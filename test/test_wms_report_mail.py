"""Тести щоденного листа зі звітом «Praca w WMS bez pobranego sprzętu».

Лист ходить без людини, тож помилка тут помічається найпізніше з усіх: або
хтось отримає порожній файл, або не отримає нічого й не дізнається про це.
Звідси перевірки на три речі: що читаємо з аркуша, кому шлемо і коли мовчимо.
"""
from datetime import datetime, timedelta, timezone

import pytest
from openpyxl import load_workbook
from io import BytesIO

from models.db_department_manager import DepartmentManagerDB
from models.db_employee import EmployeeDB
from services import wms_report_mail
from services.wms_report_mail import TEMAT, odbiorcy, wyslij_raport
from services.wms_sheet import wiersze_na_ruchy

pytestmark = pytest.mark.asyncio

NAGLOWEK = ["login", "code", "dstamp"]


def _wiersz(login: str, minut_temu: int = 30) -> list[str]:
    """Рядок у тому вигляді, в якому його кладе запит BigQuery."""
    moment = datetime.now(timezone.utc) - timedelta(minutes=minut_temu)
    return [login, "Pick", moment.strftime("%y/%m/%d %H:%M:%S.%f000")]


# ---------------------------------------------------------------------------
# Читання аркуша
# ---------------------------------------------------------------------------

async def test_kolumny_bierzemy_po_nazwie_a_nie_po_pozycji():
    # Запит може колись дописати четверту колонку — порядок не має нас зв'язувати.
    wiersze = [
        ["dstamp", "login", "code", "site"],
        ["26/12/29 05:05:26.000000000", "P-KOWALSKIJ", "Pick", "STOCK"],
    ]

    assert wiersze_na_ruchy(wiersze) == [
        {"login": "P-KOWALSKIJ", "CODE": "Pick",
         "DSTAMP": "26/12/29 05:05:26.000000000"}
    ]


async def test_brak_wymaganej_kolumny_konczy_sie_wyjasnieniem():
    with pytest.raises(ValueError, match="login, code, dstamp"):
        wiersze_na_ruchy([["user", "operacja", "czas"], ["x", "y", "z"]])


async def test_niepelne_i_puste_wiersze_pomijamy():
    # Arkusz obcina puste ogony wierszy, a ostatni wiersz bywa niedokończony.
    wiersze = [
        NAGLOWEK,
        ["P-DOBRY", "Pick", "26/12/29 05:05:26.000000000"],
        ["P-BEZ-CZASU"],
        ["", "Pick", "26/12/29 05:05:26.000000000"],
    ]

    assert [r["login"] for r in wiersze_na_ruchy(wiersze)] == ["P-DOBRY"]


async def test_pusty_arkusz_to_pusta_lista():
    assert wiersze_na_ruchy([]) == []


# ---------------------------------------------------------------------------
# Odbiorcy
# ---------------------------------------------------------------------------

async def _kierownicy(db):
    db.add_all([
        DepartmentManagerDB(department="IT", email="it@firma.pl"),
        DepartmentManagerDB(department="STOCK", email="stock@firma.pl"),
        DepartmentManagerDB(department="ALL", email="szef@firma.pl"),
    ])
    await db.commit()


async def test_grupa_wybiera_tylko_swoich(db_session):
    await _kierownicy(db_session)

    assert await odbiorcy(db_session, "IT") == ["it@firma.pl"]


async def test_gwiazdka_to_wszyscy_kierownicy(db_session):
    await _kierownicy(db_session)

    assert set(await odbiorcy(db_session, "*")) == {
        "it@firma.pl", "stock@firma.pl", "szef@firma.pl"
    }


# ---------------------------------------------------------------------------
# Wysyłka
# ---------------------------------------------------------------------------

class _Poczta:
    """Zamiast SMTP — pudełko na to, co poszłoby w świat."""

    def __init__(self):
        self.listy = []

    def __call__(self, adresy, temat, tekst, html=None, attachments=None):
        self.listy.append({
            "adresy": adresy, "temat": temat, "tekst": tekst,
            "html": html, "attachments": attachments or [],
        })


@pytest.fixture
def poczta(monkeypatch):
    skrzynka = _Poczta()
    import routers.email_agent as email_agent
    monkeypatch.setattr(email_agent, "send_email_sync", skrzynka)
    return skrzynka


def _arkusz(monkeypatch, wiersze: list[dict]):
    monkeypatch.setattr(wms_report_mail, "pobierz_ruchy", lambda: wiersze)


def _ruch(login: str) -> dict:
    moment = datetime.now(timezone.utc) - timedelta(minutes=30)
    return {
        "login": login,
        "CODE": "Pick",
        "DSTAMP": moment.strftime("%y/%m/%d %H:%M:%S.%f000"),
    }


async def test_nikt_nie_pracowal_bez_sprzetu_wiec_listu_nie_ma(
    db_session, monkeypatch, poczta
):
    """Najważniejszy warunek z zadania: pusty raport nie idzie wcale."""
    await _kierownicy(db_session)
    # Pracownik jest znany i... nie ma go w ruchach: lista „bez sprzętu" pusta.
    _arkusz(monkeypatch, [])

    with pytest.raises(ValueError, match="pusty"):
        await wyslij_raport(db_session, {"wms_report_group": "IT"})

    assert poczta.listy == []


async def test_same_nieznane_loginy_to_tez_powod_zeby_nie_wysylac(
    db_session, monkeypatch, poczta
):
    # Nieznany login nie znaczy „pracował bez sprzętu" — to osobna kolumna
    # raportu i sama z siebie nie jest powodem do listu.
    await _kierownicy(db_session)
    _arkusz(monkeypatch, [_ruch("X-NIEZNANY")])

    wynik = await wyslij_raport(db_session, {"wms_report_group": "IT"})

    assert wynik["status"] == "skipped"
    assert poczta.listy == []


async def test_list_idzie_z_zalacznikiem_do_wybranej_grupy(
    db_session, monkeypatch, poczta
):
    await _kierownicy(db_session)
    db_session.add(EmployeeDB(wms_login="P-BOSY", first_name="Piotr",
                              last_name="Bosy", company="Profit", rfid="r-1"))
    await db_session.commit()
    _arkusz(monkeypatch, [_ruch("P-BOSY")])

    wynik = await wyslij_raport(db_session, {"wms_report_group": "IT"})

    assert wynik["status"] == "sent"
    assert wynik["without_equipment"] == 1

    assert len(poczta.listy) == 1
    list_ = poczta.listy[0]
    assert list_["adresy"] == ["it@firma.pl"]
    assert list_["temat"] == TEMAT

    (nazwa, bajty), = list_["attachments"]
    assert nazwa.startswith("Praca_WMS_bez_sprzetu_") and nazwa.endswith(".xlsx")

    skoroszyt = load_workbook(BytesIO(bajty))
    assert skoroszyt.sheetnames == ["Bez sprzętu", "Nieznane loginy", "Zakres"]
    assert skoroszyt["Bez sprzętu"].cell(row=2, column=1).value == "P-BOSY"


async def test_grupa_bez_adresow_nie_wywraca_wysylki(
    db_session, monkeypatch, poczta
):
    # Literówka w nazwie działu nie ma kończyć się wyjątkiem w harmonogramie.
    db_session.add(EmployeeDB(wms_login="P-BOSY", first_name="Piotr",
                              last_name="Bosy", company="Profit", rfid="r-1"))
    await db_session.commit()
    _arkusz(monkeypatch, [_ruch("P-BOSY")])

    wynik = await wyslij_raport(db_session, {"wms_report_group": "NIE-MA"})

    assert wynik["status"] == "skipped"
    assert poczta.listy == []


async def test_kierownik_nie_trafia_do_listu(db_session, monkeypatch, poczta):
    """Raport idzie z zaznaczonym „pomiń kierowników" — tak jak w zadaniu."""
    await _kierownicy(db_session)
    db_session.add(EmployeeDB(wms_login="C-BRYGADZISTA", first_name="Bogdan",
                              last_name="Brygada", company="Ceva", rfid="r-b",
                              is_supervisor=True))
    await db_session.commit()
    _arkusz(monkeypatch, [_ruch("C-BRYGADZISTA")])

    wynik = await wyslij_raport(db_session, {"wms_report_group": "IT"})

    assert wynik["status"] == "skipped"
    assert poczta.listy == []


# ---------------------------------------------------------------------------
# Świeże dane na ekranie
# ---------------------------------------------------------------------------

async def test_ekran_czyta_arkusz_i_zapisuje_paczke(db_session, monkeypatch):
    """Przycisk „Pobierz świeże dane" ma dawać ten sam obraz, co list."""
    from routers.admin.report_wms import wms_report_from_sheet

    db_session.add(EmployeeDB(wms_login="P-BOSY", first_name="Piotr",
                              last_name="Bosy", company="Profit", rfid="r-1"))
    await db_session.commit()
    _arkusz(monkeypatch, [_ruch("P-BOSY")])

    raport = await wms_report_from_sheet(
        exclude_managers=True, db=db_session, user=None
    )

    assert raport["import"]["source"] == "sheet"
    assert raport["managers_excluded"] is True
    assert [w["login"] for w in raport["not_registered"]] == ["P-BOSY"]

    # Paczka zostaje w bazie, więc odświeżenie strony nie gubi wyniku.
    from sqlalchemy import select

    from models.db_wms_import import WmsImportDB

    paczki = (await db_session.execute(select(WmsImportDB))).scalars().all()
    assert [p.source for p in paczki] == ["sheet"]


async def test_pusty_arkusz_to_czytelny_blad_a_nie_piecsetka(db_session, monkeypatch):
    from fastapi import HTTPException

    from routers.admin.report_wms import wms_report_from_sheet

    _arkusz(monkeypatch, [])

    with pytest.raises(HTTPException) as blad:
        await wms_report_from_sheet(db=db_session, user=None)

    assert blad.value.status_code == 400
    assert "pusty" in blad.value.detail


async def test_swieze_dane_tez_tylko_dla_admina():
    import inspect

    from app.dependencies.admin import require_admin
    from routers.admin.report_wms import wms_report_from_sheet, wms_report_send_mail

    for endpoint in (wms_report_from_sheet, wms_report_send_mail):
        guard = inspect.signature(endpoint).parameters["user"].default.dependency
        assert guard is require_admin, endpoint.__name__
