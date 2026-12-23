"""Exercise the raw frame exchange format with a moving ramp and a static sky."""
from pathlib import Path
import argparse
from array import array
import math
import subprocess
import sys
import tempfile


def run(executable):
    exe = Path(executable).resolve(strict=True)
    if sys.byteorder != "little" or array("f").itemsize != 4:
        raise ValueError("needs little-endian float32")
    w, h, frames = 57, 25, 3
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        inputs = root / "input"
        inputs.mkdir()
        for n in range(frames):
            colors, guides = array("f"), array("f")
            for y in range(h):
                for x in range(w):
                    if y < 4:
                        colors.extend([0.2, 0.5, 0.7, 1])
                        guides.extend([0, 0, 0, 0])
                    else:
                        colors.extend([0.1+(x-2*n)*0.01, 0.125, 0.4, 1])
                        guides.extend([2 if n else 0, 0, 0, 5])
            (inputs / f"{n:05}.color.f32").write_bytes(colors.tobytes())
            (inputs / f"{n:05}.guide.f32").write_bytes(guides.tobytes())
        for scale in (1, 2):
            out = root / f"out-{scale}"
            cmd = [str(exe), "--sequence", str(inputs), str(out), str(w), str(h), str(frames), str(scale), "0.5"]
            subprocess.run(cmd, check=True, cwd=exe.parent)
            assert len(list(out.glob("*.rgba32f"))) == 3*frames-2
            for file in out.glob("*.rgba32f"):
                data = array("f")
                data.frombytes(file.read_bytes())
                assert len(data) == w*h*scale*scale*4
                assert all(map(math.isfinite, data))
                assert all(abs(p-1) < 1e-6 for p in data[3::4])
                assert file.with_suffix(".png").read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"
                assert abs(data[1]-0.5) < 1e-5
                if scale == 1:
                    n, mode = file.stem.split("_")
                    t = int(n) + {"I": -0.5, "E": 0.5, "real": 0}[mode]
                    assert abs(data[4*(12*w+24)] - (0.1+(24-2*t)*0.01)) < 0.0002, (file, t)
            (inputs/"00002.guide.f32").write_bytes(b"")
            invalid = subprocess.run(cmd, cwd=exe.parent, capture_output=True)
            assert invalid.returncode != 0 and b"00002.guide.f32" in invalid.stderr, invalid.stderr
            guides[3] = -1
            (inputs/"00002.guide.f32").write_bytes(guides.tobytes())
            invalid = subprocess.run(cmd, cwd=exe.parent, capture_output=True)
            assert invalid.returncode != 0 and b"negative guide distance" in invalid.stderr, invalid.stderr
            guides[3] = 0
            (inputs/"00002.guide.f32").write_bytes(guides.tobytes())
    print("Sequence replay passed at both 1x and 2x")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    run(parser.parse_args().executable)
