"""In-process UI loopback transport. Only drain() may execute business handlers."""
import asyncio
from concurrent.futures import Future
import json
import queue
import secrets
import threading

from websockets.asyncio.server import serve
from websockets.exceptions import ConnectionClosed

from shared import signals


def error(code, message, data=None):
    return {"error": {"code": code, "message": message, "data": data}}


class UiRpc:
    def __init__(self, dispatch, *, game=False):
        self.prefixes = ("game.",) if game else ("project.", "blueprint.", "editor.", "ui.")
        self.dispatch = dispatch
        self.disconnected = None if game else queue.SimpleQueue()
        self.pending = queue.Queue(maxsize=64)
        self.token = secrets.token_hex(32)
        self.ready = Future()
        self.thread = threading.Thread(target=self._run, name="ui-rpc", daemon=True)

    def __enter__(self):
        self.thread.start()
        self.ready.result()
        return self

    def __exit__(self, *_):
        self.loop.call_soon_threadsafe(self.stop.set)
        self.thread.join()

    def _run(self):
        try:
            asyncio.run(self._serve())
        except Exception as exc:
            if not self.ready.done():
                self.ready.set_exception(exc)
            else:
                raise

    async def _serve(self):
        self.loop = asyncio.get_running_loop()
        self.stop = asyncio.Event()
        async with serve(self._handle, "127.0.0.1", 0, origins=["null", "file://"],
                         compression=None, max_size=16 << 20, close_timeout=1) as server:
            self.port = server.sockets[0].getsockname()[1]
            self.url = f"ws://127.0.0.1:{self.port}"
            self.ready.set_result(None)
            await self.stop.wait()

    async def _handle(self, ws):
        origin = signals.OperationOrigin(client_id="ui-" + secrets.token_hex(16))
        tasks = {}
        try:
            token = await asyncio.wait_for(ws.recv(), 5)
            if not isinstance(token, str) or not token.isascii() or not secrets.compare_digest(token, self.token):
                await ws.close(1008)
                return
            async for raw in ws:
                try:
                    msg = json.loads(raw)
                except (ValueError, UnicodeError, RecursionError):
                    await self._reply(ws, None, error(-32700, "Invalid JSON"))
                    continue
                if (isinstance(msg, dict) and msg.get("jsonrpc") == "2.0"
                        and msg.get("method") == "$/cancelRequest" and "id" not in msg
                        and isinstance(msg.get("params"), dict) and type(msg["params"].get("id")) is int):
                    # Future.cancel races safely with drain's set_running_or_notify_cancel.
                    entry = tasks.get(msg["params"]["id"])
                    if entry is not None:
                        entry[0].cancel()
                    continue
                if (not isinstance(msg, dict) or msg.get("jsonrpc") != "2.0"
                        or type(msg.get("id")) is not int or not isinstance(msg.get("method"), str)
                        or not isinstance(msg.get("params", {}), dict)):
                    await self._reply(ws, None, error(-32600, "Invalid request"))
                    continue
                key, method = msg["id"], msg["method"]
                if key in tasks:
                    await ws.close(1008, "Duplicate request id")
                    return
                if not method.startswith(self.prefixes):
                    await self._reply(ws, key, error(-32601, "Unknown UI method"))
                    continue
                result = Future()
                try:
                    self.pending.put_nowait((method, msg.get("params", {}), result, origin))
                except queue.Full:
                    await self._reply(ws, key, error(-32001, "UI queue full"))
                    continue
                tasks[key] = result, asyncio.create_task(self._finish(ws, key, result, tasks))
        except (ConnectionClosed, TimeoutError):
            pass
        finally:
            active = []
            for result, task in list(tasks.values()):
                result.cancel()
                task.cancel()
                active.append(task)
            await asyncio.gather(*active, return_exceptions=True)
            if self.disconnected is not None:
                self.disconnected.put(origin.client_id)

    async def _finish(self, ws, key, result, tasks):
        try:
            await self._reply(ws, key, await asyncio.wrap_future(result))
        except ConnectionClosed:
            pass
        finally:
            result.cancel()
            tasks.pop(key, None)

    async def _reply(self, ws, key, body):
        header = {"jsonrpc": "2.0", "id": key}
        try:
            data = json.dumps(header | body, allow_nan=False)
        except (TypeError, ValueError, RecursionError):
            data = json.dumps(header | error(-32603, "Invalid response"))
        await ws.send(data)

    def drain(self):
        if self.disconnected is not None:
            from editor import leases as editor_leases
            editor_leases.cleanup()
            while not self.disconnected.empty():
                editor_leases.cleanup(self.disconnected.get_nowait())
        # Bound the work admitted per tick. Never call scene APIs on the socket thread.
        for _ in range(8):
            try:
                method, params, result, origin = self.pending.get_nowait()
            except queue.Empty:
                return
            if not result.set_running_or_notify_cancel():
                continue
            try:
                with signals.operation_scope(origin):
                    body = {"result": self.dispatch(method, params)}
            except Exception as exc:
                failure = signals.failure_payload(exc)
                body = error(-32000, failure["message"], failure)
            result.set_result(body)
