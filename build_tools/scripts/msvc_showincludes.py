"""Run Ninja's MSVC tools with the configure environment and normalize include traces."""

import json
import os
from pathlib import Path
import subprocess
import sys


def dependency_prefixes(raw_prefix, ansi_encoding):
    prefixes = []
    for source_encoding in ("utf-8", ansi_encoding):
        try:
            text = raw_prefix.decode(source_encoding)
        except UnicodeError:
            continue
        for output_encoding in ("utf-8", ansi_encoding):
            try:
                entry = (text.encode(output_encoding), output_encoding)
            except UnicodeError:
                continue
            if entry not in prefixes:
                prefixes.append(entry)
    return prefixes


def normalize_line(line, prefixes):
    for prefix, encoding in prefixes:
        if line.startswith(prefix):
            try:
                path = line[len(prefix):].lstrip().decode(encoding)
            except UnicodeDecodeError:
                # An ASCII prefix does not identify the path's code page.
                continue
            return b"Note: including file: " + path.encode("utf-8")
    return line


def main():
    if sys.argv[1] == "--save-environment":
        names = ("PATH", "INCLUDE", "LIB", "LIBPATH", "WindowsSdkDir", "WindowsSDKVersion",
                 "VSINSTALLDIR", "VCINSTALLDIR", "VCToolsInstallDir", "UniversalCRTSdkDir", "UCRTVersion")
        snapshot = {name: os.environ[name] for name in names if name in os.environ}
        Path(sys.argv[2]).write_text(json.dumps(snapshot), encoding="utf-8")
        return 0

    environment = os.environ.copy()
    environment.update(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8")))
    command = sys.argv[3:]
    if sys.argv[2] == "--link":
        return subprocess.call(command, env=environment)
    # MSVC uses the Windows ANSI code page even when Python is in UTF-8 mode.
    prefixes = dependency_prefixes(bytes.fromhex(sys.argv[2]), "mbcs")
    with subprocess.Popen(command, env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as compiler:
        for line in compiler.stdout:
            sys.stdout.buffer.write(normalize_line(line, prefixes))
            sys.stdout.buffer.flush()
        return compiler.wait()


if __name__ == "__main__":
    sys.exit(main())
