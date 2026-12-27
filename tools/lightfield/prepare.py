"""Build the DirectL runtime and stage its scene and display assets for CoronaEngine."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

import requests

from directl_adapter import BACKEND, bounded_backend, configure_backend

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
CACHE = REPO / ".workspace/lf"
ARCHIVES = CACHE / "archives"
DIRECT = CACHE / "DirectLStudio"
BUILD = REPO / "build/directl"
BIN = BUILD / "bin"
LOCK = json.loads((HERE / "dependencies.lock.json").read_text(encoding="utf-8"))


def sha(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while block := stream.read(1 << 20):
            digest.update(block)
    return digest.hexdigest()


def fetch(item: dict, offline: bool) -> Path:
    """Use only hash-locked inputs, even when the local cache is already populated."""
    dest = ARCHIVES / item["file"]
    if dest.is_file() and sha(dest) == item["sha256"]:
        return dest
    if offline:
        raise RuntimeError(f"Missing or corrupt archive: {dest}")
    url = item["url"]
    if not url.startswith("https://"):
        raise ValueError("HTTPS downloads only")
    with tempfile.TemporaryDirectory(dir=ARCHIVES) as folder:
        tmp = Path(folder) / "payload"
        with requests.get(url, timeout=(20, 120), stream=True) as response:
            response.raise_for_status()
            with tmp.open("wb") as output:
                for chunk in response.iter_content(1 << 20):
                    output.write(chunk)
        if sha(tmp) != item["sha256"]:
            raise ValueError(f"SHA-256 mismatch: {dest.name}")
        os.replace(tmp, dest)
    return dest


def unpack(src: Path, dest: Path, strip: int = 1) -> None:
    """Extract regular files inside the build cache. Do not follow archive links."""
    root = dest.resolve()
    if not root.is_relative_to(CACHE.resolve()):
        raise ValueError(f"Destination outside the cache: {dest}")
    with zipfile.ZipFile(src) as archive:
        for entry in archive.infolist():
            if entry.is_dir() or (entry.external_attr >> 16) & 0o170000 == 0o120000:
                continue
            parts = Path(entry.filename.replace("\\", "/")).parts
            if len(parts) <= strip or ".." in parts or any(":" in s for s in parts):
                raise ValueError(f"Invalid member: {entry.filename}")
            target = root.joinpath(*parts[strip:])
            if not target.resolve().is_relative_to(root):
                raise ValueError(f"Bad archive path: {entry.filename}")
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.open(entry) as reader, target.open("wb") as writer:
                shutil.copyfileobj(reader, writer)


def original_backend() -> str:
    with zipfile.ZipFile(ARCHIVES / LOCK["DirectLStudio"]["file"]) as zip_src:
        name = next(n for n in zip_src.namelist() if n.endswith("/" + BACKEND.as_posix()))
        return zip_src.read(name).decode("utf-8").replace("\r\n", "\n")


def compare_sources() -> None:
    package = LOCK["DirectLStudio"]
    with zipfile.ZipFile(ARCHIVES / package["file"]) as z:
        for entry in z.infolist():
            rel = entry.filename.partition("/")[2]
            if entry.is_dir() or not (rel.startswith(("src/", "cmake/", "configs/"))
                                     or rel == "CMakeLists.txt"):
                continue
            dst = DIRECT / rel
            local = dst.read_bytes().replace(b"\r\n", b"\n")
            source = z.read(entry).replace(b"\r\n", b"\n")
            if local == source:
                continue
            if rel == BACKEND.as_posix() and local == bounded_backend(source.decode()).encode():
                continue
            raise ValueError(f"Local source differs from lock: {dst}")


def stage(offline: bool, verify_only: bool) -> None:
    ARCHIVES.mkdir(parents=True, exist_ok=True)
    for key, entry in LOCK.items():
        src = fetch(entry, offline or verify_only)
        if verify_only or not entry["into"]:
            continue
        folder = CACHE / entry["into"]
        # A source checkout may already be present. Never overwrite that checkout.
        if key == "DirectLStudio" and (folder / "CMakeLists.txt").exists():
            continue
        stamp = CACHE / "stamps" / f"{key}.sha256"
        if folder.is_dir() and stamp.is_file() and stamp.read_text() == entry["sha256"]:
            continue
        print(f"Extracting {key}", flush=True)
        unpack(src, folder, entry.get("strip", 1))
        stamp.parent.mkdir(exist_ok=True)
        stamp.write_text(entry["sha256"])
    compare_sources()


def checked(command: list, log: str, env: dict) -> None:
    target = CACHE / f"{log}.log"
    print(f"Running {log}", flush=True)
    with target.open("wb") as output:
        rc = subprocess.run(list(map(str, command)), cwd=REPO, env=env,
                            stdout=output, stderr=subprocess.STDOUT).returncode
    if rc:
        print(target.read_text(errors="replace")[-2200:], file=sys.stderr)
        raise RuntimeError(f"{log} failed ({rc}). See {target}")


def compiler_environment(vcvars: Path | None) -> dict:
    """MSVC, SDK, CUDA and OptiX paths are scoped to child build processes."""
    env = {k.upper(): v for k, v in os.environ.items()}
    paths = [Path(sys.executable).parent, Path(sys.executable).parent / "Scripts"]
    if vcvars is None and not shutil.which("cl"):
        vswhere = Path(env["PROGRAMFILES(X86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        if vswhere.exists():
            vs = subprocess.check_output([str(vswhere), "-latest", "-products", "*",
                                          "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                          "-property", "installationPath"], text=True).strip()
            if vs:
                vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    if vcvars:
        bat = vcvars.resolve(strict=True)
        lines = subprocess.check_output(
            f'cmd.exe /d /c call "{bat}" >nul && set', encoding="mbcs", errors="replace")
        for line in lines.splitlines():
            key, sep, value = line.partition("=")
            if sep and key:
                env[key.upper()] = value
        cmake_tools = bat.parents[3] / "Common7/IDE/CommonExtensions/Microsoft/CMake"
        paths.append(cmake_tools / "Ninja")
        if not shutil.which("cmake", path=env["PATH"]):
            paths.append(cmake_tools / "CMake/bin")
    cuda = CACHE / "cuda"
    kit = CACHE / "sdk/microsoft.windows.sdk.cpp/c"
    libs = CACHE / "sdk/microsoft.windows.sdk.cpp.x64/c"
    version = "10.0.26100.0"
    includes = kit / "Include" / version
    env["WINDOWSSDKDIR"] = str(kit) + "\\"
    env["WINDOWSSDKVERSION"] = version + "\\"
    env["INCLUDE"] = os.pathsep.join([env.get("INCLUDE", ""), *(
        str(includes / d) for d in ["ucrt", "shared", "um", "winrt", "cppwinrt"])])
    env["LIB"] = os.pathsep.join([env.get("LIB", ""), str(libs / "um/x64"), str(libs / "ucrt/x64")])
    env["CUDA_PATH"] = str(cuda)
    env["OPTIX_ROOT"] = str(CACHE / "optix8")
    paths += [kit / "bin" / version / "x64", cuda / "bin", cuda / "bin/x64"]
    env["PATH"] = os.pathsep.join([*(str(p) for p in paths), env["PATH"]])
    env["VSLANG"] = "1033"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if not shutil.which("cl.exe", path=env["PATH"]):
        raise RuntimeError("MSVC x64 not found. Run from an x64 Native Tools prompt "
                           "or pass --vcvars <path to vcvars64.bat>.")
    for tool in ("nvcc", "ninja", "rc"):
        if not shutil.which(tool, path=env["PATH"]):
            raise RuntimeError(f"Missing build tool on PATH: {tool}")
    return env


def cuda_architectures(env: dict, arch: int | None) -> str:
    nvcc = CACHE / "cuda/bin/nvcc.exe"
    supported = subprocess.check_output([nvcc, "--list-gpu-code"], env=env, text=True).split()
    if arch is not None:
        targets = [str(arch)]
    else:
        smi = shutil.which("nvidia-smi.exe", path=env["PATH"])
        if not smi:
            raise RuntimeError("Cannot detect an NVIDIA GPU. Specify the target CUDA SM with --arch.")
        info = subprocess.run([smi, "--query-gpu=compute_cap", "--format=csv,noheader,nounits"],
                              env=env, capture_output=True, text=True, timeout=20)
        targets = list(dict.fromkeys(v.strip().replace(".", "") for v in info.stdout.splitlines()))
        if info.returncode or not targets:
            raise RuntimeError("Cannot detect the GPU compute capability. Specify --arch.")
    if any("sm_" + code not in supported for code in targets):
        raise RuntimeError(f"Unsupported CUDA target {targets}. Choose --arch from {supported}.")
    return ";".join(targets)


def build_cpp(env: dict, arch: int | None, jobs: int) -> None:
    # Windows searches the parent's PATH for a bare executable name.
    cmake = shutil.which("cmake.exe", path=env["PATH"])
    if not cmake:
        raise RuntimeError("Missing cmake.exe on the build PATH")
    cmake = Path(cmake).resolve(strict=True)
    extra = [
        f"-DCMAKE_CUDA_ARCHITECTURES={cuda_architectures(env, arch)}", "-DDIRECTL_BUILD_TESTS=OFF",
        f"-DOptiX8_INCLUDE_DIR:PATH={(CACHE / 'optix8/include').as_posix()}",
        # Skip both upstream zstd discovery paths. Defined empty cache values
        # block find_path/find_library, letting the pinned FetchContent build win.
        "-DCMAKE_DISABLE_FIND_PACKAGE_zstd:BOOL=ON",
        "-DDIRECTL_ZSTD_INCLUDE_DIR:PATH=", "-DDIRECTL_ZSTD_LIBRARY:FILEPATH=",
        "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        *[f"-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={(CACHE / 'deps' / name).as_posix()}"
          for name in ("nlohmann_json", "imgui_source", "directl_zstd")],
        f"-DCUDAToolkit_ROOT={(CACHE / 'cuda').as_posix()}",
        f"-DCMAKE_CUDA_COMPILER={(CACHE / 'cuda/bin/nvcc.exe').as_posix()}",
    ]
    checked([cmake, "-S", DIRECT, "-B", BUILD, "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release", *extra], "directl-configure", env)
    checked([cmake, "--build", BUILD, "--parallel", str(jobs), "--target",
             "directl_raster", "directl_raytracing_backend"], "directl-build", env)


def install_assets() -> None:
    for name in ("lego", "garden"):
        scenes = BIN / "assets/scenes" / name
        scenes.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ARCHIVES / LOCK[name]["file"], scenes / "scene.sog")
    configs = BIN / "configs"
    configs.mkdir(exist_ok=True)
    for name in ("scene_presets.json", "display_profiles.json"):
        shutil.copyfile(DIRECT / "configs" / name, configs / name)
    shutil.copyfile(CACHE / "cuda/bin/x64/cudart64_13.dll", BIN / "cudart64_13.dll")
    sys.path.insert(0, str(DIRECT / "src/python"))
    from directl_subpixel import generate_dlmaps

    profiles = json.loads((configs / "display_profiles.json").read_text(encoding="utf-8"))
    optics = profiles["profiles"]["7.9_2k"]["optical"]
    result = generate_dlmaps(optics["line_count_lx"], optics["tilt_angle_deg"],
                             optics["offset_px"], beta=1.5, output_dir=BIN / "maps")
    for item in result.maps:
        if not item.target_met or item.relaxed_quality:
            raise ValueError(f"Unexpected reuse map: {item.mode}")


def verify_build() -> None:
    for path in (BUILD / "lib/DirectLRaster.lib", BUILD / "lib/zstd_static.lib",
                 BIN / "DirectLRayTracingBackend.dll", BIN / "DirectLRayTracing.ptx"):
        if not path.is_file() or not path.stat().st_size:
            raise FileNotFoundError(path)
    for name in ("scene_presets.json", "display_profiles.json"):
        if sha(DIRECT / "configs" / name) != sha(BIN / "configs" / name):
            raise ValueError(f"Invalid DirectL profile: {name}")
    if sha(BIN / "cudart64_13.dll") != sha(CACHE / "cuda/bin/x64/cudart64_13.dll"):
        raise ValueError("Incorrect CUDA runtime")
    for name in ("lego", "garden"):
        if sha(BIN / "assets/scenes" / name / "scene.sog") != LOCK[name]["sha256"]:
            raise ValueError(f"Incorrect scene: {name}")
    catalog = json.loads((BIN / "maps/catalog.json").read_text(encoding="utf-8"))
    if {item["algorithm"] for item in catalog["entries"]} != {
            "viewpoint_constrained_v1", "generalized_optical_v1"}:
        raise ValueError("Expected both reuse modes")
    for item in catalog["entries"]:
        artifact = item["artifact"]
        if sha(BIN / "maps" / artifact["path"]) != artifact["sha256"].lower():
            raise ValueError("Modified DirectL reuse map")


def main() -> None:
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=["stage", "build", "verify"], nargs="?", default="build")
    cli.add_argument("--offline", action="store_true")
    cli.add_argument("--arch", type=int, help="Target CUDA SM (e.g. 75). Defaults to the local GPU.")
    cli.add_argument("--vcvars", type=Path, help="Path to vcvars64.bat when not in a developer shell")
    cli.add_argument("--jobs", type=int, default=3)
    cli.add_argument("--original-directl", action="store_true",
                     help="Use upstream 4.47 GiB PPLL. Requires a GPU with sufficient free VRAM.")
    opts = cli.parse_args()
    if (opts.arch is not None and not 75 <= opts.arch <= 121) or opts.jobs < 1:
        cli.error("Invalid GPU architecture or job count")
    stage(opts.offline, opts.action == "verify")
    if opts.action == "stage":
        return
    if opts.action == "build":
        env = compiler_environment(opts.vcvars)
        configure_backend(DIRECT, original_backend(), not opts.original_directl)
        build_cpp(env, opts.arch, opts.jobs)
        install_assets()
    verify_build()
    print(f"DirectL runtime ready: {BIN}")


if __name__ == "__main__":
    main()
