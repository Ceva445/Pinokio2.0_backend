"""API списку сервісних карток (тільки для адміністраторів).

Кожна зміна списку одразу розсилається підключеним читачам. Це не
обов'язково для коректності — плата однаково забирає список при кожному
підключенні, — але без цього додана картка почала б діяти аж після
перепідключення читача, тобто через невизначений час.
"""
import logging

from fastapi import APIRouter, Body, Depends, HTTPException, status
from sqlalchemy.ext.asyncio import AsyncSession

from app.dependencies.admin import require_admin
from db.session import get_db
from managers.service_card_manager import service_card_manager
from routers.api import get_devices

logger = logging.getLogger(__name__)

router = APIRouter(prefix="/admin/api/service-cards", tags=["Admin Service Cards"])


@router.get("")
async def list_service_cards(
    db: AsyncSession = Depends(get_db),
    devices=Depends(get_devices),
    _: dict = Depends(require_admin),
):
    """Список карток + читачі, які зараз на зв'язку.

    Читачі тут потрібні, щоб було видно, до кого зміна вже доїхала: на
    офлайновій платі далі діє її попередня копія списку.
    """
    cards = await service_card_manager.list_all(db)
    readers = [
        {"id": dev.id, "online": bool(dev.is_online)}
        for dev in sorted(devices.get_all_devices().values(), key=lambda d: d.id)
    ]
    return {"status": "ok", "cards": cards, "readers": readers}


@router.post("", status_code=status.HTTP_201_CREATED)
async def add_service_card(
    payload: dict = Body(...),
    db: AsyncSession = Depends(get_db),
    devices=Depends(get_devices),
    current_user: dict = Depends(require_admin),
):
    rfid = str(payload.get("rfid") or "")
    label = str(payload.get("label") or "")
    try:
        card = await service_card_manager.add_card(
            db, rfid, label, created_by_id=current_user.get("id")
        )
    except ValueError as blad:
        raise HTTPException(status.HTTP_422_UNPROCESSABLE_ENTITY, str(blad))

    await service_card_manager.push_to_all(db, devices)
    return {"status": "ok", "card": card.to_dict()}


@router.patch("/{card_id}")
async def update_service_card(
    card_id: int,
    payload: dict = Body(...),
    db: AsyncSession = Depends(get_db),
    devices=Depends(get_devices),
    _: dict = Depends(require_admin),
):
    label = payload.get("label")
    is_active = payload.get("is_active")
    card = await service_card_manager.update_card(
        db,
        card_id,
        label=None if label is None else str(label),
        is_active=None if is_active is None else bool(is_active),
    )
    if not card:
        raise HTTPException(status.HTTP_404_NOT_FOUND, "karta nie znaleziona")

    await service_card_manager.push_to_all(db, devices)
    return {"status": "ok", "card": card.to_dict()}


@router.delete("/{card_id}")
async def delete_service_card(
    card_id: int,
    db: AsyncSession = Depends(get_db),
    devices=Depends(get_devices),
    _: dict = Depends(require_admin),
):
    if not await service_card_manager.delete_card(db, card_id):
        raise HTTPException(status.HTTP_404_NOT_FOUND, "karta nie znaleziona")

    await service_card_manager.push_to_all(db, devices)
    return {"status": "ok"}
