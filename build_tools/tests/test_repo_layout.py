"""The engine tree stays C++: web sources belong to CoronaEditor/editor/Frontend."""

import subprocess
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

# Frontend extensions somewhere other than the editor repo.
WEB_SUFFIXES = (".vue", ".ts", ".css", ".html")
# CoronaEditor ships them; vision bundles third-party web assets; build output is generated.
ALLOWED_PREFIXES = ("CoronaEditor/", "src/vision/", "build/")
ALLOWED_PREFIXES += ("docs/", "build_tools/")
# Game projects own their UI page; test fixtures are project data, not editor sources.
ALLOWED_PREFIXES += ("tests/fixtures/",)


def tracked_web_sources() -> list[str]:
    output = subprocess.check_output(
        ["git", "ls-files", "-z"], cwd=REPO_ROOT, encoding="utf-8"
    )
    return [path for path in output.split("\0")
            if path and (REPO_ROOT / path).is_file()]


def test_no_web_sources_outside_the_editor_repository():
    """Relative writes that miss their target used to land in src/ and get committed."""
    offenders = [
        path
        for path in tracked_web_sources()
        if path.endswith(WEB_SUFFIXES) and not path.startswith(ALLOWED_PREFIXES)
    ]
    assert offenders == [], (
        "frontend sources leaked into the engine checkout: " + ", ".join(offenders)
    )
