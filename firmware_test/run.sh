#!/bin/sh
# Збирає харнес і проганяє кожен тест ОКРЕМИМ ПРОЦЕСОМ — так глобальний стан
# прошивки у кожному тесті свіжий, без жодного ручного скидання змінних.
#
#   BITS=32  зібрати 32-бітно (unsigned long = 4 байти, як на ESP32).
#            Потрібен g++-multilib — він є в firmware_test/Dockerfile.
set -e
cd "$(dirname "$0")"

OUT=${OUT:-/tmp/fwtest}
CXX=${CXX:-g++}
BITS=${BITS:-64}
[ "$BITS" = "32" ] && ARCH=-m32 || ARCH=

echo "== збірка (${BITS}-bit) =="
$CXX -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -O0 -g $ARCH \
     -I mocks -I .. \
     harness.cpp tests.cpp -o "$OUT"

echo "== тести =="
passed=0
failed=0
skipped=0
for name in $("$OUT" --list); do
  set +e
  out=$("$OUT" "$name" 2>&1)
  code=$?
  set -e
  case $code in
    0) passed=$((passed + 1)); printf '  ok   %s\n' "$name" ;;
    3) skipped=$((skipped + 1)); printf '  skip %s — %s\n' "$name" "$out" ;;
    *) failed=$((failed + 1))
       printf '  FAIL %s\n' "$name"
       printf '%s\n' "$out" | sed 's/^/         /' ;;
  esac
done

echo "== підсумок: $passed пройшло, $failed впало, $skipped пропущено =="
[ "$failed" -eq 0 ]
