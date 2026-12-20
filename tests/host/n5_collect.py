#!/usr/bin/env python3
"""tests/host/n5_collect.py - the record of one N5 window (run_n5_curve.sh).

  n5_collect.py snap <snapfile> <pid>...
      before the window: CPU ticks per pid, UDP drops of the box
  n5_collect.py rec <snapfile> <logdir> <out> key=value...
      after the window: one "[n5] run" line and one "[n5] node" line per node
      (format: n5_curve_check.py). keys: N scen rep window narrow_max zone
      registered relay_tcp nodes=<i:id:cls:pid,...>

Per node, from its log (CR and prompts stripped):
  txb, rxb  the last two [net-io] totals (the driver sends `rx` at the start
            and the end of the window) / window seconds
  cpu       utime+stime ticks over the window / HZ / window * 100
  pss       Pss of /proc/<pid>/smaps_rollup in kB at the end
Per node and topic (UDP destination port; 0 = everything else), after the
node lines (the judge reads only run/node lines; N5-SWIM-WIDE groundwork):
  "[n5] topic id cls port rxb txb rxf txf" from the [net-io-t] lines of the
            two `rx` outputs, per second over the window
Run line:
  drop_pct  UDP drops on the whole box over the window / frames the nodes
            sent and received in it (node-side counters) * 100
  alive     pids still running; stopped: nodes whose last "[stop] stopped"
            line says "signed 1 epoch 7"; rows_full: nodes whose last
            "[rows] ... refused R" has R > 0, plus any table-full line
  region_ok nodes whose last "[region] id=C ... size=S" agrees with every node
            naming C (the number of nodes naming C is S) and 2 <= S <= zone
"""
import os
import re
import sys

CLK = os.sysconf('SC_CLK_TCK')
EXH = re.compile(r'topic table full|handle table full|pending table full|'
                 r'sem create failed|slot full')


def ticks(pid):
    try:
        f = open('/proc/%s/stat' % pid).read().rsplit(')', 1)[1].split()
        return int(f[11]) + int(f[12])
    except (OSError, IndexError, ValueError):
        return None


def pss(pid):
    try:
        for ln in open('/proc/%s/smaps_rollup' % pid):
            if ln.startswith('Pss:'):
                return int(ln.split()[1])
    except OSError:
        pass
    return None


def udp_drops():
    a = 0
    for path in ('/proc/net/udp', '/proc/net/udp6'):
        try:
            for ln in open(path).read().splitlines()[1:]:
                a += int(ln.split()[-1])
        except OSError:
            pass
    return a


def clean(path):
    try:
        raw = open(path, 'rb').read().decode('latin-1')
    except OSError:
        return []
    out = []
    for ln in raw.replace('\r', '').split('\n'):
        while ln.startswith('p-kernel> '):
            ln = ln[len('p-kernel> '):]
        out.append(ln)
    return out


def last(lines, prefix, k=1):
    v = [ln for ln in lines if ln.startswith(prefix)]
    return v[-k:] if len(v) >= k else None


def nio(line):
    return dict((m.group(1), int(m.group(2))) for m in re.finditer(r'(\w+)=(\d+)', line))


def topics(lines, win):
    """per port: the [net-io-t] lines after the last [net-io] minus those between
    the last two (a port first seen in the window counts from 0); rates / win"""
    at = [k for k, ln in enumerate(lines) if ln.startswith('[net-io] ')]
    if len(at) < 2:
        return []
    def block(lo, hi):
        b = {}
        for ln in lines[lo:hi]:
            if ln.startswith('[net-io-t] port='):
                c = nio(ln)
                b[str(c.get('port'))] = c
        return b
    a, b = block(at[-2] + 1, at[-1]), block(at[-1] + 1, len(lines))
    out = []
    for port in sorted(b, key=int):
        z = a.get(port, {})
        out.append((port, dict((k, (b[port].get(k, 0) - z.get(k, 0)) / win)
                               for k in ('rxb', 'txb', 'rxf', 'txf'))))
    return out


def kdds_fields(lines, win):
    """N5-KDDS-WIDE (n5-entry.md §18), records with kdds=1 only: the last two
    [locality] tx_msgs and [n5-kdds] pubs/wide (the driver sends `kdds` after
    each `rx`) per second over the window; -1.0 when fewer than two lines"""
    def count(prefix, key):
        v = last(lines, prefix, 2)
        if not v:
            return None
        a, b = nio(v[0]), nio(v[1])
        if key not in a or key not in b:
            return None
        return b[key] - a[key]
    c = (count('[locality] ', 'tx_msgs'), count('[n5-kdds] ', 'pubs'), count('[n5-kdds] ', 'wide'))
    rates = tuple(-1.0 if x is None else x / win for x in c)
    # the counts too: a rate at one decimal is too coarse for a ratio of two
    # small rates (2026-12-20 first run, n5-entry.md §18)
    ints = tuple(-1 if x is None else x for x in c)
    return ' kdtx=%.1f kdpub=%.1f kdwide=%.1f kdtxn=%d kdpubn=%d kdwiden=%d' % (rates + ints)


def main(argv):
    if argv[1] == 'snap':
        snap, pids = argv[2], argv[3:]
        with open(snap, 'w') as f:
            f.write('drops %d\n' % udp_drops())
            for p in pids:
                f.write('pid %s %s\n' % (p, ticks(p)))
        return 0
    snap, logdir, out = argv[2], argv[3], argv[4]
    kv = dict(a.split('=', 1) for a in argv[5:])
    n, win, zone = int(kv['N']), float(kv['window']), int(kv['zone'])
    t0, drops0 = {}, 0
    for ln in open(snap):
        f = ln.split()
        if f[0] == 'drops':
            drops0 = int(f[1])
        elif f[0] == 'pid' and f[2] != 'None':
            t0[f[1]] = int(f[2])
    drops1 = udp_drops()
    nodes = []
    for ent in kv['nodes'].split(','):
        i, nid, cls, pid = ent.split(':')
        nodes.append((int(i), nid, cls, pid))

    rows, frames, alive, stopped, rows_full, regions = [], 0, 0, 0, 0, {}
    trows = []
    for i, nid, cls, pid in nodes:
        L = clean(os.path.join(logdir, 'l%d.log' % i))
        io = last(L, '[net-io] ', 2)
        if io:
            a, b = nio(io[0]), nio(io[1])
            txb = (b['txb'] - a['txb']) / win
            rxb = (b['rxb'] - a['rxb']) / win
            frames += (b['txf'] - a['txf']) + (b['rxf'] - a['rxf'])
        else:
            txb = rxb = -1.0
        t1 = ticks(pid)
        cpu = ((t1 - t0[pid]) / CLK / win * 100) if (t1 is not None and pid in t0) else -1.0
        ps = pss(pid)
        if t1 is not None:
            alive += 1
        st = last(L, '[stop] stopped ')
        if st and 'signed 1 epoch 7' in st[0]:
            stopped += 1
        rw = last(L, '[rows] used ')
        m = re.search(r'refused (\d+)', rw[0]) if rw else None
        if (m and int(m.group(1)) > 0) or any(EXH.search(x) for x in L):
            rows_full += 1
        rg = last(L, '[region] id=')
        if rg:
            m = re.search(r'id=(\d+).*size=(\d+)', rg[0])
            if m:
                regions[i] = (m.group(1), int(m.group(2)))
        if io and ps is not None:
            row = '[n5] node id=%s cls=%s txb=%.1f rxb=%.1f cpu=%.2f pss=%d' % (
                nid, cls, txb, rxb, cpu, ps)
            if kv.get('kdds') == '1':
                row += kdds_fields(L, win)
            rows.append(row)
        for port, r in topics(L, win):
            trows.append('[n5] topic id=%s cls=%s port=%s rxb=%.1f txb=%.1f rxf=%.1f txf=%.1f' % (
                nid, cls, port, r['rxb'], r['txb'], r['rxf'], r['txf']))
    naming = {}
    for c, s in regions.values():
        naming[c] = naming.get(c, 0) + 1
    region_ok = sum(1 for c, s in regions.values() if naming[c] == s and 2 <= s <= zone)
    drop_pct = (100.0 * (drops1 - drops0) / frames) if frames else 100.0
    run = ('[n5] run N=%d scen=%s rep=%s window=%d narrow_max=%s drop_pct=%.2f registered=%s '
           'alive=%d relay_tcp=%s stopped=%d rows_full=%d region_ok=%d zone=%d regions=%d drops=%d frames=%d' % (
               n, kv['scen'], kv['rep'], win, kv['narrow_max'], drop_pct, kv['registered'],
               alive, kv['relay_tcp'], stopped, rows_full, region_ok, zone, len(naming),
               drops1 - drops0, frames))
    with open(out, 'w') as f:
        f.write(run + '\n' + '\n'.join(rows) + '\n')
        if trows:
            f.write('\n'.join(trows) + '\n')
    print(run)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
