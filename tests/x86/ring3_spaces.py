#!/usr/bin/env python3
# ring3_spaces.py <kernel> <workdir> <probe.elf> <linux.elf> <infer_d.elf>
# several ring-3 programs at once — see run_ring3_sys.sh
import os, re, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from x86vm import VM, fat32

kernel, work, probe, linux, infer = sys.argv[1:6]
disk = os.path.join(work, "spaces.img")
# spawn passes no arguments: residents A-G are copies with their letter in the
# name, L and M are the Linux-style ELF
files = {"PROBE.ELF": open(probe, "rb").read(), "INFER_D.ELF": open(infer, "rb").read()}
for c in "ABCDEFG": files["RES%s.ELF" % c] = files["PROBE.ELF"]
for c in "LM":      files["RES%s.ELF" % c] = open(linux, "rb").read()
fat32(disk, files)
bad = 0

def result(name, ok, note=""):
    global bad
    bad += not ok
    print("[ring3-spaces] %s %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else "  " + note))
    sys.stdout.flush()

class Node(VM):
    def __init__(self, mem):
        VM.__init__(self, ["-kernel", kernel, "-drive", "file=%s,format=raw,if=ide,index=0" % disk],
                    os.path.join(work, "serial-m%d.log" % mem), mem)
        result("-m %d boots" % mem, self.wait("p-kernel>", 60) > 0)

    def spawn(self, c):             # resident c: True, or what the shell said
        n = len(self.out)
        out = self.cmd("spawn res%s.elf" % c.lower(), "[r3] resident up", 8)
        if out: return True
        out = self.cmd("", "p-kernel>", 5)
        return self.out[n:]

    def kill(self, c):
        self.cmd("kill res%s.elf" % c.lower(), "killed", 10)

    def run(self, mode, name, want="[r3] PASS"):
        """Run the probe in the foreground; it has to say PASS and end."""
        n = len(self.out)
        out = self.cmd("exec probe.elf " + mode, "[proc] exited", 30)
        text = out or self.out[n:]
        ok = bool(out) and want in out and "[r3] FAIL" not in out
        why = re.findall(r"\[r3\] FAIL.*|ring3 fault.*|KERNEL EXCEPTION", text)
        result(name, ok, (why or ["did not end"])[0].strip())
        self.cmd("", "p-kernel>", 5)
        return ok

NO_ROOM = "no free memory slot"

vm = Node(256)
try:
    result("a resident starts", vm.spawn("A") is True)
    vm.run("ask A", "it answers while another program runs")
    vm.run("fill", "a program fills all of its memory")
    vm.run("ask A", "the resident is unharmed")
    vm.run("virgin", "a new program sees nothing of the one before")
    out = vm.cmd("exec probe.elf cfault", "ring3 fault", 20)
    vm.cmd("", "p-kernel>", 5)
    vm.run("ask A", "the resident answers after another one faulted")

    result("a Linux-style program starts beside it", vm.spawn("L") is True)
    vm.run("ask AL", "both answer (TLS of the Linux one included)")
    vm.run("other", "a system call does not reach the Linux program")
    out = vm.cmd("exec probe.elf poke", "ring3 fault", 10)
    result("nor does a native program itself", out is not None)
    vm.cmd("", "p-kernel>", 5)
    said = vm.spawn("M")
    result("a second Linux-style program is refused", said is not True and
           "another Linux ELF is running" in said, str(said)[-200:])
    vm.run("ask AL", "both still answer")

    more = [vm.spawn(c) for c in "BC"]
    result("two more residents", more == [True] * 2)
    vm.run("ask ABCL", "four at once answer")
    vm.kill("B")
    vm.run("ask ACL", "the others answer after one was killed")
    # C ends by itself while a foreground program owns the console
    vm.cmd("exec probe.elf stop C", "type x", 15)
    out = vm.cmd("x", "[proc] exited", 10)
    result("the end of a resident does not take the console from the program",
           bool(out) and "PASS console-stays" in out, str(out)[-150:])
    vm.cmd("", "p-kernel>", 5)
    vm.run("ask AL", "the rest answers")

    # 6 slots: A and L are up, four more fit, the next one is refused
    more = [vm.spawn(c) for c in "DEFG"]
    result("six programs at once", more == [True] * 4, str(more)[-200:])
    n = len(vm.out)
    vm.cmd("exec probe.elf ask A", "p-kernel>", 10)
    time.sleep(1)
    result("a seventh is refused", NO_ROOM in vm.out[n:], vm.out[n:][-200:])
    vm.kill("G")
    vm.run("ask ALDEF", "a freed slot is used again, five others answer")
    for c in "ADEF": vm.kill(c)
    vm.run("ask L", "the Linux one answers alone")
    vm.kill("L")
    result("and can be started again", vm.spawn("L") is True)
    vm.run("ask L", "and answers")
    vm.kill("L")

    ok = 0
    for _ in range(20):
        out = vm.cmd("exec probe.elf leak", "[proc] exited", 20)
        ok += bool(out) and "PASS leak-round" in out
    result("20 more runs", ok == 20, str(ok))
    vm.cmd("", "p-kernel>", 5)
    out = vm.cmd("dproc test", "[dproc-teardown]", 60) or ""
    result("no page table is left over", "baseline pool=0" in out and "dproc-test: PASS" in out,
           "".join(re.findall(r"baseline pool=\d+", out)))
    vm.cmd("", "p-kernel>", 5)
    more = [vm.spawn(c) for c in "ABCDE"]
    vm.run("ask ABCDE", "all slots are there again")
    result("no kernel exception", "KERNEL EXCEPTION" not in vm.out and "POISON" not in vm.out)
finally:
    vm.close()

vm = Node(128)
try:
    more = [vm.spawn(c) for c in "ABCDE"]
    vm.run("ask ABCDE", "-m 128: six programs at once")
    vm.kill("E")
    said = vm.spawn("L")
    result("-m 128: no memory at the Linux address, refused", said is not True and
           "no memory at 0x08000000" in said, str(said)[-200:])
    vm.run("ask ABCD", "-m 128: the others answer")
finally:
    vm.close()

vm = Node(64)
try:
    vm.run("virgin", "-m 64: a program runs")
    result("-m 64: a resident starts", vm.spawn("A") is True)
    n = len(vm.out)
    vm.cmd("exec probe.elf fill", "p-kernel>", 10)
    time.sleep(1)
    result("-m 64: a second one is refused", NO_ROOM in vm.out[n:], vm.out[n:][-200:])
    vm.kill("A")
    vm.run("fill", "-m 64: after the first ended the next runs")
finally:
    vm.close()
print("[ring3-spaces] " + ("FAILED" if bad else "all green"))
sys.exit(1 if bad else 0)
