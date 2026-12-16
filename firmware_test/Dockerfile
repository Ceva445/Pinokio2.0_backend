# Образ для нативних тестів прошивки.
#
# Саме debian, а не офіційний gcc: там компілятор зібраний у /usr/local і не має
# 32-бітних бібліотек, тож -m32 падає на етапі лінкування. Тут g++ і multilib
# приходять з одного репозиторію і працюють разом.
#
# 32 біти потрібні для одного конкретного тесту: на ESP32 unsigned long має
# 4 байти, і тільки так відтворюється переповнення millis() через 49 діб.
FROM debian:bookworm-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ g++-multilib libc6-dev-i386 \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
