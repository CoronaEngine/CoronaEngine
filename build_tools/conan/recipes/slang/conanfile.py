import os
import shutil

from conan import ConanFile
from conan.errors import ConanInvalidConfiguration
from conan.tools.files import copy, get


def materialize_sdk_aliases(lib_dir):
    """Replace the symlink stubs the zip format leaves behind with real files.

    ``libslang.so`` and friends are symlinks in the SDK archive. ``zipfile``,
    which conan's ``get()`` uses, cannot recreate a symlink: it writes a ~30-byte
    regular file whose content is the link target, which the linker rejects as an
    invalid object. Copy the target over the stub instead of recreating the link,
    because a conan package is not a reliable place for symlinks while the
    duplicated bytes are cheap next to the rest of the SDK.

    The guards keep this to the SDK's own library aliases: short file, no NUL
    byte, no path separator, and an existing sibling with exactly that name.
    """
    for directory, _subdirectories, filenames in os.walk(lib_dir):
        for filename in filenames:
            path = os.path.join(directory, filename)
            if os.path.islink(path) or os.path.getsize(path) > 256:
                continue
            with open(path, "rb") as handle:
                target = handle.read().strip()
            if not target or b"\x00" in target or b"/" in target or b"\\" in target:
                continue
            resolved = os.path.join(directory, target.decode("utf-8"))
            if not os.path.isfile(resolved):
                continue
            os.remove(path)
            shutil.copy2(resolved, path)


class SlangConan(ConanFile):
    name = "slang"
    version = "2026.11"
    package_type = "shared-library"
    license = "Apache-2.0 WITH LLVM-exception"
    homepage = "https://github.com/shader-slang/slang"
    description = "Slang shading language compiler and runtime binary SDK."
    settings = "os", "arch"

    _assets = {
        ("Windows", "x86_64"): (
            "windows-x86_64",
            "e070e239290108dd7a83094cf72fb94ae753b2d5331adba76874bf17dd5c8b6a",
        ),
        ("Windows", "armv8"): (
            "windows-aarch64",
            "8380746b38cff5c727f7ff6a73a9d9608eee7230a886540244b977af3596d8ec",
        ),
        # glibc 2.28 build: runs on every distribution still in support, while the
        # default linux-x86_64 asset requires a much newer glibc.
        ("Linux", "x86_64"): (
            "linux-x86_64-glibc-2.28",
            "e16c6333c43d29a33fba76655777c237a420ac22696cb087ef66b789020b9f3d",
        ),
        ("Macos", "armv8"): (
            "macos-aarch64",
            "595f06cb9c1c306609cd61d9ced20dc75d56c0153d7c1bf1e509834edf133c75",
        ),
        ("Macos", "x86_64"): (
            "macos-x86_64",
            "764ae0e20714930db2e319f7e6339b233d4a7d668dc9bfa2f37772838d6ecaaa",
        ),
    }

    def _asset(self):
        return self._assets.get((str(self.settings.os), str(self.settings.arch)))

    def validate(self):
        if not self._asset():
            supported = ", ".join(f"{os_}/{arch}" for os_, arch in sorted(self._assets))
            raise ConanInvalidConfiguration(
                f"slang/{self.version} ships a binary SDK for {supported} only; "
                f"this profile asks for {self.settings.os}/{self.settings.arch}"
            )

    def package(self):
        asset_suffix, sha256 = self._asset()
        asset_name = f"slang-{self.version}-{asset_suffix}.zip"
        sdk_dir = os.path.join(self.build_folder, "sdk")
        get(
            self,
            url=f"{self.homepage}/releases/download/v{self.version}/{asset_name}",
            sha256=sha256,
            destination=sdk_dir,
            strip_root=False,
        )
        materialize_sdk_aliases(os.path.join(sdk_dir, "lib"))

        copy(self, "LICENSE", src=sdk_dir, dst=os.path.join(self.package_folder, "licenses"), keep_path=False)
        copy(self, "*", src=os.path.join(sdk_dir, "include"), dst=os.path.join(self.package_folder, "include"), keep_path=True)
        copy(self, "*", src=os.path.join(sdk_dir, "lib"), dst=os.path.join(self.package_folder, "lib"), keep_path=True)
        copy(self, "*", src=os.path.join(sdk_dir, "bin"), dst=os.path.join(self.package_folder, "bin"), keep_path=True)

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "slang")
        self.cpp_info.set_property("cmake_target_name", "slang::slang_package")
        self.cpp_info.bindirs = ["bin"]
        self.cpp_info.libdirs = ["lib"]
        self.cpp_info.includedirs = ["include"]

        self.cpp_info.components["slang"].set_property("cmake_target_name", "slang::slang")
        self.cpp_info.components["slang"].libs = ["slang"]
        self.cpp_info.components["slang"].defines = ["SLANG_DYNAMIC"]

        self.cpp_info.components["slang-rt"].set_property("cmake_target_name", "slang::slang-rt")
        self.cpp_info.components["slang-rt"].libs = ["slang-rt"]

        self.cpp_info.components["gfx"].set_property("cmake_target_name", "slang::gfx")
        self.cpp_info.components["gfx"].libs = ["gfx"]
        self.cpp_info.components["gfx"].defines = ["SLANG_GFX_DYNAMIC"]
        self.cpp_info.components["gfx"].requires = ["slang"]

        self.cpp_info.components["slang-compiler"].set_property("cmake_target_name", "slang::slang-compiler")
        self.cpp_info.components["slang-compiler"].libs = ["slang-compiler"]
        self.cpp_info.components["slang-compiler"].requires = ["slang"]

        self.runenv_info.prepend_path("PATH", os.path.join(self.package_folder, "bin"))
