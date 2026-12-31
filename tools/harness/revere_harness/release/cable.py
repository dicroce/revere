"""The cable between a simulated camera and Revere: it can be pulled while the camera goes on sending."""
from __future__ import annotations

import contextlib
import socket
import threading
import time


class Cable:
    """Passes every connection to its own port on to the camera's, on this computer."""

    def __init__(self, to_port: int) -> None:
        self.to_port = to_port
        self.connections: list[float] = []      # when each one came
        self._open: set[socket.socket] = set()
        self._lock = threading.Lock()
        self._door = socket.create_server(("127.0.0.1", 0))
        self.port: int = self._door.getsockname()[1]
        threading.Thread(target=self._let_in, daemon=True).start()

    def _let_in(self) -> None:
        while True:
            try:
                revere, _ = self._door.accept()
            except OSError:
                return      # stop()
            try:
                camera = socket.create_connection(("127.0.0.1", self.to_port), timeout=5.0)
            except OSError:
                revere.close()
                continue
            camera.settimeout(None)
            for end in (revere, camera):
                end.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            with self._lock:
                self.connections.append(time.time())
                self._open |= {revere, camera}
            for a, b in ((revere, camera), (camera, revere)):
                threading.Thread(target=self._pass_on, args=(a, b), daemon=True).start()

    def _pass_on(self, a: socket.socket, b: socket.socket) -> None:
        with contextlib.suppress(OSError):
            while data := a.recv(65536):
                b.sendall(data)
        self._end({a, b})

    def _end(self, sockets: set[socket.socket]) -> None:
        for s in sockets:
            # Closing alone doesn't wake a thread that waits for data.
            with contextlib.suppress(OSError):
                s.shutdown(socket.SHUT_RDWR)
            s.close()
        with self._lock:
            self._open -= sockets

    def pull(self) -> float:
        """End every connection there is. Returns when."""
        with self._lock:
            sockets = set(self._open)
        if not sockets:
            raise RuntimeError("nothing is connected, so there is nothing to cut")
        when = time.time()
        self._end(sockets)
        return when

    def stop(self) -> None:
        with contextlib.suppress(OSError):
            self._door.shutdown(socket.SHUT_RDWR)
        self._door.close()
        with self._lock:
            sockets = set(self._open)
        self._end(sockets)
