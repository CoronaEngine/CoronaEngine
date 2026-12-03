import os

from conan import ConanFile
from conan.errors import ConanInvalidConfiguration
from conan.tools.files import copy, get


class CefBinaryConan(ConanFile):
    name = "cef-binary"
    version = "143.0.14.gdd46a37.chromium143.0.7499.193"
    package_type = "shared-library"
    license = "BSD-3-Clause"
    homepage = "https://cef-builds.spotifycdn.com"
    description = "Chromium Embedded Framework binary distribution."
    settings = "os", "arch"

    _version_label = "143.0.14+gdd46a37+chromium-143.0.7499.193"
    # Hashes are SHA-256 of the published archive. CEF only advertises SHA-1 in its
    # index.json, so every digest here was computed from the download after checking
    # it against the published SHA-1; that keeps one hash algorithm for the project.
    _assets = {
        ("Windows", "x86_64"): (
            "windows64",
            "0fa946d0f3834165632483fa3a3c2744aaa2d69862697953766293100d2d8b1d",
        ),
        ("Linux", "x86_64"): (
            "linux64",
            "2cfc308db5cfe4d27137f298f0e6a7c2a6dab4dca652e639a2d9af42e372d4ae",
        ),
        ("Macos", "armv8"): (
            "macosarm64",
            "ae5f87645a077179ea209e33148f7db75c991d774da1a1087eb266d0b7cf4b2b",
        ),
    }

    def _asset(self):
        return self._assets.get((str(self.settings.os), str(self.settings.arch)))

    def validate(self):
        if not self._asset():
            supported = ", ".join(f"{os_}/{arch}" for os_, arch in sorted(self._assets))
            raise ConanInvalidConfiguration(
                f"cef-binary/{self.version} ships a binary distribution for {supported} only; "
                f"this profile asks for {self.settings.os}/{self.settings.arch}"
            )

    def package(self):
        platform, sha256 = self._asset()
        archive = f"cef_binary_{self._version_label}_{platform}.tar.bz2"
        cef_dir = os.path.join(self.build_folder, "cef")
        get(
            self,
            url=f"{self.homepage}/{archive}",
            sha256=sha256,
            destination=cef_dir,
            strip_root=True,
        )
        copy(self, "*", src=cef_dir, dst=self.package_folder, keep_path=True)

        # Chromium resolves icudtl.dat and the .pak files against the module
        # directory -- the directory of libcef.dll/.so -- while the archive keeps
        # them in the shared Resources/ folder. A consumer that loads the library
        # from this package (or copies it without also copying Resources/) then
        # aborts in ICU initialization, so mirror the small runtime payload next to
        # the library. The full locale set stays in Resources/ only.
        resources = os.path.join(self.package_folder, "Resources")
        if os.path.isdir(resources):
            for config in ("Release", "Debug"):
                target = os.path.join(self.package_folder, config)
                if not os.path.isdir(target):
                    continue
                copy(self, "*.pak", src=resources, dst=target, keep_path=False)
                copy(self, "icudtl.dat", src=resources, dst=target, keep_path=False)
                for locale in ("zh-CN", "en-US"):
                    copy(self, f"{locale}.pak",
                         src=os.path.join(resources, "locales"),
                         dst=os.path.join(target, "locales"), keep_path=False)

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "cef-binary")
        self.cpp_info.set_property("cmake_target_name", "cef_binary::cef_binary")
        self.cpp_info.includedirs = ["include"]
        if self.settings.os == "Macos":
            # The macOS distribution is a flat framework under Release/: there is no
            # libcef.dylib to link, only "-framework Chromium Embedded Framework".
            # The framework name contains spaces, which Conan's `frameworks`
            # property splits apart, so the link flag is emitted by the CMake side
            # (build_tools/cmake/corona_cef.cmake) and only the search directory is
            # published here.
            self.cpp_info.libdirs = []
            self.cpp_info.bindirs = []
            self.cpp_info.frameworkdirs = ["Release"]
        else:
            # Windows ships libcef.lib, Linux ships libcef.so, both under Release/
            # and Debug/.
            self.cpp_info.libdirs = [os.path.join("Release"), os.path.join("Debug")]
            self.cpp_info.bindirs = [os.path.join("Release"), os.path.join("Debug")]
