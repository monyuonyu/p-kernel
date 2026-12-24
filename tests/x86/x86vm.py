"""x86vm.py — what the QEMU tests of ring-3 programs share (run_ring3_sys.sh):
a small FAT32 image writer (8.3 names in the root directory, no mtools needed)
and a console driver for the bare x86 shell."""
import os, struct, subprocess, threading, time


def fat32(path, files, mb=33):
    """files: {"NAME.EXT": bytes}; 512-byte clusters."""
    tot, res, nf = mb * 2048, 32, 2
    fs = ((tot - res) * 4 + 511) // 512
    boot = bytearray(512)
    boot[0:3], boot[3:11] = b"\xeb\x58\x90", b"mkfs.fat"
    struct.pack_into("<HBHBHHBHHHII", boot, 11, 512, 1, res, nf, 0, 0, 0xF8, 0, 32, 64, 0, tot)
    struct.pack_into("<IHHIHH", boot, 36, fs, 0, 0, 2, 1, 6)
    boot[66], boot[82:90], boot[510:512] = 0x29, b"FAT32   ", b"\x55\xaa"
    fat, data, root = [0x0FFFFFF8, 0x0FFFFFFF], bytearray(), bytearray()

    def add(blob):
        n = max(1, (len(blob) + 511) // 512)
        first = len(fat)
        fat.extend([first + i + 1 for i in range(n - 1)] + [0x0FFFFFFF])
        data.extend(blob + bytes(n * 512 - len(blob)))
        return first

    nroot = len(files) // 16 + 1
    add(bytes(nroot * 512))                     # root = cluster 2...
    for name, blob in files.items():
        base, _, ext = name.upper().partition(".")
        assert len(base) <= 8 and len(ext) <= 3, name
        c = add(blob)
        root += (base.ljust(8) + ext.ljust(3)).encode() + b"\x20" + bytes(8) + \
            struct.pack("<HHHHI", c >> 16, 0, 0x4A21, c & 0xFFFF, len(blob))
    data[0:len(root)] = root
    img = bytearray(tot * 512)
    img[0:512] = boot
    f = struct.pack("<%dI" % len(fat), *fat)
    for k in range(nf):
        img[(res + k * fs) * 512:(res + k * fs) * 512 + len(f)] = f
    d = (res + nf * fs) * 512
    img[d:d + len(data)] = data
    with open(path, "wb") as h:
        h.write(img)


class VM:
    def __init__(self, args, log=None, mem=256):
        q = os.environ.get("QEMU", "qemu-system-x86_64")
        self.p = subprocess.Popen([q, "-m", str(mem), "-cpu", "qemu64", "-display", "none",
                                   "-serial", "stdio"] + args,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT)
        self.out, self.log = "", log
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        while True:
            d = os.read(self.p.stdout.fileno(), 4096)
            if not d:
                return
            self.out += d.decode("utf-8", "replace")

    def wait(self, pat, secs, start=0):
        """Position behind `pat` in the console output, -1 after `secs`."""
        end = time.time() + secs
        while time.time() < end:
            i = self.out.find(pat, start)
            if i >= 0:
                return i + len(pat)
            if self.p.poll() is not None:
                return -1
            time.sleep(0.05)
        return -1

    def cmd(self, line, pat, secs):
        """Type a line; the output up to and including `pat`, None on timeout."""
        start = len(self.out)
        for ch in line + "\r":
            self.p.stdin.write(ch.encode())
            self.p.stdin.flush()
            time.sleep(0.01)
        i = self.wait(pat, secs, start)
        time.sleep(0.2)
        return self.out[start:] if i >= 0 else None

    def close(self):
        self.p.kill()
        self.p.wait()
        if self.log:
            with open(self.log, "w") as h:
                h.write(self.out)
