"""Repack the optional, user-supplied MobFGSR research LUT, without network I/O.

Input: resources/lut.exr from https://github.com/Mob-FGSR/MobFGSR at
df7ed207ed66d53dc44518ce12572cd49015c125, CC BY-NC 4.0, Yang et al.
This file handles only the verified 128x128 single-channel 32-bit ZIP EXR.
"""
import argparse
import hashlib
import io
import math
from pathlib import Path
import struct
import zlib

SHA256 = '4f017895f90100944e3a62e16c532056b8f650c42bb3f5b6b75f42c61190d3ed'


def convert(source, dest):
    data = source.read_bytes()
    if hashlib.sha256(data).hexdigest() != SHA256:
        raise ValueError('Expected the original MobFGSR/resources/lut.exr file')
    f = io.BytesIO(data)
    f.seek(8)

    def field():
        name = bytearray()
        while ch := f.read(1):
            if ch == b'\0':
                break
            name += ch
        return bytes(name)

    while field():
        field()
        f.read(int.from_bytes(f.read(4), 'little'))
    scanlines = struct.unpack('<8Q', f.read(64))
    pixels = [0.0] * (128*128)
    for offset in scanlines:
        f.seek(offset)
        y, size = struct.unpack('<II', f.read(8))
        part = f.read(size)
        if size < 8192:
            pred = bytearray(zlib.decompress(part))
            for i in range(1, len(pred)):
                pred[i] = (pred[i-1] + pred[i] - 128) & 255
            part = bytearray(8192)
            part[::2] = pred[:4096]
            part[1::2] = pred[4096:]
        pixels[y*128:(y+16)*128] = struct.unpack('<2048f',part)
    result = []
    for dy in range(32):
        for dx in range(32):
            weights = [pixels[128*(j*32+dy) + i*32+dx] for j in range(4) for i in range(4)]
            total = sum(weights)
            if not math.isfinite(total) or abs(total) < 1e-8:
                raise ValueError('Invalid kernel')
            result.extend(v/total for v in weights)
    if dest.exists():
        raise FileExistsError('Please choose an unused output path for the research-only table')
    dest.parent.mkdir(parents=True,exist_ok=True)
    dest.write_bytes(struct.pack('<16384f', *result))
    print('Wrote 1024 normalized 4x4 stencils. Source: Yang et al., Mob-FGSR (CC BY-NC 4.0).')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source',type=Path)
    p.add_argument('dest',type=Path)
    args = p.parse_args()
    convert(args.source,args.dest)
