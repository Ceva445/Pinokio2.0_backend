"""Роздача прошивки: вимикач і адресний перелік отримувачів.

Активна прошивка — це ще не та, яку роздають. Заливка 1.0.9 пішла одразу на всі
читачі й наступного ранку зірвала зміну (16.12: вісімнадцять операцій замість
семисот), бо мегабайтний образ блокує читач на хвилини. Тому роздача вмикається
окремо, а перелік отримувачів дозволяє спершу перевірити версію на одній платі.
"""
import pytest

from managers.firmware_manager import (
    FirmwareManager,
    normalize_rollout_devices,
    parse_rollout_devices,
)
from models.db_firmware import FirmwareDB


@pytest.fixture
def manager_fresh():
    """Свіжий менеджер на кожен тест — кеш у нього глобальний."""
    return FirmwareManager()


async def _add_firmware(db, **kwargs):
    fields = {
        "version": "1.0.10",
        "filename": "sketch.ino.bin",
        "size": 1225120,
        "storage_name": "abc.bin",
        "sha256": "0" * 64,
        "is_active": True,
        "rollout_enabled": False,
        "rollout_devices": "",
    }
    fields.update(kwargs)
    fw = FirmwareDB(**fields)
    db.add(fw)
    await db.commit()
    await db.refresh(fw)
    return fw


# ---------------------------------------------------------------------------
# Розбір і нормалізація переліку
# ---------------------------------------------------------------------------
def test_parse_skips_empty_parts():
    assert parse_rollout_devices("E-1, ,E-2,") == ["E-1", "E-2"]
    assert parse_rollout_devices("") == []
    assert parse_rollout_devices(None) == []


def test_normalize_drops_duplicates_keeping_typed_case():
    # Регістр лишаємо як ввели — DEVICE_ID задає картка SD, і вгадувати за
    # людину ми не маємо права.
    assert normalize_rollout_devices(" E-1 , e-1 ,E-2 ") == "E-1,E-2"


def test_normalize_collapses_star_to_everyone():
    assert normalize_rollout_devices("E-1,*,E-2") == "*"


# ---------------------------------------------------------------------------
# Рішення про видачу
# ---------------------------------------------------------------------------
async def test_no_active_firmware_gives_nothing(db_session, manager_fresh):
    meta, reason = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is None
    assert "brak aktywnej" in reason


async def test_upload_alone_does_not_hand_anything_out(db_session, manager_fresh):
    """Головна вимога: залив ≠ роздав."""
    await _add_firmware(db_session, rollout_enabled=False)

    meta, reason = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is None
    assert "wylaczone" in reason


async def test_enabled_but_empty_list_gives_nothing(db_session, manager_fresh):
    await _add_firmware(db_session, rollout_enabled=True, rollout_devices="")

    meta, reason = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is None
    assert "pusta" in reason


async def test_star_hands_out_to_everyone(db_session, manager_fresh):
    await _add_firmware(db_session, rollout_enabled=True, rollout_devices="*")

    meta, _ = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is not None and meta["version"] == "1.0.10"


async def test_star_also_covers_boards_that_cannot_name_themselves(db_session, manager_fresh):
    """Прошивки до 1.0.10 не шлють DEVICE_ID — зірочка мусить їх покривати,
    інакше наявні читачі ніколи не дістануть першого оновлення."""
    await _add_firmware(db_session, rollout_enabled=True, rollout_devices="*")

    meta, _ = await manager_fresh.resolve_target(db_session, "")
    assert meta is not None


async def test_only_listed_devices_get_the_image(db_session, manager_fresh):
    await _add_firmware(db_session, rollout_enabled=True, rollout_devices="E-1,E-3")

    for device_id in ("E-1", "E-3"):
        meta, reason = await manager_fresh.resolve_target(db_session, device_id)
        assert meta is not None, f"{device_id}: {reason}"

    meta, reason = await manager_fresh.resolve_target(db_session, "E-2")
    assert meta is None
    assert "nie ma na liscie" in reason


async def test_device_match_ignores_letter_case(db_session, manager_fresh):
    await _add_firmware(db_session, rollout_enabled=True, rollout_devices="e-1")

    meta, _ = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is not None


async def test_addressed_list_refuses_anonymous_boards(db_session, manager_fresh):
    """Вузький rollout не має просочуватись на безіменні читачі."""
    await _add_firmware(db_session, rollout_enabled=True, rollout_devices="E-1")

    meta, reason = await manager_fresh.resolve_target(db_session, "")
    assert meta is None
    assert "DEVICE_ID" in reason


# ---------------------------------------------------------------------------
# Зміна налаштувань
# ---------------------------------------------------------------------------
async def test_set_rollout_normalizes_and_refreshes_the_cache(db_session, manager_fresh):
    fw = await _add_firmware(db_session)

    # Прогріваємо кеш рішенням «нікому».
    meta, _ = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is None

    await manager_fresh.set_rollout(
        db_session, fw.id, enabled=True, devices=" e-1 , E-1 ,E-2 "
    )

    # Без інвалідації кешу видача лишилась би на старому рішенні до перезапуску
    # контейнера — саме це тест і стереже.
    meta, reason = await manager_fresh.resolve_target(db_session, "E-2")
    assert meta is not None, reason
    assert meta["rollout_devices"] == "e-1,E-2"


async def test_set_rollout_can_stop_an_ongoing_handout(db_session, manager_fresh):
    fw = await _add_firmware(db_session, rollout_enabled=True, rollout_devices="*")
    meta, _ = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is not None

    await manager_fresh.set_rollout(db_session, fw.id, enabled=False, devices="*")

    meta, reason = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is None
    assert "wylaczone" in reason


async def test_set_rollout_on_missing_firmware_returns_none(db_session, manager_fresh):
    assert await manager_fresh.set_rollout(
        db_session, 999, enabled=True, devices="*"
    ) is None


async def test_rollout_of_an_inactive_version_does_not_leak_into_the_cache(
    db_session, manager_fresh
):
    """Увімкнена роздача неактивної версії нічого не роздає: віддається лише та,
    що активна."""
    active = await _add_firmware(db_session, version="1.0.9", is_active=True)
    old = await _add_firmware(
        db_session, version="1.0.8", is_active=False, storage_name="old.bin"
    )

    await manager_fresh.set_rollout(db_session, old.id, enabled=True, devices="*")

    meta, reason = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is None, reason

    await manager_fresh.set_rollout(db_session, active.id, enabled=True, devices="*")
    meta, _ = await manager_fresh.resolve_target(db_session, "E-1")
    assert meta is not None and meta["version"] == "1.0.9"
