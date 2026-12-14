#!/bin/sh

set -e

echo "Running migrations..."

alembic upgrade head

echo "Starting app..."

# Czytniki odpowiadaja na Ping serwera tylko wtedy, gdy kreci sie webSocket.loop().
# Przy domyslnych 20 s + 20 s plytka zajeta pobieraniem OTA albo zapisem na SD
# dostawala zerwanie dokladnie po 40 s - i tak wygladala co osma sesja w dzienniku.
# Dluzszy timeout daje jej szanse odpowiedziec; sam Ping zostaje, bo bez niego
# martwe gniazda wisialyby w nieskonczonosc, a czytnik swiecilby na zielono.
exec uvicorn app.main:app --host 0.0.0.0 --port 8000 \
  --ws-ping-interval 20 \
  --ws-ping-timeout 60
