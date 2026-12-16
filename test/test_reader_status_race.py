"""Status czytnika przy ponownym podłączeniu.

Płytka wraca na łącze po trzech sekundach (setReconnectInterval), a serwer
zauważa, że stare gniazdo jest martwe, dopiero po sześćdziesięciu
(--ws-ping-timeout). Przez ten czas oba połączenia żyją obok siebie. Dziennik
produkcyjny pokazuje to wprost:

    22:28:49  Device E-dev WS connected          <- połączenie A
    22:29:05  Device E-dev WS connected          <- połączenie B
    22:29:09  Device E-dev WS closed after 20s   <- dopiero teraz zamyka się A

Handler połączenia A gasił wtedy status podniesiony przez B i rozsyłał
„offline" na wszystkie monitory — przy czytniku, który właśnie działał. Stan na
serwerze wracał do prawdy po cichu (keepalive nie wysyłał niczego), więc w
przeglądarce 🔴 wisiało aż do odświeżenia strony.
"""
import asyncio
from types import SimpleNamespace

import pytest
from fastapi import WebSocketDisconnect

import routers.websocket as websocket_mod
from managers.device_manager import DeviceManager
from routers.websocket import esp_device_websocket


class FakeWebSocket:
    """Gniazdo, które wisi na receive_text(), dopóki go nie zwolnimy."""

    def __init__(self):
        self.accepted = False
        self.closed_with = None
        self.sent = []
        self.client = SimpleNamespace(host="172.18.0.1", port=33514)
        self._released = asyncio.Event()

    async def accept(self):
        self.accepted = True

    async def receive_text(self):
        await self._released.wait()
        raise WebSocketDisconnect(code=self.closed_with or 1006)

    async def send_json(self, payload):
        self.sent.append(payload)

    async def close(self, code=1000):
        self.closed_with = code
        self._released.set()

    def release(self, code=1006):
        """Zerwanie po stronie płytki (bez ramki zamykającej)."""
        self.closed_with = code
        self._released.set()


async def _spin():
    """Kilka obrotów pętli zdarzeń — handler ma dojść do receive_text()."""
    for _ in range(5):
        await asyncio.sleep(0)


# ---------------------------------------------------------------------------
# Właściciel połączenia
# ---------------------------------------------------------------------------
def test_owns_connection_recognises_the_current_socket():
    dm = DeviceManager()
    first, second = object(), object()

    dm.register_device("E-1", connection=first)
    assert dm.owns_connection("E-1", first) is True
    assert dm.owns_connection("E-1", second) is False

    dm.register_device("E-1", connection=second)
    assert dm.owns_connection("E-1", first) is False
    assert dm.owns_connection("E-1", second) is True


def test_owns_connection_is_false_for_unknown_device():
    dm = DeviceManager()
    assert dm.owns_connection("E-9", object()) is False


def test_marking_offline_drops_the_owner():
    """Zgaszony czytnik nie należy już do nikogo — nie ma komu go wskrzeszać."""
    dm = DeviceManager()
    socket = object()
    dm.register_device("E-1", connection=socket)

    dm.get_device("E-1").mark_offline()

    assert dm.owns_connection("E-1", socket) is False


def test_a_scan_does_not_steal_ownership():
    """update_device_data() też rejestruje urządzenie, ale bez gniazda —
    nie wolno mu przy okazji odbierać własności."""
    dm = DeviceManager()
    socket = object()
    dm.register_device("E-1", connection=socket)

    dm.update_device_data("E-1", {"rfid": "AD:BB:59:AD"})

    assert dm.owns_connection("E-1", socket) is True


# ---------------------------------------------------------------------------
# Wyścig dwóch połączeń
# ---------------------------------------------------------------------------
async def test_old_socket_does_not_switch_off_a_reconnected_reader(manager):
    devices = DeviceManager()
    first = FakeWebSocket()
    second = FakeWebSocket()

    task_first = asyncio.create_task(
        esp_device_websocket(first, "E-1", manager, devices)
    )
    await _spin()
    assert devices.owns_connection("E-1", first)

    # Płytka wraca na nowym gnieździe, stare jeszcze nie wie, że jest martwe.
    task_second = asyncio.create_task(
        esp_device_websocket(second, "E-1", manager, devices)
    )
    await _spin()
    assert devices.owns_connection("E-1", second)

    # Stare gniazdo dożywa swojego i zamyka się PO nowym.
    first.release(1006)
    await task_first

    device = devices.get_device("E-1")
    assert device is not None, "urządzenie zniknęło z rejestru"
    assert device.is_online is True, "stare połączenie zgasiło działający czytnik"
    assert devices.owns_connection("E-1", second)

    second.release(1006)
    await task_second


async def test_a_new_connection_closes_the_previous_socket(manager):
    """Stare gniazdo nie ma czekać minuty na ping-timeout."""
    devices = DeviceManager()
    first = FakeWebSocket()
    second = FakeWebSocket()

    task_first = asyncio.create_task(
        esp_device_websocket(first, "E-1", manager, devices)
    )
    await _spin()

    task_second = asyncio.create_task(
        esp_device_websocket(second, "E-1", manager, devices)
    )
    await _spin()

    assert first.closed_with == 1012, "poprzednie gniazdo zostaje otwarte"
    await task_first

    second.release(1006)
    await task_second


async def test_the_owning_connection_still_switches_the_reader_off(manager):
    """Fix nie może zepsuć zwykłego przypadku: czytnik odpięty od prądu
    naprawdę ma zgasnąć."""
    devices = DeviceManager()
    socket = FakeWebSocket()

    task = asyncio.create_task(esp_device_websocket(socket, "E-1", manager, devices))
    await _spin()
    assert devices.get_device("E-1").is_online is True

    socket.release(1006)
    await task

    assert devices.get_device("E-1").is_online is False
    assert manager.device_list_calls >= 2, "monitory nie dostały informacji o zgaśnięciu"


# ---------------------------------------------------------------------------
# Keepalive jako siatka bezpieczeństwa
# ---------------------------------------------------------------------------
async def test_keepalive_announces_a_status_that_came_back(manager, monkeypatch):
    """Dawniej keepalive podnosił is_online po cichu: serwer wiedział prawdę,
    a przeglądarka pokazywała 🔴 do F5."""
    monkeypatch.setattr(websocket_mod, "WS_KEEPALIVE_SECONDS", 0.01)
    devices = DeviceManager()
    socket = FakeWebSocket()

    task = asyncio.create_task(esp_device_websocket(socket, "E-1", manager, devices))
    await _spin()

    device = devices.get_device("E-1")
    device.is_online = False              # ktoś zgasił status mimo żywego gniazda
    calls_before = manager.device_list_calls

    await asyncio.sleep(0.05)             # jeden tik keepalive

    assert device.is_online is True, "keepalive nie przywrócił statusu"
    assert manager.device_list_calls > calls_before, \
        "status wrócił, ale monitory się o tym nie dowiedziały"

    socket.release(1006)
    await task


async def test_keepalive_keeps_last_seen_fresh(manager, monkeypatch):
    """cleanup_offline_devices usuwa urządzenia po last_seen — żywe gniazdo
    musi je odświeżać, inaczej czytnik zniknie z listy po pięciu minutach."""
    monkeypatch.setattr(websocket_mod, "WS_KEEPALIVE_SECONDS", 0.01)
    devices = DeviceManager()
    socket = FakeWebSocket()

    task = asyncio.create_task(esp_device_websocket(socket, "E-1", manager, devices))
    await _spin()

    device = devices.get_device("E-1")
    stale = device.last_seen
    await asyncio.sleep(0.05)

    assert device.last_seen > stale

    socket.release(1006)
    await task


async def test_keepalive_of_an_overtaken_connection_stops_itself(manager, monkeypatch):
    """Keepalive starego gniazda nie ma dotykać płytki przejętej przez nowe."""
    monkeypatch.setattr(websocket_mod, "WS_KEEPALIVE_SECONDS", 0.01)
    devices = DeviceManager()
    first = FakeWebSocket()
    second = FakeWebSocket()

    task_first = asyncio.create_task(
        esp_device_websocket(first, "E-1", manager, devices)
    )
    await _spin()
    task_second = asyncio.create_task(
        esp_device_websocket(second, "E-1", manager, devices)
    )
    await _spin()
    await task_first   # stare gniazdo zamknięte przez nowe

    devices.get_device("E-1").is_online = False
    calls_before = manager.device_list_calls
    await asyncio.sleep(0.05)

    # Podnieść status może tylko keepalive aktualnego właściciela.
    assert devices.owns_connection("E-1", second)
    assert devices.get_device("E-1").is_online is True
    assert manager.device_list_calls > calls_before

    second.release(1006)
    await task_second
