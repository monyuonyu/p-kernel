#!/usr/bin/env python3
"""tests/llm/organ_live.py - a public model as an organ over three p-kernel
nodes: the live run behind the gates G0..G3 of organ_check.py
(docs/architecture/30-module/research/organ-petals.md §3, §4).

  organ_live.py --kernel K --relay R --gguf M --fwd F --out REC
                [--port 7871] [--reps 20] [--reps0 3] [--logdir D]

Written before the kernel had an `organ` command (2026-12-22; a kernel without
it gives start=0 and every gate red). What it asks of the kernel (the shell
and the log lines this file reads; the frames between nodes are free):

  node 1 the front: embedding, head, the front layers, and the hidden states it
  sent; nodes 2, 3 the backs: the same back layers each. PKERNEL_LLM_GGUF names
  the model (sha256 pinned in run_organ.sh). Nothing starts by itself.
    organ serve A B      -> "[organ] serving A..B"   (once it can answer)
    organ gen N id,id,.. -> "[organ] gen start"
                            "[organ] tok I ID via=W" (I from 0; W = the
                             PKERNEL_NODE_ID of the node that ran the back
                             layers of the step that chose ID)
                            "[organ] gen done N"  or  "[organ] gen fail WHY"
  Falsifiers: -DORGAN_NC_NO_REPLAY (after a switch only the new token is sent:
  G2 red, a wrong token), -DORGAN_NC_NO_REROUTE (no switch: G2 red, no finish).

Arms: g1 no fault; g2 kill -9 of the node that served the last token once 64
tokens are out, a new one is started before the next run; g0 kill -9 of both
backs at the same point (run last)."""
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

N_GEN, KILL_AT = 128, 64
FRONT, BACKS = 1, (2, 3)
LAYERS = 30
# Token ids of the text by tokenizer.c (no BOS): short enough for the shell's line
PROMPTS = [
    ('In the year 1850, the', [788, 260, 713, 216, 33, 40, 37, 32, 28, 260]),
    ('Once upon a time', [6403, 1980, 253, 655]),
    ('My grandmother told me that', [5965, 20790, 3783, 549, 338]),
    ('The river runs through', [504, 4626, 7313, 738]),
    ('A good friend is someone who', [49, 1123, 3289, 314, 2206, 617]),
]
KEY = '0123456789abcdef' * 4
TOK = re.compile(r'\[organ\] tok (\d+) (\d+) via=(\d+)')


class Node:
    def __init__(self, a, d, nid):
        self.nid, self.lines, self.cv = nid, [], threading.Condition()
        env = {k: v for k, v in os.environ.items() if not k.startswith('PKERNEL_')}
        env.update(PKERNEL_NODE_ID=str(nid), PKERNEL_AUTONET='1', PKERNEL_RELAY='127.0.0.1:%d' % a.port,
                   PKERNEL_RELAY_KEY=KEY, PKERNEL_LLM_GGUF=a.gguf,
                   PKERNEL_PFS_DIR=tempfile.mkdtemp(prefix='p%d-' % nid, dir=d))
        self.log = open(os.path.join(d, 'node%d.log' % nid), 'ab')
        self.p = subprocess.Popen([a.kernel], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, env=env)
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for raw in self.p.stdout:
            t = time.monotonic()
            self.log.write(raw)
            self.log.flush()
            with self.cv:
                self.lines.append((t, raw.decode('latin-1').replace('\r', '').rstrip('\n')))
                self.cv.notify_all()
        with self.cv:
            self.lines.append((time.monotonic(), '<eof>'))
            self.cv.notify_all()

    def say(self, s):
        try:
            self.p.stdin.write(s.encode() + b'\n')
            self.p.stdin.flush()
        except OSError:
            pass

    def wait(self, pos, pat, secs):
        """-> (index after the first line from pos matching pat, its time, the line) or None"""
        end = time.monotonic() + secs
        with self.cv:
            while True:
                while pos < len(self.lines):
                    t, s = self.lines[pos]
                    pos += 1
                    if re.search(pat, s):
                        return pos, t, s
                left = end - time.monotonic()
                if left <= 0 or not self.cv.wait(left):
                    return None

    def kill(self):
        self.p.kill()
        self.p.wait()


class Swarm:
    def __init__(self, a, d):
        self.a, self.d, self.n, self.knows = a, d, {}, True
        self.relay = subprocess.Popen([a.relay, '-p', str(a.port)], stdout=open(os.path.join(d, 'relay.log'), 'wb'),
                                      stderr=subprocess.STDOUT, env=dict(os.environ, PKERNEL_RELAY_KEY=KEY))
        time.sleep(1)

    def up(self, nid):
        n = self.n[nid] = Node(self.a, self.d, nid)
        if not n.wait(0, 'mind_net_task up', 90):
            raise SystemExit('[organ] FATAL: node %d did not come up' % nid)
        n.say('stop now')
        if nid != FRONT and self.knows:
            pos = len(n.lines)
            n.say('organ serve %d %d' % (LAYERS // 2, LAYERS - 1))
            if not n.wait(pos, r'\[organ\] serving ', self.a.ask):
                self.knows = False

    def heal(self):
        for nid in (FRONT,) + BACKS:
            if nid not in self.n or self.n[nid].p.poll() is not None:
                self.up(nid)
                time.sleep(self.a.settle)

    def run(self, arm, rep):
        p = rep % len(PROMPTS)
        head = 'run arm=%s p=%d rep=%d ' % (arm, p, rep)
        self.heal()
        f = self.n[FRONT]
        pos = len(f.lines)
        if self.knows:
            f.say('organ gen %d %s' % (N_GEN, ','.join(map(str, PROMPTS[p][1]))))
            if not f.wait(pos, r'\[organ\] gen start', self.a.ask):
                self.knows = False
        if not self.knows:
            return head + 'start=0 ids= via='
        ids, via, killed, t_kill, n_kill, rec = [], [], [], None, None, None
        while len(ids) < N_GEN:
            m = f.wait(pos, r'\[organ\] (tok |gen (done|fail))|<eof>', self.a.stall)
            if not m:
                break
            pos, t, s = m
            k = TOK.search(s)
            if not k:
                break
            if int(k.group(1)) != len(ids):        # a token lost or said twice: keep what came, stop
                break
            ids.append(int(k.group(2)))
            via.append(int(k.group(3)))
            if t_kill is not None and rec is None and via[-1] not in killed:
                rec = int((t - t_kill) * 1000)
            if arm != 'g1' and t_kill is None and len(ids) >= KILL_AT:
                killed = list(BACKS) if arm == 'g0' else [via[-1]] if via[-1] in BACKS else []
                n_kill, t_kill = len(ids), time.monotonic()
                for x in killed:
                    self.n[x].kill()
        out = head + 'start=1 ids=%s via=%s' % (','.join(map(str, ids)), ','.join(map(str, via)))
        if t_kill is not None:
            out += ' kill=%d killed=%s' % (n_kill, ','.join(map(str, killed)))
        if rec is not None:
            out += ' rec_ms=%d' % rec
        # the last line belongs to this run (left behind, it ended the next one
        # at once: organ_fake_test.py found it); a stuck front is not reused
        if len(ids) < N_GEN or not f.wait(pos, r'\[organ\] gen done', self.a.ask):
            f.kill()
        return out

    def down(self):
        for n in self.n.values():
            n.kill()
        self.relay.kill()
        self.relay.wait()


def refs(a):
    def one(p):
        ids = PROMPTS[p][1]
        t = subprocess.run([a.fwd, a.gguf, str(len(ids)), str(N_GEN)] + [str(x) for x in ids],
                           stdout=subprocess.PIPE, check=True).stdout.decode()
        return 'ref p=%d ids=%s' % (p, ','.join(re.search(r'^GEN:(.*)$', t, re.M).group(1).split()))
    with concurrent.futures.ThreadPoolExecutor(2) as ex:      # one process each; each has threads of its own
        yield from ex.map(one, range(len(PROMPTS)))


def main():
    ap = argparse.ArgumentParser()
    for k in ('kernel', 'relay', 'gguf', 'fwd', 'out'):
        ap.add_argument('--' + k, required=True)
    ap.add_argument('--port', type=int, default=7871)
    ap.add_argument('--reps', type=int, default=20)
    ap.add_argument('--reps0', type=int, default=3)
    ap.add_argument('--arms', default='g1,g2,g0', help='organ_check.py wants all three')
    ap.add_argument('--logdir')
    ap.add_argument('--ask', type=float, default=30, help='s to wait for an answer to a command')
    ap.add_argument('--stall', type=float, default=60, help='s without a token = the run is over')
    ap.add_argument('--settle', type=float, default=3, help='s after a node came up')
    a = ap.parse_args()
    d = tempfile.mkdtemp(prefix='organ.')
    try:
        with open(a.out, 'w') as rec:
            for ln in refs(a):
                rec.write(ln + '\n')
            s = Swarm(a, d)
            try:
                for arm, reps in (('g1', a.reps), ('g2', a.reps), ('g0', a.reps0)):
                    if arm not in a.arms.split(','):
                        continue
                    for r in range(reps):
                        rec.write(s.run(arm, r) + '\n')
                        rec.flush()
                    print('[organ] %s %s done' % (time.strftime('%H:%M:%S'), arm), flush=True)
                if not s.knows:
                    print('[organ] note: a node did not answer `organ` (no such command?): runs recorded start=0')
            finally:
                s.down()
    finally:
        if a.logdir:
            shutil.copytree(d, a.logdir, dirs_exist_ok=True)
        shutil.rmtree(d, ignore_errors=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
