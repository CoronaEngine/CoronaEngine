"""Names the shell may ask the runtime to handle.

Both runtime modes dispatch UI RPC methods here. Only explicitly registered handlers run.
"""
from __future__ import annotations

from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import dataclass, replace
from uuid import uuid4

from shared.errors import BridgeError


@dataclass(frozen=True)
class OperationOrigin:
    """Trusted transport metadata. A connection ID is not an authenticated user."""
    client_id: str
    user_id: str | None = None
    agent_id: str | None = None
    task_id: str | None = None
    transaction_id: str | None = None
    source: str = "user"
    stateless: bool = False
    edit_id: str | None = None
    document_leases: tuple[str, ...] = ()

    @property
    def participant(self):
        """Only trusted transport IDs grant ownership. Display aliases are never credentials."""
        if self.source == "external-agent":
            return (self.source, self.user_id, "agent", self.agent_id) if self.agent_id else (
                self.source, self.user_id, "connection", self.client_id)
        return (self.source, self.user_id, "user", self.user_id or self.client_id)

    def history_ticket(self):
        if self.source == "external-agent" and self.stateless and not self.user_id and not self.agent_id:
            return uuid4().hex
        return None

    def can_replay(self, owner, ticket=None, supplied=None):
        if self.client_id == "mcp-unidentified":
            return False
        if ticket:
            return (self.stateless and self.source == "external-agent" and not self.user_id
                    and not self.agent_id and isinstance(supplied, str) and supplied == ticket)
        # Authenticated users may review and undo their own agents' tasks.
        return self.participant == owner or bool(
            self.source == "user" and self.user_id and self.user_id == owner[1])


_origin = ContextVar("operation_origin", default=None)


def current_origin():
    return _origin.get()


@contextmanager
def operation_scope(origin: OperationOrigin):
    """Keep a logical command grouped, without leaking identity to the next dispatch."""
    if origin.transaction_id is None:
        origin = replace(origin, transaction_id=uuid4().hex)
    # The synchronous editor dispatcher and MCP tool run SDK calls on the
    # current thread. Older engine builds do not expose the correlation hook.
    from host import native
    exchange = getattr(getattr(native.load(), "scene", None), "exchange_operation_id", None)
    token = _origin.set(origin)
    try:
        previous = exchange(origin.transaction_id) if exchange else None
        try:
            yield
        finally:
            if exchange:
                exchange(previous)
    finally:
        _origin.reset(token)


_handlers = {}


def register(name, handler):
    if not name or not callable(handler):
        raise ValueError("A signal needs a name and a callable handler")
    _handlers[name] = handler


def names():
    """Every registered signal, sorted."""
    return sorted(_handlers)


def dispatch(name, payload=None):
    """Run the handler for `name` and return its result."""
    handler = _handlers.get(name)
    if handler is None:
        raise BridgeError("INVALID_ARGUMENT", f"Unknown signal: {name}")
    return handler(payload or {})


def failure_payload(error):
    """The settled JSON for a refused signal: code, message, and optional details.

    ``details`` carries what a caller can act on without parsing prose (the line of a
    syntax error, the field that failed); it stays out of the payload when empty.
    """
    payload = {"code": getattr(error, "code", "SERVICE_FAILED"), "message": str(error)}
    details = getattr(error, "details", None)
    if details:
        payload["details"] = details
    return payload
