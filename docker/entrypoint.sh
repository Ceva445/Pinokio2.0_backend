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
# Za Cloudflare aplikacja i tak dostaje zwykle http, wiec bez tego uznawala,
# ze mowi po http - i kazde przekierowanie (chocby dopisanie ukosnika do
# /admin) wychodzilo jako "location: http://...". Przegladarke ratowal
# Cloudflare, podnoszac ja z powrotem na https, ale WebView w aplikacji
# na telefonie ucinal taki skok jako ERR_CLEARTEXT_NOT_PERMITTED.
#
# Ufamy naglowkom tylko z mostu dockera, bo port slucha juz wylacznie na
# localhost. Gdyby docker przenumerowal siec, wystarczy dopisac
# FORWARDED_ALLOW_IPS do .env - bez przebudowy obrazu.
exec uvicorn app.main:app --host 0.0.0.0 --port 8000 \
  --ws-ping-interval 20 \
  --ws-ping-timeout 60 \
  --forwarded-allow-ips "${FORWARDED_ALLOW_IPS:-172.18.0.1}"
