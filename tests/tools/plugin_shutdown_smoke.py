"""Run a stuck shutdown callback in a disposable host process."""
import subprocess
import sys

for option, expected in (("--stall-shutdown", b"test_ok plugin.shutdown timed out"),
                         ("--stall-legacy-stop", b"FixtureScript system.stop timed out")):
    result = subprocess.run([sys.argv[1], option], capture_output=True, timeout=20)
    if result.returncode != 1 or expected not in result.stderr:
        raise RuntimeError((option, result.returncode, result.stderr[-1000:]))
