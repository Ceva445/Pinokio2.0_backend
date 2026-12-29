"""Ruchy z WMS czytane z arkusza Google.

Zapytanie do BigQuery (po stronie Google) raz dziennie wypełnia arkusz
`Pinokio_transaction` trzema kolumnami: `login`, `code`, `dstamp`. My go
czytamy i zapisujemy jako zwykłą paczkę importu — taką samą, jaką przysyła
skrypt z maszyny przy WMS. Dzięki temu raport „Praca w WMS bez pobranego
sprzętu" nie wie, skąd przyszły dane, i liczy je tak samo.

Strefa czasu: `FORMAT_TIMESTAMP` bez trzeciego argumentu formatuje w UTC, a
krótki zapis `26/12/29 05:05:26` parser raportu czyta jako czas warszawski.
Różnicę zmierzono na 18 ruchach, które trafiły i tu, i do paczki ze skryptu:
przy czytaniu jako UTC zgadzają się co do sekundy. Dlatego zapytanie ma
podawać strefę wprost — patrz README tego modułu w komentarzu niżej.
"""
import logging
import os

from google.oauth2.service_account import Credentials
from googleapiclient.discovery import build

logger = logging.getLogger(__name__)

# Arkusz, który wypełnia zapytanie do BigQuery.
SHEET_ID = os.getenv(
    "WMS_SHEET_ID", "1cNfRjhvoNWMqPZe0CU90Q1gL0noFBbABkx76s5hd_Kw"
)
SHEET_RANGE = os.getenv("WMS_SHEET_RANGE", "Sheet1!A1:C")

SCOPES = ["https://www.googleapis.com/auth/spreadsheets.readonly"]


def _service():
    """Klient arkuszy. Tworzony przy wywołaniu, nie przy imporcie: brak
    creds.json nie ma wywracać startu całej aplikacji."""
    credentials = Credentials.from_service_account_file("creds.json", scopes=SCOPES)
    return build("sheets", "v4", credentials=credentials)


def wiersze_na_ruchy(wiersze: list[list[str]]) -> list[dict]:
    """Wiersze arkusza → lista taka, jaką przyjmuje `parse_wms`.

    Pierwszy wiersz to nagłówek; kolumny bierzemy po nazwie, a nie po
    pozycji, bo zapytanie może kiedyś dołożyć czwartą.
    """
    if not wiersze:
        return []

    naglowek = [str(k or "").strip().lower() for k in wiersze[0]]
    try:
        i_login = naglowek.index("login")
        i_code = naglowek.index("code")
        i_dstamp = naglowek.index("dstamp")
    except ValueError:
        raise ValueError(
            "Arkusz ma mieć kolumny login, code, dstamp — "
            f"znaleziono: {', '.join(naglowek) or 'nic'}"
        )

    ruchy = []
    for wiersz in wiersze[1:]:
        if len(wiersz) <= max(i_login, i_code, i_dstamp):
            continue
        login = str(wiersz[i_login] or "").strip()
        dstamp = str(wiersz[i_dstamp] or "").strip()
        if not login or not dstamp:
            continue
        ruchy.append({
            "login": login,
            "CODE": str(wiersz[i_code] or "").strip() or "—",
            "DSTAMP": dstamp,
        })
    return ruchy


def pobierz_ruchy() -> list[dict]:
    """Co stoi w arkuszu w tej chwili."""
    odpowiedz = (
        _service()
        .spreadsheets()
        .values()
        .get(spreadsheetId=SHEET_ID, range=SHEET_RANGE)
        .execute()
    )
    ruchy = wiersze_na_ruchy(odpowiedz.get("values", []))
    logger.info("WMS sheet: wczytano %d ruchow z %s", len(ruchy), SHEET_ID)
    return ruchy
