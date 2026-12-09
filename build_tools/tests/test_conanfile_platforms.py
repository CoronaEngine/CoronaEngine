"""Guard the platform-conditional dependencies of the main conanfile.

FFmpeg is only packaged for Windows. Requiring it unconditionally would make every
Linux and macOS install fail before CMake is ever configured, so the requirement
list itself has to be platform aware. The rest of the degradation path (QUIET
find_package, CORONA_RESOURCE_HAVE_FFMPEG=0, no-op import fallbacks) is exercised
by the real configure on each platform.
"""

import importlib.util
from pathlib import Path
import types

import pytest

pytest.importorskip("conan")

CONANFILE = Path(__file__).resolve().parents[1] / "conanfile.py"


def load_conanfile():
    spec = importlib.util.spec_from_file_location("coronaengine_conanfile_under_test", CONANFILE)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class RecordingRecipe:
    """Collects what the recipe would require, without building a real graph."""

    def __init__(self, module, os_name, with_cef=False):
        self._recipe = module.CoronaEngineConan
        self.settings = types.SimpleNamespace(os=os_name, arch="x86_64")
        self.options = types.SimpleNamespace(with_cef=with_cef)
        self.required = []

    def requirements(self):
        # Run the real implementation with `self.requires` replaced by a recorder.
        # The recipe is a plain function here, so the recorder lives on this object.
        self.requires = self._record
        self._recipe.requirements(self)
        return self.required

    def _record(self, ref, **_kwargs):
        self.required.append(ref)


def test_ffmpeg_is_required_only_on_windows():
    module = load_conanfile()

    for os_name in ("Windows",):
        required = RecordingRecipe(module, os_name).requirements()
        assert any(ref.startswith("ffmpeg/") for ref in required), f"{os_name} must require ffmpeg"

    for os_name in ("Linux", "Macos"):
        required = RecordingRecipe(module, os_name).requirements()
        assert not any(ref.startswith("ffmpeg/") for ref in required), (
            f"{os_name} must not require the Windows-only ffmpeg package"
        )
        # Everything else stays unconditional, so only ffmpeg is platform gated.
        assert any(ref.startswith("slang/") for ref in required)
        assert any(ref.startswith("astc-encoder/") for ref in required)


def test_cef_stays_optional_but_independent_of_the_platform():
    module = load_conanfile()

    for os_name in ("Windows", "Linux", "Macos"):
        without_cef = RecordingRecipe(module, os_name, with_cef=False).requirements()
        assert not any(ref.startswith("cef-binary/") for ref in without_cef)

        with_cef = RecordingRecipe(module, os_name, with_cef=True).requirements()
        assert any(ref.startswith("cef-binary/") for ref in with_cef)
