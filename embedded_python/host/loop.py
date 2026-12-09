"""The embedded Python host loop.

C++ enters the runtime once (``PythonAPI::enter_runtime``); this loop owns the frame until the
host asks it to stop, then runs the one shutdown path. There is no request queue today: the
transport that fed one went with the Web layer. The insertion point stays visible - a request
drain belongs before ``update()`` once a transport lands.
"""

import logging
import time

logger = logging.getLogger(__name__)


def _report(phase, name):
    """Name the loop's next action for the native side; never fail the loop.

    ``phase`` is diagnostics. The loop is the last line of defence for the editor tick and the
    shutdown path, so a reporter that raises must not abort a frame.
    """
    try:
        phase(name)
    except Exception:
        logger.debug("event=runtime.phase.report_failed phase=%s", name, exc_info=True)


def _run_drain(drain):
    """Run the signal drain; a failing handler must not abort the frame."""
    if drain is None:
        return
    try:
        drain()
    except Exception:
        logger.warning("event=runtime.signal.failed", exc_info=True)


def run_loop(engine, editor, *, phase=lambda name: None, poll_interval=0.004,
             update_period=1.0 / 60.0, clock=time.perf_counter, sleep=time.sleep,
             drain=None):
    """Tick the editor on a fixed period and return the shutdown snapshot.

    ``engine`` is injected rather than imported so the loop stays testable without an
    interpreter. ``phase`` names what the loop is about to do; it is diagnostics only, and
    ``_report`` keeps a raising reporter from changing the loop's behaviour. ``drain`` is the
    editor-signal pickup; it runs once per update, before the editor sees the frame.
    """
    next_update = clock()
    snapshot = None
    try:
        while not engine.should_stop():
            _report(phase, "waiting")
            now = clock()
            if now >= next_update:
                _report(phase, "update_runtime")
                _run_drain(drain)
                editor.update_runtime()
                next_update += update_period
                # A frame that overran its period must not leave a backlog of catch-up
                # frames behind it: re-anchor the deadline instead of replaying them.
                finished = clock()
                if next_update <= finished:
                    next_update = finished + update_period
                continue
            # Sleep only while there is nothing to do; the last sleep is truncated to the
            # update deadline so the tick stays on its absolute schedule.
            sleep(min(poll_interval, next_update - now))
    finally:
        snapshot = editor.shutdown_runtime()
    return snapshot
