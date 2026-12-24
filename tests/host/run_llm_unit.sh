#!/bin/bash
# [gguf-hostile], [frontier-mouth], [frontier-cert], [mouthd] and [mend-*]: the LLM
# tier's edges as host tests (gguf_hostile_test.c, frontier_mouth_test.c with the
# real tools/mouthd and a fake curl, student_mend_test.c). Localhost only, no API.
# LLM_UNIT_PORT = the UDP port (default 30100, and +1). exit 0 = all PASS.
set -u
export UBSAN_OPTIONS=halt_on_error=1      # else a report leaves the exit status 0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; MP=""
trap '[ -n "$MP" ] && kill -9 "$MP" 2>/dev/null; rm -rf "$W"' EXIT
PORT="${LLM_UNIT_PORT:-30100}"
L="$R/arch/common/llm"; H="$R/tests/host"
CF="-std=gnu11 -g -O1 -Wall -Wextra -ffp-contract=off -I$L"
rc=0
say() { if [ "$1" = 0 ]; then echo "  PASS  $2"; else echo "  FAIL  $2"; rc=1; fi; }

# --- a GGUF from outside (ASan: a read or write past a buffer is red) ---
# shellcheck disable=SC2086
if gcc $CF -fsanitize=address,undefined -fno-sanitize=alignment -o "$W/gguf" "$H/gguf_hostile_test.c" \
       "$L/forward.c" "$L/gguf.c" "$L/quant.c" "$L/pk_parallel.c" -lpthread -lm; then
    timeout 60 "$W/gguf" "$W/h.gguf" 2> "$W/gguf.err" || { rc=1; grep -m5 "ERROR\|SUMMARY" "$W/gguf.err"; }
else echo "gguf_hostile_test: build FAIL"; rc=1; fi

# --- the baby (each case is its own process, side by side) ---
cat > "$W/stub.c" <<'C'
unsigned short drpc_my_node = 0;
unsigned int region_contains(unsigned short n) { return n < 4; }
int my_fetch(unsigned short, void *, unsigned);
int gl_student_fetch(unsigned short n, void *o, unsigned c) { return my_fetch(n, o, c); }
int conscience_check(unsigned char s, const void *q) { (void)s; (void)q; return 0; }
const char *conscience_on_refuse(unsigned char s, int v) { (void)s; (void)v; return ""; }
void frontier_self_test(void (*emit)(const char *)) { (void)emit; }
C
# shellcheck disable=SC2086
if gcc $CF -DPK_NOSW_HOSTED -o "$W/mend" "$H/student_mend_test.c" "$W/stub.c" "$L/student.c" "$L/dev_capacity.c" \
       "$L/cradle.c" "$L/held_indep.c" -lm; then
    for c in corpus tier writer region forward dlb; do ( timeout 100 "$W/mend" $c > "$W/m.$c" 2>&1; echo $? > "$W/r.$c" ) & done
    wait
    for c in corpus tier writer region forward dlb; do
        grep -a "PASS\|FAIL\|\[mend\]" "$W/m.$c"
        [ "$(cat "$W/r.$c")" = 0 ] || { rc=1; echo "  FAIL  student_mend_test $c (exit $(cat "$W/r.$c"))"; }
    done
else echo "student_mend_test: build FAIL"; rc=1; fi

# --- the frontier mouth: kernel side + mouthd + a curl that takes 3 s ---
mkdir -p "$W/bin" "$W/log"
cat > "$W/bin/curl" <<C
#!/bin/bash
echo call >> "$W/log/calls"
for a in "\$@"; do case "\$a" in @*) stat -c '%a' "\${a#@}" >> "$W/log/modes"; cat "\${a#@}" >> "$W/log/sent";; esac; done
sleep 3
printf '{"content":[{"type":"text","text":"'
for i in \$(seq 40); do printf '空はなぜ青いのか。\\\\"光\\\\"の散乱\\\\n'; done
printf '"}]}'
C
chmod +x "$W/bin/curl"
# shellcheck disable=SC2086
if gcc $CF -DCRADLE_HAS_CONSCIENCE -o "$W/fm" "$H/frontier_mouth_test.c" "$L/cradle.c" "$L/student.c" "$L/held_indep.c" -lm -lrt \
   && gcc $CF -o "$W/mouthd" "$R/tools/mouthd/mouthd.c"; then
    timeout 60 "$W/fm" dead $((PORT + 1)) || rc=1
    ( umask 022; PATH="$W/bin:$PATH" ANTHROPIC_API_KEY=dummy-key PKERNEL_MOUTHD_PORT="" \
          exec "$W/mouthd" --provider anthropic --port "$PORT" ) 2> "$W/log/mouthd" &
    MP=$!
    sleep 0.5
    timeout 60 "$W/fm" cert "$PORT" || rc=1
    sleep 0.3
    [ ! -s "$W/log/calls" ]; say $? "[frontier-cert] nothing went out to the provider"
    timeout 60 "$W/fm" consult "$PORT" || rc=1
    [ -s "$W/log/calls" ] && grep -q 'x-api-key: dummy-key' "$W/log/sent" && grep -q 'user: ' "$W/log/sent" \
        && ! grep -qv '^600$' "$W/log/modes"
    say $? "[mouthd] only this user can read the key and the prompt files"
    kill -TERM "$MP"
    for _ in $(seq 20); do kill -0 "$MP" 2>/dev/null || break; sleep 0.1; done
    ! kill -0 "$MP" 2>/dev/null; say $? "[mouthd] SIGTERM ends an idle mouthd"
else echo "frontier_mouth_test: build FAIL"; rc=1; fi
[ $rc = 0 ] && echo "[llm-unit] PASS" || echo "[llm-unit] FAIL"
exit $rc
