"""Logowanie kierownika kartą NFC.

Kierownik wybiera czytnik na ekranie logowania, zaznacza „zaloguj kartą" i
przykłada swoją kartę. Firmware się nie zmienia: skan przychodzi tak samo jak
każdy inny, a serwer przechwytuje go tylko wtedy, gdy ten czytnik właśnie czeka
na kartę.

Karty kierowników przychodzą z WMS do employees; konta żyją w users. Wspólnym
kluczem jest login WMS: users.username == employees.wms_login.
"""
import pytest

import app.main as mainmod
from models.db_employee import EmployeeDB
from models.db_user import UserDB, UserRole
from routers.auth import nfc_login_attempt


@pytest.fixture(autouse=True)
def czysty_stan():
    """Okna oczekiwania i przypisania żyją w pamięci procesu — czyścimy je,
    żeby jeden test nie dyktował wyniku następnemu."""
    mainmod.nfc_login_waits.clear()
    mainmod.esp_watchers.clear()
    mainmod.esp_allowed_users.clear()
    yield
    mainmod.nfc_login_waits.clear()
    mainmod.esp_watchers.clear()
    mainmod.esp_allowed_users.clear()


async def _konto(db, username, rola=UserRole.manager, rfid="AA:BB:CC:DD", aktywne=True):
    user = UserDB(
        first_name="Jan",
        last_name="Kowalski",
        username=username,
        password_hash="x",
        role=rola,
        is_active=aktywne,
    )
    db.add(user)
    if rfid is not None:
        db.add(EmployeeDB(
            first_name="Jan", last_name="Kowalski", company="CEVA",
            wms_login=username, rfid=rfid,
        ))
    await db.commit()
    await db.refresh(user)
    return user


# ---------------------------------------------------------------------------
# Przechwytywanie skanu
# ---------------------------------------------------------------------------
async def test_bez_okna_skan_idzie_zwykla_droga(db_session):
    """Najważniejszy warunek: dopóki nikt nie czeka na kartę, wydawanie sprzętu
    działa dokładnie tak jak dotąd."""
    await _konto(db_session, "C-NOWAKA")

    assert await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session) is None


async def test_karta_kierownika_loguje_i_przypisuje_czytnik(db_session):
    user = await _konto(db_session, "C-NOWAKA")
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session)

    assert odp["status"] == "success"
    assert "C-NOWAKA" in odp["message"]

    wynik = mainmod.nfc_login_waits["E-1"]["result"]
    assert wynik["ok"] is True
    assert wynik["token"]

    # Kierownik dostaje czytnik na wyłączność — tak samo jak przy logowaniu hasłem.
    assert mainmod.esp_watchers["E-1"]["user_id"] == user.id
    assert user.id in mainmod.esp_allowed_users["E-1"]


async def test_admin_loguje_sie_karta_ale_nie_zajmuje_czytnika(db_session):
    await _konto(db_session, "C-ADMING", rola=UserRole.admin)
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session)

    assert odp["status"] == "success"
    assert mainmod.nfc_login_waits["E-1"]["result"]["ok"] is True
    # Admin nie jest związany z czytnikiem — zachowanie jak przy haśle.
    assert "E-1" not in mainmod.esp_watchers


# ---------------------------------------------------------------------------
# Odmowy — skan zostaje połknięty, a powód trafia na ekran
# ---------------------------------------------------------------------------
async def test_obca_karta_zostaje_polknieta_z_powodem(db_session):
    """Karta pracownika przy otwartym oknie nie wydaje sprzętu: skan jest
    przechwycony, a człowiek dostaje zrozumiały komunikat zamiast ciszy."""
    db_session.add(EmployeeDB(
        first_name="Ewa", last_name="Pracownik", company="CEVA",
        wms_login="P-PRACOWNIK", rfid="11:22:33:44",
    ))
    await db_session.commit()
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "11:22:33:44", db_session)

    assert odp is not None, "skan musi zostać przechwycony, nie przepuszczony"
    assert odp["status"] == "error"
    assert odp["code"] == "unknown_rfid"      # czytnik pika długo
    assert "nie jest przypisana" in mainmod.nfc_login_waits["E-1"]["result"]["message"]
    assert mainmod.nfc_login_waits["E-1"]["result"]["ok"] is False


async def test_nieznana_karta_konczy_sie_odmowa(db_session):
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "DE:AD:BE:EF", db_session)

    assert odp["status"] == "error"
    assert mainmod.nfc_login_waits["E-1"]["result"]["ok"] is False


async def test_nieaktywne_konto_nie_wchodzi(db_session):
    await _konto(db_session, "C-ZWOLNIONY", aktywne=False)
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session)

    assert odp["status"] == "error"
    assert "nieaktywne" in mainmod.nfc_login_waits["E-1"]["result"]["message"]
    assert "E-1" not in mainmod.esp_watchers


async def test_obserwator_nie_loguje_sie_karta(db_session):
    await _konto(db_session, "C-OBSERWATOR", rola=UserRole.observer)
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session)

    assert odp["status"] == "error"
    assert "nie może logować się kartą" in mainmod.nfc_login_waits["E-1"]["result"]["message"]


async def test_zajety_czytnik_odmawia_innemu_kierownikowi(db_session):
    zajmujacy = await _konto(db_session, "C-PIERWSZY", rfid="11:11:11:11")
    await _konto(db_session, "C-DRUGI", rfid="22:22:22:22")

    mainmod.bind_esp("E-1", {"id": zajmujacy.id, "username": "C-PIERWSZY"}, "tok-1")
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "22:22:22:22", db_session)

    assert odp["status"] == "error"
    assert "zajęte przez C-PIERWSZY" in mainmod.nfc_login_waits["E-1"]["result"]["message"]
    # Zajmujący nie traci swojego czytnika.
    assert mainmod.esp_watchers["E-1"]["user_id"] == zajmujacy.id


async def test_ten_sam_kierownik_moze_odswiezyc_swoje_logowanie(db_session):
    user = await _konto(db_session, "C-NOWAKA")
    mainmod.bind_esp("E-1", {"id": user.id, "username": "C-NOWAKA"}, "stary-token")
    mainmod.nfc_wait_open("E-1", "nonce1")

    odp = await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session)

    assert odp["status"] == "success"


# ---------------------------------------------------------------------------
# Okno oczekiwania
# ---------------------------------------------------------------------------
async def test_drugi_skan_nie_nadpisuje_gotowego_wyniku(db_session):
    """Wynik czeka na przeglądarkę. Kolejne przyłożenie nie może go zastąpić,
    bo człowiek straciłby token albo komunikat."""
    await _konto(db_session, "C-NOWAKA")
    mainmod.nfc_wait_open("E-1", "nonce1")

    await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session)
    token = mainmod.nfc_login_waits["E-1"]["result"]["token"]

    assert await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session) is None
    assert mainmod.nfc_login_waits["E-1"]["result"]["token"] == token


def test_okno_wygasa_po_czasie():
    from datetime import datetime, timedelta, timezone

    mainmod.nfc_wait_open("E-1", "nonce1")
    mainmod.nfc_login_waits["E-1"]["opened_at"] = (
        datetime.now(timezone.utc)
        - timedelta(seconds=mainmod.NFC_LOGIN_TTL_SECONDS + 5)
    )

    assert mainmod.nfc_wait_of("E-1") is None
    assert "E-1" not in mainmod.nfc_login_waits


def test_okno_znajduje_sie_po_nonce():
    mainmod.nfc_wait_open("E-2", "abc123")

    device_id, wait = mainmod.nfc_wait_by_nonce("abc123")
    assert device_id == "E-2" and wait is not None

    assert mainmod.nfc_wait_by_nonce("nie-ma-takiego") == (None, None)


def test_zamkniecie_okna_zwalnia_czytnik():
    mainmod.nfc_wait_open("E-1", "nonce1")
    mainmod.nfc_wait_close("E-1")

    assert mainmod.nfc_wait_of("E-1") is None


async def test_wygasle_okno_nie_przechwytuje_skanu(db_session):
    """Po wygaśnięciu czytnik wraca do wydawania sprzętu sam, bez restartu."""
    from datetime import datetime, timedelta, timezone

    await _konto(db_session, "C-NOWAKA")
    mainmod.nfc_wait_open("E-1", "nonce1")
    mainmod.nfc_login_waits["E-1"]["opened_at"] = (
        datetime.now(timezone.utc)
        - timedelta(seconds=mainmod.NFC_LOGIN_TTL_SECONDS + 5)
    )

    assert await nfc_login_attempt("E-1", "AA:BB:CC:DD", db_session) is None


async def test_okno_dotyczy_tylko_swojego_czytnika(db_session):
    """Oczekiwanie na E-1 nie może przechwycić skanu z E-2."""
    await _konto(db_session, "C-NOWAKA")
    mainmod.nfc_wait_open("E-1", "nonce1")

    assert await nfc_login_attempt("E-2", "AA:BB:CC:DD", db_session) is None
