"""Сервісна картка: нею технік вводить читач у сервісний режим.

Окрема таблиця, а не прапорець у `employees`, свідомо. Сервісна картка —
це ключ від плати, а не перепустка працівника: вона не мусить належати
комусь із кадрів, її видають і забирають незалежно від працевлаштування,
і список має читатися одним запитом, бо плата питає його при кожному
підключенні.

Плата тримає копію списку на своїй SD і звіряється з нею офлайн. Через це
`is_active = false` гасить картку не миттєво, а при наступному конекті
читача — вимкнена картка їде на плату так само, як і ввімкнена, лише вже
не в списку.
"""
from datetime import datetime

from sqlalchemy import Boolean, DateTime, ForeignKey, String
from sqlalchemy.orm import Mapped, mapped_column, relationship
from sqlalchemy.sql import func

from db.base import Base


class ServiceCardDB(Base):
    __tablename__ = "service_cards"

    id: Mapped[int] = mapped_column(primary_key=True)
    # UID у тому ж вигляді, у якому його шле прошивка: HEX, байти через
    # двокрапку, великими літерами (AA:BB:CC:DD).
    rfid: Mapped[str] = mapped_column(String(64), nullable=False, unique=True, index=True)
    # Для кого картка — щоб за пів року було видно, чий це ключ.
    label: Mapped[str] = mapped_column(String(100), nullable=False, default="")
    is_active: Mapped[bool] = mapped_column(Boolean, nullable=False, default=True)

    created_at: Mapped[datetime] = mapped_column(
        DateTime, nullable=False, server_default=func.now()
    )
    created_by_id: Mapped[int | None] = mapped_column(
        ForeignKey("users.id"), nullable=True
    )

    created_by = relationship("UserDB")

    def to_dict(self) -> dict:
        return {
            "id": self.id,
            "rfid": self.rfid,
            "label": self.label,
            "is_active": self.is_active,
            "created_at": self.created_at.isoformat() if self.created_at else None,
        }
