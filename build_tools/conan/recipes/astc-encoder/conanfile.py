import os
import shutil

from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy
from conan.tools.scm import Git


class AstcEncoderConan(ConanFile):
    name = "astc-encoder"
    version = "5.3.0"
    package_type = "static-library"
    license = "Apache-2.0"
    homepage = "https://github.com/ARM-software/astc-encoder"
    description = "ASTC texture compressor library."
    settings = "os", "arch", "compiler", "build_type"

    # ISA-specific static library per host architecture. Darwin defaults to a
    # universal build that pins SSE4.1+AVX2+NEON and rejects ASTCENC_ISA_NATIVE,
    # so the `astcenc-native-static` target produced everywhere else does not
    # exist there; select one concrete ISA instead. Consumers keep requiring
    # `astcenc-native-static`, only the packaged library name follows the ISA.
    _darwin_isa = {"armv8": "neon", "x86_64": "sse41"}

    def _static_target(self) -> str:
        isa = self._darwin_isa.get(str(self.settings.arch)) if self.settings.os == "Macos" else None
        return f"astcenc-{isa}-static" if isa else "astcenc-native-static"

    def layout(self):
        cmake_layout(self)

    def source(self):
        # Shallow clone of the pinned tag, retried, over HTTP/1.1.
        #
        # The full history is many times the size needed to build, and every extra
        # megabyte is another chance for a proxy to drop the transfer. The failures
        # this avoids surface as "RPC failed; curl 56 ... early EOF", which is what
        # HTTP/2 resets look like from git; HTTP/1.1 completes reliably on the same
        # network. A retry covers plain packet loss, and the partial checkout is
        # discarded so the next attempt starts clean.
        command = (
            '-c http.version=HTTP/1.1 clone "{}" --depth 1 --branch {} "."'
            .format(self.homepage, self.version)
        )
        for attempt in range(1, 4):
            try:
                Git(self).run(command)
                return
            except Exception as error:  # ConanException from a non-zero git exit
                if attempt == 3:
                    raise
                self.output.warning(f"git clone failed (attempt {attempt}/3): {error}")
                shutil.rmtree(self.source_folder, ignore_errors=True)
                os.makedirs(self.source_folder, exist_ok=True)

    def generate(self):
        toolchain = CMakeToolchain(self)
        toolchain.cache_variables["ASTCENC_CLI"] = False
        toolchain.cache_variables["ASTCENC_UNITTEST"] = False
        toolchain.cache_variables["ASTCENC_SHAREDLIB"] = False
        if self.settings.os == "Macos":
            isa = self._darwin_isa.get(str(self.settings.arch))
            if isa:
                # A single-ISA build is what makes the target name predictable.
                toolchain.cache_variables["ASTCENC_UNIVERSAL_BUILD"] = False
                toolchain.cache_variables[f"ASTCENC_ISA_{isa.upper()}"] = True
        toolchain.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build(target=self._static_target())

    def package(self):
        copy(self, "LICENSE.txt", src=self.source_folder, dst=self.package_folder, keep_path=False)
        copy(self, "astcenc*.h", src=f"{self.source_folder}/Source", dst=f"{self.package_folder}/include", keep_path=False)
        copy(self, "*.lib", src=self.build_folder, dst=f"{self.package_folder}/lib", keep_path=False)
        copy(self, "*.a", src=self.build_folder, dst=f"{self.package_folder}/lib", keep_path=False)

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "astc-encoder")
        self.cpp_info.set_property("cmake_target_name", "astcenc-native-static")
        self.cpp_info.libs = [self._static_target()]
