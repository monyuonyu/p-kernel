#!/bin/bash
# tests/host/run_ws_utf8.sh - what the baby says reaches the page as valid UTF-8 and
# loses no whole character (ws_strn/gx_utf8_len of galaxy.c, cut out as they are, with
# ASan+UBSan, against Python's strict UTF-8; ws_utf8_check.py, from audit-307).
#   plain    U1 PASS
#   nc-raw   GX_NC_RAW_UTF8, the bytes go out as they are: U1 FAIL
#   nc-no3   a 3-byte character (all of kana and kanji) counts as broken: U1 FAIL
#            (the browser test stayed green on this one)
# Output: "[ws-utf8] <arm> U1 PASS|FAIL ...", then ALL PASS or RED. ~20 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
W="$(mktemp -d /tmp/wsutf8.XXXXXX)"
trap 'rm -rf "$W"' EXIT
mkdir "$W/plain" "$W/nc-raw" "$W/nc-no3"
G="$ROOT/arch/common/galaxy.c"
A='(c & 0xF0) == 0xE0 ? 3'
[ "$(grep -cF "$A" "$G")" = 1 ] || { echo "[ws-utf8] RED (the anchor of nc-no3 is not there once)"; exit 1; }
sed 's/(c & 0xF0) == 0xE0 ? 3/(c \& 0xF0) == 0xE0 ? 0/' "$G" > "$W/no3.c"
python3 "$HERE/ws_utf8_check.py" "$G" "$W/plain" > "$W/plain.out" 2>&1 &
python3 "$HERE/ws_utf8_check.py" "$G" "$W/nc-raw" -DGX_NC_RAW_UTF8 > "$W/nc-raw.out" 2>&1 &
python3 "$HERE/ws_utf8_check.py" "$W/no3.c" "$W/nc-no3" > "$W/nc-no3.out" 2>&1 &
wait
bad=""
for a in plain nc-raw nc-no3; do
    sed "s/^\[ws-utf8\] /[ws-utf8] $a /" "$W/$a.out"
    case $a in plain) v=PASS ;; *) v=FAIL ;; esac
    grep -q "^\[ws-utf8\] U1 $v (225312 cases" "$W/$a.out" || bad="$bad $a"
done
if [ -z "$bad" ]; then echo "[ws-utf8] ALL PASS"; exit 0; fi
echo "[ws-utf8] RED:$bad"; exit 1
