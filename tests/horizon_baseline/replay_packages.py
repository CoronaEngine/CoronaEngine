"""Exercise the Windows Editor and Player bundles using a private copy of P0 WolfDemo.

Pass trusted, locally built CPack ZIPs or the two P0 rollback directories.
A fresh output directory keeps installed products and project sources untouched.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import stat
import struct
import subprocess
import sys
import time
import zipfile

from install_rollback import check_manifest


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def project_files(project):
    return {f.relative_to(project).as_posix(): digest(f) for f in project.rglob("*") if f.is_file()}


def isolated_env(out):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("CORONA_", "CONDA_", "PYTHON", "VISION_", "VK_"))}
    for key in ("LOCALAPPDATA", "APPDATA", "TEMP", "TMP", "USERPROFILE", "CORONA_GAME_USER_DIR"):
        d = out / key
        d.mkdir(exist_ok=True, parents=True)
        env[key] = str(d)
    system = Path(os.environ["SystemRoot"])
    env.update(PATH=os.pathsep.join([str(system), str(system / "System32")]),
               PYTHONDONTWRITEBYTECODE="1")
    return env


def check_editor_bridge(dest, wd):
    # Use an isolated consumer process so neither version's dependencies survive a rollback.
    probe = """\
import ctypes
import os
from pathlib import Path
import sys
path = Path(sys.argv[1])
with os.add_dll_directory(str(path.parent)):
    api = ctypes.CDLL(str(path))
    class EnginePrefix(ctypes.Structure):
        _fields_ = [
            ("size", ctypes.c_uint32), ("version", ctypes.c_uint32),
            ("reflection", ctypes.c_void_p), ("status_string", ctypes.c_void_p),
            ("last_error", ctypes.c_void_p), ("defaults", ctypes.c_void_p),
            ("initialize", ctypes.c_void_p), ("shutdown", ctypes.c_void_p),
            ("initialized", ctypes.CFUNCTYPE(ctypes.c_uint8)),
        ]
    api.get_engine_api.argtypes = [ctypes.c_uint32]
    api.get_engine_api.restype = ctypes.POINTER(EnginePrefix)
    table = api.get_engine_api(4)
    if not table or table.contents.size < ctypes.sizeof(EnginePrefix):
        raise RuntimeError("Editor bridge ABI v4 unavailable")
    if table.contents.version != 4 or not table.contents.reflection or table.contents.initialized():
        raise RuntimeError("Unexpected editor bridge ABI or engine state")
"""
    subprocess.run([sys.executable, "-IBc", probe, dest / "corona_python_bridge.dll"],
                   cwd=wd, env=isolated_env(wd), timeout=45, check=True)


def stage(src, dest, role):
    if src.is_file():
        dest.mkdir()
        # Windows CPack uses the local code page for legacy ZIP entries. UTF-8
        # entries still take precedence when the corresponding ZIP flag is set.
        with zipfile.ZipFile(src, metadata_encoding="mbcs") as z:
            z.extractall(dest)
    else:
        shutil.copytree(src, dest)
    manifest = "manifest.json" if role == "editor" else "runtime-manifest.json"
    check_manifest(dest, manifest)
    bundle = json.loads((dest / manifest).read_text(encoding="utf-8"))
    files = {r["path"] for r in bundle["files"]}
    required = {"corona_engine.exe", "corona-gpu-runtime.dll", "libcef.dll", "slang.dll",
                "CabbageEditor/main.py", "vision-integrator-ReSTIR.dll", "vision-integrator-pt.dll",
                "vision-denoiser-ReBLUR.dll", "slang/slang_device_math.slang",
                "slang/slang_device_resource.slang", "slang/slang_software_bvh.slang",
                "slang/tinybvh_cwbvh.slang"}
    if role == "editor":
        required.update({"CabbageEditor/Frontend/dist/index.html", "corona_python_bridge.dll"})
    else:
        required.add("web/index.html")
    if required - files:
        raise ValueError(f"Missing {required - files}")
    extras = ["README-运行说明.txt"]
    if role == "editor":
        extras.append("启动 Corona Engine.cmd")
    for name in extras:
        if not (dest / name).is_file():
            raise ValueError(f"Missing package document or launcher: {name}")
    if any(".cache-horizon-edsl/" in f or "node_modules/" in f for f in files):
        raise ValueError("Unexpected local cache or node_modules in package")
    wd = dest.parent / (role + "-wd")
    wd.mkdir()
    if role == "editor":
        check_editor_bridge(dest, wd)
    proc = subprocess.run([dest / "corona_engine.exe", "--game"], cwd=wd, env=isolated_env(wd),
                          capture_output=True, timeout=30)
    if proc.returncode != 1 or b"--game requires a project directory" not in proc.stderr:
        raise RuntimeError((proc.returncode, proc.stderr))
    return {"revision": bundle["revision"], "bytes": bundle["payload_bytes"], "files": len(files),
            "empty_game": proc.returncode, "runtime": digest(dest / "corona-gpu-runtime.dll"),
            "host": digest(dest / "corona_engine.exe"), "zip": digest(src) if src.is_file() else None}


def launch(cmd, out):
    start = time.monotonic()
    with (out / "stdout.log").open("wb") as log:
        with subprocess.Popen(cmd, env=isolated_env(out), cwd=out, stdout=log, stderr=subprocess.STDOUT,
                              creationflags=subprocess.CREATE_NEW_PROCESS_GROUP) as child:
            try:
                code = child.wait(timeout=480)
            except subprocess.TimeoutExpired:
                child.send_signal(signal.CTRL_BREAK_EVENT)
                try:
                    child.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    child.kill()
                raise
    if code:
        raise RuntimeError(f"{cmd[0]} exited with {code}, see {out / 'stdout.log'}")
    return time.monotonic() - start


def cache_activity(log):
    # Preparation threads can interleave. Attribute lookups by kernel ID, not log order.
    names = set(re.findall(r"task function (kernel__[a-f0-9]+) mechanics-\S+ generated start", log))
    events = re.findall(r"shader SPIR-V cache (hit|miss): (kernel__[a-f0-9]+)_", log)
    return {"named_mechanics_kernels": len(names),
            "mechanics_hits": sum(kind == "hit" and key in names for kind, key in events),
            "mechanics_misses": sum(kind == "miss" and key in names for kind, key in events),
            "other_misses": sum(kind == "miss" and key not in names for kind, key in events)}


def replay(dest, role, source, out):
    out.mkdir()
    project = out / "wolf"
    shutil.copytree(source, project)
    probe = Path(__file__).with_name("package_probe.js").read_text(encoding="utf-8")
    script = f'const role="{role}";\n' + probe
    cmd = [dest / "corona_engine.exe"]
    if role == "player":
        # Share the HUD's request / result pump. Two separate pumps consume one another's messages.
        page = project / "ui/index.html"
        original = page.read_text(encoding="utf-8")
        marker = "setInterval(pump, 50);"
        if original.count(marker) != 1:
            raise ValueError("Expected the P0 WolfDemo HUD")
        page.write_text(original.replace(marker, marker + "\n" + script), encoding="utf-8")
        for item in project.rglob("*"):
            if item.is_file():
                item.chmod(stat.S_IREAD)
        cmd.extend(["--game", project])
    else:
        # Exercise the packaged host's CEF bridge without driving native file dialogs.
        script = f"const project={json.dumps(project.as_posix())};\n" + script
        page = dest / "CabbageEditor/Frontend/dist/index.html"
        original = page.read_bytes()
        page.write_text("<!doctype html><html><body><script>" + script + "</script></body></html>",
                        encoding="utf-8")
    before = project_files(project)
    try:
        elapsed = launch(cmd, out)
    finally:
        if role == "editor":
            page.write_bytes(original)
    after = project_files(project)
    log = (out / "stdout.log").read_text(encoding="utf-8", errors="replace")
    common = ("Engine shutdown complete", "ReSTIR DI native route active", "event=python.interpreter.packaged",
              "CEF: Resource directory:", "Wolf.fbx")
    if "P7 failed" in log or any(marker not in log for marker in common):
        raise ValueError(f"Unexpected renderer or shutdown state in {out}")
    if role == "player":
        if before != after or not (out / "CORONA_GAME_USER_DIR/save.json").is_file():
            raise ValueError("Changed project or missing game save")
        required = ("event=game.started", "event=game.saved", "event=game.loaded", "event=game.quit")
    else:
        if before == after or log.count("editor.signal.taken name=project.open") < 2:
            raise ValueError("Expected project save and reopen")
        ui = json.loads((project / "ui/ui.json").read_text(encoding="utf-8"))
        if ui["generated"]["sha256"] != digest(project / "ui/index.html"):
            raise ValueError("Saved UI page differs from its recorded hash")
        required = ("editor.signal.taken name=project.save", "editor.signal.taken name=project.close",
                    "event=ui.saved", "editor.signal.taken name=ui.load")
    if any(msg not in log for msg in required):
        raise ValueError(f"Missing expected signals in {out}")
    image = out / "p7.png"
    with image.open("rb") as stream:
        header = stream.read(24)
    if not header.startswith(b"\x89PNG\r\n\x1a\n") or not (out / "p7-timings.csv").is_file():
        raise ValueError("Missing or invalid screenshot")
    return {"elapsed": elapsed, "before": before, "after": after, "screenshot": digest(image),
            "shader_cache": cache_activity(log),
            "size": list(struct.unpack(">II", header[16:24])), "retries": log.count("P7 capture retry")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("project", "editor", "player", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--stage-only", action="store_true")
    parser.add_argument("--reference", type=Path, help="Previous run with the same WolfDemo and test script")
    args = parser.parse_args()
    if args.stage_only and args.reference:
        parser.error("--reference requires a full replay")
    root = args.out.resolve()
    root.mkdir(parents=True)
    roles = ("player", "editor")
    report = {role: stage(getattr(args, role), root / role, role) for role in roles}
    for key in ("revision", "host", "runtime"):
        if report["editor"][key] != report["player"][key]:
            raise ValueError(f"Editor / Player mismatch in {key}")
    (root / "stage.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if not args.stage_only:
        for role in roles:
            out = root / (role + "-run")
            print(f"Replaying {role} in {out}", flush=True)
            checks = replay(root / role, role, args.project.resolve(), out)
            (out / "probe.json").write_text(json.dumps(checks, indent=2) + "\n", encoding="utf-8")
            if args.reference:
                reference = args.reference / out.name
                baseline = json.loads((reference / "probe.json").read_text(encoding="utf-8"))
                for key in ("before", "after", "size"):
                    if checks[key] != baseline[key]:
                        raise ValueError(f"{role} differs from reference in {key}")
                if role == "player":
                    data = Path("CORONA_GAME_USER_DIR/save.json")
                    if (reference / data).read_bytes() != (out / data).read_bytes():
                        raise ValueError("Game save differs from reference")


if __name__ == "__main__":
    main()
