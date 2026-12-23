"""Verify the Windows P7 package and P0 rollback with the same C and C++ hosts."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

SDK_TESTS = Path(__file__).resolve().parents[1] / "sdk"


def inspect_package(prefix, out):
    header = (prefix / "include/CoronaEngineC.h").read_bytes()
    dll = prefix / "bin/corona_sdk.dll"
    table = subprocess.check_output(["dumpbin", "/nologo", "/exports", dll])
    (out / "exports.txt").write_bytes(table)
    symbols = re.findall(rb"^ +(\d+) +[0-9A-F]+ +[0-9A-F]+ +(\S+)", table, re.M)
    exports = [(int(number), name.decode("ascii")) for number, name in symbols]
    if len(exports) != 121 or not all(name.startswith("ce_") for _, name in exports):
        raise ValueError(f"Expected 121 C API symbols in {dll}")
    return {"header_sha256": hashlib.sha256(header).hexdigest(),
            "exports": exports, "dll_sha256": hashlib.sha256(dll.read_bytes()).hexdigest()}


def build_hosts(prefix, out):
    # Only the installed header and import library are available to the clients.
    shutil.copy2(SDK_TESTS / "test_c_api_layout.cpp", out)
    shutil.copy2(SDK_TESTS / "package_smoke/main.c", out)
    common = ["cl", "/nologo", "/MD", "/O2", "/utf-8", "/DCE_SHARED",
              "/I", prefix / "include"]
    subprocess.run([*common, "/c", "/std:c++20", "test_c_api_layout.cpp"], cwd=out, check=True)
    for lang, flags in (("c", ["/TC", "/std:c11"]), ("cpp", ["/TP", "/std:c++20"])):
        subprocess.run([*common, *flags, "main.c", f"/Fe:host-{lang}.exe", "/link",
                        prefix / "lib/corona_sdk.lib"], cwd=out, check=True)


def run_host(exe, out):
    system = Path(os.environ["SystemRoot"])
    env = dict(os.environ, PATH=os.pathsep.join(map(str, (system / "System32", system))))
    out.mkdir()
    log = out / "program.log"
    with log.open("wb") as f:
        subprocess.run([exe], cwd=out, env=env, check=True, timeout=180,
                       stdout=f, stderr=subprocess.STDOUT)
    if b"corona C ABI package smoke passed" not in log.read_bytes():
        raise ValueError(f"Missing success marker in {log}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "candidate", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    packages = {"p0": args.baseline.resolve(), "p7": args.candidate.resolve()}
    root = args.out.resolve()
    root.mkdir(parents=True)
    reports = {}
    for name, prefix in packages.items():
        build = root / name
        build.mkdir()
        reports[name] = inspect_package(prefix, build)
        build_hosts(prefix, build)
    for key in ("exports", "header_sha256"):
        if reports["p0"][key] != reports["p7"][key]:
            raise ValueError(f"SDK {key} differs between packages")

    passed = []
    for runtime, prefix in packages.items():
        # Give each runtime its own directory. Do not run a process inside P0.
        deploy = root / runtime / "bin"
        shutil.copytree(prefix / "bin", deploy)
        for client in packages:
            for lang in ("c", "cpp"):
                case = f"{client}-{lang}-on-{runtime}"
                exe = deploy / f"{case}.exe"
                shutil.copy2(root / client / f"host-{lang}.exe", exe)
                run_host(exe, root / case)
                print(case, "passed", flush=True)
                passed.append(case)
    (root / "summary.json").write_text(json.dumps(
        {"packages": reports, "passed": passed}, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
