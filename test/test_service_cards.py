"""Сервісні картки: список ключів, якими технік вводить читач у сервісний режим.

Рішення «це сервісна картка» ухвалює сама плата, офлайн, за копією списку на
своїй SD — інакше режим був би недоступний саме тоді, коли найпотрібніший
(мертве WiFi, лежачий сервер). Сервер лише веде список і віддає його при
кожному підключенні читача. Саме це тут і перевіряється.
"""
import pytest

from managers.service_card_manager import ServiceCardManager, normalize_rfid


@pytest.fixture
def cards():
    return ServiceCardManager()


# ---------------------------------------------------------------------------
# Нормалізація UID
# ---------------------------------------------------------------------------
def test_normalize_matches_what_firmware_sends():
    # Прошивка шле HEX великими літерами через двокрапку. Усе інше, що міг
    # вписати адмін, має згорнутися саме до цього вигляду — інакше картка
    # просто ніколи не збіглася б на платі.
    assert normalize_rfid("4a:e0:a7:9a") == "4A:E0:A7:9A"
    assert normalize_rfid("4AE0A79A") == "4A:E0:A7:9A"
    assert normalize_rfid("4a-e0-a7-9a") == "4A:E0:A7:9A"
    assert normalize_rfid(" 4A E0 A7 9A ") == "4A:E0:A7:9A"


def test_normalize_rejects_what_is_not_a_uid():
    assert normalize_rfid("") == ""
    assert normalize_rfid(None) == ""
    assert normalize_rfid("zz:zz") == ""
    # Непарна кількість шістнадцяткових цифр — описка.
    assert normalize_rfid("4A:E0:A") == ""
    # ISO14443A знає 4, 7 і 10 байтів. Інша довжина — теж описка, і краще
    # сказати про це одразу, ніж тримати в списку мертвий ключ.
    assert normalize_rfid("AA:BB:CC") == ""
    assert normalize_rfid("11:22:33:44:55") == ""
    assert normalize_rfid("11:22:33:44:55:66:77") == "11:22:33:44:55:66:77"


# ---------------------------------------------------------------------------
# CRUD
# ---------------------------------------------------------------------------
async def test_added_card_is_normalized_and_active(db_session, cards):
    card = await cards.add_card(db_session, "4a-e0-a7-9a", "Serwis - Jan")
    assert card.rfid == "4A:E0:A7:9A"
    assert card.label == "Serwis - Jan"
    assert card.is_active is True


async def test_same_card_cannot_be_added_twice(db_session, cards):
    await cards.add_card(db_session, "4A:E0:A7:9A")
    # Той самий UID, інакше записаний, — це та сама картка.
    with pytest.raises(ValueError):
        await cards.add_card(db_session, "4ae0a79a")


async def test_garbage_uid_is_refused(db_session, cards):
    with pytest.raises(ValueError):
        await cards.add_card(db_session, "nie-karta")


async def test_disabled_card_stays_in_list_but_leaves_the_payload(db_session, cards):
    card = await cards.add_card(db_session, "4A:E0:A7:9A")
    await cards.update_card(db_session, card.id, is_active=False)

    assert [c["rfid"] for c in await cards.list_all(db_session)] == ["4A:E0:A7:9A"]
    assert await cards.active_uids(db_session) == []
    assert await cards.is_service_card(db_session, "4A:E0:A7:9A") is False


async def test_deleted_card_is_gone(db_session, cards):
    card = await cards.add_card(db_session, "4A:E0:A7:9A")
    assert await cards.delete_card(db_session, card.id) is True
    assert await cards.list_all(db_session) == []
    assert await cards.delete_card(db_session, card.id) is False


async def test_unknown_card_is_not_a_service_card(db_session, cards):
    await cards.add_card(db_session, "4A:E0:A7:9A")
    assert await cards.is_service_card(db_session, "11:22:33:44") is False
    # Порожній або поламаний номер не має пролазити як «збіг».
    assert await cards.is_service_card(db_session, "") is False
    assert await cards.is_service_card(db_session, "zz") is False


async def test_service_card_recognized_whatever_the_separator(db_session, cards):
    await cards.add_card(db_session, "4A:E0:A7:9A")
    assert await cards.is_service_card(db_session, "4a-e0-a7-9a") is True


# ---------------------------------------------------------------------------
# Розсилка списку на читачі
# ---------------------------------------------------------------------------
class FakeSocket:
    def __init__(self, broken: bool = False):
        self.sent = []
        self.broken = broken

    async def send_json(self, payload):
        if self.broken:
            raise RuntimeError("socket closed")
        self.sent.append(payload)


class FakeDevice:
    def __init__(self, device_id, connection=None):
        self.id = device_id
        self.connection = connection


class FakeDevices:
    def __init__(self, *devices):
        self._devices = {d.id: d for d in devices}

    def get_all_devices(self):
        return self._devices


async def test_push_sends_only_active_cards(db_session, cards):
    await cards.add_card(db_session, "4A:E0:A7:9A", "aktywna")
    wylaczona = await cards.add_card(db_session, "11:22:33:44", "wylaczona")
    await cards.update_card(db_session, wylaczona.id, is_active=False)

    socket = FakeSocket()
    devices = FakeDevices(FakeDevice("E-1", socket))

    assert await cards.push_to_all(db_session, devices) == 1
    assert socket.sent == [{"type": "service_cards", "cards": ["4A:E0:A7:9A"]}]


async def test_push_skips_offline_readers(db_session, cards):
    await cards.add_card(db_session, "4A:E0:A7:9A")
    online = FakeSocket()
    devices = FakeDevices(FakeDevice("E-1", online), FakeDevice("E-2", None))

    assert await cards.push_to_all(db_session, devices) == 1
    assert len(online.sent) == 1


async def test_broken_socket_does_not_stop_the_rest(db_session, cards):
    # Сокет міг урватися між перевіркою і відправкою. Для списку ключів це не
    # привід валити розсилку — решта читачів мусить дістати свою копію.
    await cards.add_card(db_session, "4A:E0:A7:9A")
    broken = FakeSocket(broken=True)
    healthy = FakeSocket()
    devices = FakeDevices(FakeDevice("E-1", broken), FakeDevice("E-2", healthy))

    assert await cards.push_to_all(db_session, devices) == 1
    assert len(healthy.sent) == 1


async def test_empty_list_is_still_sent(db_session, cards):
    # Порожній список — теж рішення: плата мусить стерти свою копію, інакше
    # знята картка працювала б вічно.
    socket = FakeSocket()
    devices = FakeDevices(FakeDevice("E-1", socket))

    await cards.push_to_all(db_session, devices)
    assert socket.sent == [{"type": "service_cards", "cards": []}]


# ---------------------------------------------------------------------------
# Прикладання сервісної картки до читача зі старою прошивкою
# ---------------------------------------------------------------------------
# Прошивка 1.0.11+ розпізнає сервісну картку сама й на сервер нічого не шле.
# Плати зі старішою версією шлють — і технік має дістати зрозумілу відповідь
# замість «nieznana karta», інакше виглядає, ніби картки в системі немає.
async def test_old_firmware_gets_a_clear_answer(
    db_session, devices, manager, reg_manager, set_can_register, cards
):
    set_can_register(True)
    await cards.add_card(db_session, "4A:E0:A7:9A", "Serwis")

    from routers.api import process_rfid

    res = await process_rfid(
        "E-1", {"rfid": "4A:E0:A7:9A"}, devices, manager, db_session,
        event_suffix="_v2",
    )

    assert res["code"] == "service_card"
    assert res["status"] == "info"
    assert "serwisowa" in res["message"]


async def test_service_card_does_not_create_a_transaction(
    db_session, devices, manager, reg_manager, set_can_register, cards
):
    # Сервісна картка — ключ від плати, а не перепустка: видачі з неї бути не
    # може навіть тоді, коли читач у режимі реєстрації.
    set_can_register(True)
    await cards.add_card(db_session, "4A:E0:A7:9A")

    from sqlalchemy import func, select

    from models.db_transaction import TransactionDB
    from routers.api import process_rfid

    await process_rfid(
        "E-1", {"rfid": "4A:E0:A7:9A"}, devices, manager, db_session,
        event_suffix="_v2",
    )

    policzone = (
        await db_session.execute(select(func.count()).select_from(TransactionDB))
    ).scalar_one()
    assert policzone == 0


async def test_ordinary_card_is_untouched(
    db_session, devices, manager, reg_manager, set_can_register, cards
):
    # Найважливіше: поки картка не в списку, нічого не змінюється. Інакше ця
    # гілка тихо з'їдала б звичайні прикладання.
    set_can_register(False)
    await cards.add_card(db_session, "4A:E0:A7:9A")

    from routers.api import process_rfid

    res = await process_rfid(
        "E-1", {"rfid": "11:22:33:44"}, devices, manager, db_session,
        event_suffix="_v2",
    )

    assert res.get("code") != "service_card"
