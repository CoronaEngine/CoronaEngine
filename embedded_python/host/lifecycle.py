"""Editor runtime lifecycle: one state machine, one watchdog, one shutdown path.

The service registry and the Web dispatcher are gone: Web -> Python has no transport any more,
and Python reaches the scene through the native module's dynamic namespaces. What remains is what
the two host entrypoints need - an idempotent start, a stop flag, a frame hook and a single
shutdown path.
"""

import logging
import sys
import threading

from host import native

logger = logging.getLogger(__name__)


class CoronaEditor:
    """Process-wide runtime state. Never instantiated; the host calls it by class."""

    _runtime_state = "created"
    _shutdown_requested = False
    _runtime_initialized = False
    _runtime_started = False
    _last_runtime_warning = {}
    _shutdown_snapshot = None
    _runtime_watchdog_error_logged = False
    _runtime_watchdog_file = None

    @classmethod
    def _set_state(cls, state):
        """Record and log one lifecycle transition."""
        cls._runtime_state = state
        logger.info("event=runtime.lifecycle.state state=%s", state)

    @classmethod
    def initialize_runtime(cls):
        if cls._shutdown_requested:
            return False
        if cls._runtime_initialized:
            return True
        cls._set_state("initializing")
        cls._runtime_initialized = True
        cls._set_state("initialized")
        return True

    @classmethod
    def start_runtime(cls):
        if cls._shutdown_requested:
            return False
        if not cls._runtime_initialized:
            cls.initialize_runtime()
        cls._runtime_started = True
        cls._set_state("running")
        return True

    @classmethod
    def request_shutdown(cls):
        cls._shutdown_requested = True
        logger.info("event=runtime.lifecycle.shutdown_requested state=%s", cls._runtime_state)
        if cls._runtime_state not in ("stopped", "stopping"):
            cls._set_state("stop_requested")

    @classmethod
    def checkpoint(cls):
        if cls._shutdown_requested:
            raise RuntimeError("Python runtime shutdown requested")
        return True

    @classmethod
    def _warn_runtime_phase(cls, phase, elapsed_ms, threshold):
        if elapsed_ms < threshold:
            return
        import time as _time

        now = _time.monotonic()
        last = cls._last_runtime_warning.get(phase, 0.0)
        if now - last < 5.0:
            return
        logger.warning(
            "event=python.lifecycle.overrun phase=%s elapsed_ms=%.2f state=%s",
            phase, elapsed_ms, cls._runtime_state)
        cls._last_runtime_warning[phase] = now

    @classmethod
    def shutdown_runtime(cls):
        """Stop the runtime once and return the snapshot; safe to call twice."""
        cls._cancel_runtime_watchdog()
        if cls._runtime_state == "stopped":
            return cls._shutdown_snapshot or {
                "runtime_state": "stopped",
                "python_threads": [],
            }
        cls.request_shutdown()
        cls._set_state("stopping")
        cls._runtime_started = False
        cls._set_state("stopped")
        cls._shutdown_snapshot = {
            "runtime_state": cls._runtime_state,
            "python_threads": [
                {
                    "name": thread.name,
                    "ident": thread.ident,
                    "daemon": thread.daemon,
                    "alive": thread.is_alive(),
                }
                for thread in threading.enumerate()
            ],
        }
        return cls._shutdown_snapshot

    @classmethod
    def _set_native_runtime_phase(cls, phase):
        try:
            module = native.load()
            setter = getattr(module, "python_runtime_phase", None) if module is not None else None
            if callable(setter):
                setter(str(phase))
        except Exception:
            logger.debug("event=runtime.phase.set_failed phase=%s", phase, exc_info=True)

    @classmethod
    def _cancel_runtime_watchdog(cls):
        import faulthandler

        output = cls._runtime_watchdog_file
        if output is None:
            return
        try:
            faulthandler.cancel_dump_traceback_later()
            if sys.platform != "win32" and faulthandler.is_enabled():
                faulthandler.disable()
        finally:
            cls._runtime_watchdog_file = None
            output.close()

    @classmethod
    def _disarm_runtime_watchdog(cls):
        """Cancel the hang timer, keeping its file open.

        The loop sleeps between frames, so the timer may cover only the work region. Closing
        the file here would reopen and log it again on every frame; ``_cancel_runtime_watchdog``
        remains the shutdown path.
        """
        import faulthandler

        try:
            # is_enabled() tracks the crash handler, independently of the timer.
            if cls._runtime_watchdog_file is not None:
                faulthandler.cancel_dump_traceback_later()
        except Exception:
            logger.debug("event=runtime.watchdog.disarm_failed", exc_info=True)

    @classmethod
    def _arm_runtime_watchdog(cls):
        import faulthandler

        if cls._shutdown_requested:
            return
        try:
            if cls._runtime_watchdog_file is None:
                from pathlib import Path

                output_path = Path(sys.executable).resolve().parent / "logs" / "python_faulthandler.log"
                output_path.parent.mkdir(parents=True, exist_ok=True)
                cls._runtime_watchdog_file = output_path.open(
                    "a", encoding="utf-8", buffering=1)
                # Windows file dialogs raise handled UI Automation RPC exceptions.
                # CPython's process-wide exception hook can crash while walking
                # Python frames on those native threads. The hang timer needs no hook.
                if sys.platform != "win32":
                    faulthandler.enable(file=cls._runtime_watchdog_file, all_threads=True)
                logger.info("event=runtime.watchdog.armed path=%s", output_path)
            faulthandler.cancel_dump_traceback_later()
            faulthandler.dump_traceback_later(
                2.0, repeat=True, file=cls._runtime_watchdog_file)
        except Exception:
            output = cls._runtime_watchdog_file
            cls._runtime_watchdog_file = None
            if output is not None:
                output.close()
            if not cls._runtime_watchdog_error_logged:
                logger.exception("event=runtime.watchdog.arm_failed")
                cls._runtime_watchdog_error_logged = True

    @classmethod
    def _update_runtime_impl(cls):
        import time as _time

        runtime_start = _time.perf_counter()
        if cls._shutdown_requested or not cls._runtime_started:
            return False
        cls.checkpoint()
        # The host loop sleeps between frames; covering that idle time would dump a thread
        # traceback on every frame whose idle period reaches the watchdog.
        cls._arm_runtime_watchdog()
        try:
            elapsed_ms = (_time.perf_counter() - runtime_start) * 1000.0
            cls._warn_runtime_phase("update", elapsed_ms, 50.0)
            return True
        finally:
            cls._disarm_runtime_watchdog()

    @classmethod
    def update_runtime(cls):
        cls._set_native_runtime_phase("update_entry")
        try:
            return cls._update_runtime_impl()
        finally:
            cls._set_native_runtime_phase("idle")
