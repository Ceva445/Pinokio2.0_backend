"""Сервісні картки: список ключів, якими технік вводить читач у сервісний режим.

Розв'язок свідомо асиметричний. Джерело правди — ця таблиця, але рішення
«це сервісна картка» ухвалює сама плата, офлайн, за копією списку на своїй
SD. Інакше режим був би недоступний саме тоді, коли найпотрібніший: при
мертвому WiFi або лежачому сервері прикладання нікуди не доїде.

Звідси два наслідки, і обидва навмисні:
  * список їде на плату при КОЖНОМУ підключенні читача, не лише при зміні —
    так плата після заміни SD або після рестарту сервера однаково матиме
    свіжу копію;
  * вимкнення чи видалення картки доходить до плати не миттєво, а при її
    наступному підключенні. Для ключа від корпусу це прийнятно; миттєвого
    відкликання тут не буває за будовою.
"""
import logging
import re
from typing import Any, Optional

from sqlalchemy import select
from sqlalchemy.ext.asyncio import AsyncSession

from models.db_service_card import ServiceCardDB

logger = logging.getLogger(__name__)

# Прошивка шле UID як HEX-байти через двокрапку, великими літерами. Усе, що
# адмін вписав руками, приводимо до того самого вигляду — інакше картка, яку
# внесли як "aa-bb-cc-dd", на платі не збіглася б ні з чим.


def normalize_rfid(raw: str) -> str:
    """Привести UID до вигляду, у якому його шле плата: AA:BB:CC:DD.

    Приймає роздільники `:`, `-`, пробіл або їх відсутність. Повертає
    порожній рядок, якщо це не схоже на UID — рішення про помилку лишається
    на боці того, хто викликав.
    """
    text = (raw or "").strip().upper()
    if not text:
        return ""

    cleaned = re.sub(r"[\s:\-]", "", text)
    if not re.fullmatch(r"[0-9A-F]+", cleaned) or len(cleaned) % 2:
        return ""
    # ISO14443A: NFCID1 має 4, 7 або 10 байтів. Інша довжина — майже напевно
    # описка, і краще сказати про це одразу, ніж тримати в списку мертвий ключ.
    if len(cleaned) // 2 not in (4, 7, 10):
        return ""

    return ":".join(cleaned[i:i + 2] for i in range(0, len(cleaned), 2))


class ServiceCardManager:
    """CRUD над списком сервісних карток + розсилка списку на читачі."""

    async def list_all(self, db: AsyncSession) -> list[dict]:
        stmt = select(ServiceCardDB).order_by(ServiceCardDB.id)
        result = await db.execute(stmt)
        return [card.to_dict() for card in result.scalars().all()]

    async def active_uids(self, db: AsyncSession) -> list[str]:
        """Те, що їде на плату: лише ввімкнені картки."""
        stmt = (
            select(ServiceCardDB.rfid)
            .where(ServiceCardDB.is_active.is_(True))
            .order_by(ServiceCardDB.rfid)
        )
        result = await db.execute(stmt)
        return list(result.scalars().all())

    async def get_by_rfid(self, db: AsyncSession, rfid: str) -> Optional[ServiceCardDB]:
        uid = normalize_rfid(rfid)
        if not uid:
            return None
        stmt = select(ServiceCardDB).where(ServiceCardDB.rfid == uid)
        result = await db.execute(stmt)
        return result.scalar_one_or_none()

    async def is_service_card(self, db: AsyncSession, rfid: str) -> bool:
        card = await self.get_by_rfid(db, rfid)
        return bool(card and card.is_active)

    async def add_card(
        self,
        db: AsyncSession,
        rfid: str,
        label: str = "",
        created_by_id: Optional[int] = None,
    ) -> ServiceCardDB:
        uid = normalize_rfid(rfid)
        if not uid:
            raise ValueError("niepoprawny numer karty")

        existing = await self.get_by_rfid(db, uid)
        if existing:
            raise ValueError("taka karta serwisowa juz istnieje")

        card = ServiceCardDB(
            rfid=uid,
            label=(label or "").strip()[:100],
            is_active=True,
            created_by_id=created_by_id,
        )
        db.add(card)
        await db.commit()
        await db.refresh(card)
        logger.info("Service card added: %s (%s)", uid, card.label)
        return card

    async def update_card(
        self,
        db: AsyncSession,
        card_id: int,
        *,
        label: Optional[str] = None,
        is_active: Optional[bool] = None,
    ) -> Optional[ServiceCardDB]:
        card = await db.get(ServiceCardDB, card_id)
        if not card:
            return None
        if label is not None:
            card.label = label.strip()[:100]
        if is_active is not None:
            card.is_active = bool(is_active)
        await db.commit()
        await db.refresh(card)
        logger.info("Service card %s updated: active=%s", card.rfid, card.is_active)
        return card

    async def delete_card(self, db: AsyncSession, card_id: int) -> bool:
        card = await db.get(ServiceCardDB, card_id)
        if not card:
            return False
        uid = card.rfid
        await db.delete(card)
        await db.commit()
        logger.info("Service card deleted: %s", uid)
        return True

    # ===== Розсилка на читачі =====

    @staticmethod
    def build_message(uids: list[str]) -> dict[str, Any]:
        """Фрейм, який розуміє прошивка 1.0.11+.

        Старіша прошивка просто проігнорує невідомий `type` — у неї сервісного
        режиму немає, тож і списку їй нема куди подіти.
        """
        return {"type": "service_cards", "cards": uids}

    async def push_to_device(self, db: AsyncSession, device) -> bool:
        """Віддати список одному читачеві. False — не було куди віддати."""
        connection = getattr(device, "connection", None)
        if connection is None:
            return False
        uids = await self.active_uids(db)
        try:
            await connection.send_json(self.build_message(uids))
            return True
        except Exception as blad:
            # Сокет міг урватися між перевіркою і відправкою. Для списку
            # ключів це не привід валити хендлер: плата отримає його при
            # наступному підключенні.
            logger.warning(
                "Service cards not sent to %s: %s", getattr(device, "id", "?"), blad
            )
            return False

    async def push_to_all(self, db: AsyncSession, devices) -> int:
        """Розіслати список усім підключеним читачам. Повертає кількість."""
        uids = await self.active_uids(db)
        message = self.build_message(uids)
        sent = 0
        for device in list(devices.get_all_devices().values()):
            connection = getattr(device, "connection", None)
            if connection is None:
                continue
            try:
                await connection.send_json(message)
                sent += 1
            except Exception as blad:
                logger.warning("Service cards not sent to %s: %s", device.id, blad)
        logger.info("Service cards (%d) pushed to %d readers", len(uids), sent)
        return sent


service_card_manager = ServiceCardManager()
