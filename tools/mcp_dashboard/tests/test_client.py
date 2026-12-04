"""AgentClient against a fake control socket: a timed-out call is sent once, and its late reply is never taken as
the answer to the call after it. Both happened with a slow simulator run: the run was sent twice, and every reply
after it arrived one call late."""

from __future__ import annotations

import json
import os
import socket
import tempfile
import threading
import time

import pytest

from redline_mcp.client import AgentClient


class FakeApp:
    """Answers each request; `slow` methods answer after `delay` seconds. Records every request it reads."""

    def __init__(self, slow: set[str], delay: float) -> None:
        self.dir = tempfile.mkdtemp()
        self.path = os.path.join(self.dir, "app.sock")
        self.slow, self.delay = slow, delay
        self.requests: list[str] = []
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(self.path)
        self.server.listen()
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self) -> None:
        while True:
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    def _serve(self, conn: socket.socket) -> None:
        buf = b""
        with conn:
            while True:
                try:
                    chunk = conn.recv(65536)
                except OSError:
                    return
                if not chunk:
                    return
                buf += chunk
                while b"\n" in buf:
                    line, _, buf = buf.partition(b"\n")
                    req = json.loads(line)
                    self.requests.append(req["method"])
                    if req["method"] in self.slow:
                        time.sleep(self.delay)
                    try:
                        conn.sendall((json.dumps({"jsonrpc": "2.0", "id": req["id"], "result": req["method"]}) + "\n").encode())
                    except OSError:
                        return

    def close(self) -> None:
        self.server.close()


@pytest.fixture
def app():
    a = FakeApp(slow={"run"}, delay=0.6)
    yield a
    a.close()


def test_a_timed_out_call_is_not_sent_again(app):
    c = AgentClient(app.path, timeout=0.2)
    with pytest.raises(TimeoutError):
        c.call("run")
    time.sleep(0.8)
    assert app.requests.count("run") == 1


def test_a_late_reply_is_not_the_next_calls_answer(app):
    c = AgentClient(app.path, timeout=0.2)
    with pytest.raises(TimeoutError):
        c.call("run")
    time.sleep(0.8)  # the late reply has been sent by now
    assert c.call("status") == "status"
    assert c.call("list") == "list"


def test_the_calls_own_deadline_is_waited_for(app):
    c = AgentClient(app.path, timeout=0.2)
    assert c.call("run", {"_timeout_ms": 1000}) == "run"
