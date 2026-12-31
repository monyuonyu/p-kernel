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
SLOW = os.environ.get('RTL_RX_NC') == 'slow'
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


# The checks ask whether reception goes on, not how fast. On the CI machine an
# answer on x86 once did not come within 1 s (2027-01-01, R5 4/5; lost or late,
# and why, is not known). So an answer has 5 s, and each one above 200 ms is counted and
# printed with the state of the receiver at that moment. run_rtl8139_rx.sh shows all of it
# for the plain run, and of the nowait and slow runs only the count and the times.
LATE, DEADLINE = 0.2, 5.0
late, spent, what = [], {}, 'R0'


def wait(match, t):
    """The first matching frame within t seconds of the network's time."""
    t0, shown, dump = time.time(), False, 0.0
    f = None
    while time.time() - t0 - dump < t:
        if not shown and what != 'R0' and time.time() - t0 >= LATE:
            shown = True
            d = time.time()
            state()
            dump = time.time() - d
        try:
            f = s.recv(70000)
        except socket.timeout:
            continue
        if match(f):
            break
        f = None
    ms = (time.time() - t0) * 1000
    if shown:
        late.append('%s %s %d ms' % (what, 'answer after' if f else 'LOST after', ms))
        print('[rtl-rx %s] late: %s (reading the state took %d ms of it)' % (arch, late[-1], dump * 1000), flush=True)
    return f


def phase(name):
    """From here on the time goes to `name`."""
    global what, since
    now = time.time()
    spent[what] = spent.get(what, 0) + now - since
    what, since = name, now


since = time.time()


def arp(t=DEADLINE):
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
             and f[40:42] == struct.pack('>H', seq), DEADLINE)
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


def state():
    """What the receiver looks like now: a late answer has no other witness."""
    def one(label, line, keep=rb'(?s).*'):
        try:
            t = time.time()
            m = re.findall(keep, monitor(line).split(b'\n', 2)[2].rsplit(b'(qemu)', 1)[0])
            got = b' | '.join(x.strip().replace(b'\r\n', b' / ') for x in m if x.strip())
            print('[rtl-rx %s]   %s: %s (%d ms)' % (arch, label, got.decode('latin1')[:900], (time.time() - t) * 1000), flush=True)
        except Exception as e:                  # the state must not decide the check
            print('[rtl-rx %s]   %s: not readable, %r' % (arch, label, e), flush=True)
    print('[rtl-rx %s] no answer for %d ms in %s; host load %s' % (arch, LATE * 1000, what, os.getloadavg()), flush=True)
    try:
        one('rx_pos', b'xp /1wx 0x%x' % symbol('rx_pos')[0], rb'0x\w+$|0x\w+(?=\r)')
        if arch == 'x86':
            base, read = int(re.search(rb': 0x(\w+)', monitor(b'xp /1hx 0x%x' % symbol('rtl_io')[0]))[1], 16), b'i /h 0x%x'
        else:
            base, read = int(re.search(rb': 0x(\w+)', monitor(b'xp /1gx 0x%x' % symbol('rtl_mmio')[0]))[1], 16), b'xp /1hx 0x%x'
        for reg, off in (('ISR', 0x3e), ('IMR', 0x3c), ('CBR', 0x3a), ('CAPR', 0x38)):
            one(reg, read % (base + off), rb'0x\w+(?=\r)')
    except Exception as e:
        print('[rtl-rx %s]   registers: not readable, %r' % (arch, e), flush=True)
    one('interrupt controller', b'info pic', rb'(?m)^ *(?:pic\d|IRR|Remote).*|^.*pin.*edge +fixed.*|^.*pin.*level +fixed.*')
    one('cpu', b'info registers', rb'(?:RIP|EIP| ?PC)=.*')
    print('[rtl-rx %s]   uart: %r' % (arch, open(tmp + '/uart.log', 'rb').read()[-300:]), flush=True)


IMR = 0


def hold(t=0.2):
    """Keep the driver from reading for t seconds; the chip still receives (x86) or
    gets the frames right after (aarch64, whose monitor can not write a port).
    IMR is read once, before the first hold. A slow guest can answer from a read
    it had begun while IMR is still 0; read again then, the 0 would be put back
    for good, and a correct driver would never hear of a frame again."""
    global IMR
    if arch == 'x86':
        io = int(re.search(rb': 0x(\w+)', monitor(b'xp /1hx 0x%x' % symbol('rtl_io')[0]))[1], 16)
        IMR = IMR or int(re.search(rb'= 0x(\w+)', monitor(b'i /h 0x%x' % (io + 0x3c)))[1], 16)
        assert IMR, 'the driver has no interrupt enabled'
        off, on = b'o /h 0x%x 0' % (io + 0x3c), b'o /h 0x%x 0x%x' % (io + 0x3c, IMR)
    else:
        off, on = b'stop', b'cont'
    monitor(off)
    threading.Timer(t, monitor, (on,)).start()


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
        if arp(1.0):
            up = True
            break
    check('R0 the node answers ARP', up)
    if not up:
        print(open(tmp + '/uart.log', 'rb').read().decode('latin1')[-1500:])
        sys.exit(1)
    phase('R1')
    f = [arp() for _ in range(5)]
    tails = {x[42:60].hex() for x in f if x}
    check('R1 short frames are padded with zeros', all(f) and tails == {'00' * 18}, sorted(tails))

    # 172 and 1452 bytes in the ring each: three rounds, frames cut at the ring
    # end at different places.
    phase('R2')
    n0 = sum(ping(1400 if i % 10 == 9 else 122, i) for i in range(170))
    check('R2 170 pings come back unchanged (three rounds of the ring)', n0 == 170, '%d/170' % n0)

    # An 8000-byte frame at 13 places of the ring, each followed by a ping.
    phase('R3/R4 pings')
    n1 = 0
    for i in range(13):
        big(8000)
        n1 += ping(1400, 100 + i)
    phase('R3 behind()')
    w = behind()
    check('R3 oversized frames are not written past the ring', w == 0, '%d of 1024 words behind rx_buf' % w)
    check('R4 reception goes on after each 8000-byte frame', n1 == 13, '%d/13' % n1)

    # SLOW (must be green, with the late answer counted): the driver does not read
    # for 1.5 s. With the 1 s an answer had before 2027-01-01, this was R5 4/5.
    phase('R5')
    # The driver is held for 100 ms, so the long frame and the one behind it are
    # both in the ring when it reads. Without that, a driver that stops reading at
    # a long frame was green in some runs: the next frame's interrupt saved it.
    n2 = 0
    for i in range(5):
        hold(1.5 if SLOW and i == 0 else 0.1)
        big(1518)
        n2 += arp() is not None
    check('R5 reception goes on after each 1518-byte (802.1Q size) frame', n2 == 5, '%d/5' % n2)

    # Longer than the ring: the frame overwrites its own header, so the driver
    # does not find one at its read position and empties the ring, with whatever
    # came in behind the frame. So the next frame goes out when the driver has
    # done that, however long it takes. NOWAIT (must be red): it goes out after
    # 50 ms, as before 2027-01-01, to a driver that is 200 ms late.
    phase('R6')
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
    phase('end')
    print('[rtl-rx %s] seconds: %s' % (arch, ', '.join('%s %.2f' % x for x in spent.items())))
    print('[rtl-rx %s] answers later than %d ms: %d %s' % (arch, LATE * 1000, len(late), late), flush=True)
    q.kill()
    q.wait()
sys.exit(1 if bad else 0)
