from fastapi import APIRouter, Depends
from sqlalchemy.ext.asyncio import AsyncSession
from sqlalchemy import select, func
from datetime import datetime, timedelta, timezone
import asyncio
import os
import smtplib
import logging
from email.mime.application import MIMEApplication
from email.mime.multipart import MIMEMultipart
from email.mime.text import MIMEText
from html import escape

from db.session import get_db
from models.db_transaction import TransactionDB, TransactionType
from models.db_employee import EmployeeDB
from models.db_department_manager import DepartmentManagerDB
from models.db_site import SiteDB
from models.db_device import DeviceDB

router = APIRouter(tags=["Email Agent"])

logger = logging.getLogger(__name__)

DEVICE_TYPE_PL = {
    "scanner": "skaner",
    "printer": "drukarka"
}

# ---------- SMTP (креди з .env) ----------
SMTP_HOST = os.getenv("SMTP_HOST")
SMTP_PORT = int(os.getenv("SMTP_PORT") or 587)
SMTP_USER = os.getenv("SMTP_USER")
SMTP_PASSWORD = os.getenv("SMTP_PASSWORD")
SMTP_FROM = os.getenv("SMTP_FROM")


def unikalne_adresy(adresy) -> list[str]:
    """Jeden adres = jeden odbiorca, bez względu na wielkość liter.

    W „Kierownicy działów" ten sam mail bywa wpisany dwa razy (raz z działem,
    raz bez, albo zwyczajnie dwa wiersze). Przy liście na osobę znaczyło to
    dwie identyczne kopie u tego samego człowieka i dwa razy większy rachunek
    za dzienny limit.
    """
    if isinstance(adresy, str):
        adresy = [adresy]

    czyste: dict[str, str] = {}
    for adres in adresy:
        adres = (adres or "").strip()
        if adres:
            czyste.setdefault(adres.lower(), adres)
    return list(czyste.values())


def send_email_sync(to_email: str | list[str], subject: str, message: str,
                    html: str | None = None,
                    attachments: list[tuple[str, bytes]] | None = None):
    """Синхронна відправка одного листа (викликати через asyncio.to_thread).

    `attachments` to pary (nazwa pliku, bajty) — np. gotowy XLSX z raportem.

    Odbiorców może być wielu — wtedy idzie jeden list z nimi wszystkimi w polu
    „Do", a nie kopia dla każdego. Gmail liczy dzienny limit po wiadomościach,
    więc kopia na osobę wyczerpywała go kilka razy szybciej: przy większej
    rozsyłce kończyło się na 550 5.4.5 i część kierowników nie dostawała nic.

    Gdy jest wersja HTML, list idzie jako multipart/alternative: klient pokaże
    HTML, a czysty tekst zostaje dla tych, które HTML-a nie pokazują. Bez tej
    pary nie da się niczego pogrubić — czysty tekst pogrubienia nie zna.
    """
    odbiorcy = unikalne_adresy(to_email)
    if not odbiorcy:
        raise ValueError("Brak odbiorców listu")

    if html:
        tresc = MIMEMultipart("alternative")
        tresc.attach(MIMEText(message, "plain", "utf-8"))
        # Kolejność ma znaczenie: klient bierze ostatnią część, którą umie.
        tresc.attach(MIMEText(html, "html", "utf-8"))
    else:
        tresc = MIMEText(message, "plain", "utf-8")

    if attachments:
        # Załącznik musi stać obok treści, a nie zamiast niej: stąd osobna
        # koperta "mixed", w której pierwsza część to cały list, a dalej pliki.
        msg = MIMEMultipart("mixed")
        msg.attach(tresc)
        for nazwa, bajty in attachments:
            czesc = MIMEApplication(bajty)
            czesc.add_header("Content-Disposition", "attachment", filename=nazwa)
            msg.attach(czesc)
    else:
        msg = tresc

    msg["Subject"] = subject
    msg["From"] = SMTP_FROM
    msg["To"] = ", ".join(odbiorcy)

    with smtplib.SMTP(SMTP_HOST, SMTP_PORT, timeout=20) as server:
        server.starttls()
        server.login(SMTP_USER, SMTP_PASSWORD)
        server.sendmail(SMTP_FROM, odbiorcy, msg.as_string())


def _lista_html(wiersze: list[str]) -> str:
    """Wiersze jako lista HTML. Treść idzie przez escape — imiona i nazwy
    sprzętu wpisuje człowiek, a w mailu mają zostać tekstem."""
    punkty = "".join(f"<li>{escape(w)}</li>" for w in wiersze)
    return f'<ul style="margin:0 0 14px;padding-left:20px">{punkty}</ul>'


def get_time_threshold(now: datetime, hours: int = 12) -> datetime:
    """
    Отримати часовий поріг для перевірки не повернених пристроїв.
    """
    if now.weekday() == 5:  # Saturday
        return now
    return now - timedelta(hours=hours)


@router.post("/send-email")
async def send_email_endpoint(db: AsyncSession = Depends(get_db)):
    """Ручний тригер (адмін/тест). Планувальник кличе run_email_notifications напряму."""
    return await run_email_notifications(db)


async def run_email_notifications(db: AsyncSession) -> dict:
    from managers.config_manager import config_manager

    now = datetime.now(timezone.utc)
    
    # Взяти кількість годин з конфіго
    config = await config_manager.get_config(db)
    hours = config.get("device_not_returned_hours", 12)
    
    # Pod tą nazwą przeżyje pętlę niżej, gdzie "hours" jest nadpisywane
    # godzinami pojedynczego wiersza. Napis w mailu ma mówić o tym progu,
    # a nie o zaszytej dwunastce — próg zmienia się w panelu.
    progowe_godziny = hours

    time_threshold = get_time_threshold(now, hours)
    is_instant_check = time_threshold == now

    # 🔹 subquery: остання registered транзакція для кожного device
    last_registered_subq = (
        select(
            TransactionDB.device_id,
            func.max(TransactionDB.timestamp).label("last_ts")
        )
        .where(TransactionDB.type == TransactionType.registered)
        .group_by(TransactionDB.device_id)
        .subquery()
    )

    # 🔹 головний запит
    stmt = (
        select(
            EmployeeDB.first_name,
            EmployeeDB.last_name,
            SiteDB.name.label("site"),
            DeviceDB.name,
            DeviceDB.type,
            last_registered_subq.c.last_ts
        )
        .join(DeviceDB, DeviceDB.employee_id == EmployeeDB.id)
        .outerjoin(SiteDB, SiteDB.id == EmployeeDB.site_id)
        .join(last_registered_subq, last_registered_subq.c.device_id == DeviceDB.id)
        .where(
            DeviceDB.employee_id.is_not(None),
            last_registered_subq.c.last_ts < time_threshold
        )
    )

    result = await db.execute(stmt)
    rows = result.all()

    # Wiersz trzyma też liczbę minut, bo po niej sortujemy. Bez tego zostawał
    # sam napis "3h 4min", a po napisie "27h" wypada przed "3h".
    employees_devices: dict[str, list[tuple[int, str]]] = {}

    for first_name, last_name, site, device_name, device_type, timestamp in rows:

        if timestamp.tzinfo is None:
            timestamp = timestamp.replace(tzinfo=timezone.utc)

        delta = now - timestamp
        wszystkie_minuty = int(delta.total_seconds() // 60)
        hours, minutes = divmod(wszystkie_minuty, 60)

        device_type_pl = DEVICE_TYPE_PL.get(device_type.value, device_type.value)

        # Klucz to nazwa site ze słownika, nie wpisany ręcznie tekst. Wcześniej
        # szedł tu department i wystarczyło "Stock" zamiast "STOCK", żeby nikt
        # z tego działu nie znalazł swojego kierownika i mail nie poszedł.
        employees_devices.setdefault(site, []).append((
            wszystkie_minuty,
            f"{first_name} {last_name} ({device_type_pl}: {device_name}) — {hours}h {minutes}min",
        ))

    # Najdłużej trzymane na górze — tego się w tym mailu szuka. Działy też:
    # pierwszy ten, który ma najgorszy przypadek.
    for wiersze in employees_devices.values():
        wiersze.sort(key=lambda w: w[0], reverse=True)

    employees_devices = dict(sorted(
        employees_devices.items(),
        key=lambda para: para[1][0][0],
        reverse=True,
    ))

    # 🔹 email
    notifications = []

    # W sobotę próg to "teraz", więc list wylicza wszystkich, którzy mają sprzęt
    # na rękach — nie tylko zaległych. Ten dopisek jest jedyną rzeczą, która
    # odróżnia oba listy, dlatego w wersji HTML jest pogrubiony.
    okres = ("(stan na teraz)" if is_instant_check
             else f"przez ponad {progowe_godziny} godzin")
    time_text = f"nie zwrócili urządzenia {okres}:"
    time_html = f"nie zwrócili urządzenia <b>{escape(okres)}</b>:"

    # ALL-менеджери отримують ЛИШЕ зведений лист → виключаємо їх з відділових,
    # щоб не було дублю (реальні відділи — EMAG/STOCK/XD/…, "ALL" — сентинел)
    all_emails_raw = (
        await db.execute(
            select(DepartmentManagerDB.email).where(
                func.upper(DepartmentManagerDB.department) == "ALL"
            )
        )
    ).scalars().all()
    # Дедуп ALL: регістронезалежно (одна адреса — один лист)
    all_emails = list({e.lower(): e for e in all_emails_raw}.values())
    all_lower = {e.lower() for e in all_emails_raw}

    for site, employees in employees_devices.items():
        managers_stmt = select(DepartmentManagerDB.email).where(
            DepartmentManagerDB.department == site
        )

        result = await db.execute(managers_stmt)
        # виключаємо ALL-менеджерів (регістронезалежно), щоб не дублювати
        manager_emails = [
            e for e in result.scalars().all() if e.lower() not in all_lower
        ]

        if not manager_emails:
            continue

        wiersze = [tekst for _, tekst in employees]

        message = (
            f"Pracownicy w Twoim dziale '{site}' {time_text}\n\n"
            + "\n".join(wiersze)
        )
        html = (
            f"<p>Pracownicy w Twoim dziale '{escape(site or '')}' {time_html}</p>"
            + _lista_html(wiersze)
        )

        subject = f"Alert zwrotu urządzenia - {site}"

        notifications.append({
            "emails": manager_emails,
            "subject": subject,
            "message": message,
            "html": html,
        })

    # 🔹 Один зведений лист для ALL-менеджерів: усі інциденти з усіх відділів
    if employees_devices and all_emails:
        sections = [
            f"[{site}]\n" + "\n".join(tekst for _, tekst in employees)
            for site, employees in employees_devices.items()
        ]
        combined_message = (
            f"Zestawienie wszystkich działów — pracownicy {time_text}\n\n"
            + "\n\n".join(sections)
        )
        combined_html = (
            f"<p>Zestawienie wszystkich działów — pracownicy {time_html}</p>"
            + "".join(
                f"<p><b>[{escape(site or '')}]</b></p>"
                + _lista_html([tekst for _, tekst in employees])
                for site, employees in employees_devices.items()
            )
        )
        notifications.append({
            "emails": sorted(all_emails),
            "subject": "Alert zwrotu urządzenia - wszystkie działy",
            "message": combined_message,
            "html": combined_html,
        })

    # 🔹 Фактична відправка: ОДИН лист на notification, усі адреси в ньому.
    # Раніше тут був лист на кожного отримувача — три відділи означали два
    # десятки повідомлень, і Gmail обривав розсилку на середині («daily user
    # sending limit exceeded»), лишаючи частину керівників без листа.
    sent = 0
    errors = 0
    wiadomosci = 0
    for n in notifications:
        odbiorcy = unikalne_adresy(n["emails"])
        if not odbiorcy:
            continue
        try:
            await asyncio.to_thread(
                send_email_sync, odbiorcy, n["subject"], n["message"], n.get("html")
            )
            wiadomosci += 1
            sent += len(odbiorcy)
            logger.info("Return-alert email sent (%s) to %d: %s",
                        n["subject"], len(odbiorcy), ", ".join(odbiorcy))
        except Exception as exc:
            errors += len(odbiorcy)
            logger.error("Email send FAILED (%s) to %s: %s",
                         n["subject"], ", ".join(odbiorcy), exc)

    logger.info(
        "send-email done: notifications=%d messages=%d sent=%d errors=%d",
        len(notifications), wiadomosci, sent, errors
    )

    return {
        "status": "sent",
        "notifications": len(notifications),
        # messages — ile listów poszło naprawdę, sent — ilu ludzi dostało.
        "messages": wiadomosci,
        "sent": sent,
        "errors": errors,
    }