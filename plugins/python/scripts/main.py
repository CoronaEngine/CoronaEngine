"""Host-facing entrypoint for the embedded Python runtime."""

import os

import CoronaEngine as ce

_command = ce._context.script_command()
if _command is not None:
    # No editor, RPC socket, MCP server or game session for batch scripts.
    editor = None

    def run():
        pass

    def loop():
        import runpy
        import sys
        import time
        import traceback

        try:
            # Scene creation is valid only after the SDK has finished initialization.
            deadline = time.monotonic() + 30
            while not ce.engine.state().initialized:
                if ce._context.should_stop() or time.monotonic() >= deadline:
                    raise RuntimeError("Timed out waiting for the engine")
                time.sleep(.01)
            script, expression = _command
            if script:
                sys.argv = [script]
                sys.path.insert(0, os.path.dirname(script))
                runpy.run_path(script, run_name="__main__")
            else:
                sys.argv = ["-c"]
                exec(compile(expression, "<cli>", "exec"), {"__name__": "__main__"})
        except SystemExit as exc:
            if exc.code is None or exc.code == 0:
                ce._context.script_succeeded()
            else:
                print(f"Script exited with {exc.code}", file=sys.stderr)
        except BaseException:
            traceback.print_exc()
        else:
            ce._context.script_succeeded()
        finally:
            sys.stdout.flush()
            sys.stderr.flush()
            ce.engine.exit()
        # The plugin considers an early loop return a runtime failure.
        while not ce._context.should_stop():
            time.sleep(.01)
        return {}
else:
    from host.bootstrap import editor, loop, run

__all__ = ["editor", "loop", "run"]
