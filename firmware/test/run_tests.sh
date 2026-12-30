#!/usr/bin/env sh
# Build and run the host-side transit tests with the system C compiler.
# Usage (from firmware/):  sh test/run_tests.sh
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
IDF="${IDF_PATH:-}"
if [ -z "$IDF" ]; then
    for cand in /c/esp/v5.5.2/esp-idf /cygdrive/c/esp/v5.5.2/esp-idf; do
        [ -d "$cand" ] && IDF="$cand" && break
    done
fi
if command -v cygpath >/dev/null 2>&1; then
    IDF="$(cygpath -u "$IDF")"   # C:\... or /c/... -> /cygdrive/c/...
fi
CJSON="$IDF/components/json/cJSON"
SRC="$ROOT/components/transit/src"
OUT="$ROOT/build-host"

mkdir -p "$OUT"
${CC:-gcc} -std=c11 -O1 -g -Wall -Wextra -Werror \
    -I"$ROOT/components/transit/include" -I"$ROOT/components/ambient/include" -I"$ROOT/components/ui" -I"$ROOT/components/ota/include" -I"$ROOT/components/net/include" -I"$ROOT/components/fermax_io/include" -I"$CJSON" \
    -I"$ROOT/components/ha_mqtt/include" "$ROOT/components/ha_mqtt/ha_button.c" \
    "$HERE/test_transit.c" \
    "$SRC/transit_parse.c" "$SRC/board.c" "$SRC/board_config.c" "$SRC/vienna_time.c" \
    "$ROOT/components/ambient/src/ambient_calc.c" "$ROOT/components/ambient/src/ambient_adapt.c" "$ROOT/components/ui/mdi_icons.c" "$ROOT/components/ota/ota_version.c" "$ROOT/components/net/http_date.c" "$ROOT/components/fermax_io/fermax_relay.c" \
    "$ROOT/components/ui/dir_reset.c" \
    "$CJSON/cJSON.c" -lm \
    -o "$OUT/test_transit"

"$OUT/test_transit" "$HERE/fixtures"
