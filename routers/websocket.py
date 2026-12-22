import json
import logging

from fastapi import APIRouter, WebSocket, WebSocketDisconnect, Depends
from managers.connection_manager import ConnectionManager
from managers.device_manager import DeviceManager
from managers import session_log

logger = logging.getLogger(__name__)

router = APIRouter()


def get_manager():
    from app.main import manager
    return manager


def get_devices():
    from app.main import device_manager
    return device_manager


@router.websocket("/ws")
async def websocket_endpoint(
    websocket: WebSocket,
    manager: ConnectionManager = Depends(get_manager),
    devices: DeviceManager = Depends(get_devices),
):
    await manager.connect(websocket)

    # Аутентифікація WS через cookie-токен (надійно)
    from managers.auth_manager import auth_manager
    token = websocket.cookies.get("access_token")
    user = auth_manager.get_user_from_token(token) if token else None
    websocket.token = token
    websocket.app_user = user      # не 'user' — це read-only property Starlette
    if user:
        websocket.user_id = user["id"]

    is_admin = bool(user) and user.get("role") == "admin"

    # Перепідключився той самий токен (reload / повернення на вкладку) →
    # скасовуємо відкладений логаут: вкладку не закривали.
    if user:
        session_log.event("ws_open", token, role=user.get("role"))

    if token:
        from app.main import pending_logouts
        _task = pending_logouts.pop(token, None)
        if _task is not None:
            _task.cancel()
            session_log.event("ws_reconnect", token, note="pending_logout_cancelled")

    # Менеджер: авто-підписка на його прив'язаний ESP (без перемикання)
    if user and not is_admin:
        from app.main import esp_watchers
        for did, w in esp_watchers.items():
            if w.get("token") == token:
                manager.subscribe(websocket, did)
                device = devices.get_device(did)
                if device and device.latest_data:
                    await manager.send_json(websocket, {
                        "type": "esp32_data",
                        "device_id": did,
                        "data": device.latest_data.data,
                    })
                break

    await manager.broadcast_device_list()

    try:
        while True:
            raw = await websocket.receive_text()
            msg = json.loads(raw)

            # Менеджер прив'язаний до одного ESP → ігноруємо його subscribe/unsubscribe
            if user is not None and not is_admin:
                continue

            if msg["command"] == "subscribe":
                device_id = msg["device_id"]
                manager.subscribe(websocket, device_id)

                # 🔥 КРИТИЧНО: відправити ОСТАННІ дані одразу
                device = devices.get_device(device_id)
                if device and device.latest_data:
                    await manager.send_json(websocket, {
                        "type": "esp32_data",
                        "device_id": device_id,
                        "data": device.latest_data.data,
                    })

            elif msg["command"] == "unsubscribe":
                manager.unsubscribe(websocket)

    except WebSocketDisconnect:
        manager.disconnect(websocket)
        # WS розірвався. Це може бути і reload/перехід у панель, і закриття.
        # Тому логаут — відкладений: якщо за grace-період токен не повернувся
        # на монітор І не працює в панелі — вкладку закрили → звільняємо ESP.
        _u = getattr(websocket, "app_user", None)
        if _u and _u.get("role") != "admin":
            tok = getattr(websocket, "token", None)
            if tok:
                import asyncio
                from datetime import datetime, timezone
                from app.main import (
                    release_esp_for_token, revoked_tokens,
                    pending_logouts, LOGOUT_GRACE_SECONDS,
                    still_working_after_ws_close,
                )

                closed_at = datetime.now(timezone.utc)

                async def _delayed_logout(t=tok):
                    try:
                        await asyncio.sleep(LOGOUT_GRACE_SECONDS)
                    except asyncio.CancelledError:
                        return          # встиг перепідключитись — залишаємо залогіненим
                    pending_logouts.pop(t, None)

                    # Gniazdo mają tylko monitory, więc przejście z monitora do
                    # panelu wygląda dla serwera jak zamknięcie karty. Różnica:
                    # z panelu przychodzą zapytania. Kto dalej pracuje, ten
                    # zostaje — a gdy odejdzie naprawdę, zdejmie go licznik
                    # bezczynności, który te same zapytania teraz odświeżają.
                    if still_working_after_ws_close(t, closed_at):
                        session_log.event("ws_close_kept", t, reason="working_in_panel")
                        return

                    session_log.event("revoke", t, reason="ws_closed_no_reconnect",
                                      after_s=LOGOUT_GRACE_SECONDS)
                    release_esp_for_token(t)
                    revoked_tokens.add(t)
                    auth_manager.remove_session(t)
                    await manager.broadcast_device_list()

                old = pending_logouts.pop(tok, None)
                if old is not None:
                    old.cancel()
                # Za 15 s decyzja: sesja zostaje, jeśli token wrócił na monitor
                # albo pracuje w panelu; znika, jeśli karty naprawdę nie ma.
                session_log.event("ws_close", tok, role=_u.get("role"),
                                  logout_in_s=LOGOUT_GRACE_SECONDS)
                pending_logouts[tok] = asyncio.create_task(_delayed_logout())


# ==========================================================================
# WEBSOCKET ДЛЯ ESP32 (постійне зʼєднання замість HTTP POST /api/data2/{id})
# --------------------------------------------------------------------------
# ESP тримає один відкритий сокет і шле на кожен скан {"rfid": "..."}.
# Поля телеметрії в тому порядку, у якому їх зручно читати в журналі. Ключ —
# як його шле плата, значення — як воно зветься в рядку логу.
_POLA_DIAG = (
    ("ver", "v"),
    ("up", "up"),
    ("rssi", "rssi"),
    ("chan", "chan"),
    ("bssid", "bssid"),
    ("wsDrops", "wsDrops"),
    ("wifiDrops", "wifiDrops"),
    ("ackMisses", "ackMisses"),
    ("loopMaxMs", "loopMax"),
    ("sdMaxMs", "sdMax"),
    ("logBytes", "logBytes"),
    ("heap", "heap"),
    ("nfc", "nfc"),
)


def _zapisz_diag(device_id: str, diag: object) -> None:
    """Телеметрія плати — одним рядком у журнал, придатним для grep.

    Навмисно без бази: це потік раз на хвилину з кожного читача, а цінність
    його — у порівнянні сусідніх хвилин, не в історії за місяць. Рядок іде на
    рівні INFO поруч із розривами того ж пристрою, тож обидва видно разом.
    """
    if not isinstance(diag, dict):
        logger.warning("Device %s: diag nie jest obiektem (%r)", device_id, diag)
        return

    czesci = [
        f"{etykieta}={diag[klucz]}" for klucz, etykieta in _POLA_DIAG if klucz in diag
    ]
    # Поля, яких немає в переліку, теж не губимо: прошивка може додати нове
    # раніше, ніж сервер про нього дізнається.
    znane = {klucz for klucz, _ in _POLA_DIAG}
    czesci += [f"{k}={v}" for k, v in diag.items() if k not in znane]

    logger.info("Device %s DIAG %s", device_id, " ".join(czesci) or "(pusto)")


# Сервер проганяє через ту саму process_rfid() (спільна з HTTP) і відсилає
# назад ack {"type":"ack","status":...,"message":...,"code":...} для beep-фідбека.
# ==========================================================================

# Як часто живий сокет підтверджує, що плата на звʼязку. Винесено в константу,
# щоб тест не чекав реальної хвилини.
WS_KEEPALIVE_SECONDS = 60


@router.websocket("/ws/device/{device_id}")
async def esp_device_websocket(
    websocket: WebSocket,
    device_id: str,
    manager: ConnectionManager = Depends(get_manager),
    devices: DeviceManager = Depends(get_devices),
):
    import asyncio
    import time
    from datetime import datetime
    from routers.api import process_rfid
    from db.session import async_session

    await websocket.accept()

    # Попереднє зʼєднання тієї самої плати ще може бути живим: читач
    # перепідключається за три секунди, а сервер помічає мертвий сокет аж за
    # шістдесят (ws-ping-timeout). Закриваємо старе одразу — інакше воно просто
    # доживає хвилину, тримаючи зайвий хендлер і зайвий keepalive.
    poprzednie = devices.get_device(device_id)
    stare_gniazdo = poprzednie.connection if poprzednie else None

    # Позначаємо пристрій онлайн і оновлюємо список у браузерних моніторах.
    # Власником стає ЦЕ зʼєднання: далі тільки воно має право гасити статус.
    devices.register_device(device_id, connection=websocket)

    if stare_gniazdo is not None and stare_gniazdo is not websocket:
        try:
            await stare_gniazdo.close(code=1012)   # 1012 = Service Restart
            logger.info("Device %s: zamknieto poprzednie gniazdo", device_id)
        except Exception:
            # Старий сокет міг уже впасти — тоді закривати нема чого.
            pass

    await manager.broadcast_device_list()

    # Діагностика розривів. Досі в лозі лишався тільки факт підключення, тож на
    # скаргу «читач відпадає» не було чим відповісти: ні скільки тривала сесія,
    # ні з чиєї ініціативи вона закрилась. Адреса клієнта показує, чи прийшло
    # зʼєднання через тунель (127.0.0.1), чи напряму з локальної мережі.
    sesja_start = time.monotonic()
    klient = f"{websocket.client.host}:{websocket.client.port}" if websocket.client else "?"
    ramek = 0
    diagow = 0
    powod = "unknown"
    logger.info("Device %s WS connected from %s", device_id, klient)

    # Keepalive: поки WS живий (живлення+інтернет) — тримаємо last_seen свіжим,
    # щоб cleanup_offline_devices не зняв девайс офлайн за простій.
    #
    # Заразом це страхувальна сітка для статусу. Раніше keepalive мовчки
    # піднімав is_online, нікому про це не кажучи: на сервері стан був уже
    # правильний, а в браузері лишалося 🔴 до наступної випадкової події або до
    # F5. Тепер зміна статусу завжди доїжджає до моніторів.
    async def _keepalive():
        try:
            while True:
                await asyncio.sleep(WS_KEEPALIVE_SECONDS)
                if not devices.owns_connection(device_id, websocket):
                    return   # плату перехопило свіжіше зʼєднання — це вже не наша справа
                dev = devices.get_device(device_id)
                if not dev:
                    return
                dev.last_seen = datetime.now()
                if not dev.is_online:
                    dev.is_online = True
                    logger.info("Device %s: status wrocil na online", device_id)
                    await manager.broadcast_device_list()
        except asyncio.CancelledError:
            pass

    ka_task = asyncio.create_task(_keepalive())

    try:
        while True:
            raw = await websocket.receive_text()

            try:
                data = json.loads(raw)
            except json.JSONDecodeError:
                await websocket.send_json(
                    {"type": "ack", "status": "error", "message": "invalid json"}
                )
                continue

            # Телеметрія читача: не прикладання, а розповідь про себе — рівень
            # сигналу, канал, лічильники розривів, найдовший оберт loop() і
            # тривалість запису на картку. Без неї стан плати можна дізнатись
            # лише вийнявши з неї SD, а читачі стоять на складі.
            if isinstance(data, dict) and "diag" in data:
                diagow += 1
                _zapisz_diag(device_id, data.get("diag"))
                continue

            # Кожне повідомлення — своя короткоживуча DB-сесія.
            # event_suffix="_v2" → події йдуть у новий монітор /monitor2.
            ramek += 1
            async with async_session() as db:
                result = await process_rfid(
                    device_id, data, devices, manager, db, event_suffix="_v2"
                )

            # Відповідь назад на ESP: за "code" він і вирішує, як пікати.
            # Поле додане пізніше — стара прошивка його просто ігнорує.
            await websocket.send_json(
                {
                    "type": "ack",
                    "status": result.get("status"),
                    "message": result.get("message"),
                    "code": result.get("code"),
                }
            )

    except WebSocketDisconnect as rozlaczenie:
        # Kod zamkniecia mowi, kto zerwal: 1000/1001 to czyste pozegnanie,
        # 1006 - zerwanie bez ramki zamykajacej (zanik sieci, tunel, zasilanie).
        powod = f"close code={rozlaczenie.code}"
    except Exception as blad:
        powod = f"{type(blad).__name__}: {blad}"
        raise
    else:
        powod = "loop ended"
    finally:
        logger.info(
            "Device %s WS closed after %.0fs, frames=%d, diag=%d (%s)",
            device_id, time.monotonic() - sesja_start, ramek, diagow, powod,
        )
        ka_task.cancel()
        # Гасимо статус ТІЛЬКИ якщо плата досі наша. Інакше ми — старе
        # зʼєднання, що доживало свою хвилину, а читач уже кілька секунд як
        # працює через нове: затерти йому статус означало б показати 🔴 на
        # справній платі й лишити це висіти до наступного оновлення сторінки.
        if devices.owns_connection(device_id, websocket):
            device = devices.get_device(device_id)
            if device:
                device.mark_offline()
            await manager.broadcast_device_list()
        else:
            logger.info(
                "Device %s: stare gniazdo zamkniete, status zostaje (plytka ma nowe)",
                device_id,
            )
