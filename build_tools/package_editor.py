#!/usr/bin/env python3
"""把编辑器构建产物打成一个可分发的 Windows 包（zip 便携包 + exe 安装器）。

产物来自 `cmake --build --preset examples-release` 的输出目录。这个脚本只做
"按白名单收集 + 生成清单 + 压缩"，不编译、不改构建规则，也不碰 SDK 的安装规则。

用法：
    python build_tools/package_editor.py                 # 自动找最新的 Release 输出
    python build_tools/package_editor.py --zip --sfx     # 同时出 zip 和 exe 安装器
    python build_tools/package_editor.py --dry-run       # 只看会收哪些文件

设计要点：
  1. **白名单**：先按 include 规则收集，再按 exclude 剔除。构建新增的 POST_BUILD
     不会悄悄进包——新东西必须出现在 INCLUDE 里。
  2. **清单**：每个文件记 sha256，另写 VERSION.txt 与运行说明，包可自证来源。
  3. **两种可选产物**：zip（解压即用）与 7-Zip SFX 自解压安装器（双击安装）。
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]

TARGET_DIR_REL = Path("build/conan/examples/release/examples/engine/Release")

# 包根目录下允许出现的东西。目录整体收，文件按扩展名胜出。
INCLUDE_DIRS = (
    "CabbageEditor",     # 编辑器资源：前端 dist + Python 运行时 + 插件
    "python-runtime",    # 嵌入式 CPython（标准库 + fastmcp）
    "assets",            # 引擎共享资源
    "slang",             # Slang 运行时模块
    "locales",           # CEF 语言包（可在 trim_locales 里裁剪）
)
INCLUDE_FILES = (
    "corona_engine.exe",
    "CoronaEngine.json",   # 启动配置种子；缺省也能跑
)
INCLUDE_GLOBS = (
    "*.dll",      # 运行时 DLL：CEF / Slang / FFmpeg / Vision / Ocarina / Python
    "*.pak",      # CEF resources.pak
    "*.dat",      # CEF icudtl.dat
    "*.bin",      # CEF v8_context_snapshot.bin
)

# Python 桥接 DLL 与编辑器不是同一个 target，落在输出根下的另一个子目录里，
# 所以上面的白名单收不到，需要单独定位后放到包根（与 exe 同级才能被找到）。
# The bridge is a consumer program: it lives under tests/examples/ and is built
# with the test family, while the editor host is an examples-family target.
BRIDGE_REL = Path("tests/examples/python_bridge/Release/corona_python_bridge.dll")
BRIDGE_NAME = "corona_python_bridge.dll"

# 一定要剔除的：调试符号、导入库、用户态缓存、日志。
EXCLUDE_DIRS = (".cache", "logs", "cef_root", "cache", "models", "media")
EXCLUDE_SUFFIXES = (".pdb", ".ilk", ".exp", ".lib", ".log", ".ipdb")
EXCLUDE_FILES = ("CoronaEditor.ini",)

# CEF 默认 220 个语言包约 48 MB；发行包只留这几个。
KEEP_LOCALES = ("zh-CN", "zh-TW", "en-US", "en-GB")
LOCALE_FALLBACK = ("zh-CN.pak", "en-US.pak")

SEVEN_ZIP = Path(r"C:\Program Files\7-Zip")
SEVEN_ZIP_EXE = SEVEN_ZIP / "7z.exe"
SEVEN_ZIP_SFX = SEVEN_ZIP / "7z.sfx"

RUN_README = """\
Corona Engine 编辑器 — 运行说明
================================================================

一、免安装使用（zip）
  1. 把整个目录解压到任意位置，路径里不要有中文以外的特殊符号；
  2. 双击 corona_engine.exe，或双击「启动 Corona Engine.cmd」；
  3. 首次启动会在目录下生成 logs/ 与 CEF 的用户数据目录，属正常现象。

二、安装使用（Setup.exe）
  双击安装器，选择目录（默认 我的文档/CoronaEngine），装完可直接启动。

三、注意
  - 必须把 corona_engine.exe 与同目录的 DLL、CabbageEditor/、python-runtime/、
    assets/、slang/、locales/ 放在一起，不能只拷 exe。
  - 不要在 Program Files 下直接免安装运行：那里默认只读，引擎需要写 logs/ 与
    浏览器缓存。
  - 需要支持 Vulkan 的显卡驱动（渲染器走 Vulkan）。

四、用 Python 直接调用引擎
  包根目录的 corona_python_bridge.dll 导出的是 C 接口（ce_* 前缀），任何能加载
  DLL 的语言都能直接调，不需要编辑器、不需要 MCP、不需要编译：

    import ctypes, os
    os.add_dll_directory(包目录)
    lib = ctypes.CDLL(os.path.join(包目录, "corona_python_bridge.dll"))
    lib.ce_initialize.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.ce_initialize(0, 60)              # 0 = 只装 Geometry+Mechanics，无需窗口/GPU
    scene = lib.ce_scene_create(b"my-scene")
    actor = lib.ce_actor_create(scene, b"cube", None, None, None)

  返回 0 表示失败，用 ce_last_error() 取原因；字符串在下一次调用前有效。

五、排查
  - 启动失败先看 logs/ 下最新的 *_corona.log；
  - 缺少 DLL 时通常是拷贝不完整，重新解压整个目录。
"""

LAUNCH_CMD = """\
@echo off
rem 从任意工作目录启动引擎：把工作目录固定到脚本所在目录。
cd /d "%~dp0"
start "" "corona_engine.exe" %*
"""

SFX_CONFIG = """;!@Install@!UTF-8!
Title="Corona Engine 编辑器"
BeginPrompt="即将安装 Corona Engine 编辑器。\\n\\n选择安装目录后开始解压。"
ExtractTitle="正在安装 Corona Engine 编辑器"
ExtractDialogText="请选择安装目录："
ExtractCancelText="取消安装"
GUIMode="2"
Directory="CoronaEngine"
RunProgram="corona_engine.exe"
;!@InstallEnd@!
"""


def repo_version() -> str:
    """project() 里声明的版本号，取不到就退回 0.0.0。"""
    text = (REPO / "CMakeLists.txt").read_text(encoding="utf-8", errors="ignore")
    for line in text.splitlines():
        s = line.strip()
        if s.upper().startswith("VERSION ") and "0." in s:
            parts = s.split()
            if len(parts) >= 2:
                return parts[1]
    return "0.0.0"


def git_revision() -> str:
    try:
        out = subprocess.run(
            ["git", "-C", str(REPO), "rev-parse", "--short=8", "HEAD"],
            capture_output=True, text=True, timeout=20)
        sha = out.stdout.strip()
        dirty = subprocess.run(
            ["git", "-C", str(REPO), "status", "--porcelain", "--untracked-files=no"],
            capture_output=True, text=True, timeout=30).stdout.strip()
        return sha + ("-dirty" if dirty else "")
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def find_build_dir(explicit: str | None) -> Path:
    if explicit:
        path = Path(explicit).resolve()
        if not path.is_dir():
            raise SystemExit(f"[package] 构建目录不存在: {path}")
        return path
    candidate = REPO / TARGET_DIR_REL
    if candidate.is_dir():
        return candidate
    # 退一步：任何 examples/*/examples/engine/* 里放 exe 的最新目录
    found = sorted(
        (p for p in (REPO / "build/conan/examples").glob("*/examples/engine/*") if p.is_dir()),
        key=lambda p: p.stat().st_mtime, reverse=True)
    for path in found:
        if (path / "corona_engine.exe").is_file():
            return path
    raise SystemExit(
        "[package] 找不到构建输出。先跑：\n"
        "  cmake --preset examples-release\n"
        "  cmake --build --preset examples-release --parallel 12 --target corona_engine")


def find_python_bridge(build_dir: Path) -> Path | None:
    """定位 Python 桥接 DLL；找不到返回 None（它是可选能力，不该让出包失败）。"""
    parents = build_dir.parents
    if len(parents) > 2:
        candidate = parents[2] / BRIDGE_REL
        if candidate.is_file():
            return candidate
    # The engine host is built with the examples family and the bridge with the
    # test family, so search both build roots.
    found = sorted(
        (p for family in ("examples", "tests")
         for p in (REPO / "build/conan" / family).glob(f"*/{BRIDGE_REL.as_posix()}")
         if p.is_file()),
        key=lambda p: p.stat().st_mtime, reverse=True)
    return found[0] if found else None


def should_skip(rel: Path) -> bool:
    if rel.name in EXCLUDE_FILES:
        return True
    if rel.suffix.lower() in EXCLUDE_SUFFIXES:
        return True
    return any(part in EXCLUDE_DIRS for part in rel.parts[:-1])


def collect(build_dir: Path, trim_locales: bool,
            bridge: Path | None = None) -> list[tuple[Path, Path]]:
    """返回 [(源绝对路径, 包内相对路径)]，已排序。"""
    picked: list[tuple[Path, Path]] = []

    def add(src: Path, rel: Path) -> None:
        if should_skip(rel):
            return
        if rel.parts[0] == "locales" and trim_locales:
            if rel.name not in {f"{name}.pak" for name in KEEP_LOCALES}:
                return
        picked.append((src, rel))

    if bridge is not None:
        add(bridge, Path(BRIDGE_NAME))

    for name in INCLUDE_FILES:
        src = build_dir / name
        if src.is_file():
            add(src, Path(name))

    for pattern in INCLUDE_GLOBS:
        for src in sorted(build_dir.glob(pattern)):
            if src.is_file():
                add(src, Path(src.name))

    for name in INCLUDE_DIRS:
        root = build_dir / name
        if not root.is_dir():
            continue
        for src in sorted(root.rglob("*")):
            if src.is_file():
                add(src, src.relative_to(build_dir))

    picked.sort(key=lambda item: str(item[1]).lower())
    return picked


def human(n: float) -> str:
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return f"{n:.1f} {unit}"
        n /= 1024
    return f"{n:.1f} GB"


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def stage(build_dir: Path, staging: Path, version: str, revision: str,
          trim_locales: bool, bridge: Path | None = None) -> tuple[list[dict], int]:
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)

    picked = collect(build_dir, trim_locales, bridge)
    if not picked:
        raise SystemExit("[package] 没有收集到任何文件，构建目录可能不对")

    entries: list[dict] = []
    total = 0
    for index, (src, rel) in enumerate(picked, start=1):
        dest = staging / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest)
        size = dest.stat().st_size
        total += size
        entries.append({
            "path": rel.as_posix(),
            "bytes": size,
            "sha256": sha256_of(dest),
        })
        if index % 40 == 0 or index == len(picked):
            print(f"[package] 收集 {index}/{len(picked)} … {rel.as_posix()[:60]}", flush=True)

    (staging / "VERSION.txt").write_text(
        f"product: Corona Engine Editor\n"
        f"version: {version}\n"
        f"revision: {revision}\n"
        f"platform: windows-x64\n"
        f"config: Release\n"
        f"built: {time.strftime('%Y-%m-%dT%H:%M:%S%z')}\n",
        encoding="utf-8")
    (staging / "README-运行说明.txt").write_text(RUN_README, encoding="utf-8")
    (staging / "启动 Corona Engine.cmd").write_text(LAUNCH_CMD, encoding="utf-8-sig")

    manifest = {
        "product": "Corona Engine Editor",
        "version": version,
        "revision": revision,
        "platform": "windows-x64",
        "configuration": "Release",
        "generated_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "file_count": len(entries) + 3,
        "payload_bytes": total,
        "files": entries,
    }
    (staging / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
    return entries, total


def make_zip(staging: Path, out: Path) -> Path:
    if out.exists():
        out.unlink()
    count = 0
    with zipfile.ZipFile(out, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for path in sorted(staging.rglob("*")):
            if path.is_file():
                zf.write(path, path.relative_to(staging).as_posix())
                count += 1
    print(f"[package] zip {count} 个文件 -> {out.name} ({human(out.stat().st_size)})")
    return out


def make_sfx(staging: Path, out: Path, work: Path) -> Path:
    if not SEVEN_ZIP_EXE.is_file() or not SEVEN_ZIP_SFX.is_file():
        raise SystemExit(f"[package] 找不到 7-Zip：{SEVEN_ZIP}（安装器需要 7z.exe 与 7z.sfx）")
    if out.exists():
        out.unlink()
    work.mkdir(parents=True, exist_ok=True)
    archive = work / "payload.7z"
    config = work / "sfx-config.txt"
    if archive.exists():
        archive.unlink()
    config.write_text(SFX_CONFIG, encoding="utf-8")

    subprocess.run(
        [str(SEVEN_ZIP_EXE), "a", "-t7z", "-mx=7", "-mmt=12", str(archive), "*"],
        cwd=staging, check=True, stdout=subprocess.DEVNULL)

    # SFX = 自解压模块 + 压缩体 + 配置。三段的先后顺序就是 7-Zip 约定的扫描顺序。
    with out.open("wb") as dst:
        for part in (SEVEN_ZIP_SFX, archive, config):
            with part.open("rb") as src:
                shutil.copyfileobj(src, dst, 1 << 20)
    print(f"[package] sfx {out.name} ({human(out.stat().st_size)})")
    return out


def verify_sfx(installer: Path) -> bool:
    """用 7z 列一遍自解压体的内容，确认它真的是一个可解压的包。

    7-Zip 在中文 Windows 上按 ANSI 代码页输出，不能按 UTF-8 严格解码；
    这里用 replace 兜底，只关心清单里有没有关键文件。
    """
    try:
        result = subprocess.run(
            [str(SEVEN_ZIP_EXE), "l", str(installer)],
            capture_output=True, encoding="utf-8", errors="replace", timeout=180)
    except (OSError, subprocess.SubprocessError):
        return False
    text = result.stdout or ""
    return result.returncode == 0 and "corona_engine.exe" in text


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="把编辑器构建产物打成 zip 便携包与 exe 安装器")
    parser.add_argument("--build-dir", help="构建输出目录（默认自动定位）")
    parser.add_argument("--output-dir", default="dist", help="产物输出目录（默认 dist）")
    parser.add_argument("--version", help="版本号（默认取 project() 的 VERSION）")
    parser.add_argument("--zip", action="store_true", help="生成 zip 便携包")
    parser.add_argument("--sfx", action="store_true", help="生成 exe 自解压安装器")
    parser.add_argument("--keep-all-locales", action="store_true",
                        help="保留 CEF 全部 220 个语言包（默认只留 zh-CN/zh-TW/en-US/en-GB）")
    parser.add_argument("--no-python-bridge", action="store_true",
                        help="不打包 corona_python_bridge.dll（默认找到就带上）")
    parser.add_argument("--dry-run", action="store_true", help="只列清单，不落盘")
    args = parser.parse_args(argv)

    do_zip = args.zip or not args.sfx
    do_sfx = args.sfx

    build_dir = find_build_dir(args.build_dir)
    version = args.version or repo_version()
    revision = git_revision()
    print(f"[package] 构建目录 {build_dir}")
    print(f"[package] 版本 {version} · 修订 {revision}")

    bridge = None if args.no_python_bridge else find_python_bridge(build_dir)
    if args.no_python_bridge:
        print("[package] 已跳过 Python 桥接 DLL（--no-python-bridge）")
    elif bridge is not None:
        print(f"[package] Python 桥接 DLL {bridge}（{human(bridge.stat().st_size)}）")
    else:
        print("[package] 警告：没找到 corona_python_bridge.dll，包里将不含 Python 直调能力；"
              "先构建它：cmake --build --preset tests-release --parallel 12 "
              "--target corona_python_bridge", file=sys.stderr)

    picked = collect(build_dir, trim_locales=not args.keep_all_locales, bridge=bridge)
    if not picked:
        raise SystemExit("[package] 没有收集到任何文件")
    total = sum(src.stat().st_size for src, _ in picked)

    if args.dry_run:
        buckets: dict[str, list[int]] = {}
        for src, rel in picked:
            key = rel.parts[0] if len(rel.parts) > 1 else "(根目录文件)"
            bucket = buckets.setdefault(key, [0, 0])
            bucket[0] += 1
            bucket[1] += src.stat().st_size
        width = max(len(k) for k in buckets)
        for key in sorted(buckets, key=lambda k: -buckets[k][1]):
            count, size = buckets[key]
            print(f"  {key:<{width}}  {count:>5} 个文件  {human(size):>10}")
        print(f"  {'合计':<{width}}  {len(picked):>5} 个文件  {human(total):>10}")
        return 0

    out_dir = (REPO / args.output_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    staging = out_dir / f"CoronaEngine-Editor-{version}-win64"

    started = time.time()
    entries, payload = stage(build_dir, staging, version, revision,
                             not args.keep_all_locales, bridge)
    print(f"[package] 暂存完成：{len(entries)} 个文件 / {human(payload)}"
          f"（{time.time() - started:.1f}s）")

    stem = f"CoronaEngine-Editor-{version}-win64"
    produced: list[Path] = []
    if do_zip:
        zip_path = make_zip(staging, out_dir / f"{stem}.zip")
        produced.append(zip_path)
    if do_sfx:
        sfx_path = make_sfx(staging, out_dir / f"{stem}-Setup.exe", out_dir / ".sfx-work")
        if verify_sfx(sfx_path):
            print("[package] 安装器自检通过（7z 可列出 corona_engine.exe）")
        else:
            print("[package] 警告：安装器自检失败，请手工确认", file=sys.stderr)
        produced.append(sfx_path)

    print()
    print("[package] 产物：")
    for path in produced:
        print(f"  {path}  ({human(path.stat().st_size)})")
    print(f"  {staging}  (解压后的暂存目录，{human(payload)})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
