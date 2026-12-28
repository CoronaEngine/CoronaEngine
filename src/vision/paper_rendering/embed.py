"""Build-time Slang -> SPIR-V. Keep deployment self-contained and validate the LUT."""
from pathlib import Path
from contextlib import contextmanager
import ctypes as ct
import math
import struct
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


@contextmanager
def slang_compiler(library):
    lib = ct.CDLL(library)

    def bind(name, result, *args):
        function = getattr(lib, name)
        function.restype = result
        function.argtypes = args
        return function

    handle = ct.c_void_p
    create_session = bind("spCreateSession", handle, ct.c_char_p)
    destroy_session = bind("spDestroySession", None, handle)
    create_request = bind("spCreateCompileRequest", handle, handle)
    destroy_request = bind("spDestroyCompileRequest", None, handle)
    set_args = bind("spProcessCommandLineArguments", ct.c_int, handle, ct.POINTER(ct.c_char_p), ct.c_int)
    compile_request = bind("spCompile", ct.c_int, handle)
    diagnostics = bind("spGetDiagnosticOutput", ct.c_char_p, handle)
    get_code = bind("spGetCompileRequestCode", handle, handle, ct.POINTER(ct.c_size_t))

    def compile_spirv(path, entry, options):
        args = [str(path), "-entry", entry, "-stage", "compute", "-target", "spirv",
                "-profile", "glsl_460", "-emit-spirv-directly", "-O3", *options]
        request = create_request(session)
        if not request:
            raise RuntimeError("Slang could not create a compile request")
        try:
            argv = (ct.c_char_p * len(args))(*(arg.encode("utf-8") for arg in args))
            result = set_args(request, argv, len(args))
            if result >= 0:
                result = compile_request(request)
            message = diagnostics(request)
            if message:
                sys.stderr.write(message.decode("utf-8", errors="replace"))
            if result < 0:
                raise RuntimeError(f"Slang failed to compile {path} ({entry})")
            size = ct.c_size_t()
            data = get_code(request, ct.byref(size))
            if not data or not size.value:
                raise RuntimeError(f"Slang returned no SPIR-V for {entry}")
            return ct.string_at(data, size.value)
        finally:
            destroy_request(request)

    session = create_session(None)
    if not session:
        raise RuntimeError(f"Could not start Slang from {library}")
    try:
        yield compile_spirv
    finally:
        destroy_session(session)


def compile_shader(compiler, root, module, entry):
    options = []
    if entry in FSR31_DEFINES:
        options.append(f"-D{FSR31_DEFINES[entry]}=1")
    if root.name == "fsr31":
        options.extend(["-I", str(root / "amd")])
    if entry in ("lumaPyramid", "motionPyramid", "colorPyramid", "sceneChange"):
        options.append("-DPAPER_COHERENT_HEAP=1")
    if entry in FSR31_DEFINES or module == "optical_flow":
        # The vendor SPD function has an unreachable fallback after its HLSL branch.
        options.append("-Wno-41000")
    if module == "optical_flow":
        # AMD's SM6 unroll pragma and the FP32-only SPD include.
        options.extend(["-Wno-15601", "-Wno-15205"])
    return emit(entry, compiler(root / (module + ".slang"), entry, options))


if __name__ == "__main__":
    library, source, output = sys.argv[1:]
    root = Path(__file__).resolve().parent
    if source == "--fsr31":
        root = root / "fsr31"
        modules = FSR31_SHADERS
        arrays = []
    else:
        modules = SHADERS
        arrays = [read_weights(source)]
    with slang_compiler(library) as compiler:
        for module, names in modules.items():
            for entry in names:
                arrays.append(compile_shader(compiler, root, module, entry))
    with tempfile.TemporaryDirectory(dir=Path(output).parent) as temp:
        header = Path(temp) / "shaders.inl"
        header.write_text("namespace shader {\n" + "".join(arrays) + "}\n", encoding="ascii")
        header.replace(output)
