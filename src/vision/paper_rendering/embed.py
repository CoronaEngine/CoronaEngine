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


FSR31_SHADERS = {
    "interpolate": ("setupInterpolation", "reconstructDepth", "gameMotionField", "motionPyramid",
                    "opticalFlowField", "disocclusionMask", "interpolateFrame", "colorPyramid", "inpaint"),
    "optical_flow": ("flowLuma", "flowPyramid", "flowHistogram", "sceneChange",
                     "searchFlow", "filterFlow", "scaleFlow"),
    "upscale": ("beginFrame", "prepareInputs", "lumaPyramid", "shadingPyramid",
                "shadingChange", "prepareReactivity", "lumaInstability", "accumulate"),
}
FSR31_DEFINES = {
    "motionPyramid": "MOTION_PYRAMID",
    "colorPyramid": "COLOR_PYRAMID",
    "lumaPyramid": "LUMA_PYRAMID",
    "shadingPyramid": "SHADING_PYRAMID",
}


def emit(name, data):
    words = struct.unpack(f"<{len(data)//4}I", data)
    if name != "mobWeights" and words[0] != 0x07230203:
        raise ValueError(f"{name}: invalid SPIR-V")
    return f"constexpr uint32_t {name}[] = {{\n" + "".join(
        ",".join(f"0x{v:08x}u" for v in words[i:i+12]) + ",\n" for i in range(0, len(words), 12)
    ) + "};\n"


def read_weights(path):
    raw = Path(path).read_bytes()
    weights = struct.unpack("<16384f", raw)
    if (not all(math.isfinite(w) and abs(w) < 16 for w in weights) or
            any(abs(sum(weights[i:i+16]) - 1) > 1e-4 for i in range(0, len(weights), 16))):
        raise ValueError("Every LUT stencil must be finite and preserve constant colors")
    return emit("mobWeights", raw)


def compile_shader(compiler, root, module, entry, spv):
    options = []
    if entry in FSR31_DEFINES:
        options.append(f"-D{FSR31_DEFINES[entry]}=1")
    if root.name == "fsr31":
        options.extend(["-I", str(root / "amd")])
    if entry in ("lumaPyramid", "motionPyramid", "colorPyramid", "sceneChange"):
        options.append("-DPAPER_COHERENT_HEAP=1")
    if entry in FSR31_DEFINES or entry == "flowPyramid":
        options.extend(["-capability", "spvGroupNonUniformQuad"])
    if entry in FSR31_DEFINES or module == "optical_flow":
        # The vendor SPD function has an unreachable fallback after its HLSL branch.
        options.append("-Wno-41000")
    if entry == "searchFlow":
        options.extend(["-capability", "spvGroupNonUniform+spvGroupNonUniformArithmetic"])
    if module == "optical_flow":
        # AMD's SM6 unroll pragma and the FP32-only SPD include.
        options.extend(["-Wno-15601", "-Wno-15205"])
    subprocess.run([compiler, str(root / (module + ".slang")), "-entry", entry, "-stage", "compute",
                    "-target", "spirv", "-profile", "glsl_460",
                    "-emit-spirv-directly", "-O3", *options, "-o", str(spv)], check=True)
    return emit(entry, spv.read_bytes())


if __name__ == "__main__":
    compiler, source, output = sys.argv[1:]
    root = Path(__file__).resolve().parent
    if source == "--fsr31":
        root = root / "fsr31"
        modules = FSR31_SHADERS
        arrays = []
    else:
        modules = SHADERS
        arrays = [read_weights(source)]
    with tempfile.TemporaryDirectory(dir=Path(output).parent) as temp:
        spv = Path(temp) / "kernel.spv"
        for module, names in modules.items():
            for entry in names:
                arrays.append(compile_shader(compiler, root, module, entry, spv))
        header = Path(temp) / "shaders.inl"
        header.write_text("namespace shader {\n" + "".join(arrays) + "}\n", encoding="ascii")
        header.replace(output)
