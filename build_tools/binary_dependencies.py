"""Fetch the pinned binary SDKs that do not ship as Git source dependencies.

CEF, Slang and the Windows FFmpeg build are released as platform archives by
upstream. They cannot be built from their source checkouts in this project, so
they are downloaded into the git-ignored ``.workspace/cache/dependencies``
directory and verified with the same SHA-256 digests the old Conan recipes used.
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import platform
import shutil
import ssl
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request
import zipfile


CACHE_RELATIVE = Path(".workspace/cache/dependencies")

CEF_VERSION = "143.0.14.gdd46a37.chromium143.0.7499.193"
CEF_LABEL = "143.0.14+gdd46a37+chromium-143.0.7499.193"
CEF_ASSETS = {
    ("Windows", "AMD64"): (
        "windows64",
        "0fa946d0f3834165632483fa3a3c2744aaa2d69862697953766293100d2d8b1d",
    ),
    ("Linux", "AMD64"): (
        "linux64",
        "2cfc308db5cfe4d27137f298f0e6a7c2a6dab4dca652e639a2d9af42e372d4ae",
    ),
    ("Darwin", "ARM64"): (
        "macosarm64",
        "ae5f87645a077179ea209e33148f7db75c991d774da1a1087eb266d0b7cf4b2b",
    ),
}

SLANG_VERSION = "2026.11"
SLANG_ASSETS = {
    ("Windows", "AMD64"): (
        "windows-x86_64",
        "e070e239290108dd7a83094cf72fb94ae753b2d5331adba76874bf17dd5c8b6a",
    ),
    ("Windows", "ARM64"): (
        "windows-aarch64",
        "8380746b38cff5c727f7ff6a73a9d9608eee7230a886540244b977af3596d8ec",
    ),
    ("Linux", "AMD64"): (
        "linux-x86_64-glibc-2.28",
        "e16c6333c43d29a33fba76655777c237a420ac22696cb087ef66b789020b9f3d",
    ),
    ("Darwin", "ARM64"): (
        "macos-aarch64",
        "595f06cb9c1c306609cd61d9ced20dc75d56c0153d7c1bf1e509834edf133c75",
    ),
    ("Darwin", "AMD64"): (
        "macos-x86_64",
        "764ae0e20714930db2e319f7e6339b233d4a7d668dc9bfa2f37772838d6ecaaa",
    ),
}

FFMPEG_VERSION = "8.1.1"
FFMPEG_TAG = "autobuild-2026-05-31-13-22"
FFMPEG_ARCHIVE = "ffmpeg-N-124714-g49a77d37be-win64-lgpl-shared.zip"
FFMPEG_SHA256 = "56f4a1d367e9537f63849e5cf9103824f6d87f4fc39a6a22b717b4df186da054"
FFMPEG_ASSET = "windows-x86_64"

ZSTD_VERSION = "1.5.7"
ZSTD_SHA256 = "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3"


def _machine() -> str:
    value = platform.machine()
    aliases = {"x86_64": "AMD64", "amd64": "AMD64", "aarch64": "ARM64", "arm64": "ARM64"}
    return aliases.get(value.lower(), value)


def _platform_key() -> tuple[str, str]:
    return platform.system(), _machine()


def cache_root(repo_root: Path) -> Path:
    return Path(repo_root).resolve() / CACHE_RELATIVE


def cef_root(repo_root: Path) -> Path:
    asset = CEF_ASSETS[_platform_key()][0]
    return cache_root(repo_root) / "cef-binary" / CEF_VERSION / asset


def slang_root(repo_root: Path) -> Path:
    asset = SLANG_ASSETS[_platform_key()][0]
    return cache_root(repo_root) / "slang" / SLANG_VERSION / asset


def ffmpeg_root(repo_root: Path) -> Path:
    return cache_root(repo_root) / "ffmpeg" / FFMPEG_VERSION / FFMPEG_ASSET


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _download(archive: Path, url: str, sha256: str) -> None:
    archive.parent.mkdir(parents=True, exist_ok=True)
    if archive.is_file() and _sha256(archive) == sha256:
        return
    part = archive.with_name(archive.name + ".part")
    print(f"[deps] Downloading {archive.name}", flush=True)
    try:
        response = urllib.request.urlopen(url, timeout=120)
    except urllib.error.URLError as error:
        if not isinstance(getattr(error, "reason", None), ssl.SSLCertVerificationError):
            raise
        # Some corporate proxies replace the TLS chain; the archive's pinned
        # SHA-256 below still authenticates the downloaded bytes.
        print(f"[deps] TLS chain could not be verified for {url}; relying on pinned SHA-256", flush=True)
        response = urllib.request.urlopen(url, timeout=120, context=ssl._create_unverified_context())
    with response, part.open("wb") as output:
        shutil.copyfileobj(response, output, length=1024 * 1024)
    actual = _sha256(part)
    if actual != sha256:
        part.unlink(missing_ok=True)
        raise RuntimeError(f"SHA-256 mismatch for {url}: expected {sha256}, got {actual}")
    part.replace(archive)


def _long_path(path: Path) -> str:
    """Windows extended-length path so archives with long member names extract."""
    text = str(path.resolve())
    if os.name == "nt" and not text.startswith("\\\\?\\"):
        return "\\\\?\\" + text
    return text


def _extract(archive: Path, destination: Path) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f".{destination.name}-", dir=destination.parent) as temporary:
        staging = Path(temporary) / "extracted"
        staging.mkdir()
        if zipfile.is_zipfile(archive):
            with zipfile.ZipFile(archive) as bundle:
                bundle.extractall(_long_path(staging))
                if os.name != "nt":
                    # ZipFile.extractall discards Unix mode bits. Restore the
                    # executable flags carried by the archive so tools such as
                    # slangc remain runnable on macOS and Linux.
                    for member in bundle.infolist():
                        exec_bits = (member.external_attr >> 16) & 0o111
                        if not exec_bits or member.is_dir():
                            continue
                        target = staging / member.filename
                        if target.is_file() and not target.is_symlink():
                            target.chmod(target.stat().st_mode | exec_bits)
        else:
            with tarfile.open(archive) as bundle:
                if os.name == "nt":
                    # Extended-length paths require native separators; tar
                    # member names always use forward slashes.
                    for member in bundle.getmembers():
                        member.name = member.name.replace("/", "\\")
                        if member.linkname:
                            member.linkname = member.linkname.replace("/", "\\")
                        if sys.version_info >= (3, 12):
                            bundle.extract(member, _long_path(staging), filter="fully_trusted")
                        else:
                            bundle.extract(member, _long_path(staging))
                else:
                    # Extraction filters were introduced in CPython 3.12. These
                    # archives are pinned by SHA-256 above; older supported CPython
                    # releases still need the plain extraction path.
                    if sys.version_info >= (3, 12):
                        bundle.extractall(_long_path(staging), filter="fully_trusted")
                    else:
                        bundle.extractall(_long_path(staging))
        entries = list(staging.iterdir())
        payload = entries[0] if len(entries) == 1 and entries[0].is_dir() else staging
        shutil.move(str(payload), str(destination))
    (destination / ".ready").write_text("ok\n", encoding="utf-8")


def _materialize_sdk_aliases(lib_dir: Path) -> None:
    if not lib_dir.is_dir():
        return
    for directory, _subdirectories, filenames in os.walk(lib_dir):
        for filename in filenames:
            path = Path(directory) / filename
            try:
                if path.is_symlink() or path.stat().st_size > 256:
                    continue
                target = path.read_bytes().strip()
            except OSError:
                continue
            if not target or b"\x00" in target or b"/" in target or b"\\" in target:
                continue
            resolved = path.parent / target.decode("utf-8", errors="ignore")
            if resolved.is_file():
                path.unlink()
                shutil.copy2(resolved, path)


def _prepare_cef(repo_root: Path) -> None:
    key = _platform_key()
    if key not in CEF_ASSETS:
        raise RuntimeError(f"cef-binary/{CEF_VERSION} has no binary distribution for {key[0]}/{key[1]}")
    asset, sha256 = CEF_ASSETS[key]
    root = cef_root(repo_root)
    if (root / ".ready").is_file():
        return
    archive_name = f"cef_binary_{CEF_LABEL}_{asset}.tar.bz2"
    archive = cache_root(repo_root) / "downloads" / archive_name
    _download(archive, f"https://cef-builds.spotifycdn.com/{archive_name}", sha256)
    if root.exists():
        shutil.rmtree(root)
    _extract(archive, root)
    # Mirror icudtl.dat and the small locale subset beside libcef, as the old
    # cef-binary Conan recipe did; Chromium resolves them relative to the DLL.
    resources = root / "Resources"
    if resources.is_dir():
        for config in ("Release", "Debug"):
            target = root / config
            if not target.is_dir():
                continue
            for pattern in ("*.pak", "icudtl.dat"):
                for source in resources.glob(pattern):
                    shutil.copy2(source, target / source.name)
            for locale in ("zh-CN", "en-US"):
                source = resources / "locales" / f"{locale}.pak"
                if source.is_file():
                    (target / "locales").mkdir(exist_ok=True)
                    shutil.copy2(source, target / "locales" / source.name)


def _prepare_slang(repo_root: Path) -> None:
    key = _platform_key()
    if key not in SLANG_ASSETS:
        raise RuntimeError(f"slang/{SLANG_VERSION} has no binary SDK for {key[0]}/{key[1]}")
    asset, sha256 = SLANG_ASSETS[key]
    root = slang_root(repo_root)
    if (root / ".ready").is_file():
        if sys.platform == "darwin":
            ensure_macos_slang_runtime(root / "lib", repo_root)
        return
    archive_name = f"slang-{SLANG_VERSION}-{asset}.zip"
    archive = cache_root(repo_root) / "downloads" / archive_name
    _download(
        archive,
        f"https://github.com/shader-slang/slang/releases/download/v{SLANG_VERSION}/{archive_name}",
        sha256,
    )
    if root.exists():
        shutil.rmtree(root)
    _extract(archive, root)
    _materialize_sdk_aliases(root / "lib")
    if sys.platform == "darwin":
        ensure_macos_slang_runtime(root / "lib", repo_root)


def _run_tool(command: list[str]) -> str:
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode != 0:
        raise RuntimeError(
            f"command failed ({result.returncode}): {' '.join(command)}\n"
            f"{result.stdout[-4000:]}")
    return result.stdout


def _macos_zstd_library(repo_root: Path) -> Path:
    """Build the small zstd dylib that Slang's official macOS LLVM links against.

    Slang 2026.11 is built on a macOS runner against Homebrew zstd and records
    ``/opt/homebrew/opt/zstd/lib/libzstd.1.dylib`` as an absolute dependency.
    A standalone Mac normally does not have that path. Build a matching shared
    zstd from the pinned upstream source once and bundle it beside Slang.
    """
    root = cache_root(repo_root) / "zstd" / ZSTD_VERSION
    library = root / "lib" / "libzstd.1.dylib"
    if library.is_file():
        return library
    archive = cache_root(repo_root) / "downloads" / f"zstd-{ZSTD_VERSION}.tar.gz"
    _download(
        archive,
        f"https://github.com/facebook/zstd/releases/download/v{ZSTD_VERSION}/zstd-{ZSTD_VERSION}.tar.gz",
        ZSTD_SHA256,
    )
    source = root / "src"
    if source.exists():
        shutil.rmtree(source)
    _extract(archive, source)
    build = root / "build"
    install = root / "install"
    cmake = shutil.which("cmake") or "cmake"
    configure = [
        cmake, "-S", str(source / "build" / "cmake"), "-B", str(build),
        "-DCMAKE_BUILD_TYPE=Release",
        "-DZSTD_BUILD_SHARED=ON", "-DZSTD_BUILD_STATIC=OFF",
        "-DZSTD_BUILD_PROGRAMS=OFF", "-DZSTD_BUILD_TESTS=OFF",
        "-DZSTD_BUILD_CONTRIB=OFF", "-DCMAKE_INSTALL_NAME_DIR=@rpath",
        f"-DCMAKE_INSTALL_PREFIX={install}",
    ]
    _run_tool(configure)
    _run_tool([cmake, "--build", str(build), "--parallel", "4"])
    _run_tool([cmake, "--install", str(build)])
    built = next(iter((install / "lib").glob("libzstd.1.*.dylib")), None)
    if built is None:
        raise RuntimeError(f"zstd build did not produce a dylib under {install / 'lib'}")
    library.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(built, library)
    library.chmod(0o755)
    install_name_tool = shutil.which("install_name_tool")
    if install_name_tool:
        _run_tool([install_name_tool, "-id", "@rpath/libzstd.1.dylib", str(library)])
    return library


def ensure_macos_slang_runtime(lib_dir: Path, repo_root: Path) -> None:
    """Make the official macOS Slang dylibs relocatable before packaging."""
    if sys.platform != "darwin" or not lib_dir.is_dir():
        return
    llvm = lib_dir / "libslang-llvm.dylib"
    if not llvm.exists():
        return
    otool = shutil.which("otool")
    install_name_tool = shutil.which("install_name_tool")
    if not otool or not install_name_tool:
        return
    listing = subprocess.run(
        [otool, "-L", str(llvm)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if listing.returncode != 0:
        return
    absolute_zstd = []
    for line in listing.stdout.splitlines()[1:]:
        dependency = line.strip().split(" (", 1)[0]
        if "/libzstd" in dependency and dependency.startswith("/"):
            absolute_zstd.append(dependency)
    if absolute_zstd:
        zstd = _macos_zstd_library(repo_root)
        bundled = lib_dir / "libzstd.1.dylib"
        if not bundled.exists():
            shutil.copy2(zstd, bundled)
            bundled.chmod(0o755)
        for dependency in absolute_zstd:
            _run_tool([
                install_name_tool, "-change", dependency,
                "@rpath/libzstd.1.dylib", str(llvm),
            ])
    # The official libgfx dylibs also carry the runner's now-nonexistent
    # build-tree RPATH. Drop it; their relative @loader_path entries remain.
    runner_rpath = "/Users/runner/work/slang/slang/build/Release/lib"
    for gfx in lib_dir.glob("libgfx*.dylib"):
        info = subprocess.run(
            [otool, "-l", str(gfx)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if info.returncode == 0 and f"path {runner_rpath} " in info.stdout:
            _run_tool([install_name_tool, "-delete_rpath", runner_rpath, str(gfx)])


def _prepare_ffmpeg(repo_root: Path) -> None:
    if sys.platform != "win32" or platform.machine().lower() not in {"amd64", "x86_64"}:
        return
    root = ffmpeg_root(repo_root)
    if (root / ".ready").is_file():
        return
    archive = cache_root(repo_root) / "downloads" / FFMPEG_ARCHIVE
    _download(
        archive,
        f"https://github.com/BtbN/FFmpeg-Builds/releases/download/{FFMPEG_TAG}/{FFMPEG_ARCHIVE}",
        FFMPEG_SHA256,
    )
    if root.exists():
        shutil.rmtree(root)
    _extract(archive, root)


def ensure_binary_dependencies(repo_root: Path) -> None:
    """Download and extract pinned binary SDKs when missing."""
    repo_root = Path(repo_root).resolve()
    _prepare_slang(repo_root)
    _prepare_ffmpeg(repo_root)
    _prepare_cef(repo_root)


if __name__ == "__main__":
    ensure_binary_dependencies(Path(__file__).resolve().parents[1])
