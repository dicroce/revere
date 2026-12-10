"""Removing a camera is done as a signed-in person: the recorder refuses the local token for it."""
from __future__ import annotations

import json
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from revere_harness.api import Api, ApiError

LOCAL = "local-token"
SESSION = "a-persons-session"


class _Recorder:
    """A stand-in for the recorder's web API that keeps the rules /remove_camera has."""

    def __init__(self, login_token: str | None = SESSION) -> None:
        self.calls: list[tuple[str, str, dict]] = []
        self.password: str | None = None
        self.login_token = login_token
        outer = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args) -> None:
                pass

            def do_POST(self) -> None:
                body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
                token = self.headers.get("Authorization", "").removeprefix("Bearer ")
                outer.calls.append((self.path, token, body))
                status, answer = outer.answer(self.path, token, body)
                data = json.dumps(answer).encode()
                self.send_response(status)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}"

    def answer(self, path: str, token: str, body: dict) -> tuple[int, dict]:
        if path == "/set_password":
            if token != LOCAL:
                return 401, {"error": "Provide a valid token."}
            self.password = body["new_password"]
            return 200, {"status": "ok"}
        if path == "/login":
            if body.get("password") != self.password:
                return 401, {"error": "Wrong password."}
            return 200, {"token": self.login_token} if self.login_token else {}
        if path == "/remove_camera":
            if token != SESSION:
                return 403, {"error": "Only a signed-in person removes a camera."}
            if body.get("delete_files") and body.get("password") != self.password:
                return 403, {"error": "Enter the web password to delete recordings."}
            return 200, {"status": "ok"}
        return 404, {}

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()


@pytest.fixture
def recorder():
    made = _Recorder()
    yield made
    made.close()


def test_a_camera_is_removed_as_a_signed_in_person_with_the_password(recorder):
    api = Api(recorder.url, LOCAL)
    assert api.remove_camera("cam1") == {"status": "ok"}
    path, token, body = recorder.calls[-1]
    assert (path, token) == ("/remove_camera", SESSION)
    assert body == {"camera_id": "cam1", "delete_files": True, "password": recorder.password}
    assert recorder.password


def test_the_local_token_alone_is_refused_by_this_recorder(recorder):
    # What the harness did before: the stand-in refuses it as the recorder does, so the test above proves something.
    api = Api(recorder.url, LOCAL)
    status, _ = api.request("POST", "/remove_camera", body={"camera_id": "cam1", "delete_files": True})
    assert status == 403


def test_it_signs_in_once_for_many_removals(recorder):
    api = Api(recorder.url, LOCAL)
    for name in ("cam1", "cam2", "cam3"):
        api.remove_camera(name, delete_files=False)
    paths = [path for path, _, _ in recorder.calls]
    assert paths.count("/set_password") == 1 and paths.count("/login") == 1 and paths.count("/remove_camera") == 3


def test_removals_from_several_threads_share_one_sign_in(recorder):
    api = Api(recorder.url, LOCAL)
    threads = [threading.Thread(target=api.remove_camera, args=(f"cam{i}",)) for i in range(8)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    paths = [path for path, _, _ in recorder.calls]
    assert paths.count("/set_password") == 1 and paths.count("/login") == 1 and paths.count("/remove_camera") == 8


def test_other_requests_keep_the_local_token(recorder):
    api = Api(recorder.url, LOCAL)
    api.remove_camera("cam1")
    api.request("POST", "/anything", body={})
    assert recorder.calls[-1][1] == LOCAL


def test_a_refusal_is_raised_with_its_status(recorder):
    api = Api(recorder.url, LOCAL)
    api.sign_in()
    api.web_password = "not-the-password"
    with pytest.raises(ApiError) as raised:
        api.remove_camera("cam1")
    assert raised.value.status == 403


def test_a_login_without_a_token_fails_clearly():
    made = _Recorder(login_token=None)
    try:
        with pytest.raises(ApiError, match="without a token"):
            Api(made.url, LOCAL).remove_camera("cam1")
    finally:
        made.close()
