"""Telemetria czytnika: stan płytki bez wyjmowania karty SD.

Płytka raz na minutę opowiada o sobie — poziom sygnału, kanał, liczniki zerwań,
najdłuższy obrót pętli i czas zapisu na kartę. Wcześniej wszystko to leżało
wyłącznie w logu na SD, a czytniki stoją w magazynie: żeby sprawdzić
jakąkolwiek hipotezę, trzeba było po nie pojechać.

Ramka telemetrii nie jest przyłożeniem karty. Gdyby trafiła do process_rfid(),
serwer odesłałby ack, płytka zapikałaby bez powodu, a licznik „frames" w logu
zerwania przestałby znaczyć „tyle kart przeszło przez to połączenie".
"""
import asyncio
import json
import logging
from types import SimpleNamespace

import pytest
from fastapi import WebSocketDisconnect

import routers.websocket as websocket_mod
from managers.device_manager import DeviceManager
from routers.websocket import _zapisz_diag, esp_device_websocket

DIAG = {
    "ver": "1.0.12",
    "up": 3601,
    "rssi": -42,
    "chan": 1,
    "bssid": "C4:EB:42:B2:36:E4",
    "wsDrops": 7,
    "wifiDrops": 0,
    "ackMisses": 0,
    "loopMaxMs": 4120,
    "sdMaxMs": 3980,
    "logBytes": 1981437,
    "heap": 137332,
    "nfc": True,
}


class OneFrameWebSocket:
    """Gniazdo, które oddaje jedną ramkę i zrywa się jak płytka bez prądu."""

    def __init__(self, frame):
        self.frame = frame
        self.sent = []
        self.accepted = False
        self.client = SimpleNamespace(host="172.18.0.1", port=33514)
        self._given = False

    async def accept(self):
        self.accepted = True

    async def receive_text(self):
        if self._given:
            raise WebSocketDisconnect(code=1006)
        self._given = True
        return self.frame

    async def send_json(self, payload):
        self.sent.append(payload)

    async def close(self, code=1000):
        pass


# ---------------------------------------------------------------------------
# Sam zapis do dziennika
# ---------------------------------------------------------------------------
def test_telemetry_lands_in_the_journal_as_one_greppable_line(caplog):
    with caplog.at_level(logging.INFO, logger="routers.websocket"):
        _zapisz_diag("E-2", DIAG)

    linie = [r.getMessage() for r in caplog.records if "DIAG" in r.getMessage()]
    assert len(linie) == 1, linie
    linia = linie[0]
    assert "Device E-2 DIAG" in linia
    # Najważniejsze dwie liczby całego pomysłu: ile stała pętla i ile trwał
    # zapis na kartę. To one rozstrzygają, czy winna jest karta.
    assert "loopMax=4120" in linia
    assert "sdMax=3980" in linia
    assert "rssi=-42" in linia
    assert "logBytes=1981437" in linia


def test_a_field_the_server_does_not_know_yet_is_not_dropped(caplog):
    """Firmware może dodać pole wcześniej, niż serwer się o nim dowie."""
    with caplog.at_level(logging.INFO, logger="routers.websocket"):
        _zapisz_diag("E-1", {"rssi": -50, "nowePole": 12})

    linia = next(r.getMessage() for r in caplog.records if "DIAG" in r.getMessage())
    assert "rssi=-50" in linia
    assert "nowePole=12" in linia


def test_junk_instead_of_an_object_does_not_kill_the_connection(caplog):
    with caplog.at_level(logging.WARNING, logger="routers.websocket"):
        _zapisz_diag("E-1", "nie-obiekt")

    assert any("diag nie jest obiektem" in r.getMessage() for r in caplog.records)


# ---------------------------------------------------------------------------
# Ramka w prawdziwym obiegu
# ---------------------------------------------------------------------------
async def test_a_diag_frame_is_not_a_card_tap(manager, monkeypatch):
    """Telemetria nie może iść przez process_rfid(): płytka dostałaby ack."""
    wolania = []

    async def fake_process_rfid(*args, **kwargs):
        wolania.append(args)
        return {"status": "success", "message": "ok", "code": "ok"}

    import routers.api as api_mod

    monkeypatch.setattr(api_mod, "process_rfid", fake_process_rfid)

    devices = DeviceManager()
    ws = OneFrameWebSocket(json.dumps({"diag": DIAG}))

    await esp_device_websocket(ws, "E-2", manager, devices)

    assert wolania == [], "telemetria poszła do obsługi przyłożeń"
    assert not [p for p in ws.sent if p.get("type") == "ack"], (
        "serwer odesłał ack na telemetrię — płytka zapikałaby bez karty"
    )


async def test_a_real_tap_still_gets_its_ack(manager, monkeypatch):
    """Kontrola: zmiana nie wycięła zwykłej drogi przyłożenia."""

    async def fake_process_rfid(*args, **kwargs):
        return {"status": "success", "message": "Wydano", "code": "issued"}

    import routers.api as api_mod

    monkeypatch.setattr(api_mod, "process_rfid", fake_process_rfid)

    devices = DeviceManager()
    ws = OneFrameWebSocket(json.dumps({"rfid": "AD:BB:59:AD"}))

    await esp_device_websocket(ws, "E-2", manager, devices)

    acki = [p for p in ws.sent if p.get("type") == "ack"]
    assert len(acki) == 1 and acki[0]["code"] == "issued"
