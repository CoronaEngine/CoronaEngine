"""Stage the pinned Windows P0 artifacts without modifying the old checkout."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile


BASE = "cdcb84afff040a623df7515bf29eb5d57289e341"
SDK = "9ae453efe2b2e126f3d38756819adb7fa8ce4c6c"
TOOLS = Path(__file__).resolve().parents[2] / "build_tools"


def check_manifest(folder, filename):
    records = json.loads((folder / filename).read_text(encoding="utf-8"))["files"]
    paths = {item["path"] for item in records}
    if not {"corona_engine.exe", "corona-gpu-runtime.dll", "slang/slang_device_math.slang"} <= paths:
        raise ValueError(f"Missing host or GPU runtime in {filename}")
    for item in records:
        path = folder / item["path"]
        with path.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if digest != item["sha256"] or path.stat().st_size != item["bytes"]:
            raise ValueError(f"Invalid installed file: {path}")
    print(f"{folder.name}: verified {len(records)} files")


def install(base, dest, temp, part):
    # Use the generated component settings for the original CEF, bridge and assets.
    source = base / "build/examples/release/src"
    if part == "sdk":
        source /= "sdk"
    script = (source / "cmake_install.cmake").read_text(encoding="utf-8")
    if part == "sdk":
        # The immediately preceding docs removal left an unconditional install rule.
        # Recover the last reference only for this historical binary and identical ABI.
        subprocess.run(["git", "diff", "--exit-code", "67fc0ae3", BASE, "--",
                        "include/CoronaEngineC.h"], cwd=base, check=True)
        old = base / "docs/c-abi-reference.md"
        new = temp / old.name
        new.write_bytes(subprocess.check_output(
            ["git", "show", "67fc0ae3:docs/c-abi-reference.md"], cwd=base))
    else:
        # Only substitute the corrected file copier. Host binaries come from P0.
        relative = f"cmake/corona_{part}_install.cmake"
        old, new = base / "build_tools" / relative, TOOLS / relative
    if old.as_posix() not in script:
        raise ValueError(f"Expected install input missing: {old}")
    runner = temp / f"install-{part}.cmake"
    runner.write_text(script.replace(old.as_posix(), new.as_posix()), encoding="utf-8")
    subprocess.run([
        "cmake", f"-DCMAKE_INSTALL_PREFIX={dest.as_posix()}", "-DCMAKE_INSTALL_CONFIG_NAME=Release",
        "-DCMAKE_INSTALL_LOCAL_ONLY=ON", f"-DCMAKE_INSTALL_COMPONENT=corona-{part}", "-P", runner,
    ], cwd=base, check=True)
    if part != "sdk":
        check_manifest(dest, "manifest.json" if part == "editor" else "runtime-manifest.json")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", type=Path, help="P0 worktree with examples-release already built")
    parser.add_argument("parts", nargs="+", choices=("editor", "player", "sdk"))
    args = parser.parse_args()
    base = args.base.resolve(strict=True)
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=base, text=True).strip()
    stamp = json.loads((base / ".workspace/horizon-package/release/stamp.json").read_text(encoding="utf-8"))
    if head != BASE or stamp["source"]["head"] != SDK or stamp["configuration"] != "Release":
        parser.error("This workaround is only for the frozen cdcb84af + 9ae453ef Release build")
    with tempfile.TemporaryDirectory() as temp:
        for part in args.parts:
            dest = base / ".workspace/p0/rollback" / ("SDK" if part == "sdk" else part)
            install(base, dest, Path(temp), part)


if __name__ == "__main__":
    main()
