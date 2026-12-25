#!/bin/bash
# ---------------------------------------------------------------------------
# emulator_smoke.sh — RUNTIME smoke test for the shipped UMP Android APK
#                      (fable5 audit gap G1, ranked highest risk).
#
# WHY: ci.yml's `android-apk-build` job only proves the APK COMPILES + LINKS
# (assembleDebug + "does app-debug.apk exist" — see its own header comment).
# Nothing in CI has ever EXECUTED it. That gap let two runtime-only breakages
# ship with CI green in the same week:
#   4141d325 — PKernelService.onStartCommand silently skipped bootKernelOnce()
#              when the battery/WiFi run-gate was false, even on a genuine
#              user tap (fixed by the EXTRA_USER_EXPLICIT gate-pierce this
#              script deliberately exercises below).
#   90feb043 — the consent/manifesto CSS died (a WebView/HTML-rendering bug;
#              out of scope for this script, which asserts kernel-boot +
#              galaxy-HTTP health, not pixel-level page rendering).
#
# WHAT THIS PROVES (all via the REAL, shipped JNI/Kotlin/native code paths,
# never a mock):
#   1. The debug APK installs on a real emulator.
#   2. With the owner's consent (keep_awake, inbox #64-3; written into the
#      app's prefs here, default off) launching MainActivity with NO extras boots the native T-Kernel thread
#      (pkernel_jni.c nativeBoot -> arch/linux/aarch64/usermain.c) even when
#      the phone reports a low, unplugged battery -- i.e. the
#      EXTRA_USER_EXPLICIT gate-pierce (MainActivity.startKernelWith /
#      PKernelService.onStartCommand) still fires. A CI emulator normally
#      reports a full/AC battery, so runAllowed() alone would be true and a
#      regression in the pierce logic would go UNNOTICED -- this script
#      forces the exact gate condition 4141d325 broke under.
#   3. The in-kernel galaxy HTTP server (arch/common/galaxy.c) answers on its
#      loopback port with the real boot console output AND a structurally
#      valid /galaxy.json.
#
# BOOT MARKER: arch/linux/aarch64/usermain.c:900 prints
#   "T-Kernel is alive inside a Linux process."
# via print() -> sio_send_frame() -> console_ring_note() (arch/linux/aarch64/
# sio.c:89-92), which arch/common/galaxy.c's GET /console.txt route serves
# straight out of that ring (console_ring.c; _TK_HOSTED_LIBC_-gated, and IS
# defined for the Android build -- see CMakeLists.txt:55). This is a BETTER
# signal than `adb logcat`: the kernel's stdout is captured by pkernel_jni.c
# into an in-process pipe for the in-app LogActivity UI (PKernelService.kt's
# appendLog ring) and is NEVER routed through android.util.Log, so it does
# NOT appear in logcat at all. /console.txt is the one channel that carries
# it out over the wire, unmodified, for exactly this kind of remote/CI check.
#
# NODE ID / PORT: the galaxy port is 7800 + (node_id - 1) (galaxy.c:94,1597).
# A real install derives a RANDOM stable node id in [1..63] on first launch
# (MainActivity.ensureNodeId, the N-0 wave), so the exact port is NOT known
# ahead of time on a fresh emulator. This script forwards + polls the whole
# 7800-7862 range rather than assuming node 1 / port 7800.
#
# Usage:
#   ./emulator_smoke.sh [path/to/app-debug.apk]
#   Must run against an already-booted, adb-reachable emulator/device (this
#   is the `script:` body of the reactivecircus/android-emulator-runner step
#   in ci.yml's proposed android-emulator-smoke job). Exits 0 on PASS.
# ---------------------------------------------------------------------------
set -u

APK="${1:-android/app/build/outputs/apk/debug/app-debug.apk}"
PKG="io.pkernel.ump"                    # applicationId (build.gradle.kts)
ACTIVITY="io.pkernel.MainActivity"      # namespace=io.pkernel + MainActivity.kt
PORT_LO=7800
PORT_HI=7862                            # 7800 + (DNODE_MAX-1 max id 63) - 1
BOOT_TIMEOUT_S=60
BOOT_MARKER="T-Kernel is alive inside a Linux process."
SHELL_PROMPT="p-kernel> "

DIAG=0
fail() { echo "  FAIL  $1: $2"; DIAG=1; }
have_python() { command -v python3 >/dev/null 2>&1; }

echo "[emulator-smoke] APK=$APK"
test -f "$APK" || { echo "[emulator-smoke] missing $APK -- build it first (gradlew assembleDebug)"; exit 1; }

adb wait-for-device
echo "[emulator-smoke] installing (adb install -r -g)"
adb install -r -g "$APK" || { echo "[emulator-smoke] adb install FAILED"; exit 1; }

# --- Force the exact gate condition 4141d325 broke under --------------------
# PKernelService.powerAllowed(): battery <= floor (default 30%) AND unplugged
# holds the boot UNLESS the launching intent carries EXTRA_USER_EXPLICIT=true.
# MainActivity's default (no-extras) launch path calls startKernelWith(), which
# always sets that extra -- so a regression that drops (or never sets) the
# pierce would silently strand the kernel exactly as 4141d325 did, and this
# smoke would time out below instead of going unnoticed.
echo "[emulator-smoke] forcing battery LOW+unplugged (exercises the EXTRA_USER_EXPLICIT gate-pierce)"
adb shell dumpsys battery unplug         >/dev/null 2>&1
adb shell dumpsys battery set ac 0       >/dev/null 2>&1
adb shell dumpsys battery set usb 0      >/dev/null 2>&1
adb shell dumpsys battery set wireless 0 >/dev/null 2>&1
adb shell dumpsys battery set status 3   >/dev/null 2>&1   # BATTERY_STATUS_DISCHARGING
adb shell dumpsys battery set level 10   >/dev/null 2>&1   # well under the 30% floor

adb shell wm dismiss-keyguard >/dev/null 2>&1 || true

# Without consent opening the app must not light the star (inbox #64-3).
echo "[emulator-smoke] am start without consent: no service may run"
adb shell am start -W -n "$PKG/$ACTIVITY" || { echo "[emulator-smoke] am start FAILED"; exit 1; }
sleep 5
if adb shell dumpsys activity services "$PKG" 2>/dev/null | grep -q 'ServiceRecord.*PKernelService'; then
    fail "[no-consent]" "opening the app started PKernelService without the owner's consent"
fi
adb shell am force-stop "$PKG" >/dev/null 2>&1

# The consent, as the switch in the settings writes it (the debug APK lets run-as
# write the app's prefs; the app is stopped, so it reads them at its next start).
# node_id etc. of the first start are dropped with it: the next start makes them.
echo "[emulator-smoke] writing the consent (keep_awake=true)"
printf '%s\n' "<?xml version='1.0' encoding='utf-8' standalone='yes' ?>" '<map>' \
    '    <boolean name="keep_awake" value="true" />' '</map>' \
    | adb shell "run-as $PKG sh -c 'mkdir -p shared_prefs && cat > shared_prefs/ump.xml'"
adb shell run-as "$PKG" cat shared_prefs/ump.xml | grep -q 'keep_awake' \
    || { echo "[emulator-smoke] could not write the consent"; exit 1; }

echo "[emulator-smoke] am start -n $PKG/$ACTIVITY (default no-extras path, with consent)"
adb shell am start -W -n "$PKG/$ACTIVITY" || { echo "[emulator-smoke] am start FAILED"; exit 1; }

# forward the whole node-id port range ONCE; harmless no-ops on ports nobody
# ever binds (adb forward only registers the redirect, no connection yet).
for p in $(seq "$PORT_LO" "$PORT_HI"); do
    adb forward "tcp:$p" "tcp:$p" >/dev/null 2>&1
done

echo "[emulator-smoke] polling 127.0.0.1:{$PORT_LO..$PORT_HI}/console.txt for the boot banner (<= ${BOOT_TIMEOUT_S}s)"
FOUND_PORT=""
CONSOLE=""
DEADLINE=$((SECONDS + BOOT_TIMEOUT_S))
while [ "$SECONDS" -lt "$DEADLINE" ]; do
    # ark-entry.md 7.2 6: /console.txt wants this boot's pass, which the app
    # keeps in its private files dir (the debug APK lets run-as read it)
    TK="$(adb exec-out run-as "$PKG" cat files/ark/galaxy.token 2>/dev/null | tr -d '\r\n')"
    for p in $(seq "$PORT_LO" "$PORT_HI"); do
        # -f: a 401 body ("this route wants the pass") is not the console. The kernel can
        # write the pass after TK was read above; the next round reads it again.
        C="$(curl -sf --max-time 1 -H "X-Galaxy-Token: $TK" "http://127.0.0.1:$p/console.txt" 2>/dev/null)"
        if [ -n "$C" ]; then
            FOUND_PORT="$p"; CONSOLE="$CONSOLE$C"
            PORT_LO="$p"; PORT_HI="$p"            # only this port from here on
            break
        fi
    done
    # the node can answer while it still boots: go on until both lines were seen
    case "$CONSOLE" in *"$BOOT_MARKER"*) case "$CONSOLE" in *"$SHELL_PROMPT"*) break ;; esac ;; esac
    sleep 2
done

if [ -z "$FOUND_PORT" ]; then
    fail "[boot-port]" "no node answered GET /console.txt on any port $PORT_LO-$PORT_HI within ${BOOT_TIMEOUT_S}s"
    # 2026-11-20: the tail below was all adbd's port probes; the app's own start
    # (or crash) had scrolled out. The app's lines from the WHOLE log first.
    echo "----- the app's process and services (diagnostics only) -----"
    adb shell pidof io.pkernel.ump 2>/dev/null || echo "(no io.pkernel.ump process)"
    adb shell dumpsys activity services io.pkernel.ump 2>/dev/null | head -40
    # 2026-11-20 (CI 44629065908, API 34): the app died 4 s after start, and
    # the 150 lines were all AppsFilter "interaction ... BLOCKED" lines (they
    # name io.pkernel), so no line said why. The crash buffer first, then the
    # app's lines without AppsFilter.
    echo "----- adb logcat -b crash (diagnostics only) -----"
    adb logcat -d -b crash 2>/dev/null | tail -120
    # 2026-11-20 (CI 44740868265): the app's process was alive, it had no
    # service, the crash buffer was empty, and the 150 lines below were all
    # ActivityManager restarts of gms services 25 s after the start -- the
    # app's own lines had scrolled out. ActivityManager/ActivityTaskManager
    # lines now only when they name the app; then the app's own pids, then
    # the events buffer (am_proc_start/died, am_kill, FGS) for the app.
    echo "----- adb logcat, the app and crash lines from the whole log (diagnostics only) -----"
    adb logcat -d 2>/dev/null | grep -aE 'io\.pkernel|PKernel|pkernel|AndroidRuntime|FATAL|DEBUG +:|libc +:' \
        | grep -av 'adbd *:' | grep -av 'AppsFilter' \
        | grep -avE ' (ActivityManager|ActivityTaskManager): ' | tail -100
    echo "----- ActivityManager / ActivityTaskManager lines that name the app (diagnostics only) -----"
    adb logcat -d 2>/dev/null | grep -aE ' (ActivityManager|ActivityTaskManager): ' \
        | grep -aE 'io\.pkernel|PKernel' | grep -av 'AppsFilter' | tail -60
    for p in $(adb shell pidof io.pkernel.ump 2>/dev/null | tr -d '\r'); do
        echo "----- adb logcat --pid=$p (diagnostics only) -----"
        adb logcat -d --pid="$p" 2>/dev/null | grep -av 'AppsFilter' | tail -80
    done
    echo "----- adb logcat -b events, the app (diagnostics only) -----"
    adb logcat -d -b events 2>/dev/null | grep -aE 'io\.pkernel|pkernel' | tail -60
    echo "----- adb logcat tail (diagnostics only -- kernel stdout is NOT routed here, see header) -----"
    adb logcat -d -t 200 2>/dev/null | tail -200
    exit 1
fi
echo "[emulator-smoke] node answered on port $FOUND_PORT"

echo "$CONSOLE" | grep -qF "$BOOT_MARKER" \
    || fail "[boot-marker]" "console.txt (port $FOUND_PORT) never printed: $BOOT_MARKER"
echo "$CONSOLE" | grep -qF "$SHELL_PROMPT" \
    || fail "[shell-prompt]" "console.txt (port $FOUND_PORT) never reached the shell prompt"

# --- /galaxy.json structural check ------------------------------------------
GJ="$(curl -s --max-time 5 "http://127.0.0.1:$FOUND_PORT/galaxy.json" 2>/dev/null)"
echo "[emulator-smoke] /galaxy.json: $GJ"
if [ -z "$GJ" ]; then
    fail "[galaxy-json]" "no response from /galaxy.json"
elif have_python; then
    echo "$GJ" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert "me" in d and "id" in d["me"]' 2>/dev/null \
        || fail "[galaxy-json]" "/galaxy.json is not valid JSON with a me.id field"
else
    echo "$GJ" | grep -qE '"me":\{"id":[0-9]+' \
        || fail "[galaxy-json]" "/galaxy.json missing the expected me.id shape (no python3 to parse strictly)"
fi

# --- the wake lock (inbox #64-3): none on battery, one while charging ---------
# Printed only, not judged, until one CI run has shown what dumpsys prints here.
awake() { adb shell dumpsys power 2>/dev/null | grep -c 'yurikago:awake'; }
echo "[emulator-smoke] wake lock lines on battery (want 0): $(awake)"
adb shell dumpsys battery set ac 1 >/dev/null 2>&1
adb shell dumpsys battery set status 2 >/dev/null 2>&1
sleep 5
echo "[emulator-smoke] wake lock lines while charging (want 1 or more): $(awake)"

# --- bonus: /ask round-trip (NOT consent-gated, unlike /teach) -------------
# Informational only -- does not gate the job. /teach requires the ark-profile
# consent handshake (POST /profile with a content-id-bound ack); wiring that
# up is future work (it would also guard the 90feb043-class consent/CSS
# regression on the SAME machinery, but from the data side, not pixels). /ask
# is explicitly NOT consent-gated (galaxy.c comment: "the SHELL mouth is NOT
# gated (operator trust)"), so a well-formed JSON reply -- refusal or a real
# answer -- both prove the HTTP -> mind_cmd -> HTTP path is alive end-to-end.
ASK="$(curl -s --max-time 5 -H "X-Galaxy-Token: $TK" --data 'k=sky' "http://127.0.0.1:$FOUND_PORT/ask" 2>/dev/null)"
echo "[emulator-smoke] /ask k=sky (informational, not gated): $ASK"

adb shell dumpsys battery reset >/dev/null 2>&1 || true

if [ "$DIAG" -ne 0 ]; then
    echo ""
    echo "----- console.txt tail (port $FOUND_PORT) -----"
    echo "$CONSOLE" | tail -80
    echo "----- FAIL: one or more runtime assertions failed, see above -----"
    exit 1
fi

echo ""
echo "[emulator-smoke] PASS -- node on port $FOUND_PORT booted the real kernel thread," \
     "printed the T-Kernel banner, reached the shell prompt, and served /galaxy.json."
exit 0
