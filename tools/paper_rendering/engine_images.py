"""Read an sRGB float4 image from the Corona display bridge, already tone mapped."""
from array import array
import math
from pathlib import Path
import struct
import sys
import zlib


def chunk(tag, body):
    return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag+body))


def display_png(file, width, height):
    raw = array("f")
    raw.frombytes(Path(file).read_bytes())
    if sys.byteorder == "big":
        raw.byteswap()
    if len(raw) != width*height*4 or not all(map(math.isfinite, raw)):
        raise ValueError(f"Invalid display output {file}")
    rgb = bytearray()
    for y in range(height):
        rgb.append(0)
        row = raw[4*y*width:4*(y+1)*width]
        rgb.extend(int(max(0., min(1., c))*255+0.5) for i, c in enumerate(row) if i%4 != 3)
    return (b"\x89PNG\r\n\x1a\n" +
            chunk(b"IHDR", struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rgb, 6)) + chunk(b"IEND", b""))


def save_engine_images(folder):
    for f in sorted(Path(folder).glob("*/*.rgba32f")):
        dims = (321, 181) if f.stem == "frame4" else (640, 360)
        f.with_suffix(".png").write_bytes(display_png(f, *dims))


if __name__ == "__main__":
    save_engine_images(sys.argv[1])
