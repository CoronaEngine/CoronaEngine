"""Rules the Python runtime deploy needs to ship a distribution's real files.

The runtime deploy only copies site-packages entries whose normalized name is allowed. A package
that ships a single-file module, a compiled extension or a `.pth` bootstrap used to be silently
dropped, which surfaced as an `ImportError` inside the engine. These tests pin the name rules and
the dependency closure.
"""
import importlib.util
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "build_tools/scripts/deploy_python_runtime.py"


def _module():
    spec = importlib.util.spec_from_file_location("deploy_python_runtime", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_single_file_modules_are_recognised():
    deploy = _module()
    assert deploy._package_name("typing_extensions.py") == "typing-extensions"
    assert deploy._package_name("_cffi_backend.cp313-win_amd64.pyd") == "-cffi-backend"
    assert deploy._package_name("pywin32.pth") == "pywin32"
    assert deploy._package_name("pywintypes313.dll") == "pywintypes313"


def test_dist_info_and_libs_are_recognised():
    deploy = _module()
    assert deploy._package_name("fastmcp-4.2.7.dist-info") == "fastmcp"
    assert deploy._package_name("numpy.libs") == "numpy"


def test_allowed_keeps_site_packages_by_import_or_dist_name():
    deploy = _module()
    allowed = {"typing-extensions", "win32"}

    assert deploy.allowed("site-packages/typing_extensions.py", allowed)
    assert deploy.allowed("site-packages/win32/lib/win32con.py", allowed)
    assert not deploy.allowed("site-packages/pip/_internal.py", allowed)
    assert deploy.allowed("Lib/os.py", allowed)  # outside site-packages


def test_embedded_runtime_uses_venv_packages_without_mixing_base(tmp_path, monkeypatch):
    deploy = _module()
    stdlib = tmp_path / "base" / "Lib"
    packages = tmp_path / "venv" / "Lib" / "site-packages"
    (stdlib / "site-packages").mkdir(parents=True)
    (stdlib / "os.py").write_text("stdlib")
    (stdlib / "site-packages" / "old.py").write_text("base only")
    packages.mkdir(parents=True)
    (packages / "websockets.py").write_text("in-process UI")
    (packages / "unrequested.py").write_text("tooling")
    monkeypatch.setattr(deploy.sys, "prefix", str(tmp_path / "venv"))
    paths = {"stdlib": str(stdlib), "purelib": str(packages)}
    monkeypatch.setattr(deploy.sysconfig, "get_path", paths.__getitem__)
    roots = deploy.runtime_roots([(stdlib, "Lib")])
    target = tmp_path / "runtime"
    target.mkdir()
    assert deploy.deploy(roots, target, {"websockets", "old"}) == 0
    assert (target / "Lib" / "os.py").read_text() == "stdlib"
    site = target / "Lib" / "site-packages"
    assert (site / "websockets.py").read_text() == "in-process UI"
    assert not (site / "old.py").exists()
    assert not (site / "unrequested.py").exists()


def test_requirements_ignore_comments_and_find_the_name():
    deploy = _module()
    requirements = deploy.read_requirements(
        ROOT / "plugins/python/scripts/runtime-requirements.txt")

    assert "fastmcp" in requirements


def test_dependency_closure_follows_extras_and_markers():
    try:
        import packaging  # noqa: F401
    except ImportError:
        pytest.skip("packaging is not installed in this interpreter")
    deploy = _module()

    extra_requires = {
        "root": ["dep[a]==1"],
        "dep": ["sub>=1; extra == 'a'", "other; extra == 'b'"],
        "sub": [],
        "other": [],
    }
    closure = deploy.dependency_closure({"root"}, extra_requires)

    assert {"root", "dep", "sub"} <= closure
    assert "other" not in closure
