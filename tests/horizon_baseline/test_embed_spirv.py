"""Exercise the Mechanics include generator without a driver or Slang installation."""
import importlib.util
import io
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPT = Path(__file__).resolve().parents[2] / "src/systems/mechanics/embed_spirv.py"
SPEC = importlib.util.spec_from_file_location("embed_spirv", SCRIPT)
embed = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(embed)


# Minimal SPIR-V 1.5 compute module with an empty main function.
HEADER = (0x07230203, 0x00010500, 0, 5, 0)
PREAMBLE = (0x20011, 1, 0x3000e, 0, 1)  # Shader, Logical GLSL450
ENTRY = (0x5000f, 5, 3, 0x6e69616d, 0)  # GLCompute %3 "main"
SIZE = (0x60010, 3, 17, 64, 1, 1)
BODY = (0x20013, 1, 0x30021, 2, 1,     # void %1, function type %2
        0x50036, 1, 3, 0, 2,           # void %3()
        0x200f8, 4, 0x100fd, 0x10038)  # label %4, return, end
MODULE = HEADER + PREAMBLE + ENTRY + SIZE + BODY


def binary(words):
    return struct.pack(f"<{len(words)}I", *words)


def write_pair(directory, stem, words=MODULE):
    (directory / f"{stem}.slang").write_text("void main() {}", encoding="ascii")
    (directory / f"{stem}.spv").write_bytes(binary(words))


class EmbedTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="mechanics modules ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def test_sorted_modules_and_little_endian_words(self):
        write_pair(self.root, "z")
        write_pair(self.root, "a")
        out = io.StringIO()
        embed.emit(self.root, out)
        text = out.getvalue()
        self.assertLess(text.index('publish("a.spv"'), text.index('publish("z.spv"'))
        self.assertEqual(text.count("0x7230203,0x10500,"), 2)

    def test_missing_or_unmatched_files(self):
        for name in (None, "first.slang", "second.spv"):
            if name:
                (self.root / name).write_bytes(binary(MODULE))
            with self.assertRaises(ValueError):
                embed.emit(self.root, io.StringIO())

    def test_duplicate_entry_and_wrong_compute_interface(self):
        for wrong in (ENTRY + ENTRY + SIZE, (ENTRY[0], 4, *ENTRY[2:]) + SIZE,
                      ENTRY[:3] + (0x6e69616e, 0) + SIZE, ENTRY + SIZE[:3] + (32, 1, 1),
                      ENTRY + (SIZE[0], 4, *SIZE[2:]), ENTRY):
            with self.subTest(words=wrong), self.assertRaises(ValueError):
                write_pair(self.root, "invalid", HEADER + PREAMBLE + wrong + BODY)
                embed.emit(self.root, io.StringIO())

    def test_invalid_second_module_produces_no_partial_include(self):
        write_pair(self.root, "a")
        write_pair(self.root, "b")
        for bad in (b"", binary(MODULE)[:-1], binary((0, *MODULE[1:])),
                    binary((HEADER[0], 0x00010600, *MODULE[2:])), binary(HEADER),
                    binary(MODULE[:-1]), binary(MODULE[:-3]), binary(MODULE + (0,))):
            with self.subTest(size=len(bad)):
                (self.root / "b.spv").write_bytes(bad)
                out = io.StringIO()
                with self.assertRaises(ValueError):
                    embed.emit(self.root, out)
                self.assertEqual(out.getvalue(), "")

    def test_unsafe_module_name(self):
        write_pair(self.root, "invalid-name")
        with self.assertRaises(ValueError):
            embed.emit(self.root, io.StringIO())

    def test_failed_generation_preserves_last_good_file(self):
        output = self.root / "mechanics_spirv.cpp"
        output.write_bytes(b"previous")

        def incomplete(command, **kwargs):
            cache = command[1] / "slang_cache"
            cache.mkdir()
            write_pair(cache, "first")
            write_pair(cache, "second", MODULE[:-1])

        with patch.object(sys, "argv", [str(SCRIPT), "compiler", str(output)]):
            for failure in (incomplete, subprocess.CalledProcessError(1, "compiler")):
                with patch.object(embed.subprocess, "run", side_effect=failure):
                    with self.assertRaises((ValueError, subprocess.CalledProcessError)):
                        embed.main()
                self.assertEqual(output.read_bytes(), b"previous")
                self.assertEqual(list(self.root.iterdir()), [output])


if __name__ == "__main__":
    unittest.main()
