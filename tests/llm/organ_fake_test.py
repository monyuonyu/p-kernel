#!/usr/bin/env python3
"""tests/llm/organ_fake_test.py - can organ_live.py + organ_check.py go green,
and red for the right gate? ([organ-fake], about a minute, no model, no kernel)

This file plays the kernel, the relay and forward_test. The fake "model": the
next id is a checksum of every id so far, held by the back node (its KV cache),
so a back that missed the past gives a wrong token, as a real one would.
  ok          replay after a switch                   -> GREEN
  no_replay   after a switch only the new token       -> RED (G2)
  no_reroute  waits for the dead back                 -> RED (G2 G3)
  alone       the front computes it all and says 2    -> RED (G0 G2 G3)
  none        does not know `organ`                   -> RED (G0 G1 G2 G3)"""
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
WANT = {'ok': 'GREEN', 'no_replay': 'RED (G2)', 'no_reroute': 'RED (G2 G3)', 'alone': 'RED (G0 G2 G3)',
        'none': 'RED (G0 G1 G2 G3)'}


def nxt(h):
    return zlib.crc32(json.dumps(h).encode()) % 49152


def say(s):
    sys.stdout.write(s + '\r\n')
    sys.stdout.flush()


def node():
    me, mode = int(os.environ['PKERNEL_NODE_ID']), os.environ['ORGAN_FAKE']
    base = int(os.environ['PKERNEL_RELAY'].split(':')[1]) + 100
    sk = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sk.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sk.bind(('127.0.0.1', base + me))
    say('mind_net_task up')
    back = 2
    for ln in sys.stdin:
        w = ln.split()
        if w[:1] != ['organ'] or mode == 'none':
            continue
        if w[1] == 'serve':
            say('[organ] serving %s..%s' % (w[2], w[3]))
            hist = []
            while True:
                m, src = sk.recvfrom(65535)
                q = json.loads(m)
                if q['pos'] == 0:
                    hist = []
                # a request sent twice must not count twice; a back that missed the past
                # (no_replay) has a shorter history and still answers wrong
                hist = hist[:q['pos']] + q['new']
                sk.sendto(json.dumps([me, q['n'], nxt(hist)]).encode(), src)
        h, sent = [int(x) for x in w[3].split(',')], 0
        say('[organ] gen start')
        for i in range(int(w[2])):
            time.sleep(0.004)
            got = [2, 0, nxt(h)] if mode == 'alone' else None
            tries = 0
            while got is None and tries < 8:
                n = time.monotonic()
                sk.sendto(json.dumps({'pos': sent, 'new': h[sent:], 'n': n}).encode(), ('127.0.0.1', base + back))
                # 0.5 s, not 0.1: a loaded runner stalls a live back for 100 ms, and a switch
                # for that is a red the script under test did not earn
                try:
                    while got is None:              # an answer to an older request is dropped
                        sk.settimeout(max(0.001, n + 0.5 - time.monotonic()))
                        r = json.loads(sk.recv(65535))
                        got = r if r[1] == n else None
                except (OSError, ValueError):
                    tries += 1
                    if mode != 'no_reroute':
                        back = 5 - back
                        sent = 0 if mode != 'no_replay' else sent
            if got is None:
                say('[organ] gen fail no back')
                break
            sent = len(h)
            h.append(got[2])
            say('[organ] tok %d %d via=%d' % (i, got[2], got[0]))
        else:
            say('[organ] gen done %s' % w[2])


def fwd(a):
    h = [int(x) for x in a[4:]]
    k = len(h)
    for _ in range(int(a[3])):
        h.append(nxt(h))
    print('GEN: ' + ' '.join(map(str, h[k:])))


def one(mode, port, d):
    me, rec = os.path.abspath(__file__), os.path.join(d, mode)
    p = subprocess.run([sys.executable, os.path.join(HERE, 'organ_live.py'), '--kernel', me, '--relay', me, '--gguf', 'x',
                        '--fwd', me, '--out', rec, '--port', str(port), '--settle', '0.05', '--stall', '6', '--ask', '3'],
                       env=dict(os.environ, ORGAN_FAKE=mode), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    q = subprocess.run([sys.executable, os.path.join(HERE, 'organ_check.py'), rec], stdout=subprocess.PIPE).stdout.decode()
    v = re.findall(r'^\[organ\] VERDICT (.*)$', q, re.M)
    ok = p.returncode == 0 and v == [WANT[mode]]
    return ok, '[organ-fake] %s %s %s (want %s)%s' % (mode, 'PASS' if ok else 'FAIL', v, WANT[mode],
                                                     '' if ok else '\n' + p.stdout.decode()[-600:] + q)


def main():
    from concurrent.futures import ThreadPoolExecutor
    bad = 0
    with tempfile.TemporaryDirectory() as d, ThreadPoolExecutor(5) as ex:
        for ok, s in ex.map(lambda x: one(x[1], 17000 + 200 * x[0], d), enumerate(WANT)):
            print(s, flush=True)
            bad += not ok
    print('[organ-fake] ' + ('RED' if bad else 'ALL PASS'))
    return 1 if bad else 0


if __name__ == '__main__':
    if 'ORGAN_FAKE' not in os.environ:
        sys.exit(main())
    if sys.argv[1:2] == ['-p']:
        time.sleep(3600)
    elif len(sys.argv) > 3:
        fwd(sys.argv)
    else:
        node()
