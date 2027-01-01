"""Exercise CEF in the actual Player with isolated startup files and a local page."""
from pathlib import Path


def check_game(ctx):
    import ctypes
    import time
    from host import bootstrap

    directory = Path(__file__).resolve().parents[1]
    expected = (directory / "enabled").exists()
    loaded = ctypes.windll.kernel32.GetModuleHandleW
    loaded.argtypes = [ctypes.c_wchar_p]
    loaded.restype = ctypes.c_void_p
    deadline = time.monotonic() + (35 if expected else 2)
    while time.monotonic() < deadline and not (directory / "painted").exists():
        yield 0.0
    if expected:
        # Give the display DAG time to stage the first completed frame.
        yield 1.0
    if all(bool(loaded(name)) == expected for name in ("corona_cef_plugin.dll", "libcef.dll")):
        (directory / "modules-ok").touch()
    bootstrap._game_runtime.quit()


HANDLERS = {"start": [check_game]}


def main():
    import argparse
    import http.server
    import json
    import os
    import shutil
    import subprocess
    import tempfile
    import threading

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    args = parser.parse_args()
    exe = args.engine.resolve(strict=True)
    if os.name != "nt":
        parser.error("This DLL residency check requires Windows")
    root = Path(__file__).resolve().parents[2]
    for enabled in (False, True):
        with tempfile.TemporaryDirectory(prefix="cef-check-", dir=root / "build") as tmp:
            cwd = Path(tmp)
            game = cwd / "game"
            shutil.copytree(root / "tests/fixtures/wolf_demo", game)
            shutil.copyfile(__file__, game / "blueprints/zz_cef_check.py")
            if enabled:
                (game / "enabled").touch()
            plugins = [
                {"name": "cef", "path": "plugins/cef/corona_cef_plugin", "enabled": enabled},
                {"name": "python", "path": "plugins/python/corona_python_plugin"},
            ]
            (cwd / "CoronaEngine.json").write_text(json.dumps({"plugins": plugins}), encoding="utf-8")

            class Receipt(http.server.BaseHTTPRequestHandler):
                def do_GET(self):
                    if self.path == "/ready":
                        (game / "painted").touch()
                    self.send_response(204)
                    self.end_headers()

            with http.server.HTTPServer(("127.0.0.1", 0), Receipt) as server:
                url = f"http://127.0.0.1:{server.server_port}/ready"
                (game / "ui/index.html").write_text(
                    '<body style="background:green"><script>'
                    'const b = window.coronaNative;'
                    'function ready(){'
                    'if (!b || !b.__rpcEndpoint || b.__reflection || b.__subscribeScene) return;'
                    'if (!/^[0-9]+:[0-9a-f]{64}$/.test(b.__rpcEndpoint())) {setTimeout(ready, 50); return;}'
                    f'requestAnimationFrame(() => new Image().src = "{url}");'
                    '} ready();</script>',
                    encoding="utf-8")
                worker = threading.Thread(target=server.serve_forever, daemon=True)
                worker.start()
                try:
                    trace = cwd / "frame-trace.log"
                    with trace.open("wb") as stream:
                        process = subprocess.run(
                            [str(exe), "--game", str(game)], timeout=85, cwd=cwd, stderr=stream,
                            env=dict(os.environ, CORONA_GAME_USER_DIR=str(cwd / "user"),
                                     CORONA_UI_FRAME_TRACE="1", CORONA_UI_RPC="stale"))
                    log = trace.read_bytes()
                    if process.returncode or (b"op=dag_upload " in log) != enabled:
                        raise RuntimeError(f"Display upload check failed with {enabled=}: {log[-1200:]!r}")
                finally:
                    server.shutdown()
                    worker.join()
            if not (game / "modules-ok").exists() or (game / "painted").exists() != enabled:
                raise RuntimeError(f"Unexpected CEF module or page state with enabled={enabled}")
            print(f"CEF enabled={enabled}: module, page privileges and display upload checks passed", flush=True)


if __name__ == "__main__":
    main()
