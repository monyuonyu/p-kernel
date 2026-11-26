#!/bin/bash
# tests/host/run_mind_snapshot_nc.sh — the four negative controls of ROADMAP 1-5
# (docs/architecture/30-module/research/mind-snapshot.md §3), fixed before any
# implementation. Each NC build must turn ITS check red in run_mind_snapshot.sh:
#   MSNAP_NC_BYNAME   -> s2-code     (slots keyed by ref NAME, the genome shape)
#   MSNAP_NC_NOFACTS  -> s2-teach    (the facts slot left empty)
#   MSNAP_NC_NOLINK   -> s3-lineage  (no self/lin entry for the snapshot)
#   MSNAP_NC_SELFLIN  -> s1-idem     (the lineage slot counts our own entries)
# The plain build must be ALL PASS. Rebuilds boot/<host> in place (make clean
# between builds) and leaves the plain build behind.
# Output: "[mind-snap-nc] <arm> PASS|FAIL", then ALL PASS (exit 0) or RED (exit 1).
# Env: MSNAP_WAIT is passed through; MSNAP_NC_ONLY="NOFACTS NOLINK" runs a subset.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
W="$(mktemp -d /tmp/msnapnc.XXXXXX)"
REDS=""
res() { echo "[mind-snap-nc] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
build() {  # <tag> <cflags>
    make -C "$BOOT" clean >/dev/null 2>&1
    make -C "$BOOT" EXTRA_CFLAGS="$2" >"$W/build-$1.log" 2>&1 || return 1
    cp "$BOOT/p-kernel" "$W/pk-$1"
}
run() {  # <tag> -> output in $W/out-<tag>.txt
    MSNAP_KERNEL="$W/pk-$1" MSNAP_LOGDIR="$W/logs-$1" bash "$HERE/run_mind_snapshot.sh" >"$W/out-$1.txt" 2>&1
}

if build plain ""; then
    run plain
    if grep -aqF '[mind-snap] ALL PASS' "$W/out-plain.txt"; then res plain PASS
    else res plain FAIL "$(grep -a '^\[mind-snap\] RED' "$W/out-plain.txt")"; fi
else res plain FAIL "build"; fi

ARMS="${MSNAP_NC_ONLY:-BYNAME NOFACTS NOLINK SELFLIN}"
for nc in $ARMS; do
    case "$nc" in
        BYNAME)  want=s2-code ;;
        NOFACTS) want=s2-teach ;;
        NOLINK)  want=s3-lineage ;;
        SELFLIN) want=s1-idem ;;
        *) res "nc-$nc" FAIL "unknown arm"; continue ;;
    esac
    if ! build "$nc" "-DMSNAP_NC_$nc"; then res "nc-$nc" FAIL "build"; continue; fi
    run "$nc"
    if grep -aqE "^\[mind-snap\] $want FAIL" "$W/out-$nc.txt"; then res "nc-$nc" PASS "$want red"
    else res "nc-$nc" FAIL "$want not red"; fi
    grep -a '^\[mind-snap\] RED' "$W/out-$nc.txt" | sed "s/^/[mind-snap-nc]   $nc: /"
done

make -C "$BOOT" clean >/dev/null 2>&1; make -C "$BOOT" >/dev/null 2>&1
echo "[mind-snap-nc] work: $W"
if [ -z "$REDS" ]; then echo "[mind-snap-nc] ALL PASS"; exit 0; fi
echo "[mind-snap-nc] RED:$REDS"; exit 1
