#!/usr/bin/env python3
"""rtl8139_rx.py <x86|aarch64> <kernel image> <kernel ELF (symbols)> [udp port]
Raw Ethernet frames to and from the RTL8139 driver of one bare-metal node
(QEMU -netdev socket,udp=). Prints one line per check; exit 0 = all PASS.
See run_rtl8139_rx.sh."""
import os, re, socket, struct, subprocess, sys, tempfile, threading, time

arch, image, elf = sys.argv[1:4]
P = int(sys.argv[4]) if len(sys.argv) > 4 else 30500      # P: we, P+1: QEMU
ME, NODE = bytes.fromhex('525400000009'), bytes.fromhex('525400000001')
MYIP, NODEIP = bytes([10, 1, 0, 9]), bytes([10, 1, 0, 1])

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(('127.0.0.1', P))
s.settimeout(0.2)
tmp = tempfile.mkdtemp()
mon = tmp + '/mon'
if arch == 'x86':
    cmd = ['qemu-system-x86_64', '-m', '256', '-cpu', 'qemu64']
else:
    cmd = ['qemu-system-aarch64', '-M', 'virt,gic-version=2', '-cpu', 'cortex-a53', '-m', '256M']
NOWAIT = os.environ.get('RTL_RX_NC') == 'nowait'
log = open(tmp + '/uart.log', 'wb')
q = subprocess.Popen(cmd + ['-kernel', image, '-serial', 'stdio', '-display', 'none', '-no-reboot',
    '-monitor', f'unix:{mon},server,nowait',
    '-netdev', f'socket,id=n0,udp=127.0.0.1:{P},localaddr=127.0.0.1:{P + 1}',
    '-device', 'rtl8139,netdev=n0,romfile=,mac=52:54:00:00:00:01'],
    stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT)


def send(f):
    s.sendto(f, ('127.0.0.1', P + 1))


def csum(b):
    t = sum(struct.unpack('>%dH' % (len(b) // 2), b))
    t = (t >> 16) + (t & 0xffff)
    return ~(t + (t >> 16)) & 0xffff


def wait(match, t):
    e = time.time() + t
    while time.time() < e:
        try:
            f = s.recv(70000)
        except socket.timeout:
            continue
        if match(f):
            return f
    return None


def arp(t=1.0):
    send(b'\xff' * 6 + ME + b'\x08\x06' + struct.pack('>HHBBH', 1, 0x800, 6, 4, 1)
         + ME + MYIP + b'\0' * 6 + NODEIP + b'\0' * 18)
    return wait(lambda f: f[12:14] == b'\x08\x06' and f[20:22] == b'\0\x02', t)


def ping(n, seq):
    data = os.urandom(n)
    c = struct.pack('>BBHHH', 8, 0, 0, 7, seq) + data
    c = c[:2] + struct.pack('>H', csum(c)) + c[4:]
    h = struct.pack('>BBHHHBBH', 0x45, 0, 20 + len(c), seq, 0, 64, 1, 0) + MYIP + NODEIP
    h = h[:10] + struct.pack('>H', csum(h)) + h[12:]
    send(NODE + ME + b'\x08\0' + h + c)
    f = wait(lambda f: f[12:14] == b'\x08\0' and f[23] == 1 and f[34] == 0
             and f[40:42] == struct.pack('>H', seq), 1.0)
    return f is not None and f[42:42 + min(n, 128)] == data[:128]    # it echoes 128 bytes at most


def big(n):
    send(NODE + ME + b'\x08\0' + b'A' * (n - 14))


def symbol(name):
    """Address and size of a variable of the kernel."""
    nm = subprocess.run(['nm', '-S', elf], capture_output=True, text=True).stdout
    m = re.search(r'^(\w+) (\w+) \w %s$' % name, nm, re.M)
    return int(m[1], 16), int(m[2], 16)


def monitor(line):
    c = socket.socket(socket.AF_UNIX)
    c.connect(mon)
    c.settimeout(5.0)
    c.sendall(line + b'\n')
    out = b''
    while out.count(b'(qemu)') < 2:
        out += c.recv(65536)
    return out


def rx_pos():
    """The driver's read position in the ring."""
    return int(re.search(rb': 0x(\w+)', monitor(b'xp /1wx 0x%x' % symbol('rx_pos')[0]))[1], 16)


def hold():
    """Keep the driver from reading for 200 ms; the chip still receives (x86) or
    gets the frames right after (aarch64, whose monitor can not write a port)."""
    if arch == 'x86':
        io = int(re.search(rb': 0x(\w+)', monitor(b'xp /1hx 0x%x' % symbol('rtl_io')[0]))[1], 16)
        imr = int(re.search(rb'= 0x(\w+)', monitor(b'i /h 0x%x' % (io + 0x3c)))[1], 16)
        off, on = b'o /h 0x%x 0' % (io + 0x3c), b'o /h 0x%x 0x%x' % (io + 0x3c, imr)
    else:
        off, on = b'stop', b'cont'
    monitor(off)
    threading.Timer(0.2, monitor, (on,)).start()


def wait_read(pos, t=5.0):
    """Until the driver has moved on from read position pos."""
    e = time.time() + t
    while time.time() < e:
        if rx_pos() != pos:
            return True
        time.sleep(0.01)
    return False


def behind():
    """Words 0x41414141 in the 4 KB behind rx_buf."""
    end = sum(symbol('rx_buf'))
    c = socket.socket(socket.AF_UNIX)
    c.connect(mon)
    c.settimeout(1.0)
    c.sendall(b'xp /1024wx 0x%x\n' % end)
    out = b''
    try:
        while out.count(b'(qemu)') < 2:
            out += c.recv(65536)
    except socket.timeout:
        pass
    assert out.count(b': 0x') >= 256, out[-300:]
    return out.count(b'0x41414141')


bad = 0


def check(name, ok, info=''):
    global bad
    bad += not ok
    print('[rtl-rx %s] %s %s %s' % (arch, 'PASS' if ok else 'FAIL', name, info), flush=True)


try:
    up = False
    for i in range(60):
        if arch != 'x86' and i % 4 == 0:
            q.stdin.write(b'net\r')
            q.stdin.flush()
        if arp():
            up = True
            break
    check('R0 the node answers ARP', up)
    if not up:
        print(open(tmp + '/uart.log', 'rb').read().decode('latin1')[-1500:])
        sys.exit(1)
    f = [arp() for _ in range(5)]
    tails = {x[42:60].hex() for x in f if x}
    check('R1 short frames are padded with zeros', all(f) and tails == {'00' * 18}, sorted(tails))

    # 172 and 1452 bytes in the ring each: three rounds, frames cut at the ring
    # end at different places.
    n0 = sum(ping(1400 if i % 10 == 9 else 122, i) for i in range(170))
    check('R2 170 pings come back unchanged (three rounds of the ring)', n0 == 170, '%d/170' % n0)

    # An 8000-byte frame at 13 places of the ring, each followed by a ping.
    n1 = 0
    for i in range(13):
        big(8000)
        n1 += ping(1400, 100 + i)
    w = behind()
    check('R3 oversized frames are not written past the ring', w == 0, '%d of 1024 words behind rx_buf' % w)
    check('R4 reception goes on after each 8000-byte frame', n1 == 13, '%d/13' % n1)

    big(1518)
    n2 = sum(arp() is not None for _ in range(5))
    check('R5 reception goes on after a 1518-byte (802.1Q size) frame', n2 == 5, '%d/5' % n2)

    # Longer than the ring: the frame overwrites its own header, so the driver
    # does not find one at its read position and empties the ring, with whatever
    # came in behind the frame. So the next frame goes out when the driver has
    # done that, however long it takes. NOWAIT (must be red): it goes out after
    # 50 ms, as before 2027-01-01, to a driver that is 200 ms late.
    n3 = moved = 0
    for _ in range(5):
        pos = rx_pos()
        if NOWAIT:
            hold()
        big(16500)
        if NOWAIT:
            time.sleep(0.05)
        else:
            moved += wait_read(pos)
        n3 += arp() is not None
    check('R6 reception goes on after a frame longer than the ring', n3 == 5 and (moved == 5 or NOWAIT),
          '%d/5, the driver read on after %d/5' % (n3, moved))
finally:
    q.kill()
    q.wait()
sys.exit(1 if bad else 0)
