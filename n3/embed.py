# SPDX-License-Identifier: AGPL-3.0-or-later
"""Validate the N3 build before embedding it into the dedicated helper."""
import hashlib
from pathlib import Path
import struct
import sys


def embed(image: bytes, header: Path):
    if not 192 < len(image) <= 0x22000 or len(image) % 4:
        raise ValueError("Invalid N3 application size")
    vectors = struct.unpack_from("<48I", image)
    if vectors[0] != 0x20006000:
        raise ValueError("Invalid initial stack pointer")
    for slot, handler in enumerate(vectors[1:], 1):
        if slot in (7, 8, 9, 10, 13):
            if handler:
                raise ValueError(f"Unexpected reserved vector {slot}")
        elif not (handler & 1 and 0x10C0 <= (handler & ~1) < 0x1000 + len(image)):
            raise ValueError(f"Invalid Thumb vector {slot}")
    if b"RCBR/2.5-N3" not in image:
        raise ValueError("Missing N3 probe identity")
    sha = hashlib.sha256(image).digest()
    print(f"N3 firmware {len(image)} bytes, SHA-256 {sha.hex()}")
    with header.open("w") as out:
        for name, data in (("n3_image", image), ("n3_image_sha256", sha)):
            print(f"static const uint8_t {name}[] = {{", file=out)
            for i in range(0, len(data), 16):
                print("    " + ", ".join(f"0x{v:02x}" for v in data[i:i+16]) + ",", file=out)
            print("};", file=out)


if __name__ == "__main__":
    embed(Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]))
