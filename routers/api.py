import logging
from datetime import datetime, timezone

from fastapi import APIRouter, Depends, HTTPException
from fastapi import status
from typing import Dict, Any
from sqlalchemy.ext.asyncio import AsyncSession
from sqlalchemy import select
from sqlalchemy.orm import selectinload

from managers.connection_manager import ConnectionManager
from managers.device_manager import DeviceManager
from managers.config_manager import config_manager
from managers.service_card_manager import service_card_manager
from db.session import get_db
from models.db_employee import EmployeeDB
from models.db_device import DeviceDB, DeviceType
from models.db_transaction import TRANSACTION_SOURCE_BORROWED, TransactionDB
from models.db_guest import DBGuest
from services import borrowed_cards
from schemas.transaction import TransactionType
from routers.auth import get_current_user
from app.dependencies.admin import forbid_observer

logger = logging.getLogger(__name__)

router = APIRouter(prefix="/api", tags=["API"])

# ---------- DEPENDENCIES ----------

def get_manager():
    from app.main import manager
    return manager


def get_devices():
    from app.main import device_manager
    return device_manager


def zrodlo_rejestracji(session) -> str | None:
    """Czym otwarto sesje: karta zastepcza zostawia slad w historii.

    None = zwykla karta pracownika; tak powstaje wiekszosc wierszy i tak
    wygladaja wszystkie dotychczasowe.
    """
    return TRANSACTION_SOURCE_BORROWED if getattr(session, "borrowed", False) else None


def komunikat_zablokowanego(employee) -> str:
    """Jeden komunikat dla czytnika i dla monitora.

    Znacznik expired stawia dziś tylko administrator. Karta gościa po terminie
    odczepia się od pracownika (puste rfid), więc jej sam czytnik już nie zna i
    ten komunikat jej nie dotyczy.
    """
    return (
        f"Pracownik {employee.wms_login} jest zablokowany — rejestracja "
        f"niemożliwa. Skontaktuj się z administratorem."
    )


# ===============================
# REGISTRATION PERMISSION CHECK (STRICT AND)
# ===============================
async def can_register_on_device(
    device_id: str,
    manager,
):
    """
    Дозвіл на реєстрацію якщо є websocket-слухач цього ESP, який
    ЗАЛОГІНЕНИЙ і авторизований (його user_id є в esp_allowed_users).
    Гість-слухач (user_id=None) права не дає.
    """

    from app.main import esp_allowed_users

    # users які дозволили реєстрацію
    device_users = esp_allowed_users.get(device_id, set())
    if not device_users:
        return False

    # має бути слухач, чий user_id входить у device_users (авторизований)
    for ws, subscribed in manager.connections.items():
        if subscribed == device_id and getattr(ws, "user_id", None) in device_users:
            return True

    return False


async def registration_authorizer_id(device_id: str, manager) -> int | None:
    """Хто саме дозволив видачу на цьому ESP.

    Це менеджер, який при вході обрав цей пристрій для прослуховування,
    або (за старою логікою) адмін, що підписався на нього вручну.
    Повертає users.id або None, якщо авторизованого слухача немає.
    """
    from app.main import esp_allowed_users, esp_watchers

    watcher = esp_watchers.get(device_id)
    if watcher and watcher.get("user_id") is not None:
        return watcher["user_id"]

    device_users = esp_allowed_users.get(device_id, set())
    for ws, subscribed in manager.connections.items():
        if subscribed == device_id:
            uid = getattr(ws, "user_id", None)
            if uid in device_users:
                return uid
    return None


# ---------- CORE RFID PROCESSING (спільне для HTTP і WebSocket) ----------

async def process_rfid(
    device_id: str,
    data: Dict[str, Any],
    devices: DeviceManager,
    manager: ConnectionManager,
    db: AsyncSession,
    event_suffix: str = "",
) -> Dict[str, Any]:
    """Спільна бізнес-логіка обробки RFID від ESP32 — єдина на всі транспорти.

    Викликається WebSocket-ендпоінтом /ws/device/{device_id} (на ньому
    живуть реальні читачі) і HTTP-резервом POST /data2/{device_id}.

    event_suffix керує тим, який монітор слухає події:
      "_v2"  → type=esp32_data_v2 / registration_status_v2   (/monitor2)
      ""     → без суфікса; сюди слухав старий /monitor і ніхто вже так
             не викликає

    Транслює стан у браузерні монітори і повертає
    {"status": ui_status, "message": ui_message}, щоб транспорт (напр. WS)
    міг віддати фідбек назад на ESP (beep success/error).
    """
    from app.main import registration_manager, esp_allowed_users

    device = devices.update_device_data(device_id, data)

    # Сервісна картка не є ні перепусткою, ні логіном — це ключ від плати.
    # Прошивка 1.0.11+ розпізнає її сама й сюди не шле нічого; цей фрагмент
    # потрібен старішим платам, щоб технік дістав зрозумілу відповідь
    # («karta serwisowa», а не «nieznana karta») і бачив, що картка в системі
    # таки є. Стоїть ПЕРЕД входом карткою свідомо: відкрите вікно логіну має
    # далі чекати на картку менеджера, а не вважати цей дотик невдалою спробою.
    if data.get("rfid"):
        if await service_card_manager.is_service_card(db, data["rfid"]):
            logger.info(
                "Device %s: karta serwisowa %s (firmware bez trybu serwisowego)",
                device_id, data["rfid"],
            )
            odpowiedz = {
                "status": "info",
                "message": "Karta serwisowa - ta wersja firmware nie ma trybu serwisowego",
                "code": "service_card",
            }
            await manager.broadcast_device_data(
                device_id,
                {
                    "type": f"registration_status{event_suffix}",
                    "device_id": device_id,
                    "status": odpowiedz["status"],
                    "message": odpowiedz["message"],
                },
            )
            return odpowiedz

    # Вхід карткою: якщо цей читач ЗАРАЗ чекає на картку замість клавіатури,
    # прикладання йде на вхід, а не на видачу. Вікно відкриває сам менеджер з
    # екрана логіну, живе воно хвилину і скасовується — тож звичайна робота
    # читача не змінюється ніяк, поки ніхто на нього не чекає.
    if data.get("rfid"):
        from routers.auth import nfc_login_attempt

        odpowiedz = await nfc_login_attempt(device_id, data["rfid"], db)
        if odpowiedz is not None:
            await manager.broadcast_device_data(
                device_id,
                {
                    "type": f"registration_status{event_suffix}",
                    "device_id": device_id,
                    "status": odpowiedz["status"],
                    "message": odpowiedz["message"],
                },
            )
            return odpowiedz
    # Broadcast ESP data
    if device.latest_data:
        await manager.broadcast_device_data(
            device_id,
            {
                "type": f"esp32_data{event_suffix}",
                "device_id": device_id,
                "data": device.latest_data.data,
            }
        )

    await manager.broadcast_device_list()

    # Отримати конфіг динамічно з БД
    config = await config_manager.get_config(db)
    allow_registration_without_login = config.get("allow_registration_without_login", False)

    if allow_registration_without_login:
        can_register = True
    else:
        can_register = await can_register_on_device(device_id, manager)

    # менеджер, який дозволив видачу — пишемо його в історію реєстрацій
    authorizer_id = await registration_authorizer_id(device_id, manager)

    rfid = data.get("rfid")
    ui_message = None
    ui_status = "info"
    # Kod maszynowy obok komunikatu: czytnik reaguje dźwiękiem na kod, a nie na
    # treść zdania — przeredagowanie komunikatu nie zepsuje wtedy buzzera.
    ui_code = None

    if not rfid:
        return {"status": "info", "message": None, "code": None}

    # ---------- EMPLOYEE ----------
    result = await db.execute(
        select(EmployeeDB)
        .options(selectinload(EmployeeDB.devices))
        .where(EmployeeDB.rfid == rfid)
    )
    employee = result.scalar_one_or_none()

    # Pracownik przylozyl wlasna karte, a ma na rekach zastepcza: znalazla sie,
    # wiec pozyczke zamykamy od razu i karta wraca do puli.
    zwrocona = None
    if employee is not None:
        pozyczka_pracownika = await borrowed_cards.aktywna_pracownika(db, employee.id)
        if pozyczka_pracownika is not None:
            await borrowed_cards.zwroc(
                db, pozyczka_pracownika, borrowed_cards.POWOD_WLASNA_KARTA,
                guest=pozyczka_pracownika.guest,
            )
            zwrocona = pozyczka_pracownika.guest.name if pozyczka_pracownika.guest else None

    # Karty zastepczej nie ma wsrod pracownikow — pracownika znajdujemy po
    # wierszu pozyczki. employees.rfid zostaje nietkniete, wiec sesja, sprzet
    # i historia ida na ten sam rekord co przy wlasnej karcie.
    pozyczka = None
    pozyczka_po_terminie = None
    if employee is None:
        pozyczka = await borrowed_cards.aktywna_po_rfid(db, rfid)
        if pozyczka is not None:
            if pozyczka.expires_at <= borrowed_cards.teraz_utc():
                # Zadanie w tle chodzi co pol godziny, wiec karta po terminie
                # moze jeszcze tu trafic. Zwalniamy ja w tej samej chwili,
                # zamiast udawac, ze nic sie nie stalo.
                await borrowed_cards.zwroc(
                    db, pozyczka, borrowed_cards.POWOD_TERMIN, guest=pozyczka.guest,
                )
                pozyczka_po_terminie = pozyczka
                pozyczka = None
            else:
                employee = pozyczka.employee

    if pozyczka_po_terminie is not None:
        registration_manager.end(device_id)
        ui_message = (
            "Karta zastępcza straciła ważność — rejestracja niemożliwa. "
            "Zgłoś się do kierownika po nową."
        )
        ui_status = "error"
        ui_code = "unknown_rfid"

    elif employee:
        if can_register:
            if employee.expired:
                # Zablokowany pracownik nie otwiera sesji. Wcześniej sesja
                # startowała mimo ostrzeżenia, więc sprzęt dawało się na niego
                # wydać tak samo jak na kartę czynną. Zamykamy też sesję otwartą
                # chwilę wcześniej na tym czytniku — inaczej urządzenie
                # przyłożone po tej karcie trafiłoby do poprzedniego pracownika.
                registration_manager.end(device_id)
                ui_message = komunikat_zablokowanego(employee)
                ui_status = "error"
            else:
                registration_manager.start_or_replace(
                    device_id, employee, borrowed=pozyczka is not None
                )
                ui_message = (
                    f"Pracownik {employee.wms_login} aktywny"
                    f"{' (karta zastępcza)' if pozyczka is not None else ''}. "
                    f"Przyłóż skaner lub drukarkę"
                )
                print("ui message:", ui_message)
                ui_status = "success"
        else:
            result = await db.execute(
                    select(DeviceDB).where(DeviceDB.employee_id == employee.id)
                )
            print("Employee devices query result:", result)
            user_devices = result.scalars().all()

            if user_devices:
                ui_message = (
                    f"Pracownik {employee.wms_login} posiada: "
                    f"{', '.join(f'{d.type.value}: {d.name}' for d in user_devices)}."
                )
            else:
                ui_message = (
                    f"Pracownik {employee.wms_login} nie posiada żadnego sprzętu."
                )
            print("ui message:", ui_message)
            ui_status = "info"
            if employee.expired:
                ui_message = komunikat_zablokowanego(employee)
                ui_status = "warning"

        if zwrocona and ui_message:
            ui_message = f"{ui_message} Karta zastępcza {zwrocona} zwrócona."

    else:
        # ---------- DEVICE ----------
        result = await db.execute(
            select(DeviceDB).where(DeviceDB.rfid == rfid)
        )
        device_db = result.scalar_one_or_none()

        if not device_db:
            ui_message = "Nieznany RFID"
            ui_status = "error"
            ui_code = "unknown_rfid"
            guest = await db.execute(
                select(DBGuest).where(DBGuest.rfid == rfid, DBGuest.used == False)
            )
            guest = guest.scalar_one_or_none()
            if guest:
                ui_message = f"To jest: {guest.name}"
                ui_status = "success"
                ui_code = None

        else:
            if not can_register:
                if device_db.employee_id is None:
                    ui_message = (
                        f"{device_db.type.value} {device_db.name} nie jest przypisany do nikogo. "
                    )
                    ui_status = "info"
                else:
                    employee_full_name = await db.execute(
                        select(EmployeeDB).where(EmployeeDB.id == device_db.employee_id)
                    )
                    employee_full_name = employee_full_name.scalar_one_or_none()
                    ui_message = (
                        f"{device_db.type.value} {device_db.name} "
                        f"należy do {employee_full_name.wms_login}. "
                        f"Brak uprawnień do rejestracji."
                    )
                    ui_status = "info"
            else:
                session = registration_manager.get(device_id)

                # brak sesji pracownika
                if not session:
                    if device_db.employee_id is not None:
                        device_db.employee_id = None
                        await db.commit()

                        ui_message = f"{device_db.type.value} {device_db.name} został odpięty"
                        ui_status = "success"

                        transaction = TransactionDB(
                            type=TransactionType.unregistered,
                            device_id=device_db.id,
                            employee_id=None,
                            manager_id=authorizer_id,
                        )
                        db.add(transaction)
                        await db.commit()
                    else:
                        ui_message = "Najpierw przyłóż kartę pracownika"
                        ui_status = "error"

                else:
                    employee = session.employee

                    result = await db.execute(
                        select(DeviceDB).where(DeviceDB.employee_id == employee.id)
                    )
                    user_devices = result.scalars().all()
                    # Sprzęt tego typu, który pracownik ma w rękach. W komunikacie
                    # ma stać jego nazwa — wcześniej szła nazwa właśnie
                    # zeskanowanego, czyli tego jednego, którego pracownik NIE ma.
                    posiadany = next(
                        (d for d in user_devices if d.type == device_db.type), None
                    )

                    if posiadany is not None:
                        ui_message = (
                            f"Pracownik już posiada {posiadany.type.value} {posiadany.name}"
                        )
                        ui_status = "error"
                    else:
                        device_db.employee_id = employee.id
                        await db.commit()

                        result = await db.execute(
                            select(DeviceDB)
                            .where(DeviceDB.employee_id == employee.id)
                        )
                        user_devices = result.scalars().all()
                        owned_types = {d.type.value for d in user_devices}

                        if owned_types == {"scanner", "printer"}:
                            registration_manager.end(device_id)

                            scanner = next(d for d in user_devices if d.type.value == DeviceType.scanner.value)
                            printer = next(d for d in user_devices if d.type.value == DeviceType.printer.value)
                            ui_message = (
                                f"{employee.wms_login} "
                                f"ma już skaner {scanner.name} i drukarkę {printer.name}. "
                                f"Rejestracja zakończona."
                            )
                            ui_status = "success"
                            transaction = TransactionDB(
                                type=TransactionType.registered,
                                device_id=device_db.id,
                                employee_id=employee.id,
                                manager_id=authorizer_id,
                                source=zrodlo_rejestracji(session),
                            )
                            db.add(transaction)
                            await db.commit()
                        else:
                            registration_manager.refresh(device_id)
                            ui_message = (
                                f"{device_db.type.value} {device_db.name} "
                                f"przypisano do {employee.wms_login}"
                            )
                            ui_status = "success"
                            transaction = TransactionDB(
                                type=TransactionType.registered,
                                device_id=device_db.id,
                                employee_id=employee.id,
                                manager_id=authorizer_id,
                                source=zrodlo_rejestracji(session),
                            )
                            db.add(transaction)
                            await db.commit()

    session = registration_manager.get(device_id)
    timeout_left = None
    if session:
        # обчислюємо скільки секунд залишилось до закінчення сесії
        timeout_left = (session.started_at + registration_manager.timeout - datetime.now(timezone.utc)).total_seconds()
        timeout_left = max(0, timeout_left)
        print(f"Timeout left for device {device_id}: {timeout_left} seconds")

    await manager.broadcast_device_data(
        device_id,
        {
            "type": f"registration_status{event_suffix}",
            "status": ui_status,
            "message": ui_message,
            "session": {
                "timeout_seconds": timeout_left
            } if session else None
        },
    )

    return {"status": ui_status, "message": ui_message, "code": ui_code}


# ---------- DATA ENDPOINT (ESP32) ----------
# HTTP-резерв для прошивки: живі читачі сидять на /ws/device/{id}.
# Старий /data/{device_id} видалений — він дублював логіку process_rfid
# окремою копією на ~240 рядків, тому правки треба було вписувати двічі.

@router.post("/data2/{device_id}")
async def receive_esp32_data_v2(
    device_id: str,
    data: Dict[str, Any],
    devices: DeviceManager = Depends(get_devices),
    manager: ConnectionManager = Depends(get_manager),
    db: AsyncSession = Depends(get_db),
    current_user: dict = Depends(get_current_user(False)),
):
    # Події йдуть із суфіксом _v2 (esp32_data_v2 /
    # registration_status_v2) — туди, куди слухає /monitor2.
    await process_rfid(device_id, data, devices, manager, db, event_suffix="_v2")
    return {"status": "ok"}


# ---------- ESP SUBSCRIBE / UNSUBSCRIBE ----------

@router.post("/subscribe-esp/{esp_id}")
async def subscribe_esp(
    esp_id: str,
    current_user: dict = Depends(forbid_observer)
):
    from app.main import esp_allowed_users

    if esp_id not in esp_allowed_users:
        esp_allowed_users[esp_id] = set()

    esp_allowed_users[esp_id].add(current_user["id"])

    return {
        "status": "success",
        "message": f"User {current_user['username']} can now register devices on ESP {esp_id}",
    }


@router.post("/unsubscribe-esp/{esp_id}")
async def unsubscribe_esp(
    esp_id: str,
    current_user: dict = Depends(get_current_user())
):
    from app.main import esp_allowed_users

    if esp_id in esp_allowed_users:
        esp_allowed_users[esp_id].discard(current_user["id"])
        if not esp_allowed_users[esp_id]:
            esp_allowed_users.pop(esp_id)

    return {
        "status": "success",
        "message": f"User {current_user['username']} stopped listening to ESP {esp_id}",
    }


# ---------- DEVICES ----------

@router.post("/devices", status_code=status.HTTP_201_CREATED)
async def create_device(
    payload: Dict[str, Any],
    db: AsyncSession = Depends(get_db),
):
    rfid = payload.get("rfid")
    if not rfid:
        raise HTTPException(400, "rfid is required")

    result = await db.execute(
        select(DeviceDB).where(DeviceDB.rfid == rfid)
    )
    if result.scalar_one_or_none():
        raise HTTPException(409, "Device with this RFID already exists")

    device = DeviceDB(
        name=payload.get("name"),
        rfid=rfid,
        serial_number=payload.get("serial_number"),
        type=payload.get("type"),
    )

    db.add(device)
    await db.commit()
    await db.refresh(device)

    return {
        "id": device.id,
        "name": device.name,
        "rfid": device.rfid,
        "serial_number": device.serial_number,
        "type": device.type,
    }


@router.post("/end-session/{device_id}")
async def end_session(
        device_id: str,
        manager: ConnectionManager = Depends(get_manager),
    ):
    from app.main import registration_manager

    session = registration_manager.get(device_id)
    if not session:
        return {"status": "error", "message": "Brak aktywnej sesji"}

    registration_manager.sessions.pop(device_id, None)

    await manager.broadcast_device_data(
            device_id,
            {
                "type": "registration_status",
                "status": "info",
                "message": f"Sesja dla {device_id} zakończona",
                "session": None
            },
        )

    return {
        "status": "success",
        "message": f"Sesja dla {device_id} zakończona",
    }
