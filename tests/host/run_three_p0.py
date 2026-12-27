#!/usr/bin/env python3
"""run_three_p0.py — [three-p0]: the rehearsal of P0 (ROADMAP 1-9, docs/three-machines.md) on ONE machine.

Three hosted kernels stand in for the three machines and get the commands of the guide, in its order;
tools/threenode/p0_check.py judges their logs. Two arms at the same time:
  joined  one relay, one key: the judge says ALL PASS
  alone   a relay of its own for each node (they cannot meet): the judge says ALL PASS with --alone,
          and RED when it is asked as if they were joined (the negative)
Node 3 stands for the phone: it never types `nodes` (the app has no shell).
P0_BIN2 is the command of node 2 of the joined arm, e.g. "wine64 pipe_run.exe .../p-kernel.exe" (Windows code, not a
Windows machine; why pipe_run: tests/windows/pipe_run.c).
What it does not show: Wi-Fi, a real Windows, Android. Env: P0_BIN, P0_RELAY, P0_PORT (7821, four ports), P0_ARMS ("joined alone"), P0_KEEP=<dir>.
About a minute and a half."""
import os, re, secrets, shlex, shutil, subprocess, sys, tempfile, threading, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("P0_BIN", ROOT + "/boot/linux_x86_64/p-kernel")
RELAY = os.environ.get("P0_RELAY", ROOT + "/relay/relay")
PORT = int(os.environ.get("P0_PORT", "7821"))
W = os.environ.get("P0_KEEP") or tempfile.mkdtemp(prefix="p0.")
os.makedirs(W, exist_ok=True)
KEY, VAL = "sun", "yellow"
ENV = {k: v for k, v in os.environ.items() if not k.startswith("PKERNEL_")}
procs = []
ARMS = os.environ.get("P0_ARMS", "joined alone").split()


class Node:
    def __init__(s, arm, i, port, key):
        s.i, s.path = i, "%s/%s-%d.log" % (W, arm, i)
        d = "%s/%s-%d.d" % (W, arm, i)
        os.makedirs(d)
        e = dict(ENV, PKERNEL_NODE_ID=str(i), PKERNEL_AUTONET="1", PKERNEL_PFS_DIR=d, PKERNEL_RELAY_HOST="127.0.0.1",
                 PKERNEL_RELAY_PORT=str(port), PKERNEL_RELAY_KEY=key, PKERNEL_RELAY_AUTOFALLBACK="0")
        cmd = shlex.split(os.environ.get("P0_BIN2", "")) if (arm, i) == ("joined", 2) else None
        s.p = subprocess.Popen(cmd or [BIN], stdin=subprocess.PIPE, stdout=open(s.path, "wb"), stderr=subprocess.STDOUT, env=e, cwd=d)
        procs.append(s.p)

    def text(s):
        return open(s.path, "rb").read().decode("utf-8", "replace")

    def do(s, line, want=None, sec=60, n=1):
        """type a line; wait until `want` has come n times more"""
        a = len(re.findall(want, s.text())) if want else 0
        s.p.stdin.write((line + "\n").encode())
        s.p.stdin.flush()
        return s.wait(want, sec, a + n) if want else True

    def wait(s, want, sec, n=1):
        end = time.time() + sec
        while time.time() < end:
            if len(re.findall(want, s.text())) >= n:
                return True
            time.sleep(0.3)
        print("[three-p0] %s: no '%s' in %d s" % (os.path.basename(s.path), want, sec), flush=True)
        return False


def relay(port, key):
    procs.append(subprocess.Popen([RELAY, "-p", str(port)], env=dict(ENV, PKERNEL_RELAY_KEY=key),
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))


def arm(name, ports):
    keys = [secrets.token_hex(32) for _ in ports]
    for p, k in zip(ports, keys):
        relay(p, k)
    time.sleep(1)
    a, b, c = N = [Node(name, i + 1, ports[i % len(ports)], keys[i % len(ports)]) for i in range(3)]
    for n in N:
        n.wait("mind_net_task up", 60)
    if name == "joined":                                    # guide step 4: both computers see two others
        for n in (a, b):
            end = time.time() + 90
            while time.time() < end:
                n.do("nodes", r"\[cluster\]  ID", 10)
                time.sleep(1.5)
                if sum(int(x) <= 50 for x in re.findall(r"ALIVE +\S+ +rtt=(\d+)ms", n.text().split("[cluster]  ID")[-1])) == 2:
                    break
    asked = r'\[mind\] ask "%s"' % KEY
    for n in (b, c):                                        # step 5: ask before the teaching
        n.do("mind ask " + KEY, asked)
    a.do("mind teach %s %s" % (KEY, VAL), r'\[mind\] teach "%s"' % KEY, 90)     # step 6
    if name == "joined":
        for n in (b, c):
            n.wait("remote teach arrived", 90)
    for n in (b, c):                                        # step 7: let them sleep on it, then ask again
        n.do("mind wait 90")
    for n in (b, c):
        n.wait(r"\[mind\] wait: ", 100)
        n.do("mind ask " + KEY, asked)
    for n in (a, b):                                        # step 8
        n.do("nodes", r"\[cluster\]  ID", 10)
    time.sleep(2)


def check(name, *more):
    logs = ["%d=%s/%s-%d.log" % (i, W, name, i) for i in (1, 2, 3)]
    r = subprocess.run([sys.executable, ROOT + "/tools/threenode/p0_check.py", "--key", KEY, "--val", VAL, "--teacher", "1", *more, *logs],
                       capture_output=True, text=True)
    print("--- %s %s (rc %d)\n%s" % (name, " ".join(more), r.returncode, r.stdout + r.stderr), flush=True)
    return r.returncode


t0 = time.time()
try:
    T = [threading.Thread(target=arm, args=x) for x in (("joined", [PORT]), ("alone", [PORT + 1, PORT + 2, PORT + 3])) if x[0] in ARMS]
    [t.start() for t in T]
    [t.join() for t in T]
    dead = [p.args[0] for p in procs if p.poll() is not None]
finally:
    for p in procs:                     # `exit` first: killing wine64 would leave its p-kernel.exe behind
        if p.stdin and p.poll() is None:
            try:
                p.stdin.write(b"exit\n")
                p.stdin.flush()
                p.wait(8)
            except (OSError, subprocess.TimeoutExpired):
                pass
    for p in procs:
        if p.poll() is None:
            p.kill()
        p.wait()
rc = (check("joined") if "joined" in ARMS else 0,) + ((check("alone", "--alone"), check("alone")) if "alone" in ARMS else (0, 1))
ok = rc == (0, 0, 1) and not dead
if dead:
    print("[three-p0] gone before the end: %s" % dead)
print("[three-p0] rehearsal %s (joined %d, alone %d, alone judged as joined %d; %d s)" % ((("ALL PASS" if ok else "RED") + ("" if len(ARMS) == 2 else " (only: %s)" % ARMS[0]),) + rc + (time.time() - t0,)))
if not os.environ.get("P0_KEEP"):
    shutil.rmtree(W, ignore_errors=True)
sys.exit(0 if ok else 1)
