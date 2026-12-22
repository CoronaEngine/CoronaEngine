"""Compile one engine shader and check the interface of the emitted SPIR-V."""
from __future__ import annotations

import argparse
from collections import defaultdict
import difflib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def literal(words: tuple[int, ...]) -> str:
    return struct.pack(f"<{len(words)}I", *words).split(b"\0", 1)[0].decode("utf-8")


def reflect(words: tuple[int, ...], grammar: dict, entry: str, stage: str, profile: str) -> dict:
    """Extract the engine's Vulkan interface using the pinned Khronos grammar.

    Resolve IDs to names, types and slots so changes to the instruction order
    and temporary registers do not affect the checked layout.
    """
    if len(words) < 5 or words[0] != 0x07230203 or words[4] != 0:
        raise ValueError("Invalid SPIR-V module header")
    actual = f"spirv_{words[1] >> 16}_{(words[1] >> 8) & 255}"
    if actual != profile:
        raise ValueError(f"Expected profile {profile}, got {actual}")

    ops = {op["opcode"]: op["opname"] for op in grammar["instructions"]}
    enums = {
        kind["kind"]: {e["value"]: e["enumerant"] for e in kind["enumerants"]}
        for kind in grammar["operand_kinds"] if "enumerants" in kind
    }
    names, types, constants = {}, {}, {}
    decorations = defaultdict(dict)
    variables, entries, modes, capabilities, extensions = [], [], [], [], []
    index = 5
    while index < len(words):
        size = words[index] >> 16
        if size == 0 or index + size > len(words):
            raise ValueError(f"Invalid SPIR-V instruction at word {index}")
        op = ops[words[index] & 0xFFFF]
        args = words[index + 1:index + size]
        index += size
        if op == "OpCapability":
            capabilities.append(enums["Capability"][args[0]])
        elif op == "OpExtension":
            extensions.append(literal(args))
        elif op == "OpEntryPoint":
            entries.append((enums["ExecutionModel"][args[0]], literal(args[2:])))
        elif op in ("OpExecutionMode", "OpExecutionModeId"):
            modes.append((enums["ExecutionMode"][args[1]], args[2:]))
        elif op == "OpName":
            names[args[0]] = literal(args[1:])
        elif op == "OpMemberName":
            names[args[:2]] = literal(args[2:])
        elif op in ("OpDecorate", "OpMemberDecorate"):
            target, rest = (args[0], args[1:]) if op == "OpDecorate" else (args[:2], args[2:])
            decorations[target][enums["Decoration"][rest[0]]] = rest[1] if len(rest) > 1 else True
        elif op.startswith("OpType"):
            types[args[0]] = (op, args[1:])
        elif op == "OpConstant":
            constants[args[1]] = args[2]
        elif op == "OpVariable":
            variables.append(args[:3])

    model = {"compute": "GLCompute", "vertex": "Vertex", "fragment": "Fragment"}[stage]
    if entries != [(model, entry)]:
        raise ValueError(f"Expected a single {model} entry {entry}, got {entries}")

    def type_name(id_: int) -> str:
        op, params = types[id_]
        if op == "OpTypeInt":
            return ("i" if params[1] else "u") + str(params[0])
        if op == "OpTypeFloat":
            return f"f{params[0]}"
        if op in ("OpTypeVector", "OpTypeMatrix"):
            return f"{type_name(params[0])}x{params[1]}"
        if op == "OpTypePointer":
            return f"{type_name(params[1])}*"
        if op == "OpTypeStruct":
            return names[id_]
        if op in ("OpTypeArray", "OpTypeRuntimeArray"):
            count = constants[params[1]] if op == "OpTypeArray" else ""
            stride = decorations[id_].get("ArrayStride")
            return f"{type_name(params[0])}[{count}]" + (f" stride={stride}" if stride else "")
        if op == "OpTypeSampledImage":
            return f"combined({type_name(params[0])})"
        if op == "OpTypeImage":
            scalar, dim, depth, arrayed, ms, sampled, fmt = params[:7]
            shape = enums["Dim"][dim] + ("Array" if arrayed else "") + ("MS" if ms else "")
            usage = ("unknown", "sampled", "storage")[sampled]
            return f"{usage}{shape}<{type_name(scalar)},{enums['ImageFormat'][fmt]},depth={depth}>"
        if op in ("OpTypeSampler", "OpTypeBool", "OpTypeAccelerationStructureKHR"):
            return op.removeprefix("OpType")
        raise ValueError(f"Unsupported SPIR-V interface type {op}")

    layout = dict(entry=entry, stage=stage, profile=profile, capabilities=sorted(capabilities),
                  extensions=sorted(extensions), descriptors={}, inputs={}, outputs={}, blocks={})
    if stage == "compute":
        for mode, params in modes:
            if mode == "LocalSize":
                layout["local_size"] = list(params)
            elif mode == "LocalSizeId":
                layout["local_size"] = [constants[i] for i in params]
        if len(layout.get("local_size", [])) != 3 or min(layout["local_size"]) == 0:
            raise ValueError("A fixed, positive compute workgroup size is required")

    for pointer, var, storage in variables:
        kind = enums["StorageClass"][storage]
        flags = decorations[var]
        if kind in ("Input", "Output"):
            if "BuiltIn" in flags:
                slot = enums["BuiltIn"][flags["BuiltIn"]]
            else:
                slot = f"location {flags['Location']}"
            layout[kind.lower() + "s"][slot] = type_name(types[pointer][1][1])
        elif kind == "PushConstant":
            layout["push_constant"] = type_name(types[pointer][1][1])
        elif kind in ("Uniform", "UniformConstant", "StorageBuffer"):
            descriptor = dict(set=flags["DescriptorSet"], binding=flags["Binding"], storage=kind,
                              type=type_name(types[pointer][1][1]))
            for flag in ("NonWritable", "NonReadable"):
                if flag in flags:
                    descriptor[flag] = True
            layout["descriptors"][names[var]] = descriptor

    for id_, (op, fields) in types.items():
        if op == "OpTypeStruct" and "Offset" in decorations[id_, 0]:
            block = {}
            for i, field in enumerate(fields):
                key = (id_, i)
                flags = decorations[key]
                member = dict(offset=flags["Offset"], type=type_name(field))
                for flag in ("RowMajor", "ColMajor", "MatrixStride"):
                    if flag in flags:
                        member[flag] = flags[flag]
                block[names.get(key, str(i))] = member
            layout["blocks"][names[id_]] = block
    return layout


def header(symbol: str, words: tuple[int, ...]) -> str:
    lines = [
        "#pragma once", "#include <array>", "#include <cstdint>", "",
        "namespace Corona::Spirv {",
        f"inline constexpr std::array<std::uint32_t, {len(words)}> {symbol} = {{",
    ]
    for i in range(0, len(words), 8):
        lines.append("    " + ", ".join(f"0x{w:08x}u" for w in words[i:i + 8]) + ",")
    return "\n".join([*lines, "};", "} // namespace Corona::Spirv", ""])


def fix_depfile(depfile: Path, output: Path) -> None:
    # Slang escapes Windows drive letters and backslashes. CMake's DEPFILE
    # transformer expects forward slashes and an unescaped drive prefix.
    _, _, dependencies = depfile.read_text(encoding="utf-8").partition(": ")
    if not dependencies.strip():
        raise ValueError(f"Slang generated an empty or malformed depfile: {depfile}")
    if os.name == "nt":
        dependencies = dependencies.replace("\\\\", "/").replace("\\:", ":")
    target = output.as_posix().replace("$", "$$").replace("#", "\\#").replace(" ", "\\ ")
    depfile.write_text(f"{target}: {dependencies}", encoding="utf-8", newline="\n")


def compile_shader(args: argparse.Namespace) -> None:
    args.output.parent.mkdir(parents=True, exist_ok=True)
    # Publish only after all checks pass. A failed compile must not leave a new
    # header or overwrite the last successfully checked layout.
    with tempfile.TemporaryDirectory(dir=args.output.parent) as directory:
        stem = Path(directory) / args.output.name
        spv = stem.with_suffix(".spv")
        depfile = stem.with_suffix(".d")
        command = [
            args.slangc, "-lang", args.language, args.source, "-entry", args.entry,
            "-stage", args.stage, "-target", "spirv", "-profile", args.profile,
            "-emit-spirv-directly", "-fvk-use-entrypoint-name", "-depfile", depfile, "-o", spv,
        ]
        for path in args.include:
            command.extend(["-I", path])
        subprocess.run(command, check=True)
        if args.validator:
            subprocess.run([args.validator, "--target-env", "vulkan1.3", spv], check=True)
        if args.disassembler:
            subprocess.run([args.disassembler, spv, "-o", stem.with_suffix(".spvasm")], check=True)
        data = spv.read_bytes()
        words = struct.unpack(f"<{len(data) // 4}I", data)
        grammar = json.loads(args.grammar.read_text(encoding="utf-8"))
        layout = reflect(words, grammar, args.entry, args.stage, args.profile)
        actual = json.dumps(layout, sort_keys=True, indent=2) + "\n"
        if args.layout:
            expected = json.loads(args.layout.read_text(encoding="utf-8"))
            if expected != layout:
                diff = difflib.unified_diff(
                    (json.dumps(expected, sort_keys=True, indent=2) + "\n").splitlines(True),
                    actual.splitlines(True), str(args.layout), str(args.source))
                raise ValueError("SPIR-V layout mismatch\n" + "".join(diff))
        stem.with_suffix(".json").write_text(actual, encoding="utf-8", newline="\n")
        stem.with_suffix(".hpp").write_text(header(stem.name, words), encoding="utf-8", newline="\n")
        fix_depfile(depfile, args.output.with_suffix(".spv"))
        for file in stem.parent.glob(stem.name + ".*"):
            file.replace(args.output.parent / file.name)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("slangc", "source", "output", "grammar"):
        parser.add_argument("--" + arg, type=Path, required=True)
    for arg in ("language", "stage", "entry", "profile"):
        parser.add_argument("--" + arg, required=True)
    parser.add_argument("--include", type=Path, action="append", default=[])
    parser.add_argument("--layout", type=Path)
    parser.add_argument("--validator", type=Path)
    parser.add_argument("--disassembler", type=Path)
    args = parser.parse_args()
    try:
        compile_shader(args)
    except (OSError, subprocess.CalledProcessError, ValueError, struct.error, LookupError) as error:
        print(f"{args.source}: SPIR-V compilation failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
