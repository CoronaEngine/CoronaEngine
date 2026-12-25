"""Build-time Slang -> SPIR-V. Keep deployment self-contained and validate the LUT."""
from pathlib import Path
import math
import struct
import subprocess
import sys
import tempfile

SHADERS = {
    "atmosphere": ["transmittance", "multipleScattering", "skyView", "aerialPerspective", "compositeSky"],
    "mob_fgsr": ["splatDepth", "splatOwner", "refineMotion", "reconstruct", "superResolve"],
}


def emit(name, data):
    words = struct.unpack(f"<{len(data)//4}I", data)
    if name != "mobWeights" and words[0] != 0x07230203:
        raise ValueError(f"{name}: invalid SPIR-V")
    return f"constexpr uint32_t {name}[] = {{\n" + "".join(
        ",".join(f"0x{v:08x}u" for v in words[i:i+12]) + ",\n" for i in range(0, len(words), 12)
    ) + "};\n"


if __name__ == "__main__":
    compiler, lut, output = sys.argv[1:]
    raw = Path(lut).read_bytes()
    weights = struct.unpack("<16384f", raw)
    if (not all(math.isfinite(w) and abs(w) < 16 for w in weights) or
            any(abs(sum(weights[i:i+16]) - 1) > 1e-4 for i in range(0, len(weights), 16))):
        raise ValueError("Every LUT stencil must be finite and preserve constant colors")
    arrays = [emit("mobWeights", raw)]
    with tempfile.TemporaryDirectory(dir=Path(output).parent) as temp:
        spv = Path(temp) / "kernel.spv"
        for module, names in SHADERS.items():
            for entry in names:
                subprocess.run([compiler, str(Path(__file__).with_name(module+".slang")),
                                "-entry", entry, "-stage", "compute", "-target", "spirv",
                                "-profile", "glsl_460", "-emit-spirv-directly",
                                "-O3", "-o", str(spv)], check=True)
                arrays.append(emit(entry, spv.read_bytes()))
    Path(output).write_text("namespace shader {\n" + "".join(arrays) + "}\n", encoding="ascii")
