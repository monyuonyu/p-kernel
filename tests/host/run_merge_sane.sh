#!/bin/bash
# tests/host/run_merge_sane.sh — #62-4: a model holding NaN, an infinity or an
# extreme value (|w| > GL_WEIGHT_ABS_MAX = 1e6) must not poison the merge.
# Three places merge weights: gl_merge and gl_merge_w (gossip_learn.c) and the
# Path W fold mw_fold_region (r3_incontext.c, which sums its sources itself).
#
# Expectations fixed before the code ran (one hosted node, no mesh):
#   [gl-sane] s0 w0  three sane models -> the pre-#62 arithmetic, bit for bit
#   [gl-sane] s1-s3  one model with NaN / inf / 1e30 -> left out whole, the
#                    result is the mean of the other two (bits), all finite
#   [gl-sane] s4     exactly +-1e6 is still sane
#   [gl-sane] s5     every model broken -> out untouched, 0 kept
#   [gl-sane] w1-w3  weighted: model NaN / weight NaN / weight < 0 -> left out
#   [mw-sane] m0     the fold's sum == gl_merge over the same three sources
#   [mw-sane] m1 m2  a broken peer / a broken self is left out
#   [mw-sane] m3     both peers broken -> no fold
# Falsifier "nc": -DGL_SANE_OFF (the check always says sane = the old merge)
# must turn s1 s2 s3 s5 w1 w2 w3 m1 m2 m3 red and keep s0 s4 w0 m0 green.
# Output: the [gl-sane]/[mw-sane] lines, then "[merge-sane] ALL PASS" (exit 0)
# or "[merge-sane] RED" (1). With "nc": "[merge-sane] NC RED as expected" (0).
# Rebuilds boot/linux* with EXTRA_CFLAGS and cleans it afterwards.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
MODE="${1:-plain}"
CF=""
[ "$MODE" = nc ] && CF="-DGL_SANE_OFF"
WORK="$(mktemp -d /tmp/msane.XXXXXX)"
trap 'make -C "$BOOT" clean >/dev/null 2>&1; rm -rf "$WORK"' EXIT
make -C "$BOOT" clean >/dev/null 2>&1
make -C "$BOOT" EXTRA_CFLAGS="$CF" > "$WORK/build.log" 2>&1 \
    || { echo "[merge-sane] build FAIL"; tail -20 "$WORK/build.log"; exit 1; }
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_RELAY_KEY
export PKERNEL_PFS_DIR="$WORK/pfs"
mkdir -p "$PKERNEL_PFS_DIR"
( cd "$BOOT" && timeout 120 sh -c "printf 'dtr gossip sane\nmind foldsane\nexit\n' | ./p-kernel" ) \
    > "$WORK/run.log" 2>&1
grep -aE '^\[(gl|mw)-sane\]' "$WORK/run.log" | tr -d '\r'

GL_ALL="s0-clean-same-bits s1-nan-left-out s2-inf-left-out s3-1e30-left-out s4-bound-is-sane s5-all-broken-untouched w0-clean-same-bits w1-model-nan-left-out w2-weight-nan-left-out w3-weight-negative-left-out"
MW_ALL="m0-clean-equals-gl_merge m1-peer-nan-left-out m2-self-nan-left-out m3-broken-peers-no-fold"
GREEN_NC="s0-clean-same-bits s4-bound-is-sane w0-clean-same-bits m0-clean-equals-gl_merge"
reds=""; greens=""; missing=""
for c in $GL_ALL $MW_ALL; do
    case " $GL_ALL " in *" $c "*) tag=gl-sane ;; *) tag=mw-sane ;; esac
    if grep -aqF "[$tag] $c PASS" "$WORK/run.log"; then greens="$greens $c"
    elif grep -aqF "[$tag] $c FAIL" "$WORK/run.log"; then reds="$reds $c"
    else missing="$missing $c"; fi
done
if [ -n "$missing" ]; then
    echo "[merge-sane] missing (verb absent or crashed):$missing"
    tail -5 "$WORK/run.log"
    echo "[merge-sane] RED"; exit 1
fi
if [ "$MODE" = nc ]; then
    want_red=""
    for c in $GL_ALL $MW_ALL; do
        case " $GREEN_NC " in *" $c "*) ;; *) want_red="$want_red $c" ;; esac
    done
    ok=1
    for c in $want_red; do case " $reds " in *" $c "*) ;; *) ok=0; echo "[merge-sane] nc: $c stayed green" ;; esac; done
    for c in $GREEN_NC; do case " $greens " in *" $c "*) ;; *) ok=0; echo "[merge-sane] nc: $c went red" ;; esac; done
    if [ "$ok" = 1 ]; then echo "[merge-sane] NC RED as expected:$reds"; exit 0; fi
    echo "[merge-sane] NC did not go red as expected"; exit 1
fi
if [ -z "$reds" ]; then echo "[merge-sane] ALL PASS"; exit 0; fi
echo "[merge-sane] RED:$reds"; exit 1
