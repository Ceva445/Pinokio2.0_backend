from sqlalchemy import ForeignKey
from sqlalchemy.orm import Mapped, mapped_column, relationship
from db.base import Base

class EmployeeDB(Base):
    __tablename__ = "employees"

    id: Mapped[int] = mapped_column(primary_key=True)
    last_name: Mapped[str]
    first_name: Mapped[str]
    # Puste po zdjęciu karty gościa: pracownik zostaje w bazie razem
    # z historią i czeka na ponowne zatrudnienie.
    rfid: Mapped[str | None] = mapped_column(unique=True, index=True, nullable=True)
    company: Mapped[str]
    wms_login: Mapped[str] = mapped_column(unique=True, index=True, nullable=True)
    expired: Mapped[bool] = mapped_column(default=False)
    # Чи є людина керівником на майданчику. Не те саме, що роль manager
    # у Pinokio: бригадир працює у WMS під віртуальним сканером і свого
    # скана не бере, але облікового запису в нас може й не мати. Прапорець
    # ставить адміністратор, і за ним звіт WMS прибирає таких людей.
    is_supervisor: Mapped[bool] = mapped_column(default=False)
    # Майданчик, до якого приписаний працівник (довідник sites)
    site_id: Mapped[int | None] = mapped_column(
        ForeignKey("sites.id"), nullable=True
    )

    devices = relationship(
        "DeviceDB",
        back_populates="employee",
        cascade="all, delete-orphan"
    )
    transactions = relationship(
        "TransactionDB",
        back_populates="employee"
    )
    site = relationship("SiteDB", back_populates="employees")