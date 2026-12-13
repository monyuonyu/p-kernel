"""tools/n5_port_bytes.py - a reading of N5 records (n5-entry.md §16, not a gate):
per node class and UDP port (0 = not IPv4 UDP), the medians over nodes of rx B/s,
rx and tx frames/s, and of bytes per received frame (42.0 = an ARP frame).

    python3 tools/n5_port_bytes.py <run-N*-S*-*.txt>...
"""
import sys, statistics
for path in sys.argv[1:]:
    rows = {}
    for line in open(path):
        if not line.startswith("[n5] topic"):
            continue
        d = dict(kv.split("=") for kv in line.split()[2:])
        rows.setdefault((d["cls"], d["port"]), []).append(d)
    print("==", path.split("/")[-1])
    for (cls, port), L in sorted(rows.items()):
        per = [float(x["rxb"]) / float(x["rxf"]) for x in L if float(x["rxf"]) > 0]
        rxb = statistics.median(float(x["rxb"]) for x in L)
        rxf = statistics.median(float(x["rxf"]) for x in L)
        txf = statistics.median(float(x["txf"]) for x in L)
        print(f"  {cls:6} port {port:5}  nodes {len(L):3}  rx B/s med {rxb:9.1f}  rx frames/s med {rxf:7.1f}  "
              f"tx frames/s med {txf:6.1f}  bytes/frame med {(statistics.median(per) if per else 0):6.1f}")
