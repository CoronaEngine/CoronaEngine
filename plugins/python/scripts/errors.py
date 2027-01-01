"""Typed refusals shared by the archive and SDK layers.

A refusal names the business code the caller branches on, never a message to parse. The
vocabulary lives in ``tests/embedded_python/rejection_codes.py`` so the guard and the contract agree.
"""


class BridgeError(Exception):
    def __init__(self, code: str, message: str, details: dict | None = None):
        super().__init__(message)
        self.code = code or "SERVICE_FAILED"
        self.message = message or ""
        self.details = details or None


__all__ = ["BridgeError"]
