"""Маршрути для автентифікації користувачів"""
import secrets

from fastapi import APIRouter, Depends, HTTPException, status, Form, Request, Response
from fastapi.security import OAuth2PasswordBearer
from sqlalchemy.ext.asyncio import AsyncSession
from sqlalchemy import select
from datetime import timedelta
from pydantic import BaseModel

from db.session import get_db
from schemas.user import UserCreate, UserOut, Token, UserUpdate
from schemas.user import PasswordChange
from models.db_user import UserDB, UserRole
from models.db_employee import EmployeeDB
from managers.auth_manager import auth_manager, ACCESS_TOKEN_EXPIRE_MINUTES
from managers.config_manager import config_manager
from managers import session_log

router = APIRouter(prefix="/auth", tags=["Authentication"])

oauth2_scheme = OAuth2PasswordBearer(tokenUrl="auth/login", auto_error=False)


def get_token_from_cookie(request: Request) -> str | None:
    return request.cookies.get("access_token")

def get_current_user(required: bool = True):
    async def _get_current_user(
        request: Request,
        token: str = Depends(oauth2_scheme),
        db: AsyncSession = Depends(get_db)
    ):
        token = token or get_token_from_cookie(request)

        # 🔹 Якщо користувач НЕ обовʼязковий і токена немає
        if not token:
            if required:
                raise HTTPException(
                    status_code=status.HTTP_401_UNAUTHORIZED,
                    detail="Not authenticated",
                    headers={"WWW-Authenticate": "Bearer"},
                )
            return None

        # 🔹 Токен «виловлений» (менеджер закрив вкладку → WS-розрив) → недійсний
        from app.main import revoked_tokens
        if token in revoked_tokens:
            session_log.event("reject", token, reason="revoked_token",
                              path=session_log.path(request))
            if required:
                raise HTTPException(
                    status_code=status.HTTP_401_UNAUTHORIZED,
                    detail="Session revoked",
                )
            return None

        # 🔹 Спроба взяти з кешу (але перевіряємо, що JWT ще не протух — рівно 12 год)
        user_data = auth_manager.get_user_from_token(token)
        if user_data:
            if auth_manager.decode_token(token) is not None:
                _note_user_request(token, request)
                return user_data
            auth_manager.remove_session(token)  # токен протух → знімаємо сесію

        payload = auth_manager.decode_token(token)
        if not payload:
            session_log.event("reject", token, user="?", reason="invalid_or_expired",
                              path=session_log.path(request))
            if required:
                raise HTTPException(
                    status_code=status.HTTP_401_UNAUTHORIZED,
                    detail="Invalid authentication credentials",
                    headers={"WWW-Authenticate": "Bearer"},
                )
            return None

        username = payload.get("sub")
        if not username:
            if required:
                raise HTTPException(
                    status_code=status.HTTP_401_UNAUTHORIZED,
                    detail="Invalid authentication credentials",
                )
            return None

        result = await db.execute(
            select(UserDB).where(UserDB.username == username)
        )
        user = result.scalar_one_or_none()

        if not user or not user.is_active:
            session_log.event("reject", token, user=username, reason="user_missing_or_inactive",
                              path=session_log.path(request))
            if required:
                raise HTTPException(
                    status_code=status.HTTP_401_UNAUTHORIZED,
                    detail="User not found or inactive",
                )
            return None

        # Administrator wyrzucił tego użytkownika: wszystko, co wystawiono
        # wcześniej, jest martwe. Zbiór revoked_tokens żyje tylko w pamięci
        # procesu, więc po restarcie backendu został już tylko ten warunek.
        if user.sessions_valid_from:
            issued_at = payload.get("iat")
            cutoff = user.sessions_valid_from.timestamp()
            if issued_at is None or issued_at < cutoff:
                session_log.event("reject", token, user=username,
                                  reason="issued_before_admin_logout",
                                  path=session_log.path(request))
                if required:
                    raise HTTPException(
                        status_code=status.HTTP_401_UNAUTHORIZED,
                        detail="Session revoked",
                    )
                return None

        user_dict = {
            "id": user.id,
            "username": user.username,
            "first_name": user.first_name,
            "last_name": user.last_name,
            "role": user.role.value,
            "is_active": user.is_active,
            "must_change_password": user.must_change_password
        }

        auth_manager.add_session(token, user_dict)
        _note_user_request(token, request)
        return user_dict

    return _get_current_user


def _note_user_request(token: str, request: Request) -> None:
    """Zapytanie przeszło — zaznacz, że człowiek pracuje (automaty pomijamy).

    Tu trafia każde zapytanie z sesją, więc to jedyne miejsce, które widzi
    pracę w panelu. Błąd tej notatki nie może nikomu odebrać odpowiedzi.
    """
    try:
        from app.main import note_user_request
        note_user_request(token, session_log.path(request))
    except Exception:  # noqa: BLE001
        pass

def require_role(required_role: UserRole):
    def role_checker(current_user: dict = Depends(get_current_user())):
        if current_user["role"] != required_role.value:
            raise HTTPException(
                status_code=status.HTTP_403_FORBIDDEN,
                detail="Insufficient permissions"
            )
        return current_user
    return role_checker


@router.post("/register", response_model=UserOut)
async def register_user(
    user_data: UserCreate,
    db: AsyncSession = Depends(get_db),
    current_user: dict = Depends(get_current_user())
):
    if current_user["role"] != UserRole.admin.value:
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail="Only administrators can register new users"
        )
    
    result = await db.execute(
        select(UserDB).where(UserDB.username == user_data.username)
    )
    if result.scalar_one_or_none():
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Username already registered"
        )
    
    hashed_password = auth_manager.get_password_hash(user_data.password)
    user = UserDB(
        first_name=user_data.first_name,
        last_name=user_data.last_name,
        username=user_data.username,
        password_hash=hashed_password,
        role=user_data.role,
        is_active=True
    )
    
    db.add(user)
    await db.commit()
    await db.refresh(user)
    
    return UserOut(
        id=user.id,
        first_name=user.first_name,
        last_name=user.last_name,
        username=user.username,
        role=user.role,
        is_active=user.is_active
    )


@router.post("/login", response_model=Token)
async def login_form(
    response: Response,
    username: str = Form(...),
    password: str = Form(...),
    device_id: str = Form(None),
    db: AsyncSession = Depends(get_db)
):

    user = await auth_manager.authenticate_user(db, username, password)

    if not user:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Incorrect username or password",
            headers={"WWW-Authenticate": "Bearer"},
        )

    # --- Вибір ESP: лише менеджер, і для нього ОБОВʼЯЗКОВО (онлайн + вільний,
    # ексклюзив). Адмін поза правилом. Спостерігач сприяту не видає, тож
    # зчитувача не обирає — і, головне, не потрапляє в esp_allowed_users. ---
    from app.main import esp_watchers, bind_esp, device_manager
    role = user.role.value
    binds_reader = role == UserRole.manager.value
    device_id = (device_id or "").strip()
    if binds_reader:
        if not device_id:
            raise HTTPException(status.HTTP_400_BAD_REQUEST, "Wybierz urządzenie ESP")
        dev = device_manager.get_device(device_id)
        if not dev or not dev.is_online:
            raise HTTPException(status.HTTP_400_BAD_REQUEST, "Wybrane urządzenie jest niedostępne (offline)")
        watcher = esp_watchers.get(device_id)
        if watcher and watcher.get("user_id") != user.id:
            raise HTTPException(status.HTTP_409_CONFLICT, f"Urządzenie zajęte przez {watcher.get('username')}")

    access_token = await issue_session(
        db, user, device_id=device_id, binds_reader=binds_reader
    )

    response.set_cookie(
        key="access_token",
        value=access_token,
        httponly=True,
        samesite="lax"
    )
    
    return Token(access_token=access_token, token_type="bearer")


@router.post("/logout")
async def logout(
    request: Request,
    response: Response,
    current_user: dict | None = Depends(get_current_user(False)),
    token: str = Depends(oauth2_scheme)
):
    """Wylogowanie działa również wtedy, gdy sesja już nie żyje.

    Wcześniej stał tu wymagany użytkownik, więc token wygasły albo unieważniony
    kończył się na 401: przycisk mówił "Nie udało się wylogować", a ciasteczko
    zostawało w przeglądarce. Człowiek widział ekran zalogowanego i nie miał jak
    z niego wyjść. Wylogowanie to sprzątanie — nie może wymagać tego, co właśnie
    zniknęło.
    """
    from app.main import (
        release_esp_for_token,
        remove_user_from_all_esps,
        remove_user_ws_subscriptions,
        revoked_tokens,
    )

    if current_user:
        remove_user_from_all_esps(current_user["id"])
        remove_user_ws_subscriptions(current_user["id"])

    # Logowanie działa na ciasteczku, więc nagłówka Authorization zwykle nie ma
    # i token z oauth2_scheme jest pusty. Bez sięgnięcia do ciasteczka sesja
    # zostawała w pamięci: użytkownik wyglądał na zalogowanego, a jego token
    # dalej był ważny po stronie serwera.
    token = token or get_token_from_cookie(request)
    if token:
        session_log.event("logout", token, reason="user_clicked_logout")
        auth_manager.remove_session(token)
        revoked_tokens.add(token)
        # Gdy użytkownika nie da się już rozpoznać, czytnik zwalniamy po samym
        # tokenie — inaczej zostałby zajęty przez nieistniejącą sesję.
        release_esp_for_token(token)

    response.delete_cookie("access_token")
    return {"message": "Successfully logged out"}

@router.get("/me")
async def me(
    request: Request,
    current_user: dict = Depends(get_current_user()),
    token: str = Depends(oauth2_scheme),
):
    from app.main import esp_watchers
    tok = token or get_token_from_cookie(request)
    bound = None
    for did, w in esp_watchers.items():
        if w.get("token") == tok:
            bound = did
            break
    return {**current_user, "bound_device": bound}


@router.post("/change-password")
async def change_password(
    payload: PasswordChange,
    db: AsyncSession = Depends(get_db),
    current_user: dict = Depends(get_current_user()),
):
    """Zmiana własnego hasła (ekran pierwszego logowania).

    Jedyne wymaganie: co najmniej 4 znaki — bez reguł złożoności.
    """
    new_password = payload.new_password or ""
    if len(new_password) < 4:
        raise HTTPException(
            status.HTTP_400_BAD_REQUEST,
            "Hasło musi mieć co najmniej 4 znaki"
        )

    result = await db.execute(
        select(UserDB).where(UserDB.id == current_user["id"])
    )
    db_user = result.scalar_one_or_none()
    if not db_user:
        raise HTTPException(status.HTTP_404_NOT_FOUND, "Użytkownik nie znaleziony")

    db_user.password_hash = auth_manager.get_password_hash(new_password)
    db_user.must_change_password = False
    await db.commit()

    # sesja w pamięci trzyma kopię danych użytkownika — odświeżamy flagę,
    # inaczej /auth/me dalej odsyłałby na ekran zmiany hasła
    current_user["must_change_password"] = False

    return {"status": "ok"}


async def issue_session(
    db: AsyncSession,
    user,
    *,
    device_id: str = "",
    binds_reader: bool = False,
    via_card: bool = False,
) -> str:
    """Видати токен і підняти сесію. Спільне для входу паролем і карткою.

    Винесено з самого логіну, щоб вхід карткою не був другою, паралельною
    реалізацією того самого: термін сесії з адмінки, запис у памʼять сесій,
    ексклюзивна привʼязка читача і рядок у журналі — усе в одному місці.
    """
    from app.main import bind_esp

    # Термін сесії бере з адмінки (system_config.access_token_expire_minutes).
    # Раніше тут стояло жорстке timedelta(hours=12): поле в «Konfiguracja systemu»
    # малювалося, адмін його зберігав, а логін далі видавав свої 12 годин.
    cfg = await config_manager.get_config(db)
    minuty = int(cfg.get("access_token_expire_minutes") or 0)
    if minuty <= 0:
        minuty = ACCESS_TOKEN_EXPIRE_MINUTES

    access_token = auth_manager.create_access_token(
        data={"sub": user.username},
        expires_delta=timedelta(minutes=minuty)
    )

    user_dict = {
        "id": user.id,
        "username": user.username,
        "first_name": user.first_name,
        "last_name": user.last_name,
        "role": user.role.value,
        "is_active": user.is_active,
        "must_change_password": user.must_change_password
    }
    auth_manager.add_session(access_token, user_dict)

    if binds_reader:
        bind_esp(device_id, user_dict, access_token)

    session_log.event("login", access_token, user=user.username,
                      role=user.role.value, esp=device_id or None,
                      metoda="karta" if via_card else None)
    return access_token


# ===============================
# ВХІД КАРТКОЮ (NFC)
# ===============================
# Картки менеджерів приходять із WMS у таблицю employees, а облікові записи
# живуть в users. Спільний ключ — логін WMS: users.username == employees.wms_login.
# Окремого поля для картки в users немає і не треба: імпорт WMS і так тримає
# rfid у employees, тож вхід карткою працює рівно для тих, кому картку видали.
NFC_LOGIN_ROLES = (UserRole.manager.value, UserRole.admin.value)


async def _user_by_card(db: AsyncSession, rfid: str) -> UserDB | None:
    stmt = (
        select(UserDB)
        .join(EmployeeDB, EmployeeDB.wms_login == UserDB.username)
        .where(EmployeeDB.rfid == rfid)
        .limit(1)
    )
    return (await db.execute(stmt)).scalar_one_or_none()


async def nfc_login_attempt(device_id: str, rfid: str, db: AsyncSession) -> dict | None:
    """Прикладена картка на читачі, який чекає на вхід.

    Повертає відповідь для ESP (вона ж вирішує, як пікне читач) або None, якщо
    вікна очікування немає — тоді скан має йти звичайним шляхом, на видачу.
    """
    from app.main import esp_watchers, nfc_wait_finish, nfc_wait_of

    wait = nfc_wait_of(device_id)
    if not wait or wait.get("result") is not None:
        return None   # ніхто не чекає, або відповідь уже лежить і чекає на браузер

    def refuse(message: str) -> dict:
        nfc_wait_finish(device_id, {"ok": False, "message": message})
        session_log.event("nfc_login_failed", None, esp=device_id, powod=message)
        # unknown_rfid → читач пікне довго, так само як на невідому картку.
        return {"status": "error", "message": message, "code": "unknown_rfid"}

    user = await _user_by_card(db, rfid)
    if user is None:
        return refuse("Ta karta nie jest przypisana do żadnego konta")
    if not user.is_active:
        return refuse(f"Konto {user.username} jest nieaktywne")
    if user.role.value not in NFC_LOGIN_ROLES:
        return refuse(f"Konto {user.username} nie może logować się kartą")

    watcher = esp_watchers.get(device_id)
    if watcher and watcher.get("user_id") != user.id:
        return refuse(f"Urządzenie zajęte przez {watcher.get('username')}")

    # Менеджер привʼязується до читача ексклюзивно, адмін — ні: так само, як
    # при вході логіном і паролем.
    binds_reader = user.role.value == UserRole.manager.value
    token = await issue_session(
        db, user, device_id=device_id, binds_reader=binds_reader, via_card=True
    )
    nfc_wait_finish(device_id, {
        "ok": True,
        "token": token,
        "username": user.username,
        "must_change_password": user.must_change_password,
    })
    return {
        "status": "success",
        "message": f"Zalogowano {user.username}",
        "code": "nfc_login_ok",
    }


@router.post("/nfc-login/start")
async def nfc_login_start(
    device_id: str = Form(...),
    db: AsyncSession = Depends(get_db),
):
    """Відкрити на читачі вікно очікування картки. Публічно — це ще до входу."""
    from app.main import (
        NFC_LOGIN_TTL_SECONDS,
        device_manager,
        esp_watchers,
        nfc_wait_of,
        nfc_wait_open,
    )

    device_id = (device_id or "").strip()
    if not device_id:
        raise HTTPException(status.HTTP_400_BAD_REQUEST, "Wybierz urządzenie ESP")

    dev = device_manager.get_device(device_id)
    if not dev or not dev.is_online:
        raise HTTPException(
            status.HTTP_400_BAD_REQUEST, "Wybrane urządzenie jest niedostępne (offline)"
        )

    watcher = esp_watchers.get(device_id)
    if watcher:
        raise HTTPException(
            status.HTTP_409_CONFLICT, f"Urządzenie zajęte przez {watcher.get('username')}"
        )
    if nfc_wait_of(device_id):
        raise HTTPException(
            status.HTTP_409_CONFLICT, "Ktoś już czeka na kartę przy tym czytniku"
        )

    nonce = secrets.token_urlsafe(16)
    nfc_wait_open(device_id, nonce)
    return {"nonce": nonce, "device_id": device_id, "ttl": NFC_LOGIN_TTL_SECONDS}


@router.get("/nfc-login/poll")
async def nfc_login_poll(nonce: str, response: Response):
    """Чи приклали вже картку. Вікно закривається щойно відповідь забрали."""
    from app.main import nfc_wait_by_nonce, nfc_wait_close

    device_id, wait = nfc_wait_by_nonce(nonce)
    if not wait:
        return {"status": "expired"}

    result = wait.get("result")
    if result is None:
        return {"status": "waiting", "device_id": device_id}

    nfc_wait_close(device_id)
    if not result.get("ok"):
        return {"status": "error", "message": result.get("message")}

    # Те саме куки, що й при звичайному вході — далі все працює як завжди.
    response.set_cookie(
        key="access_token",
        value=result["token"],
        httponly=True,
        samesite="lax",
    )
    return {
        "status": "ok",
        "access_token": result["token"],
        "token_type": "bearer",
        "username": result.get("username"),
        "must_change_password": result.get("must_change_password", False),
    }


@router.post("/nfc-login/cancel")
async def nfc_login_cancel(nonce: str = Form(...)):
    """Зняли галочку або пішли зі сторінки — читач вертається до видачі."""
    from app.main import nfc_wait_by_nonce, nfc_wait_close

    device_id, wait = nfc_wait_by_nonce(nonce)
    if wait:
        nfc_wait_close(device_id)
    return {"status": "ok"}


@router.get("/available-esps")
async def available_esps():
    """Публічно (до логіну): онлайн-ESP + хто на них слідкує."""
    from app.main import device_manager, esp_watchers
    result = []
    for did, dev in device_manager.get_online_devices().items():
        w = esp_watchers.get(did)
        result.append({
            "id": did,
            "name": dev.name,
            "watched_by": w.get("username") if w else None,
        })
    return result
