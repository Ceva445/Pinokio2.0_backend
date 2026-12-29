"""Головний файл додатку"""
import logging
import asyncio
from fastapi import FastAPI, Request, status
from fastapi.exception_handlers import http_exception_handler
from fastapi.responses import RedirectResponse
from starlette.exceptions import HTTPException as StarletteHTTPException
from fastapi.staticfiles import StaticFiles
from contextlib import asynccontextmanager

from config import STATIC_DIR, LOG_CONFIG, templates
from managers.connection_manager import ConnectionManager
from managers.device_manager import DeviceManager
from routers import api, email_agent, pages, websocket, auth, firmware
from fastapi.middleware.cors import CORSMiddleware
from managers.registration_manager import RegistrationManager
from managers.auth_manager import auth_manager
from managers.config_manager import config_manager
from sqlalchemy.ext.asyncio import AsyncSession
from pathlib import Path
import sys
from routers.admin.api import router as admin_api_router
from routers.admin.api_users import router as admin_users_api_router
from routers.admin.device_statuses import router as admin_device_statuses_router
from routers.admin.api_sites import router as admin_sites_router
from routers.admin.api_system_config import router as admin_system_config_router
from routers.admin.api_borrowed_cards import router as admin_borrowed_cards_router
from routers.admin.api_firmware import router as admin_firmware_router
from routers.admin.pages import router as admin_pages_router
from routers.admin.admin_transactions import router as admin_transactions_router
from routers.admin.admin_device_transactions import router as admin_device_transactions_router
from routers.admin.reports import router as admin_reports_router
from routers.admin.report_usage import router as admin_usage_report_router
from routers.admin.report_wms import router as admin_wms_report_router
from routers.wms_import import router as wms_import_router
from routers.manager.pages import router as manager_pages_router
from routers.manager.api_transactions import router as manager_transactions_router
from routers.manager.api_devices import router as manager_devices_router
from routers.damage_reports import router as damage_reports_router



# Налаштування логування
logging.basicConfig(**LOG_CONFIG)
logger = logging.getLogger(__name__)

# Глобальні менеджери
device_manager = DeviceManager(timeout_minutes=5)
manager = ConnectionManager(device_manager)
registration_manager = RegistrationManager(timeout_seconds=7)
esp_allowed_users: dict[str, set[int]] = {}
# --- Вибір ESP при логіні (ексклюзивна прив'язка, тільки менеджери) ---
esp_watchers: dict[str, dict] = {}   # device_id → {"user_id", "username", "token"}
# --- Вхід карткою: читач, який ЗАРАЗ чекає на картку замість клавіатури ---
# Одне вікно на читач. Поки воно відкрите, прикладена картка йде на вхід, а не
# на видачу — тож вікно свідомо коротке і його можна скасувати.
nfc_login_waits: dict[str, dict] = {}   # device_id → {"nonce", "opened_at", "result"}
NFC_LOGIN_TTL_SECONDS = 60
revoked_tokens: set[str] = set()     # токени, «виловлені» на закритті вкладки (WS-розрив)
# Розрив WS ≠ закриття вкладки (reload/перехід теж рвуть сокет), тому логаут
# відкладаємо: якщо той самий токен перепідключився за LOGOUT_GRACE_SECONDS —
# скасовуємо. Реально розлогінюємо тільки якщо вкладку закрили назовсім.
LOGOUT_GRACE_SECONDS = 15
pending_logouts: dict[str, object] = {}   # token → asyncio.Task відкладеного логауту
# Остання активність (скан) на ESP — для авто-вилогування менеджера при простої.
# Час у хвилинах налаштовується в адмінці (manager_idle_logout_minutes, 0 = вимкнено).
esp_last_activity: dict[str, "datetime"] = {}   # device_id → datetime (aware, UTC)

# Kiedy człowiek ostatnio coś zrobił danym tokenem — otworzył stronę, szukał,
# zapisał. Gniazdo /ws mają tylko monitory, więc przejście z monitora do panelu
# rwie je tak samo jak zamknięcie karty. Po tym rozróżniamy jedno od drugiego:
# kto dalej klika w panelu, ten karty nie zamknął.
token_last_user_request: dict[str, "datetime"] = {}   # token → datetime (aware, UTC)

# Zapytania, które strona wysyła sama, bez udziału człowieka. base.html co 5 s
# sprawdza /auth/me — gdyby to się liczyło, zapomniana karta trzymałaby sesję
# i czytnik w nieskończoność.
AUTOMATIC_PATHS = frozenset({"/auth/me"})

# Nowa strona potrafi dojść do serwera ułamek sekundy PRZED zerwaniem gniazda
# starej — przeglądarka najpierw pyta o nową, potem zamyka poprzednią.
NAVIGATION_OVERLAP_SECONDS = 5

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))


async def load_config_on_startup():
    """Завантажити конфіги з БД при старті та оновити менеджери"""
    try:
        from db.session import engine
        from sqlalchemy.ext.asyncio import async_sessionmaker
        
        async_session_factory = async_sessionmaker(engine, class_=AsyncSession, expire_on_commit=False)
        
        async with async_session_factory() as db:
            config = await config_manager.get_config(db)
            
            # Оновити менеджери з конфігами з БД
            if "device_timeout_minutes" in config:
                device_manager.update_timeout(config["device_timeout_minutes"])
                logger.info(f"Device timeout set to {config['device_timeout_minutes']} minutes")
            
            if "registration_timeout_seconds" in config:
                registration_manager.update_timeout(config["registration_timeout_seconds"])
                logger.info(f"Registration timeout set to {config['registration_timeout_seconds']} seconds")
            
            logger.info("Configuration loaded from database successfully")
    except Exception as e:
        logger.warning(f"Could not load config from database on startup: {e}")
        logger.info("Using default configuration values")


@asynccontextmanager
async def lifespan(app: FastAPI):
    logger.info("ESP32 Multi-Device Monitor started")
    
    # Завантажити конфіги з БД при старті
    await load_config_on_startup()
    
    cleanup_task = asyncio.create_task(cleanup_offline_devices())
    auth_cleanup_task = asyncio.create_task(cleanup_auth_sessions())
    registration_cleanup_task = asyncio.create_task(cleanup_registration_sessions())
    employee_expiration_task = asyncio.create_task(do_employee_expired_if_needed())
    email_scheduler_task = asyncio.create_task(email_notification_scheduler())
    idle_logout_task = asyncio.create_task(manager_idle_logout_watchdog())
    wms_report_task = asyncio.create_task(wms_report_scheduler())

    yield

    _bg_tasks = [cleanup_task, auth_cleanup_task, registration_cleanup_task, employee_expiration_task, email_scheduler_task, idle_logout_task, wms_report_task]
    for task in _bg_tasks:
        task.cancel()

    for task in _bg_tasks:
        try:
            await task
        except asyncio.CancelledError:
            pass

    logger.info("ESP32 Multi-Device Monitor stopped")


async def zdejmij_karty_po_terminie(db: AsyncSession, godzin: int) -> dict:
    """Jedno przejście: karty po terminie wracają do puli.

    Ważność liczy się od chwili wydania karty — pole last_used_at. Karta
    wydana w poniedziałek o 8:00 przy progu 23 godzin jest martwa we wtorek
    o 7:00, niezależnie od tego, czy ktoś nią jeszcze skanował.

    Po terminie karta odczepia się od pracownika: pracownikowi zostaje puste
    rfid, czyli żadnej rejestracji, a karta wraca na listę wolnych i można ją
    wydać komuś innemu. Sam pracownik zostaje w bazie razem z historią i
    loginem WMS — przy ponownym zatrudnieniu bierze się ten sam rekord, zamiast
    zakładać drugi z dopiskiem w loginie.
    """
    from datetime import datetime, timedelta, timezone
    from sqlalchemy import select
    from sqlalchemy.orm import selectinload

    from models.db_borrowed_card import BorrowedCardDB
    from models.db_employee import EmployeeDB
    from models.db_guest import DBGuest

    teraz = datetime.now(timezone.utc).replace(tzinfo=None)

    # Karta pozyczona pracownikowi ma wlasny, krotszy termin i wlasne zadanie.
    # Gdyby wpadla tutaj, ten przebieg zwolnilby ja wczesniej, zostawiajac
    # otwarty wiersz pozyczki - czyli karte wydana i wolna naraz.
    pozyczone = select(BorrowedCardDB.guest_id).where(BorrowedCardDB.returned_at.is_(None))

    # Karty wydane, którym nikt nie zapisał daty. Dawniej tworzenie pracownika
    # tymczasowego ustawiało samo used=True, więc warunek "last_used_at nie
    # jest puste" odrzucał je na zawsze i nic nigdy nie wygasało. Takim kartom
    # zegar rusza od teraz — lepiej policzyć je od tej chwili niż nigdy.
    bez_daty = (await db.execute(
        select(DBGuest).where(
            DBGuest.used.is_(True),
            DBGuest.last_used_at.is_(None),
            DBGuest.id.notin_(pozyczone),
        )
    )).scalars().all()
    for karta in bez_daty:
        karta.last_used_at = teraz
        logger.info("Karta %s nie miala daty wydania - licze waznosc od teraz", karta.name)

    granica = teraz - timedelta(hours=godzin)
    po_terminie = (await db.execute(
        select(DBGuest).where(
            DBGuest.used.is_(True),
            DBGuest.last_used_at.isnot(None),
            DBGuest.last_used_at < granica,
            DBGuest.id.notin_(pozyczone),
        )
    )).scalars().all()

    zdjete = 0
    for karta in po_terminie:
        pracownik = (await db.execute(
            select(EmployeeDB)
            .options(selectinload(EmployeeDB.devices))
            .where(EmployeeDB.rfid == karta.rfid)
        )).scalar_one_or_none()

        karta.used = False
        karta.last_used_at = None
        zdjete += 1

        if pracownik is None:
            logger.info("Karta %s po terminie wraca do puli - nikt jej nie trzymal", karta.name)
            continue

        # Sprzęt zostaje zapisany na pracownika: zdanie urządzenia nie wymaga
        # karty, wiec oddac je mozna i po zdjeciu karty. Do logu, zeby bylo
        # widac, komu sprzet zostal na rekach.
        w_rekach = ", ".join(f"{d.type.value}: {d.name}" for d in pracownik.devices)
        pracownik.rfid = None
        logger.info("Karta %s po terminie zdjeta pracownikowi %s%s",
                    karta.name, pracownik.wms_login,
                    f" - sprzet nadal u niego: {w_rekach}" if w_rekach else "")

    if bez_daty or zdjete:
        await db.commit()

    return {"bez_daty": len(bez_daty), "zdjete": zdjete}


async def do_employee_expired_if_needed():
    """Фонова задача: тимчасові картки знімаються після свого терміну."""
    from db.session import engine
    from sqlalchemy.ext.asyncio import async_sessionmaker

    async_session_factory = async_sessionmaker(engine, class_=AsyncSession, expire_on_commit=False)

    while True:
        try:
            # Брати інтервал з БД через конфіг-менеджер (з кешуванням)
            async with async_session_factory() as db:
                config = await config_manager.get_config(db)
                godzin = config.get("temporary_card_duration_hours", 72)
                await zdejmij_karty_po_terminie(db, godzin)

                # Karty zastepcze: wlasny termin, ta sama petla. Czytnik
                # zwalnia taka karte takze przy probie uzycia po czasie, wiec
                # polgodzinny krok nikogo nie przepuszcza dalej niz do ekranu.
                from services import borrowed_cards
                zwolnione = await borrowed_cards.zwolnij_po_terminie(db)
                if zwolnione:
                    logger.info("Karty zastepcze po terminie: %s", zwolnione)

            # Перевіряти кожні 30 хвилин
            await asyncio.sleep(30 * 60)
            
        except Exception as exc:
            logger.error("Error in employee expiration check task: %s", exc)
            # Не дозволити crash, спробувати знову через деякий час
            await asyncio.sleep(60)


async def cleanup_offline_devices():
    """Фонова задача для очищення офлайн пристроїв"""
    from db.session import engine
    from sqlalchemy.ext.asyncio import async_sessionmaker
    
    async_session_factory = async_sessionmaker(engine, class_=AsyncSession, expire_on_commit=False)
    
    while True:
        try:
            # Брати інтервал з БД через конфіг-менеджер (з кешуванням на 5 хвилин)
            async with async_session_factory() as db:
                config = await config_manager.get_config(db)
                interval = config.get("device_cleanup_interval_seconds", 300)
            
            await asyncio.sleep(interval)
            offline_devices = device_manager.cleanup_offline_devices()
            if offline_devices:
                # Сповістити клієнтів про зміни статусу
                await manager.broadcast_device_list()
        except Exception as exc:
            logger.error("Error in cleanup task: %s", exc)


async def cleanup_auth_sessions():
    from db.session import engine
    from sqlalchemy.ext.asyncio import async_sessionmaker
    
    async_session_factory = async_sessionmaker(engine, class_=AsyncSession, expire_on_commit=False)
    
    while True:
        try:
            # Брати інтервал з БД через конфіг-менеджер (з кешуванням на 5 хвилин)
            async with async_session_factory() as db:
                config = await config_manager.get_config(db)
                interval = config.get("auth_cleanup_interval_seconds", 3600)
            
            await asyncio.sleep(interval)
            auth_manager.cleanup_expired_sessions()
        except Exception as exc:
            logger.error("Error in auth cleanup task: %s", exc)


async def cleanup_registration_sessions():
    logger.info("Registration cleanup task started")
    
    while True:
        try:
            await asyncio.sleep(60)  # інтервал
            
            deleted = registration_manager.cleanup_expired()
            
            if deleted:
                logger.info(f"Removed {deleted} expired sessions")
                
        except Exception as exc:
            logger.error("Error in registration cleanup task: %s", exc)


async def email_notification_scheduler():
    """Планувальник email-нотифікацій про неповернені пристрої.

    Тикає кожні 20с; коли час (Europe/Warsaw) збігається з одним із
    email_send_times у конфізі (адмін задає в панелі) — кличе розсилку.
    Захист від подвійної відправки в межах хвилини через last_fired.
    """
    from datetime import datetime
    from zoneinfo import ZoneInfo
    from sqlalchemy.ext.asyncio import async_sessionmaker
    from db.session import engine

    tz = ZoneInfo("Europe/Warsaw")
    async_session_factory = async_sessionmaker(engine, class_=AsyncSession, expire_on_commit=False)
    last_fired = None

    logger.info("Email notification scheduler started")

    while True:
        try:
            now = datetime.now(tz)
            hhmm = now.strftime("%H:%M")
            minute_key = now.strftime("%Y-%m-%d %H:%M")

            if minute_key != last_fired:
                async with async_session_factory() as db:
                    config = await config_manager.get_config(db)
                    enabled = config.get("email_notifications_enabled", True)

                    # Окремі розклади: будні (пн-пт) / субота / неділя
                    weekday = now.weekday()  # Mon=0 ... Sat=5, Sun=6
                    if weekday == 5:
                        times_str = config.get("email_send_times_saturday")
                    elif weekday == 6:
                        times_str = config.get("email_send_times_sunday")
                    else:
                        times_str = config.get("email_send_times")

                    times = [t.strip() for t in str(times_str or "").split(",") if t.strip()]

                    if enabled and hhmm in times:
                        last_fired = minute_key
                        from routers.email_agent import run_email_notifications
                        result = await run_email_notifications(db)
                        logger.info(
                            "Scheduled email notifications fired at %s (Warsaw): %s",
                            hhmm, result
                        )

            await asyncio.sleep(20)
        except Exception as exc:
            logger.error("Error in email notification scheduler: %s", exc)
            await asyncio.sleep(30)


async def wms_report_scheduler():
    """Щоденний лист зі звітом «Praca w WMS bez pobranego sprzętu».

    Тільки в будні: у вихідні в магазині нікого немає, а порожній лист учить
    людей не відкривати листи взагалі. Години беремо з конфігурації
    (`wms_report_times`), бо таблиця з даними оновлюється о 9:00 і цей час
    може зміститися без нашої участі.
    """
    from datetime import datetime
    from zoneinfo import ZoneInfo
    from sqlalchemy.ext.asyncio import async_sessionmaker
    from db.session import engine

    tz = ZoneInfo("Europe/Warsaw")
    async_session_factory = async_sessionmaker(
        engine, class_=AsyncSession, expire_on_commit=False
    )
    last_fired = None

    logger.info("WMS report scheduler started")

    while True:
        try:
            now = datetime.now(tz)
            hhmm = now.strftime("%H:%M")
            minute_key = now.strftime("%Y-%m-%d %H:%M")

            # Mon=0 ... Fri=4; субота й неділя пропускаються.
            if minute_key != last_fired and now.weekday() < 5:
                async with async_session_factory() as db:
                    config = await config_manager.get_config(db)
                    times = [
                        t.strip()
                        for t in str(config.get("wms_report_times") or "").split(",")
                        if t.strip()
                    ]

                    if config.get("wms_report_enabled", True) and hhmm in times:
                        last_fired = minute_key
                        from services.wms_report_mail import wyslij_raport

                        wynik = await wyslij_raport(db, config)
                        logger.info(
                            "WMS report mail fired at %s (Warsaw): %s", hhmm, wynik
                        )

            await asyncio.sleep(20)
        except Exception as exc:
            logger.error("Error in WMS report scheduler: %s", exc)
            await asyncio.sleep(30)


# ===============================
# ESP SELECTION (login-bound tracking)
# ===============================
def bind_esp(device_id: str, user: dict, token: str):
    """Прив'язати менеджера (за токеном сесії) до ESP: ексклюзивно."""
    esp_watchers[device_id] = {
        "user_id": user["id"],
        "username": user["username"],
        "token": token,
    }
    esp_allowed_users.setdefault(device_id, set()).add(user["id"])
    touch_esp_activity(device_id)      # відлік простою стартує з моменту входу


def release_esp_for_token(token: str) -> str | None:
    """Зняти прив'язку за токеном (при виловлюванні/розриві). Повертає device_id."""
    token_last_user_request.pop(token, None)
    for device_id, w in list(esp_watchers.items()):
        if w.get("token") == token:
            esp_watchers.pop(device_id, None)
            esp_last_activity.pop(device_id, None)
            uid = w.get("user_id")
            if uid is not None and device_id in esp_allowed_users:
                esp_allowed_users[device_id].discard(uid)
                if not esp_allowed_users[device_id]:
                    esp_allowed_users.pop(device_id, None)
            return device_id
    return None


def esp_watcher_of(device_id: str) -> dict | None:
    return esp_watchers.get(device_id)


# ===============================
# ВХІД КАРТКОЮ (очікування на читачі)
# ===============================
def _nfc_wait_expired(wait: dict) -> bool:
    from datetime import datetime, timezone

    opened = wait.get("opened_at")
    if not opened:
        return True
    return (datetime.now(timezone.utc) - opened).total_seconds() > NFC_LOGIN_TTL_SECONDS


def nfc_wait_sweep() -> None:
    """Прибрати прострочені вікна. Кличеться перед кожним читанням: інакше
    забуте вікно тримало б читач у режимі входу до перезапуску сервера."""
    for device_id in [d for d, w in nfc_login_waits.items() if _nfc_wait_expired(w)]:
        nfc_login_waits.pop(device_id, None)
        logger.info("NFC login: okno dla %s wygaslo", device_id)


def nfc_wait_open(device_id: str, nonce: str) -> None:
    from datetime import datetime, timezone

    nfc_login_waits[device_id] = {
        "nonce": nonce,
        "opened_at": datetime.now(timezone.utc),
        "result": None,
    }
    logger.info("NFC login: czekamy na karte na %s", device_id)


def nfc_wait_of(device_id: str) -> dict | None:
    nfc_wait_sweep()
    return nfc_login_waits.get(device_id)


def nfc_wait_by_nonce(nonce: str) -> tuple[str | None, dict | None]:
    nfc_wait_sweep()
    for device_id, wait in nfc_login_waits.items():
        if wait.get("nonce") == nonce:
            return device_id, wait
    return None, None


def nfc_wait_finish(device_id: str, result: dict) -> None:
    """Покласти наслідок прикладання картки. Вікно лишається, поки по нього не
    прийде браузер — інакше людина не побачила б ні успіху, ні причини відмови."""
    wait = nfc_login_waits.get(device_id)
    if wait is not None:
        wait["result"] = result


def nfc_wait_close(device_id: str) -> None:
    nfc_login_waits.pop(device_id, None)


def note_user_request(token: str | None, path: str | None) -> None:
    """Zapytanie od człowieka: sesja żyje, a jego czytnik nie stoi bezczynnie.

    Wcześniej licznik bezczynności kasowały tylko skany. Kierownik, który
    kwadrans pisał protokół albo przeglądał raporty, wylatywał w trakcie pracy.
    """
    if not token or path in AUTOMATIC_PATHS:
        return
    from datetime import datetime, timezone

    now = datetime.now(timezone.utc)
    token_last_user_request[token] = now
    for device_id, watcher in esp_watchers.items():
        if watcher.get("token") == token:
            esp_last_activity[device_id] = now
            break


def still_working_after_ws_close(token: str, closed_at) -> bool:
    """Czy po zerwaniu gniazda ten sam człowiek dalej pracuje — tylko w panelu.

    Tak, jeśli od chwili zerwania (z zapasem na kolejność nawigacji) przyszło
    od niego choć jedno zapytanie, które sam wywołał.
    """
    from datetime import timedelta

    last = token_last_user_request.get(token)
    return last is not None and last >= closed_at - timedelta(seconds=NAVIGATION_OVERLAP_SECONDS)


def touch_esp_activity(device_id: str):
    """Зафіксувати активність (скан) на ESP — скидає таймер простою."""
    from datetime import datetime, timezone
    esp_last_activity[device_id] = datetime.now(timezone.utc)


async def force_logout_watcher(device_id: str, reason: str = "idle"):
    """Вилогувати менеджера, привʼязаного до ESP: повідомити вкладку і згасити токен."""
    watcher = esp_watchers.get(device_id)
    if not watcher:
        return None

    token = watcher.get("token")
    username = watcher.get("username")

    # Ile minęło od ostatniego skanu — przy "idle" to jedyny argument, że
    # człowiek naprawdę nic nie robił na czytniku.
    from datetime import datetime, timezone
    from managers import session_log
    last = esp_last_activity.get(device_id)
    idle_s = int((datetime.now(timezone.utc) - last).total_seconds()) if last else None
    session_log.event("revoke", token, user=username, reason=reason, esp=device_id,
                      idle_s=idle_s)

    # повідомити вкладку менеджера, щоб вона показала причину і пішла на /login
    for ws, _sub in list(manager.connections.items()):
        if getattr(ws, "token", None) == token:
            try:
                await ws.send_json({"type": "force_logout", "reason": reason})
            except Exception:
                pass
            try:
                await ws.close()
            except Exception:
                pass

    release_esp_for_token(token)
    if token:
        revoked_tokens.add(token)
        from managers.auth_manager import auth_manager
        auth_manager.remove_session(token)
        # відкладений логаут більше не потрібен
        task = pending_logouts.pop(token, None)
        if task is not None:
            task.cancel()

    await manager.broadcast_device_list()
    logger.info("Manager %s logged out from %s (%s)", username, device_id, reason)
    return username


async def manager_idle_logout_watchdog():
    """Вилоговує менеджера, якщо на його ESP давно нічого не сканували.

    Час простою задає адмін у панелі (manager_idle_logout_minutes).
    0 або відʼємне значення — функція вимкнена.
    """
    from datetime import datetime, timedelta, timezone
    from sqlalchemy.ext.asyncio import async_sessionmaker
    from db.session import engine

    async_session_factory = async_sessionmaker(engine, class_=AsyncSession, expire_on_commit=False)
    logger.info("Manager idle-logout watchdog started")

    while True:
        try:
            if esp_watchers:
                async with async_session_factory() as db:
                    config = await config_manager.get_config(db)
                minutes = int(config.get("manager_idle_logout_minutes", 15) or 0)

                if minutes > 0:
                    deadline = datetime.now(timezone.utc) - timedelta(minutes=minutes)
                    for device_id in list(esp_watchers.keys()):
                        last = esp_last_activity.get(device_id)
                        if last is None:
                            touch_esp_activity(device_id)
                            continue
                        if last < deadline:
                            await force_logout_watcher(device_id, reason="idle")

            await asyncio.sleep(20)
        except Exception as exc:
            logger.error("Error in manager idle-logout watchdog: %s", exc)
            await asyncio.sleep(30)


# ===============================
# CLEANUP USER ESP ACCESS
# ===============================
def remove_user_from_all_esps(user_id: int):
    global esp_allowed_users

    for esp_id in list(esp_allowed_users.keys()):
        esp_allowed_users[esp_id].discard(user_id)

        if not esp_allowed_users[esp_id]:
            esp_allowed_users.pop(esp_id)

    # також зняти watcher-прив'язку цього користувача
    for device_id, w in list(esp_watchers.items()):
        if w.get("user_id") == user_id:
            esp_watchers.pop(device_id, None)


def remove_user_ws_subscriptions(user_id: int):
    from app.main import manager

    for ws in list(manager.connections.keys()):
        # websocket не знає user_id напряму
        # але можна зберегти його в ws.state
        if hasattr(ws, "user_id") and ws.user_id == user_id:
            manager.unsubscribe(ws)

# Ініціалізація додатку
app = FastAPI(
    title="ESP32 Multi-Device Monitor",
    lifespan=lifespan
)

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)


# Powody, dla których sesja znika użytkownikowi pod ręką. Login pokazuje je
# jako komunikat, więc niosą je w ?reason=, a nie w surowym JSON-ie.
_LOGOUT_REASONS = {
    "Session revoked": "revoked",
    "Invalid authentication credentials": "expired",
    "Not authenticated": "expired",
    "User not found or inactive": "inactive",
}


# Z czym trafiamy na ekran logowania. Login pokazuje to jako komunikat, więc
# powód jedzie w ?reason=, a nie w surowym JSON-ie.
_LOGOUT_REASONS = {
    "Session revoked": "revoked",
    "Invalid authentication credentials": "expired",
    "Not authenticated": "expired",
    "User not found or inactive": "inactive",
}

_ERROR_REASONS = {
    403: "forbidden",
    404: "notfound",
}


def _wants_a_page(request: Request) -> bool:
    """Czy to wejście na stronę, czy zapytanie skryptu.

    Panel odpytuje API fetch-em i sam pokazuje błąd w tabeli; gdyby dostał
    przekierowanie, rozbierałby stronę logowania jako dane.
    """
    return (
        "text/html" in request.headers.get("accept", "")
        and request.headers.get("x-requested-with") != "XMLHttpRequest"
    )


def _to_login(request: Request, reason: str):
    """Przekierowanie na logowanie — chyba że to samo logowanie się wysypało;
    wtedy pętla byłaby gorsza od błędu."""
    if request.url.path.startswith("/login"):
        return None
    return RedirectResponse(url=f"/login?reason={reason}", status_code=303)


@app.exception_handler(StarletteHTTPException)
async def page_error_goes_to_login(request: Request, exc: StarletteHTTPException):
    """Błąd na otwartej stronie ma prowadzić na logowanie, a nie zostawiać JSON.

    Token żyje 12 godzin, a sesja kierownika ginie też przy zamknięciu zakładki
    monitora i po czasie bezczynności. Kiedy to trafiało w otwartą kartę, na
    ekranie lądowało samo {"detail": "Session revoked"} na białym tle —
    komunikat prawdziwy, ale dla człowieka przy wózku wyglądający jak awaria.

    Skrypty panelu dostają swój status i treść tak jak dotąd.
    """
    if not _wants_a_page(request):
        return await http_exception_handler(request, exc)

    if exc.status_code == status.HTTP_401_UNAUTHORIZED:
        reason = _LOGOUT_REASONS.get(str(exc.detail), "expired")
    else:
        reason = _ERROR_REASONS.get(exc.status_code, "error")

    return _to_login(request, reason) or await http_exception_handler(request, exc)


@app.exception_handler(Exception)
async def unhandled_error_goes_to_login(request: Request, exc: Exception):
    """Nieprzewidziany błąd: w logu pełny ślad, na ekranie ekran logowania."""
    logger.exception("Unhandled error on %s %s", request.method, request.url.path)

    if not _wants_a_page(request):
        raise exc

    redirect = _to_login(request, "error")
    if redirect is None:
        raise exc
    return redirect


@app.middleware("http")
async def no_cache_middleware(request, call_next):
    """Забороняємо кешування (браузер + Cloudflare) для всіх відповідей —
    щоб оновлення HTML/CSS/JS зʼявлялись одразу, без застарілого кешу."""
    response = await call_next(request)
    response.headers["Cache-Control"] = "no-cache, no-store, must-revalidate"
    response.headers["Pragma"] = "no-cache"
    response.headers["Expires"] = "0"
    return response


# Монтування статичних файлів
app.mount("/static", StaticFiles(directory=STATIC_DIR), name="static")

# Підключення маршрутів
app.include_router(auth.router)
app.include_router(api.router)
app.include_router(firmware.router)
app.include_router(admin_api_router)
app.include_router(admin_firmware_router)
app.include_router(admin_device_statuses_router)
app.include_router(admin_sites_router)
app.include_router(admin_users_api_router)
app.include_router(admin_system_config_router)
app.include_router(admin_borrowed_cards_router)
app.include_router(admin_pages_router)
app.include_router(admin_transactions_router)
app.include_router(admin_device_transactions_router)
app.include_router(admin_reports_router)
app.include_router(admin_usage_report_router)
app.include_router(admin_wms_report_router)
app.include_router(wms_import_router)
app.include_router(manager_pages_router)
app.include_router(manager_transactions_router)
app.include_router(manager_devices_router)
app.include_router(damage_reports_router)
app.include_router(websocket.router)
app.include_router(pages.router)
app.include_router(email_agent.router)