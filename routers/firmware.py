"""Публічні ендпоінти прошивки для ESP32 (OTA)."""
import logging

from fastapi import APIRouter, Depends, Request, Response, status
from fastapi.responses import FileResponse
from sqlalchemy.ext.asyncio import AsyncSession

from db.session import get_db
from managers.firmware_manager import firmware_manager

logger = logging.getLogger(__name__)

router = APIRouter(prefix="/api/firmware", tags=["Firmware (ESP32)"])

# Заголовок, яким плата називає себе. Прошивка шле його і при запиті версії, і
# при завантаженні образу. До 1.0.10 його не було взагалі, тому в журналі
# лишався тільки docker-шлюз 172.18.0.1 — однаковий для всіх читачів, і на
# питання «хто саме оновився» відповісти було нічим.
DEVICE_HEADER = "x-device-id"


def _device_id(request: Request) -> str:
    return (request.headers.get(DEVICE_HEADER) or "").strip()


@router.get("/version")
async def firmware_version(request: Request, db: AsyncSession = Depends(get_db)):
    """Версія, яку цей конкретний читач має поставити.

    Навмисно не «активна версія взагалі»: якщо роздачу вимкнено або плати немає
    в переліку отримувачів, вертаємо null. Тоді прошивка просто нічого не
    робить — і не лізе щопівгодини по мегабайтний образ, щоб дістати 304.
    """
    device_id = _device_id(request)
    meta, reason = await firmware_manager.resolve_target(db, device_id)

    if not meta:
        logger.info(
            "OTA version: %s -> nic (%s)", device_id or "urzadzenie bez ID", reason
        )
        return {"version": None}

    return {"version": meta["version"]}


@router.get("/download")
async def firmware_download(
    request: Request,
    db: AsyncSession = Depends(get_db),
):
    """
    Віддає прошивку для OTA — але тільки тому, кому вона призначена.

    ESP (HTTPUpdate) шле свою поточну версію в хедері `x-ESP32-version`, а
    прошивка додає ще й `X-Device-Id`.
    - роздача вимкнена або пристрій не в переліку → 304 Not Modified;
    - версія збігається з активною → 304 Not Modified;
    - інакше → 200 з тілом .bin.

    Скрізь 304, а не 403/404: HTTPUpdate трактує його як «оновлень немає» і не
    пише OTA FAILED у лог плати при кожній перевірці.
    """
    current = request.headers.get("x-ESP32-version", "")
    device_id = _device_id(request)

    meta, reason = await firmware_manager.resolve_target(db, device_id)
    if not meta:
        logger.info(
            "OTA download: %s (ma v%s) -> odmowa (%s)",
            device_id or "urzadzenie bez ID",
            current or "?",
            reason,
        )
        return Response(status_code=status.HTTP_304_NOT_MODIFIED)

    # Порівняння версії — по кешу, без диску/БД
    if current and current == meta["version"]:
        logger.info(
            "OTA download: %s juz ma v%s -> 304",
            device_id or "urzadzenie bez ID",
            current,
        )
        return Response(status_code=status.HTTP_304_NOT_MODIFIED)

    fw = await firmware_manager.get_active_file(db)
    if not fw:
        # Кеш казав що є, але файлу вже нема — рідкісний гонковий випадок
        firmware_manager.invalidate_cache()
        return Response(status_code=status.HTTP_404_NOT_FOUND)

    logger.info(
        "OTA download: %s v%s -> v%s (%d B, %s)",
        device_id or "urzadzenie bez ID",
        current or "?",
        fw["version"],
        fw["size"],
        reason,
    )

    # FileResponse стрімить файл з диска (sendfile), не тягне в пам'ять
    return FileResponse(
        path=fw["path"],
        media_type="application/octet-stream",
        filename=fw["filename"],
        headers={
            "X-Firmware-Version": fw["version"],
            "X-Firmware-SHA256": fw["sha256"],
        },
    )
