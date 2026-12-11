"""Конфігурація додатку"""
import os
from pathlib import Path
from dotenv import load_dotenv
from fastapi.templating import Jinja2Templates

load_dotenv()

# Шляхи
BASE_DIR = Path(__file__).resolve().parent
APP_DIR = BASE_DIR / "app"

STATIC_DIR = APP_DIR / "static"

# Директорія для зберігання бінарників прошивок (OTA).
# Файли лежать на диску, у БД — лише метадані (шлях, версія, sha256).
# На власному сервері з постійним диском це ефективніше за bytea в БД.
FIRMWARE_DIR = BASE_DIR / "firmware_store"
FIRMWARE_DIR.mkdir(parents=True, exist_ok=True)

TEMPLATES_DIR = BASE_DIR / "app" / "templates"
templates = Jinja2Templates(directory=TEMPLATES_DIR)

# Nazwa instancji na pasku u góry każdej strony. Pusta (produkcja) = paska nie
# ma w ogóle. Kopia testowa wygląda dokładnie tak samo jak produkcja i ma te
# same loginy, więc bez tego nie da się na pierwszy rzut oka poznać, gdzie się
# jest — a wpisy robione "na próbę" trafiałyby do prawdziwej bazy.
INSTANCE_LABEL = (os.getenv("INSTANCE_LABEL") or "").strip()
templates.env.globals["instance_label"] = INSTANCE_LABEL

# Налаштування логування
LOG_CONFIG = {
    "level": "INFO",
    "format": "%(asctime)s - %(name)s - %(levelname)s - %(message)s"
}

# ===== СИСТЕМА КОНФІГУРАЦІЇ =====
# Ці значення є дефолтними. Актуальні значення завжди беруться з БД (таблиця system_config)
# якщо в БД немає значення - використовується дефолт

# Таймаути (вплив на UI)
# Як довго токен залишається валідним. 720 хвилин = 12 годин — ціла зміна:
# менеджера з екрана виганяє не термін токена, а простій на зчитувачі
# (manager_idle_logout_minutes), тож коротший термін тільки б рвав роботу.
ACCESS_TOKEN_EXPIRE_MINUTES = 720
DEVICE_TIMEOUT_MINUTES = 5  # як довго пристрій вважається онлайн без оновлень
REGISTRATION_TIMEOUT_SECONDS = 7  # таймаут реєстрації пристрою
DEVICE_CLEANUP_INTERVAL_SECONDS = 300  # як часто перевіряти офлайн пристрої (5 хвилин)
AUTH_CLEANUP_INTERVAL_SECONDS = 3600  # як часто очищувати застарілі сесії (1 година)

# Скільки годин діє картка гостя, позичена штатному працівникові (він забув
# свою вдома). Позика на одну зміну — звідси 12, а не термін картки гостя.
BORROWED_CARD_DURATION_HOURS = 12

# Довгі таймаути (вплив на UI - email оповіщення)
DEVICE_NOT_RETURNED_HOURS = 12  # скільки годин перед оповіщенням про не повернення

# Настройки реєстрації
ALLOW_REGISTRATION_WITHOUT_LOGIN = False  # дозволити реєстрацію користувачів без входу в систему
