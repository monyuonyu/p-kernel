#!/usr/bin/env python3
"""tests/llm/b6l_mkshelf.py - B6S6-LIVE (research/b6s6-live.md §2): write the
shelf file ns1_corpus.bin that the product's shelf_load reads after a start
(student_shell.c, the image of shelf_image): "PKCS", version 1, n, len,
n x (len, tag), the bytes, FNV-1a 64 of all before it. Records of 1,536 B
from [offset, offset + records * 1,536) of the text, net tags 1..n (no top
bit = not an ark record). Default 1,024 records = 1.5 MB = B6S6_CAP.

  b6l_mkshelf.py <text> <offset> <out file> [records]
Prints the sha256 of the file and of the bytes taken."""
import hashlib
import struct
import sys

SEG = 1536
MAGIC = 0x53434B50          # "PKCS" (B6S6_MAGIC)
CAP = 1536 * 1024           # B6S6_CAP
SEGS_MAX = 1024             # B6S6_SEGS


def fnv1a64(b):
    h = 0xcbf29ce484222325
    for x in b:
        h ^= x
        h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def image(data, records):
    body = data[:records * SEG]
    if len(body) != records * SEG or records < 1 or records > SEGS_MAX or len(body) > CAP:
        raise SystemExit("b6l_mkshelf: need %d records of %d B, have %d B" % (records, SEG, len(body)))
    out = struct.pack("<4I", MAGIC, 1, records, len(body))
    out += b"".join(struct.pack("<2I", SEG, i + 1) for i in range(records))
    out += body
    return out + struct.pack("<Q", fnv1a64(out)), body


def main():
    if len(sys.argv) not in (4, 5):
        print(__doc__)
        return 2
    text, off, dst = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    records = int(sys.argv[4]) if len(sys.argv) == 5 else SEGS_MAX
    with open(text, "rb") as f:
        f.seek(off)
        data = f.read(records * SEG)
    img, body = image(data, records)
    with open(dst, "wb") as f:
        f.write(img)
    print("[b6l-shelf] %s records=%d bytes=%d offset=%d file_sha256=%s text_sha256=%s"
          % (dst, records, len(body), off, hashlib.sha256(img).hexdigest(), hashlib.sha256(body).hexdigest()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
