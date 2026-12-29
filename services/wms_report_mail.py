"""Codzienny list z raportem „Praca w WMS bez pobranego sprzętu".

Jak to chodzi:

1. Zapytanie do BigQuery wypełnia arkusz Google (po stronie Google, o 9:00).
2. My o ustalonej godzinie czytamy arkusz i zapisujemy go jako zwykłą paczkę
   importu — tę samą, którą widzi ekran raportu.
3. Liczymy zestawienie z zaznaczonym „pomiń kierowników" i wysyłamy XLSX.

Pustego raportu nie wysyłamy: list bez treści tylko uczy ludzi go nie czytać.
"""
import asyncio
import json
import logging
from datetime import datetime

from sqlalchemy import select
from sqlalchemy.ext.asyncio import AsyncSession

from models.db_department_manager import DepartmentManagerDB
from models.db_wms_import import WmsImportDB
from routers.admin.report_wms import (
    REPORT_TZ,
    Ruch,
    build_workbook,
    okno,
    parse_wms,
    report_file_name,
    zbierz,
)
from services.wms_sheet import pobierz_ruchy

logger = logging.getLogger(__name__)

TEMAT = "Pinokio - Praca_WMS_bez_sprzetu"

# Wartość `wms_report_group`, która znaczy „wszyscy kierownicy działów".
GRUPA_WSZYSCY = "*"


async def odbiorcy(db: AsyncSession, grupa: str) -> list[str]:
    """Adresy z „Kierownicy działów".

    Dopóki raport jest sprawdzany, w konfiguracji stoi jedna grupa (IT).
    Przestawienie na „*" rozsyła go wszystkim — bez zmiany kodu i bez wdrożenia.
    """
    zapytanie = select(DepartmentManagerDB.email)
    if grupa != GRUPA_WSZYSCY:
        zapytanie = zapytanie.where(DepartmentManagerDB.department == grupa)

    return [a for a in (await db.execute(zapytanie)).scalars().all() if a]


async def zapisz_z_arkusza(db: AsyncSession) -> WmsImportDB:
    """Przepisać arkusz do paczki importu.

    Paczkę zapisujemy nawet wtedy, gdy listu nie będzie: ekran raportu ma
    pokazywać dokładnie to, na czym oparta jest decyzja o wysyłce.
    """
    surowe = await asyncio.to_thread(pobierz_ruchy)
    if not surowe:
        raise ValueError("Arkusz z ruchami WMS jest pusty")

    # Ten sam parser, co przy pliku wgranym ręcznie — łącznie z czytaniem
    # znaczników czasu, więc arkusz nie rządzi się własnymi regułami.
    ruchy = parse_wms(json.dumps(surowe).encode("utf-8"))
    od, do = okno(ruchy)

    paczka = WmsImportDB(
        source="sheet",
        origin="google-sheet",
        rows_total=len(ruchy),
        period_from=od,
        period_to=do,
        payload=[{"login": r.login, "code": r.code,
                  "dstamp": r.moment.isoformat()} for r in ruchy],
    )
    db.add(paczka)
    await db.commit()
    await db.refresh(paczka)
    return paczka


def ruchy_z_paczki(paczka: WmsImportDB) -> list[Ruch]:
    """Zapisane wiersze z powrotem na ruchy — znaczniki leżą już w ISO."""
    return [
        Ruch(login=w["login"], code=w.get("code") or "—",
             moment=datetime.fromisoformat(w["dstamp"]))
        for w in (paczka.payload or [])
    ]


def tresc_listu(raport: dict) -> tuple[str, str]:
    """Krótki tekst listu: ile osób i za jaki okres. Szczegóły są w załączniku."""
    totals = raport.get("totals", {})
    ile = totals.get("not_registered", 0)

    linie = [
        f"Osoby, które pracowały w WMS bez pobranego sprzętu: {ile}.",
        f"Okres: {raport.get('from', '?')} – {raport.get('to', '?')} "
        f"({raport.get('hours', '?')} h).",
        f"Nieznane loginy: {totals.get('unknown', 0)}.",
        "",
        "Szczegóły w załączonym pliku. Kierownicy są pominięci.",
    ]
    tekst = "\n".join(linie)
    html = "<br>".join(linie)
    return tekst, html


async def wyslij_raport(db: AsyncSession, config: dict) -> dict:
    """Przeczytać arkusz, policzyć raport i rozesłać go — albo powiedzieć czemu nie.

    Zwraca słownik z powodem, żeby ręczne uruchomienie z panelu mówiło to samo,
    co widać w dzienniku.
    """
    from routers.email_agent import send_email_sync

    paczka = await zapisz_z_arkusza(db)

    raport = await zbierz(db, ruchy_z_paczki(paczka), exclude_managers=True)

    if not raport.get("not_registered"):
        logger.info("WMS report mail: nie ma czego wysylac (0 osob bez sprzetu)")
        return {"status": "skipped", "reason": "brak danych", "rows": paczka.rows_total}

    grupa = str(config.get("wms_report_group") or "IT").strip()
    adresy = await odbiorcy(db, grupa)
    if not adresy:
        logger.warning("WMS report mail: grupa %s nie ma ani jednego adresu", grupa)
        return {"status": "skipped", "reason": f"grupa {grupa} bez adresow"}

    tekst, html = tresc_listu(raport)
    nazwa = report_file_name(datetime.now(REPORT_TZ).date())
    plik = build_workbook(raport)

    await asyncio.to_thread(
        send_email_sync, adresy, TEMAT, tekst, html, [(nazwa, plik)]
    )

    logger.info(
        "WMS report mail: wyslano do %d adresow (grupa %s), osob bez sprzetu %d",
        len(adresy), grupa, len(raport["not_registered"]),
    )
    return {
        "status": "sent",
        "recipients": len(adresy),
        "group": grupa,
        "without_equipment": len(raport["not_registered"]),
        "file": nazwa,
    }
