"""Split one captured Vision GI candidate program into the six benchmark stages.

This is a source-level reproducer for the measured 32-lane compute variant.
It relies on the generated loop shape, declaration order and source comments.
No renderer code imports it. The runtime checks the original source again.
"""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import re


ORDER = ("init", "front", "shadow", "back", "closest", "finish")
# Offsets in 32-bit words times the number of pixels. Path state starts at word 32.
STATUS = "((uint*)(storePtr + 0u*count))[pixel]"
SHADOW = "((uint*)(storePtr + 16u*count))[pixel]"
RAY = "readRay139(storePtr+8u*count,pixel,count)"
HIT = "readTriangleHit139(storePtr+4u*count,pixel,count)"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def variables(lines):
    return set(re.findall(r"\bv\d+\b", "\n".join(lines)))


def writes(lines):
    return set(re.findall(r"^\s*(v\d+)(?:\.|\[|\s*=)", "\n".join(lines), re.M))


def references(lines):
    # Conservatively include generated functions with inout parameters.
    return variables(line for line in lines if "function_" in line)


def declarations(lines, indent):
    result = {}
    for line in lines:
        clean = re.sub(r"/\*.*?\*/", "", line)
        match = re.match(r"^(\s+)(\w+(?:\[\d+u?\])?)\s+(v\d+)(\[[0-9]+u?\])? = \{", clean)
        if match and len(match[1]) == indent:
            result[match[3]] = match[2] + (match[4] or "")
    return result


def fields(name, kind):
    # Keep the original component representation. The only struct crossing
    # either boundary in this capture is the 40-byte GISample.
    if kind == "structure_3962ad2eb5c211f7":
        for member in ("m0.m0", "m0.m1", "m1"):
            for k in range(3):
                yield "float", f"{name}.{member}[{k}]"
        yield "float", f"{name}.m2"
    elif kind == "TriangleHit":
        for attr in ("inst_id", "prim_id", "bary.x", "bary.y"):
            yield ("float" if attr.startswith("bary") else "uint"), f"{name}.{attr}"
    elif kind == "Ray":
        for attr in ("org_min", "dir_max"):
            for component in "xyzw":
                yield "float", f"{name}.{attr}.{component}"
    elif kind in ("float[1u]", "float[3u]"):
        for k in range(int(kind[6])):
            yield "float", f"{name}[{k}]"
    else:
        m = re.fullmatch(r"(bool|uint|float|int)([234]?)", kind)
        require(m, f"Unsupported value {name} of type {kind}")
        if m[2]:
            for component in "xyzw"[: int(m[2])]:
                yield m[1], f"{name}.{component}"
        else:
            yield kind, name


def pack(kind, expr):
    if kind == "bool":
        return f"uint({expr})"
    return expr if kind == "uint" else f"asuint({expr})"


def unpack(kind, expr):
    if kind == "bool":
        return f"({expr}!=0u)"
    return expr if kind == "uint" else f"as{kind}({expr})"


class Columns:
    """Co-locate only words that are always saved together, even at early exits."""

    def __init__(self, types, write_sets):
        groups = defaultdict(list)
        for name in sorted(set.union(*write_sets)):
            key = tuple(name in names for names in write_sets)
            groups[key].extend((name, k, v) for k, v in fields(name, types[name]))
        self.rows = [g[i : i + 4] for g in groups.values() for i in range(0, len(g), 4)]
        self.reserved = (len(self.rows) + 8) * 16
        require(self.reserved <= 2048, "State exceeds diagnostic storage")

    def save(self, names):
        result = []
        for j, row in enumerate(self.rows, 8):
            keep = [name in names for name, _, _ in row]
            if any(keep):
                require(all(keep), "Partial write to a packed state column")
                words = [pack(k, v) for _, k, v in row] + ["0u"] * (4 - len(row))
                result.append(
                    f"storeAligned<16>(((uint4*)storePtr)+{j}u*count+pixel,uint4({','.join(words)}));"
                )
        return result

    def load(self, names):
        result = []
        for j, row in enumerate(self.rows, 8):
            if not any(name in names for name, _, _ in row):
                continue
            result.append(f"{{uint4 col=loadAligned<16>(((uint4*)storePtr)+{j}u*count+pixel);")
            for (name, kind, expr), channel in zip(row, "xyzw"):
                if name in names:
                    result.append(f"{expr}={unpack(kind, 'col.' + channel)};")
            result.append("}")
        return result


# Preserve the raw load/store helpers and spelling of the measured Slang,
# including whitespace, so re-emission can be checked byte for byte.
HELPERS = """void writeRay139(uint* p,uint id,uint count,Ray r){
   ((float4*)p)[id]=r.org_min;((float4*)p)[id+count]=r.dir_max;
  }
  Ray readRay139(uint* p,uint id,uint count){
    Ray r;r.org_min=((float4*)p)[id];r.dir_max=((float4*)p)[id+count];return r;
  }
  void writeTriangleHit139(uint* p,uint id,uint count,TriangleHit t){((uint4*)p)[id]=uint4(t.inst_id,t.prim_id,asuint(t.bary));}
  TriangleHit readTriangleHit139(uint* p,uint id,uint count){
    uint4 v=((uint4*)p)[id];TriangleHit t;t.inst_id=v.x;t.prim_id=v.y;t.bary=asfloat(v.zw);return t;
  }
  """


def emit(counter, ray):
    return f"""{{
       uint mask139=WaveActiveBallot(true).x;
       uint start139=0u;
       if(WaveIsFirstLane())InterlockedAdd(error139[{counter}],countbits(mask139),start139);
       uint index139=WaveReadLaneFirst(start139)+WavePrefixCountBits(true);
       ((uint*)(storePtr + 2u*count))[index139]=pixel;
       writeRay139(storePtr+8u*count,index139,count,{ray});
    }}"""


def dequeue(counter):
    return [
        f"if(pixel>=error139[{counter}])return;",
        f"Ray pending139={RAY};",
        "pixel=((uint*)(storePtr + 2u*count))[pixel];",
    ]


def split(source, compact=True):
    lines = source.splitlines()
    for setting in ("SOFTWARE_TRACE 1", "SOFTWARE_CLIPMAP 1", "WORKGROUP_X 32", "WORKGROUP_Y 1", "WORKGROUP_Z 1"):
        require(f"#define OC_{setting}" in lines, f"Expected OC_{setting}")
    require("/* ReSTIR GI shared PT initial candidates */" in source, "Unexpected program")
    require(source.count("oc_trace_") == 2, "Expected exactly two trace sites")

    def unique(text):
        positions = [j for j, line in enumerate(lines) if text in line]
        require(len(positions) == 1, f"Expected one occurrence of {text}")
        return positions[0]

    def first(start, pattern):
        regex = re.compile(pattern)
        for j in range(start, len(lines)):
            if regex.match(lines[j]):
                return j
        raise ValueError(f"Missing generated block {pattern}")

    main = unique("void main(uint3 oc_dispatch_thread_id")
    header = first(main, r"    \w+\s+v\d+\s+=\s+\{")
    begin = first(header, r"    for \(;\(")
    closest_call = unique(" = oc_trace_closest(")
    shadow_call = unique(" = oc_trace_occlusion(")
    cut = unique("/* sample bsdf */")
    end = first(shadow_call, r"    \};")
    start = first(header, r"^\s*v\d+[\[. ]")
    inner = first(begin + 1, r"^\s*v\d+[\[. ]")
    require(start < begin < inner < closest_call < shadow_call < cut < end, "Unexpected GI loop")
    require(lines[-1].strip() == "}", "Unexpected epilogue")
    exits = [lines[j + 1].strip() for j in range(inner, end)
             if "/* break:" in lines[j] and "integrator.cpp," in lines[j]]
    require(exits == ["break;", "continue;", "break;", "break;"], "Unexpected path exits")
    require(not any("return;" in line for line in lines[start:end]), "Early return")
    body = "\n".join(lines[main:])
    for op in ("GroupMemoryBarrier", "WaveActive", "Interlocked", "GroupSync"):
        require(op not in body, f"Cannot split across {op}")

    def query(j, op):
        match = re.fullmatch(rf"\s*(v\d+) = oc_trace_{op}\((\w+),(v\d+)\);", lines[j])
        require(match, f"Unexpected {op} invocation")
        return match.groups()

    hit, accel, ray = query(closest_call, "closest")
    flag, other, shadow_ray = query(shadow_call, "occlusion")
    copied = re.fullmatch(rf"\s*(v\d+) = {flag};", lines[shadow_call + 1])
    loop = re.search(r"for \(;\((\w+) < (\w+)\);", lines[begin])
    require(loop and copied and accel == other, "Unexpected loop or shadow copy")
    require(shadow_call + 3 == cut and lines[shadow_call + 2].strip() == "};", "Unexpected shadow branch")
    counter, limit = loop.groups()
    occluded = copied[1]

    outer_decl, inner_decl = lines[header:start], lines[begin + 1 : inner]
    for line in outer_decl + inner_decl:
        require(not line.strip() or (" = " in line and line.endswith(";")), "Unexpected declaration")
    before = lines[header:begin]
    head, tail, post = lines[begin + 1 : cut], lines[cut:end], lines[end + 1 :]
    outer = declarations(before, 4)
    local = declarations(head, 8)
    types = outer | local
    head_refs, tail_refs = references(head), references(tail)
    live = variables(head + tail + post + [lines[begin]]) & outer.keys()
    live &= writes(before) | writes(head) | writes(tail)
    live |= (head_refs | tail_refs) & outer.keys() & (writes(before) | writes(head))
    cross = variables(tail) & local.keys() & writes(head)
    require({counter, limit, ray} <= live and occluded in cross, "Missing path state")
    cross.remove(occluded)  # Shadow result has a dedicated slot.
    front_out = (writes(head) | head_refs) & live
    back_out = ((writes(tail) | tail_refs) & live) | {counter}
    finish_in = variables(post) & live
    front_in = (variables(lines[inner:cut]) & live) | front_out | {counter, limit}
    back_in = (variables(tail) & live) | back_out | {counter, limit}
    columns = Columns(types, [
        live, front_out | cross, back_out, front_out & finish_in, back_out & finish_in,
        front_out | {counter}, front_out | back_out, (front_out | back_out) & finish_in,
    ])

    def status(value):
        return f"{STATUS}={value};"

    def read_ray():
        return [f"Ray {ray};"] + columns.load({ray})

    more = f"{counter}<{limit}"
    has_next = f"uint({more})"

    def part(first_line, last_line, written):
        # Only rewrite exits belonging to the outer path loop. Keep nested
        # material switches and loops as emitted by Horizon.
        result = []
        for j in range(first_line, last_line):
            line, previous = lines[j], lines[j - 1]
            outer_exit = "/* break:" in previous and "integrator.cpp," in previous
            if outer_exit and line.strip() == "break;":
                result += ["{"] + columns.save(written & finish_in) + [status("0u"), "return;}"]
            elif outer_exit and line.strip() == "continue;":
                result += ["{", counter + "+=1;"] + columns.save(written | {counter})
                result += [status(f"({more})?4u:0u" if compact else has_next), "return;}"]
            elif j == closest_call:
                result.append(f"{hit}={HIT};")
            elif j == shadow_call:
                payload = (f"unsent139={shadow_ray};" if compact
                           else f"writeRay139(storePtr+8u*count,pixel,count,{shadow_ray});")
                result += ["issued139=true;", payload, f"{flag}=false;"]
            else:
                result.append(line)
        return result

    # Status 0 is finished, 1 resumes at the front, 2/3 at the back
    # without/with a shadow result. 4 is a continue that still needs a ray.
    init = before + columns.save(live) + [status(has_next)]
    read_status = f"uint part139={STATUS};"
    front = [read_status, "if(part139!=1u)return;"]
    back = [read_status, "if(part139<2u)return;"]
    if compact:
        # Only the opposite producer may clear the previous queue counter.
        init.append("if(pixel==0u){error139[8]=0u;error139[9]=0u;}")
        front = ["if(pixel==0u)error139[8]=0u;", read_status, "Ray unsent139;", front[1]]
        resume = "if(part139==4u){" + "".join(read_ray()) + status("1u") + emit(8, ray) + "return;}"
        back = ["if(pixel==0u)error139[9]=0u;", read_status, resume, back[1]]
    front += outer_decl + inner_decl + columns.load(front_in) + ["bool issued139=false;"]
    front += part(inner, cut, front_out) + columns.save(front_out) + columns.save(cross)
    front += [status("2u+uint(issued139)")]
    back += outer_decl + inner_decl + columns.load(back_in) + columns.load(cross)
    back += [f"{occluded}=part139==3u && {SHADOW}!=0u;"]
    back += part(cut, end, back_out) + [counter + "+=1;"] + columns.save(back_out) + [status(has_next)]
    if compact:
        front.append("if(issued139)" + emit(9, "unsent139"))
        back.append(f"if({more})" + emit(8, ray))
        shadow, closest = dequeue(9), dequeue(8)
    else:
        shadow = [f"if({STATUS}!=3u)return;"]
        closest = [f"if({STATUS}!=1u)return;"] + read_ray()
    shadow += [
        f"bool answer=oc_trace_occlusion({accel},{'pending139' if compact else RAY});",
        f"{SHADOW}=uint(answer);",
    ]
    closest += [
        f"TriangleHit answer=oc_trace_closest({accel},{'pending139' if compact else ray});",
        "writeTriangleHit139(storePtr+4u*count,pixel,count,answer);",
    ]
    finish = [f"if({STATUS}!=0u){{ uint p;InterlockedAdd(error139[0],1u,p); }}"]
    finish += outer_decl + columns.load(finish_in) + post[:-1]
    prefix = lines[:header] + [
        f"    OCGridScene diag139=*((OCGridScene*){accel});",
        "    uint* storePtr=((uint*)diag139.tab139)+1024u;",
        "    uint count=diag139.n139;",
        "    uint pixel=d_idx.x+d_idx.y*d_dim.x;",
        "    uint* error139=((uint*)diag139.tab139);",
    ]
    marker = '[shader("compute")]'
    require(source.count(marker) == 1, "Expected a single compute entry point")
    programs = []
    for stage in (init, front, shadow, back, closest, finish):
        text = "\n".join(prefix + stage + ["}", ""])
        programs.append(text.replace(marker, HELPERS + marker))
    return programs, columns.reserved


def generate(src: Path, folder: Path, compact=True):
    source = src.read_text(encoding="utf-8")
    programs, capacity = split(source, compact)
    folder.mkdir(parents=True, exist_ok=False)
    for i, text in enumerate(programs):
        (folder / f"stage{i}.slang").write_text(text, encoding="utf-8", newline="\n")
    info = dict(order=ORDER, reserved=capacity, mode="colcompact" if compact else "colall")
    (folder / "info.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    # The runtime only consumes a directory once its original source is present.
    (folder / "expected.slang").write_text(source, encoding="utf-8", newline="\n")
    return info


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Complete exported GI compute source")
    parser.add_argument("output", type=Path, help="New output directory")
    parser.add_argument("--keep-slots", action="store_true", help="Disable query compaction")
    args = parser.parse_args()
    try:
        print(json.dumps(generate(args.source, args.output, not args.keep_slots)))
    except (OSError, ValueError) as error:
        parser.error(str(error))
