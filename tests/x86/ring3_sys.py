#!/usr/bin/env python3
# ring3_sys.py <kernel> <workdir> <udp port> <probe.elf> [sample.elf ...] — see run_ring3_sys.sh
import os, re, socket, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from x86vm import VM, fat32

kernel, work, port, elfs = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4:]
files = {"TEN.TXT": b"0123456789"}
for i, e in enumerate(elfs):        # 8.3 names; samples keep a readable list
    files["PROBE.ELF" if i == 0 else "S%d.ELF" % i] = open(e, "rb").read()
    if "infer_d" in e: files["INFER_D.ELF"] = files.pop("S%d.ELF" % i)
    if "hello" in e: files["HELLO.ELF"] = files["S%d.ELF" % i]      # posix2 looks for it
files["LEAK.ELF"] = files["PROBE.ELF"]      # spawn passes no arguments
disk = os.path.join(work, "disk.img")
fat32(disk, files)

bad = 0
def result(name, ok, note=""):
    global bad
    bad += not ok
    print("[ring3-sys] %s %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else "  " + note))
    sys.stdout.flush()

def tail(vm, n=12):
    print("\n".join("    | " + l for l in vm.out.replace("\r", "").split("\n")[-n:]))

vm = VM(["-kernel", kernel, "-drive", "file=%s,format=raw,if=ide,index=0" % disk],
        os.path.join(work, "serial.log"))
try:
    if vm.wait("p-kernel>", 60) < 0:
        tail(vm); result("boot", False); sys.exit(2)

    def ntask():
        return len(re.findall(r"^\s+\d+\s+\d+\s+\S+", vm.cmd("ps", "p-kernel>", 20) or "", re.M))
    before = ntask()

    # programs that leave everything behind come first: the checks after them
    # need the pipes, fds, AI slots and child slots back
    left = [vm.cmd("exec probe.elf leak", "[proc] exited", 20) for _ in range(8)]
    result("8 programs that clean up nothing", all(o and "PASS leak-round" in o for o in left),
           "round %d" % next((i for i, o in enumerate(left) if not o or "PASS leak-round" not in o), 0))
    bad_round = [i for i, o in enumerate(left) if not o or "PASS leak-round-objects" not in o]
    result("their semaphores, flags, mutexes and ports are gone", not bad_round,
           "round %s" % bad_round[:1])
    vm.cmd("", "p-kernel>", 10)
    after = ntask()
    result("their tasks are gone", before == after and before > 0, "%d -> %d" % (before, after))

    out = vm.cmd("exec probe.elf", "[r3] probe: ", 90)
    n = len(re.findall(r"\[r3\] PASS", vm.out if out is None else out))
    fails = re.findall(r"\[r3\] FAIL.*", vm.out if out is None else out)
    for f in fails: print("    " + f.strip())
    result("probe (%d checks)" % n, out is not None and not fails and n >= 40,
           "did not finish" if out is None else "")
    if out is None: tail(vm)

    out = vm.cmd("exec probe.elf cfault", "p-kernel>", 20)
    result("a fault in a child ends the program", bool(out) and "ring3 fault" in out
           and "FAIL" not in out and ntask() == before, "")

    out = vm.cmd("spawn leak.elf", "[proc] exited", 20)
    ran = bool(out) and "[r3] PASS leak-round" in out
    out = vm.cmd("dproc", "p-kernel>", 20) or ""
    result("a spawned program that ended is EXITED",
           ran and "leak.elf" in out and "RUNNING" not in out, out.strip()[-200:])

    # a sample is right when it ends by itself and prints no error
    for i, e in enumerate(elfs[1:], 1):
        if "infer_d" in e: continue
        out = vm.cmd("exec s%d.elf" % i, "[proc] exited (code=0)", 40)
        name = os.path.basename(e)
        errs = re.findall(r".*(?:FAIL|ERROR|failed|error|\bNG\b).*", out or "")
        result("sample " + name, out is not None and not errs,
               "did not end" if out is None else "".join(errs[:1]).strip())
        if out is None: tail(vm); break

    # the inference daemon answers one request once (it used to answer the
    # last one again and again); it prints its count at 1, 33, 65, ...
    vm.cmd("spawn infer_d.elf", "listening on ai/req", 20)
    vm.cmd("topic pub ai/req AREQ00010000", "total=1", 20)
    time.sleep(3)
    result("infer_d answers a request once",
           "  total=1\r" in vm.out and "  total=33" not in vm.out)
    vm.cmd("kill infer_d.elf", "p-kernel>", 20)

    # last, because they damage a kernel that lets them through
    def broken():
        # the KLOAD door (kload_rx_open) is one kernel byte the fill used to hit
        o = vm.cmd("kload", "p-kernel>", 10) or ""
        h = vm.cmd("exec hello.elf", "[proc] exited (code=0)", 20)
        return ("the KLOAD door is open" if "receiver closed" not in o else
                "the kernel does not run programs any more" if not h or ntask() <= 0 else "")
    for mode, name in (("fill", "a program writes to all of its memory, the kernel lives"),
                       ("foreign", "a program cannot touch the kernel's objects")):
        vm.cmd("", "p-kernel>", 10)
        out = vm.cmd("exec probe.elf " + mode, "[proc] exited", 40)
        ok = bool(out) and "[r3] PASS" in out and "[r3] FAIL" not in out
        note = "".join(re.findall(r"\[r3\] FAIL.*", out or "")[:1]).strip() or broken()
        result(name, ok and not note, note)
        if not ok or note: tail(vm)
finally:
    vm.close()

# datagrams that arrive before the program asks for them: 3 sent, 3 read; of 12
# the 8 oldest are kept (a full queue drops the new one); then all is normal
vm = VM(["-kernel", kernel, "-drive", "file=%s,format=raw,if=ide,index=0" % disk, "-netdev",
         "user,id=n0,hostfwd=udp:127.0.0.1:%d-10.0.2.15:7777" % port,
         "-device", "rtl8139,netdev=n0"], os.path.join(work, "serial2.log"))
try:
    vm.wait("p-kernel>", 60); vm.cmd("", "p-kernel>", 10)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    pos, got = len(vm.out), []
    for ch in "exec probe.elf udp\r":
        vm.p.stdin.write(ch.encode()); vm.p.stdin.flush(); time.sleep(0.01)
    for n in (3, 12, 1):
        pos = vm.wait("udp: send now", 20, pos)
        if pos < 0: break
        for k in range(n):
            s.sendto(bytes([97 + k]) * (k + 1), ("127.0.0.1", port)); time.sleep(0.03)
        a = vm.wait("udp: got ", 20, pos)
        pos = vm.wait(".\r", 20, a)
        got.append(vm.out[a:pos - 2])
    result("a UDP socket queues datagrams", got == ["abc", "abcdefgh", "a"], str(got))
finally:
    vm.close()
print("[ring3-sys] " + ("FAILED" if bad else "all green"))
sys.exit(1 if bad else 0)
