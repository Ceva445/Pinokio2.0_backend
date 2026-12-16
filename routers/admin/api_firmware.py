"""API для керування прошивками ESP32 (тільки для адміністраторів)."""
import logging

from fastapi import APIRouter, Body, Depends, HTTPException, UploadFile, File, Form, status
from sqlalchemy.ext.asyncio import AsyncSession

from db.session import get_db
from app.dependencies.admin import require_admin
from managers.firmware_manager import firmware_manager
from routers.api import get_devices

logger = logging.getLogger(__name__)

router = APIRouter(prefix="/admin/api/firmware", tags=["Admin Firmware"])

MAX_FIRMWARE_SIZE = 4 * 1024 * 1024  # 4 МБ — з запасом на ESP32


@router.get("")
async def list_firmware(
    db: AsyncSession = Depends(get_db),
    devices=Depends(get_devices),
    _: dict = Depends(require_admin),
):
    """Активна прошивка, історія версій і список відомих читачів.

    Читачі потрібні, щоб у формі роздачі можна було тицяти реальні DEVICE_ID, а
    не вписувати їх напамʼять. Живуть вони лише в памʼяті процесу (окремої
    таблиці для зчитувачів немає), тож після рестарту контейнера список
    порожній, доки плати не підключаться знову.
    """
    active = await firmware_manager.get_active_meta(db)
    history = await firmware_manager.list_all(db)
    readers = [
        {"id": dev.id, "online": bool(dev.is_online)}
        for dev in sorted(devices.devices.values(), key=lambda d: d.id)
    ]
    return {"status": "ok", "active": active, "history": history, "readers": readers}


@router.post("", status_code=status.HTTP_201_CREATED)
async def upload_firmware(
    version: str = Form(...),
    file: UploadFile = File(...),
    db: AsyncSession = Depends(get_db),
    current_user: dict = Depends(require_admin),
):
    """
    Залити нову прошивку і зробити її активною.

    Активна — це ще НЕ «роздається». Роздача лишається вимкненою, доки її не
    ввімкнуть окремо: інакше кожна заливка одразу йде на всі читачі, а саме це
    16.12 зранку зірвало зміну.
    """
    version = (version or "").strip()
    if not version:
        raise HTTPException(status.HTTP_422_UNPROCESSABLE_ENTITY, "version is required")

    filename = file.filename or "firmware.bin"
    if not filename.lower().endswith(".bin"):
        raise HTTPException(status.HTTP_422_UNPROCESSABLE_ENTITY, "Oczekiwany plik .bin")

    content = await file.read()
    if not content:
        raise HTTPException(status.HTTP_422_UNPROCESSABLE_ENTITY, "Pusty plik")
    if len(content) > MAX_FIRMWARE_SIZE:
        raise HTTPException(
            status.HTTP_413_REQUEST_ENTITY_TOO_LARGE,
            f"Plik za duży (max {MAX_FIRMWARE_SIZE // (1024 * 1024)} MB)",
        )

    meta = await firmware_manager.save_new(
        db,
        version=version,
        filename=filename,
        content=content,
        content_type=file.content_type or "application/octet-stream",
        uploaded_by=current_user.get("username"),
    )
    return {"status": "ok", "message": "Firmware uploaded", "active": meta}


@router.put("/{firmware_id}/rollout")
async def set_rollout(
    firmware_id: int,
    enabled: bool = Body(..., embed=True),
    devices: str = Body("", embed=True),
    db: AsyncSession = Depends(get_db),
    _: dict = Depends(require_admin),
):
    """Увімкнути/вимкнути роздачу версії та вказати, яким читачам її віддавати.

    `devices`: порожньо — нікому; `*` — усім (зокрема платам, які ще не вміють
    називати себе); інакше перелік DEVICE_ID через кому, напр. `E-1,E-2`.
    """
    meta = await firmware_manager.set_rollout(
        db, firmware_id, enabled=enabled, devices=devices
    )
    if not meta:
        raise HTTPException(status.HTTP_404_NOT_FOUND, "Firmware not found")
    return {"status": "ok", "message": "Rollout updated", "firmware": meta}


@router.post("/{firmware_id}/activate")
async def activate_firmware(
    firmware_id: int,
    db: AsyncSession = Depends(get_db),
    _: dict = Depends(require_admin),
):
    """Активувати вже залиту прошивку (rollback на попередню версію)."""
    meta = await firmware_manager.set_active(db, firmware_id)
    if not meta:
        raise HTTPException(status.HTTP_404_NOT_FOUND, "Firmware not found")
    return {"status": "ok", "message": "Firmware activated", "active": meta}


@router.delete("/{firmware_id}")
async def delete_firmware(
    firmware_id: int,
    db: AsyncSession = Depends(get_db),
    _: dict = Depends(require_admin),
):
    ok = await firmware_manager.delete(db, firmware_id)
    if not ok:
        raise HTTPException(status.HTTP_404_NOT_FOUND, "Firmware not found")
    return {"status": "ok", "message": "Firmware deleted"}
