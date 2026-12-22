"""Build a deterministic, private Mechanics SPIR-V source file from a fresh Horizon cache."""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def read_module(path):
    """Check the offline compiler's fixed compute interface and instruction boundaries."""
    data = path.read_bytes()
    if not re.fullmatch(r"[a-zA-Z0-9_]+\.spv", path.name) or len(data) < 20 or len(data) % 4:
        raise ValueError(f"Invalid SPIR-V output: {path.name}")
    words = struct.unpack(f"<{len(data) // 4}I", data)
    magic, version, _, bound, schema = words[:5]
    if magic != 0x07230203 or version != 0x00010500 or schema:
        raise ValueError(f"Expected SPIR-V 1.5: {path.name}")

    # Horizon requests one GLCompute entry named main. MechanicsKernel fixes
    # its local size. Check the function itself too, since a truncated cache
    # file can still contain the entire entry-point declaration.
    entry = local_size = function = None
    complete = set()
    i = 5
    while i < len(words):
        count, op = words[i] >> 16, words[i] & 0xffff
        if not count or i + count > len(words):
            raise ValueError(f"Invalid instruction at word {i}: {path.name}")
        if op == 15:  # OpEntryPoint
            if (entry is not None or count < 5 or words[i + 1] != 5 or
                    data[(i + 3) * 4:(i + 5) * 4] != b"main\0\0\0\0"):
                raise ValueError(f"Expected a single compute entry named main: {path.name}")
            entry = words[i + 2]
        elif op == 16 and count >= 3 and words[i + 2] == 17:  # OpExecutionMode LocalSize
            if local_size is not None or words[i + 3:i + count] != (64, 1, 1):
                raise ValueError(f"Expected local size 64x1x1: {path.name}")
            local_size = words[i + 1]
        elif op == 54:  # OpFunction
            if function is not None or count != 5:
                raise ValueError(f"Invalid function: {path.name}")
            function = words[i + 2]
        elif op == 56:  # OpFunctionEnd
            if function is None or count != 1:
                raise ValueError(f"Invalid function end: {path.name}")
            complete.add(function)
            function = None
        i += count
    if not entry or entry >= bound or entry != local_size or entry not in complete or function is not None:
        raise ValueError(f"Incomplete compute entry: {path.name}")
    return words


def emit(folder, out):
    modules = sorted(folder.glob("*.spv"))
    sources = {p.stem for p in folder.glob("*.slang")}
    if not modules or {p.stem for p in modules} != sources:
        raise ValueError("Incomplete Mechanics shader output")
    checked = [(module, read_module(module)) for module in modules]
    for module, words in checked:
        out.write('    {\n        static constexpr std::uint32_t words[] = {\n')
        for offset in range(0, len(words), 16):
            out.write("            " + "".join(f"0x{w:x}," for w in words[offset:offset + 16]) + "\n")
        out.write('        };\n        publish("' + module.name + '", words);\n    }\n')
    print(f"Embedded {len(modules)} Mechanics compute modules")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compiler", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    # Never copy artifacts from the developer's executable cache. The build
    # tree may be shared between configurations or concurrent builds.
    with tempfile.TemporaryDirectory(dir=args.output.parent.resolve()) as temp:
        root = Path(temp)
        env = {k: v for k, v in os.environ.items() if not k.startswith("OC_")}
        subprocess.run([args.compiler.resolve(), root], check=True, env=env)
        # The translation unit itself is the build output. An indirectly
        # included blob can go stale with localized MSVC /showIncludes.
        template = Path(__file__).with_name("gpu_shader_cache.cpp.in").read_text(encoding="utf-8")
        prefix, marker, suffix = template.partition("// @embedded_modules@")
        if not marker:
            raise ValueError("Missing shader pack insertion point")
        generated = root / "modules.cpp"
        with generated.open("w", encoding="ascii", newline="\n") as out:
            out.write(prefix)
            emit(root / "slang_cache", out)
            out.write(suffix)
        generated.replace(args.output)


if __name__ == "__main__":
    main()
