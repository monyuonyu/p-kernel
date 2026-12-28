#!/bin/bash
# tests/host/run_organ_unit.sh — [organ-unit]: arch/common/organ.c against packets that do not fit, come
# twice, out of order, from another node or for another generation (organ_rx_test.c, ASan and UBSan).
# Then organ.c is broken in ten places, one at a time, and each break must turn its own item red.
# Output: the items, "[organ-unit] <break> red: <item>", then "[organ-unit] every build as expected: ALL PASS"
# (exit 0) or RED (exit 1). ~20 s.
set -u
export UBSAN_OPTIONS=halt_on_error=1
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/arch/common/llm"
build() {   # <organ.c> <out>
    # shellcheck disable=SC2086
    "${CC:-gcc}" -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment \
        -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC "-DORGAN_C=\"$1\"" -o "$2" "$R/tests/host/organ_rx_test.c"
}
red=0
build "$R/arch/common/organ.c" "$W/plain" && timeout 60 "$W/plain" || { echo "[organ-unit] plain RED"; red=1; }

python3 - "$R/arch/common/organ.c" "$W" <<'P' || exit 1
import sys
src = open(sys.argv[1], encoding="utf-8").read()
B = {   # name: (what is cut, what stands there instead, the item that must turn red)
    "part-bound": ("p->part >= p->parts || ", "", "the back takes no part that does not fit"),
    "length": (" ||\n        len != ORG_HEAD + org_part_n(p->part) * 4) return;", ") return;", "the back takes no part that does not fit"),
    "model-sum": ("p->sum != org_sum || ", "", "the back takes no part that does not fit"),
    "node-number": ("            (UW)pk_node_ip_like((pk_node_t)(p->node - 1), (unsigned int)net_my_ip) != ip) return;", "            0) return;",
                    "a node number that is not the sender's is refused"),
    "overwrite": ("    if (bx->full) return 0;\n", "", "nothing is written over a state not read yet"),
    "no-repeat": ("if (next > 0 && from == ip && g == gen && pos == (UW)(next - 1)) {", "if (0) {", "the last token again: the same answer, computed once"),
    "stale-parts": ("        org_in.have = 0;                            /* one part of a repeat is not the whole */\n", "", "one part of a repeat: no answer yet"),
    "gap": ("} else if (from != ip || g != gen || pos != (UW)next) {", "} else if (0) {", "a gap or another generation's token: no answer"),
    "two-fronts": ("if (next > 0 && from != ip && org_now() - seen < ORG_IDLE_MS) { org_busy = 0; continue; }", "", "a second front waits while the first one talks"),
    "any-answer": ("org_back.ip != ip || org_back.gen != p->gen || org_back.pos != p->pos", "0",
                   "an answer nobody asked for, from another node, or for another token: refused"),
}
with open(sys.argv[2] + "/list", "w") as f:
    for n, (a, b, item) in B.items():
        if src.count(a) != 1:
            sys.exit("[organ-unit] break %s: its place in organ.c is found %d times" % (n, src.count(a)))
        open("%s/%s.c" % (sys.argv[2], n), "w", encoding="utf-8").write(src.replace(a, b))
        f.write("%s\t%s\n" % (n, item))
P
one() {     # <break>
    build "$W/$1.c" "$W/$1" > "$W/$1.txt" 2>&1 && timeout 60 "$W/$1" >> "$W/$1.txt" 2>&1
    echo "rc=$?" >> "$W/$1.txt"
}
while IFS=$'\t' read -r n _; do
    one "$n" &
    [ "$(jobs -rp | wc -l)" -ge 3 ] && wait -n
done < "$W/list"
wait
while IFS=$'\t' read -r n item; do
    # red = the item says FAIL, or ASan stops the test (then the later items did not run)
    if grep -qF "[organ-unit] FAIL $item" "$W/$n.txt" || grep -q "ERROR: AddressSanitizer\|runtime error" "$W/$n.txt"; then
        echo "[organ-unit] $n red: $item"
    else echo "[organ-unit] $n is NOT red: $item"; tail -5 "$W/$n.txt"; red=1; fi
done < "$W/list"
[ "$red" = 0 ] && echo "[organ-unit] every build as expected: ALL PASS" || echo "[organ-unit] RED"
exit "$red"
