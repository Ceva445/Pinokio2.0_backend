"""Lista „Kierownicy działów" — kolejność wierszy.

Lista szła w kolejności dodawania do bazy, więc adresy jednego działu były
porozrzucane po całej tabeli: nie dało się ani sprawdzić, kto należy do
którego site, ani zauważyć, że ten sam adres jest wpisany dwa razy.
"""
import pytest

from models.db_department_manager import DepartmentManagerDB
from routers.admin.api import get_department_managers

pytestmark = pytest.mark.asyncio


async def _kierownicy(db, *pary):
    db.add_all([DepartmentManagerDB(department=d, email=e) for d, e in pary])
    await db.commit()


async def test_sortuje_po_site_a_potem_po_mailu(db_session):
    await _kierownicy(
        db_session,
        ("STOCK", "lpoznanski@ext.leroymerlin.pl"),
        ("EMAG", "smichalak@ext.leroymerlin.pl"),
        ("STOCK", "Adam.Scieszko@cevalogistics.com"),
        ("ALL", "szef@cevalogistics.com"),
        ("EMAG", "afurmaniak@ext.leroymerlin.pl"),
    )

    lista = await get_department_managers(q=None, db=db_session, user=None)

    assert [(m.department, m.email) for m in lista] == [
        ("ALL", "szef@cevalogistics.com"),
        ("EMAG", "afurmaniak@ext.leroymerlin.pl"),
        ("EMAG", "smichalak@ext.leroymerlin.pl"),
        ("STOCK", "Adam.Scieszko@cevalogistics.com"),
        ("STOCK", "lpoznanski@ext.leroymerlin.pl"),
    ]


async def test_wielkosc_liter_nie_rozrzuca_adresow(db_session):
    """„Adam.Scieszko" i „ascieszko" to sąsiedzi, a nie dwa końce listy."""
    await _kierownicy(
        db_session,
        ("STOCK", "bwlodarczyk@cevalogistics.com"),
        ("STOCK", "Adam.Scieszko@cevalogistics.com"),
        ("STOCK", "ascieszko@ext.leroymerlin.pl"),
    )

    lista = await get_department_managers(q=None, db=db_session, user=None)

    assert [m.email for m in lista] == [
        "Adam.Scieszko@cevalogistics.com",
        "ascieszko@ext.leroymerlin.pl",
        "bwlodarczyk@cevalogistics.com",
    ]


async def test_szukanie_po_dziale_zostaje_posortowane(db_session):
    await _kierownicy(
        db_session,
        ("STOCK", "zenon@cevalogistics.com"),
        ("EMAG", "ktos@cevalogistics.com"),
        ("STOCK", "anna@cevalogistics.com"),
    )

    lista = await get_department_managers(q="stoc", db=db_session, user=None)

    assert [m.email for m in lista] == [
        "anna@cevalogistics.com",
        "zenon@cevalogistics.com",
    ]
