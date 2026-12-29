"""Host-facing entrypoint for the embedded Python runtime."""

import os

if os.environ.get("CORONA_CLI_SCRIPT") or os.environ.get("CORONA_CLI_EXPR"):
    # No editor, RPC socket, MCP server or game session for batch scripts.
    editor = None

    def run():
        pass

    def loop():
        import runpy
        import sys
        import time
        import traceback
        import CoronaEngine as ce

        try:
            # Scene creation is valid only after the SDK has finished initialization.
            deadline = time.monotonic() + 30
            while not ce.engine.state().initialized:
                if ce.should_stop() or time.monotonic() >= deadline:
                    raise RuntimeError("Timed out waiting for the engine")
                time.sleep(.01)
            script = os.environ.pop("CORONA_CLI_SCRIPT", "")
            if script:
                sys.argv = [script]
                sys.path.insert(0, os.path.dirname(script))
                runpy.run_path(script, run_name="__main__")
            else:
                sys.argv = ["-c"]
                exec(compile(os.environ.pop("CORONA_CLI_EXPR"), "<cli>", "exec"), {"__name__": "__main__"})
        except SystemExit as exc:
            if exc.code is None or exc.code == 0:
                os.environ["CORONA_CLI_OK"] = "1"
            else:
                print(f"Script exited with {exc.code}", file=sys.stderr)
        except BaseException:
            traceback.print_exc()
        else:
            os.environ["CORONA_CLI_OK"] = "1"
        finally:
            sys.stdout.flush()
            sys.stderr.flush()
            ce.engine.exit()
        # The plugin considers an early loop return a runtime failure.
        while not ce.should_stop():
            time.sleep(.01)
        return {}
else:
    from host.bootstrap import editor, loop, run

__all__ = ["editor", "loop", "run"]
