#!/usr/bin/env python3
# kloader_boot.py <boot/x86 dir> <PKNL.BIN> <workdir> <port> — see run_kloader_boot.sh
import os, socket, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from x86vm import VM, fat32

boot, image, work, port = sys.argv[1:5]
disk = os.path.join(work, "disk.img")
fat32(disk, {"PKNL.BIN": open(image, "rb").read()})
drive = ["-drive", "file=%s,format=raw,if=ide,index=0" % disk]
bad = 0

def result(name, ok, vm):
    global bad
    bad += not ok
    print("[kloader-boot] %s %s" % ("PASS" if ok else "FAIL", name)); sys.stdout.flush()
    if not ok:
        print("\n".join("    | " + l for l in vm.out.replace("\r", "").split("\n")[-12:]))

# 1. from disk, and again after a reset that keeps the RAM: a KLOAD door the
#    owner opened must be shut again (.bss is not part of PKNL.BIN)
mon = os.path.join(work, "mon")
vm = VM(["-kernel", boot + "/kloader.bin", "-monitor", "unix:%s,server,nowait" % mon] + drive)
try:
    result("boots PKNL.BIN from disk", vm.wait("p-kernel>", 60) > 0, vm)
    result("the kernel gets the memory map", "Memory map available" in vm.out, vm)
    vm.cmd("kload open", "p-kernel>", 10)
    n = len(vm.out)
    s = socket.socket(socket.AF_UNIX); s.connect(mon); s.sendall(b"system_reset\n"); time.sleep(0.5)
    ok = vm.wait("p-kernel>", 60, n) > 0
    out = vm.cmd("kload", "p-kernel>", 10) or ""
    result("the KLOAD door is shut after a warm reset", ok and "receiver closed" in out, vm)
finally:
    vm.close()

# 2. a node without a disk gets the kernel of its neighbour over the network
nic = lambda mac, s: ["-netdev", "socket,id=n0," + s, "-device", "rtl8139,netdev=n0,mac=52:54:00:00:00:0%d" % mac]
a = VM(["-kernel", boot + "/bootloader.bin"] + nic(1, "listen=127.0.0.1:" + port))
b = None
try:
    a.wait("BEACON listener ready", 60); time.sleep(1)
    a.cmd("kload autopush on", "p-kernel>", 10)
    b = VM(["-kernel", boot + "/kloader.bin"] + nic(2, "connect=127.0.0.1:" + port))
    result("netboot: pushed, received whole and booted", b.wait("p-kernel>", 150) > 0, b)
finally:
    a.close()
    if b: b.close()
print("[kloader-boot] " + ("FAILED" if bad else "all green"))
sys.exit(1 if bad else 0)
