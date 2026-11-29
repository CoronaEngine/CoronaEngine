"""The Python runtime deploy is incremental: an unchanged tree costs stats, not a recopy."""

import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "build_tools" / "scripts" / "deploy_python_runtime.py"

WINDOWS_ROOTS = (("Lib", "Lib"), ("DLLs", "DLLs"))
POSIX_ROOTS = (("lib/python3.10", "lib/python3.10"),)


def run(source: Path, destination: Path, requirements=None,
        roots=WINDOWS_ROOTS) -> subprocess.CompletedProcess:
    command = [sys.executable, str(SCRIPT)]
    for source_relative, deployed_relative in roots:
        command += ["--root", str(source / source_relative), deployed_relative]
    command += ["--destination", str(destination)]
    if requirements is not None:
        file = source.parent / "requirements.txt"
        file.write_text("\n".join(requirements) + "\n", encoding="utf-8")
        command += ["--requirements", str(file)]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
    assert result.returncode == 0, result.stderr
    return result


def make_source(root: Path) -> Path:
    (root / "Lib" / "site-packages" / "pkg").mkdir(parents=True)
    (root / "Lib" / "json").mkdir(parents=True)
    (root / "DLLs").mkdir(parents=True)
    (root / "Lib" / "json" / "__init__.py").write_text("VALUE = 1\n", encoding="utf-8")
    (root / "Lib" / "site-packages" / "pkg" / "mod.py").write_text("X = 1\n", encoding="utf-8")
    (root / "DLLs" / "python313.dll").write_bytes(b"MZ")
    return root


def test_first_deploy_copies_everything(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    result = run(source, destination)
    assert "deployed 3 changed file(s)" in result.stdout, result.stdout
    assert (destination / "Lib" / "json" / "__init__.py").read_text(encoding="utf-8") == "VALUE = 1\n"
    assert (destination / "DLLs" / "python313.dll").is_file()
    manifest = json.loads((destination / ".deploy-manifest.json").read_text(encoding="utf-8"))
    assert set(manifest) == {"Lib/json/__init__.py", "Lib/site-packages/pkg/mod.py",
                             "DLLs/python313.dll"}


def test_second_deploy_is_a_stat_only_no_op(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    run(source, destination)
    result = run(source, destination)
    assert "up to date (3 files)" in result.stdout, result.stdout
    assert "deployed" not in result.stdout


def test_only_the_changed_file_is_copied(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    run(source, destination)
    untouched = destination / "Lib" / "site-packages" / "pkg" / "mod.py"
    before = untouched.stat().st_mtime_ns
    (source / "Lib" / "json" / "__init__.py").write_text("VALUE = 2\n", encoding="utf-8")
    result = run(source, destination)
    assert "deployed 1 changed file(s)" in result.stdout, result.stdout
    assert (destination / "Lib" / "json" / "__init__.py").read_text(encoding="utf-8") == "VALUE = 2\n"
    assert untouched.stat().st_mtime_ns == before


def test_a_file_removed_from_the_source_leaves_the_deployment(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    run(source, destination)
    (source / "Lib" / "site-packages" / "pkg" / "mod.py").unlink()
    result = run(source, destination)
    assert "removed 1 stale file(s)" in result.stdout, result.stdout
    assert not (destination / "Lib" / "site-packages" / "pkg" / "mod.py").exists()


def test_only_requirements_distributions_are_copied(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    (source / "Lib" / "site-packages" / "numpy").mkdir()
    (source / "Lib" / "site-packages" / "numpy" / "init.py").write_text("", encoding="utf-8")
    (source / "Lib" / "site-packages" / "numpy-2.1.0.dist-info").mkdir()
    (source / "Lib" / "site-packages" / "numpy-2.1.0.dist-info" / "METADATA").write_text("", encoding="utf-8")
    (source / "Lib" / "site-packages" / "torch").mkdir()
    (source / "Lib" / "site-packages" / "torch" / "init.py").write_text("", encoding="utf-8")
    result = run(source, destination, requirements=["numpy", "Pillow"])
    # stdlib + DLLs + numpy (the fixture's "pkg" is a site-package, so it is filtered too).
    assert "deployed 4 changed file(s)" in result.stdout, result.stdout
    assert not (destination / "Lib" / "site-packages" / "pkg").exists()
    assert (destination / "Lib" / "site-packages" / "numpy" / "init.py").is_file()
    assert (destination / "Lib" / "site-packages" / "numpy-2.1.0.dist-info" / "METADATA").is_file()
    assert not (destination / "Lib" / "site-packages" / "torch").exists()
    assert (destination / "Lib" / "json" / "__init__.py").is_file()  # stdlib is always deployed


def test_requirements_names_are_normalized(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    (source / "Lib" / "site-packages" / "PIL").mkdir()
    (source / "Lib" / "site-packages" / "PIL" / "init.py").write_text("", encoding="utf-8")
    # Distribution names and import names differ (Pillow -> PIL); a module name listed
    # directly is accepted as well.
    result = run(source, destination, requirements=["PIL"])
    assert "deployed 3 changed file(s)" in result.stdout, result.stdout
    assert (destination / "Lib" / "site-packages" / "PIL" / "init.py").is_file()


def test_a_distribution_removed_from_requirements_leaves_the_deployment(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    (source / "Lib" / "site-packages" / "numpy").mkdir()
    (source / "Lib" / "site-packages" / "numpy" / "init.py").write_text("", encoding="utf-8")
    (source / "Lib" / "site-packages" / "pandas").mkdir()
    (source / "Lib" / "site-packages" / "pandas" / "init.py").write_text("", encoding="utf-8")
    run(source, destination, requirements=["numpy", "pandas"])
    assert (destination / "Lib" / "site-packages" / "pandas" / "init.py").is_file()
    result = run(source, destination, requirements=["numpy"])
    assert "removed 1 stale file(s)" in result.stdout, result.stdout
    assert not (destination / "Lib" / "site-packages" / "pandas" / "init.py").exists()


def test_an_empty_requirements_file_keeps_only_the_standard_library(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    (source / "Lib" / "site-packages" / "numpy").mkdir()
    (source / "Lib" / "site-packages" / "numpy" / "init.py").write_text("", encoding="utf-8")
    result = run(source, destination, requirements=[])
    # stdlib + the Python DLLs, and nothing from site-packages.
    assert "deployed 2 changed file(s)" in result.stdout, result.stdout
    assert (destination / "Lib" / "json" / "__init__.py").is_file()
    assert (destination / "DLLs" / "python313.dll").is_file()
    assert not (destination / "Lib" / "site-packages" / "numpy").exists()
    assert not (destination / "Lib" / "site-packages" / "pkg").exists()


def test_without_requirements_everything_is_deployed(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    (source / "Lib" / "site-packages" / "torch").mkdir()
    (source / "Lib" / "site-packages" / "torch" / "init.py").write_text("", encoding="utf-8")
    result = run(source, destination)
    assert "deployed 4 changed file(s)" in result.stdout, result.stdout
    assert (destination / "Lib" / "site-packages" / "torch" / "init.py").is_file()


def test_a_removed_package_leaves_no_empty_directories(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    run(source, destination)
    import shutil
    shutil.rmtree(source / "Lib" / "site-packages" / "pkg")
    run(source, destination)
    assert not (destination / "Lib" / "site-packages" / "pkg").exists()


def test_a_deleted_deployment_file_is_restored(tmp_path):
    source, destination = make_source(tmp_path / "env"), tmp_path / "runtime" / "python-runtime"
    run(source, destination)
    (destination / "DLLs" / "python313.dll").unlink()
    result = run(source, destination)
    assert "deployed 1 changed file(s)" in result.stdout, result.stdout
    assert (destination / "DLLs" / "python313.dll").is_file()


# ---------------------------------------------------------------------------
# POSIX layout: one root (lib/pythonX.Y) holds the stdlib, lib-dynload and
# site-packages. The script itself is layout-agnostic; these cases pin the
# deployment shape python_path_config.cpp expects on that platform.
# ---------------------------------------------------------------------------

def make_posix_source(root: Path) -> Path:
    stdlib = root / "lib" / "python3.10"
    (stdlib / "site-packages" / "pkg").mkdir(parents=True)
    (stdlib / "json").mkdir(parents=True)
    (stdlib / "lib-dynload").mkdir(parents=True)
    (stdlib / "json" / "__init__.py").write_text("VALUE = 1\n", encoding="utf-8")
    (stdlib / "site-packages" / "pkg" / "mod.py").write_text("X = 1\n", encoding="utf-8")
    (stdlib / "lib-dynload" / "_speedups.cpython-310-x86_64-linux-gnu.so").write_bytes(b"\x7fELF")
    return root


def test_posix_layout_deploys_the_whole_stdlib_tree(tmp_path):
    source = make_posix_source(tmp_path / "env")
    destination = tmp_path / "runtime" / "python-runtime"

    result = run(source, destination, roots=POSIX_ROOTS)

    assert "deployed 3 changed file(s)" in result.stdout, result.stdout
    stdlib = destination / "lib" / "python3.10"
    assert (stdlib / "json" / "__init__.py").is_file()
    assert (stdlib / "lib-dynload" / "_speedups.cpython-310-x86_64-linux-gnu.so").is_file()
    manifest = json.loads((destination / ".deploy-manifest.json").read_text(encoding="utf-8"))
    assert set(manifest) == {
        "lib/python3.10/json/__init__.py",
        "lib/python3.10/site-packages/pkg/mod.py",
        "lib/python3.10/lib-dynload/_speedups.cpython-310-x86_64-linux-gnu.so",
    }


def test_posix_layout_is_incremental(tmp_path):
    source = make_posix_source(tmp_path / "env")
    destination = tmp_path / "runtime" / "python-runtime"
    run(source, destination, roots=POSIX_ROOTS)

    result = run(source, destination, roots=POSIX_ROOTS)

    assert "up to date (3 files)" in result.stdout, result.stdout
    assert "deployed" not in result.stdout


def test_posix_layout_filters_site_packages_by_requirements(tmp_path):
    source = make_posix_source(tmp_path / "env")
    stdlib = source / "lib" / "python3.10"
    (stdlib / "site-packages" / "numpy").mkdir()
    (stdlib / "site-packages" / "numpy" / "init.py").write_text("", encoding="utf-8")
    (stdlib / "site-packages" / "torch").mkdir()
    (stdlib / "site-packages" / "torch" / "init.py").write_text("", encoding="utf-8")
    destination = tmp_path / "runtime" / "python-runtime"

    run(source, destination, requirements=["numpy"], roots=POSIX_ROOTS)

    deployed = destination / "lib" / "python3.10" / "site-packages"
    assert (deployed / "numpy" / "init.py").is_file()
    assert not (deployed / "torch").exists()
    assert not (deployed / "pkg").exists()  # the fixture package is not in requirements
    assert (destination / "lib" / "python3.10" / "json" / "__init__.py").is_file()


def test_a_missing_source_root_fails_before_deploying(tmp_path):
    source = tmp_path / "env"
    destination = tmp_path / "runtime" / "python-runtime"
    command = [sys.executable, str(SCRIPT),
               "--root", str(source / "lib" / "python3.10"), "lib/python3.10",
               "--destination", str(destination)]

    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")

    assert result.returncode == 2
    assert "missing source directory" in result.stderr
    assert not destination.exists()


def test_an_invalid_deployment_root_is_rejected(tmp_path):
    source = make_posix_source(tmp_path / "env")
    destination = tmp_path / "runtime" / "python-runtime"
    command = [sys.executable, str(SCRIPT),
               "--root", str(source / "lib" / "python3.10"), "../escape",
               "--destination", str(destination)]

    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")

    assert result.returncode == 2
    assert "invalid deployment root" in result.stderr
