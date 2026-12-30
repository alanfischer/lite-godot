"""A map blob of a few sections, for the tests."""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from convert import MAGIC, VERSION  # noqa: E402

SECTIONS = 21  # map.h: sec_count


def write(path, sections, tail=b""):
    """sections: by number, how many are in it and its bytes."""
    head, body = b"", b""
    for i in range(SECTIONS):
        count, data = sections.get(i, (0, b""))
        head += struct.pack("<II", 8 + 8 * SECTIONS + len(body), count)
        body += data + bytes(-len(data) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<II", MAGIC, VERSION) + head + body + tail)
