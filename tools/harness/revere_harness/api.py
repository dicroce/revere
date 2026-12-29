"""Client for the recorder's local HTTP API, as the tests use it."""

from __future__ import annotations

import json
import secrets
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone


class ApiError(RuntimeError):
    """Carries .status (int) and .body (str)."""

    def __init__(self, status: int, body: str) -> None:
        super().__init__(f"HTTP {status}: {body}")
        self.status = status
        self.body = body


def iso(t: datetime.datetime) -> str:
    """UTC time as 'YYYY-MM-DDTHH:MM:SS.mmmZ'."""
    if t.tzinfo is None:
        t = t.replace(tzinfo=timezone.utc)
    return t.strftime("%Y-%m-%dT%H:%M:%S.") + f"{t.microsecond // 1000:03d}Z"


def parse_iso(text: str) -> datetime.datetime:
    """Inverse of iso; returns an aware UTC datetime."""
    # Accepts with or without milliseconds
    if "." in text:
        fmt = "%Y-%m-%dT%H:%M:%S.%fZ"
    else:
        fmt = "%Y-%m-%dT%H:%M:%SZ"
    dt = datetime.strptime(text, fmt)
    return dt.replace(tzinfo=timezone.utc)


def utcnow() -> datetime.datetime:
    """Aware UTC now."""
    return datetime.now(timezone.utc)


class Api:
    def __init__(self, base_url: str, token: str) -> None:
        self.base_url = base_url.rstrip("/")
        self.token = token
        # A signed-in person's session and the web password it was opened with (sign_in), for what the local token
        # may not do.
        self.session: str | None = None
        self.web_password: str | None = None
        self._sign_in_lock = threading.Lock()

    def request(self, method: str, path: str, query: dict | None = None, body: dict | None = None,
                timeout: float = 60.0, token: str | None = None) -> tuple[int, bytes]:
        """Send HTTP request; returns (status, body bytes). `token` replaces the local token for this request."""
        url = self.base_url + path
        if query:
            encoded = urllib.parse.urlencode(query)
            url += "?" + encoded

        headers = {"Authorization": f"Bearer {token or self.token}"}
        data = None
        if body is not None:
            data = json.dumps(body).encode("utf-8")
            headers["Content-Type"] = "application/json"

        req = urllib.request.Request(url, data=data, headers=headers, method=method)
        try:
            resp = urllib.request.urlopen(req, timeout=timeout)
            return (resp.status, resp.read())
        except urllib.error.HTTPError as e:
            # An error status is still an answer; only a failed connection raises.
            return (e.code, e.read())
        except Exception as e:
            raise ApiError(0, str(e)) from e

    def get_json(self, path: str, **query) -> object:
        """GET request; raises ApiError unless status is 200."""
        status, body = self.request("GET", path, query=query)
        if status != 200:
            raise ApiError(status, body.decode("utf-8", errors="replace"))
        return json.loads(body)

    def post_json(self, path: str, body: dict) -> object:
        """POST request; raises ApiError unless status is 200."""
        status, resp_body = self.request("POST", path, body=body)
        if status != 200:
            raise ApiError(status, resp_body.decode("utf-8", errors="replace"))
        return json.loads(resp_body)

    def picture(self, camera_id: str, width: int = 640, behind_s: float = 3.0) -> bytes | None:
        """A JPEG of what the recorder has recorded of the camera a moment ago, or None.

        A snapshot is taken from the recorder, never from the fake camera: a second RTSP client on the fake camera
        makes its media seek, which resets its timeline under the recorder that is recording it.
        """
        at = utcnow() - datetime.timedelta(seconds=behind_s)
        try:
            status, body = self.request("GET", "/jpg", query={"camera_id": camera_id, "start_time": iso(at),
                                                              "width": width, "height": width * 9 // 16}, timeout=20.0)
        except ApiError:
            return None
        return body if status == 200 and body[:2] == b"\xff\xd8" else None

    def cameras(self, timeout: float | None = None) -> list[dict]:
        """GET /cameras -> the 'cameras' list. `timeout` (seconds) replaces the usual long one for a caller that
        must not be kept waiting."""
        if timeout is None:
            data = self.get_json("/cameras")
        else:
            status, body = self.request("GET", "/cameras", timeout=timeout)
            if status != 200:
                raise ApiError(status, body.decode("utf-8", errors="replace"))
            data = json.loads(body)
        return data.get("cameras", [])

    def camera(self, name: str) -> dict | None:
        """Entry whose 'camera_name' equals name."""
        for cam in self.cameras():
            if cam.get("camera_name") == name:
                return cam
        return None

    def wait_for_camera(self, name: str, timeout: float = 30.0) -> dict:
        """Poll once a second until camera(name) is not None."""
        deadline = utcnow().timestamp() + timeout
        while True:
            cam = self.camera(name)
            if cam is not None:
                return cam
            if utcnow().timestamp() > deadline:
                raise ApiError(0, f"Timeout waiting for camera '{name}'")
            time.sleep(1.0)

    def add_camera(self, name: str, username: str, password: str, profile_token: str = "main",
                   retention_days: float = 0.02, motion: bool = True, find_s: float = 30.0) -> dict:
        """Add a discovered camera to the recorder, which has `find_s` seconds to find it."""
        cam = self.wait_for_camera(name, find_s)
        camera_id = cam["id"]

        # Get profiles
        profiles_resp = self.get_json("/camera_profiles", camera_id=camera_id, username=username, password=password)
        profiles = profiles_resp.get("profiles", [])
        tokens = [p["token"] for p in profiles]
        if profile_token not in tokens:
            raise ApiError(0, f"Profile token '{profile_token}' not found")

        return self._measure_and_record(camera_id, name, username, password, retention_days, motion, profile_token=profile_token) | {"profiles": profiles}

    def add_camera_by_address(self, name: str, rtsp_url: str, username: str, password: str, retention_days: float = 0.02, motion: bool = True) -> dict:
        """Add a camera by its RTSP address, as a person does for one that Revere doesn't find by itself."""
        added = self.post_json("/add_rtsp_camera", body={"camera_name": name, "rtsp_url": rtsp_url, "rtsp_username": username, "rtsp_password": password})
        return self._measure_and_record(added["camera_id"], name, username, password, retention_days, motion)

    def _measure_and_record(self, camera_id: str, name: str, username: str, password: str, retention_days: float, motion: bool, **profile: str) -> dict:
        # Measure camera
        measure_resp = self.get_json("/measure_camera", camera_id=camera_id, username=username, password=password, **profile)
        job_id = measure_resp["id"]

        # Poll progress
        # A measurement streams the camera for about 15 s; with several adds at once, one may wait for another's.
        deadline = utcnow().timestamp() + 150.0
        while True:
            if utcnow().timestamp() > deadline:
                raise ApiError(0, f"Timeout measuring camera {name}")
            prog = self.get_json("/measure_progress", id=job_id)
            if prog.get("failed"):
                raise ApiError(0, f"Measurement failed: {prog.get('error')}")
            if prog.get("percent_complete", 0) >= 100:
                break
            time.sleep(0.5)

        # Get result
        result = self.get_json("/measure_result", id=job_id)
        byte_rate = result.get("byte_rate", 0)
        video_codec = result.get("video_codec", "h264")

        # Configure camera
        config_body = {
            "camera_id": camera_id,
            "byte_rate": byte_rate,
            "retention_days": retention_days,
            "friendly_name": name,
            "do_motion_detection": motion,
            "username": username,
            "password": password,
        }
        self.post_json("/configure_camera", body=config_body)

        return {
            "camera_id": camera_id,
            "byte_rate": byte_rate,
            "video_codec": video_codec,
        }

    def sign_in(self) -> str:
        """Sign in as a person and return the session's token, once: later calls return the same one.

        The local token is what a plugin holds, and the recorder lets it neither remove a camera nor delete
        recordings: those take a person's session, and deleting takes the web password again with the request. A
        throwaway recorder has no web password, so one is set here (the local token may, from this machine).
        """
        with self._sign_in_lock:
            if self.session is None:
                password = secrets.token_urlsafe(12)
                self.post_json("/set_password", body={"new_password": password})
                answer = self.post_json("/login", body={"password": password})
                token = answer.get("token") if isinstance(answer, dict) else None
                if not token:
                    raise ApiError(0, "the recorder's /login answered without a token")
                self.session, self.web_password = token, password
            return self.session

    def remove_camera(self, camera_id: str, delete_files: bool = True) -> dict:
        """POST /remove_camera, as a signed-in person, with the web password for the files it deletes."""
        session = self.sign_in()
        body = {"camera_id": camera_id, "delete_files": delete_files, "password": self.web_password}
        status, answer = self.request("POST", "/remove_camera", body=body, token=session)
        if status != 200:
            raise ApiError(status, answer.decode("utf-8", errors="replace"))
        return json.loads(answer)

    def stop_camera(self, camera_id: str) -> dict:
        """POST /stop_camera: the camera stops recording until it is started, across restarts; its video is kept."""
        return self.post_json("/stop_camera", {"camera_id": camera_id})

    def start_camera(self, camera_id: str) -> dict:
        """POST /start_camera."""
        return self.post_json("/start_camera", {"camera_id": camera_id})

    def thumbnails(self, camera_id: str, start: datetime.datetime, end: datetime.datetime,
                   every_s: int | None = None) -> list[tuple[datetime.datetime, bytes]]:
        """GET /thumbnails: the camera's thumbnail strip for a span, as (time, WebP) pairs, oldest first."""
        query = {"camera_id": camera_id, "start_time": iso(start), "end_time": iso(end)}
        if every_s is not None:
            query["every_s"] = every_s
        status, body = self.request("GET", "/thumbnails", query=query)
        if status != 200:
            raise ApiError(status, body.decode("utf-8", errors="replace"))
        return unpack_thumbnails(body)

    def thumbnails_raw(self, camera_id: str, start: datetime.datetime, end: datetime.datetime,
                       every_s: int | None = None) -> tuple[int, bytes]:
        """GET /thumbnails as it came: (status, body), for callers that compare answers byte for byte."""
        query = {"camera_id": camera_id, "start_time": iso(start), "end_time": iso(end)}
        if every_s is not None:
            query["every_s"] = every_s
        return self.request("GET", "/thumbnails", query=query)

    def picture_at(self, camera_id: str, at: datetime.datetime, width: int = 640) -> tuple[int, bytes]:
        """GET /jpg for one recorded moment and size: (status, body)."""
        return self.request("GET", "/jpg", query={"camera_id": camera_id, "start_time": iso(at),
                                                  "width": width, "height": width * 9 // 16}, timeout=30.0)

    def strip_from(self, camera_id: str) -> datetime | None:
        """Where the camera's thumbnail strip begins (the X-Strip-From header of /thumbnails), or None for no strip."""
        now = utcnow()
        url = self.base_url + "/thumbnails?" + urllib.parse.urlencode(
            {"camera_id": camera_id, "start_time": iso(now), "end_time": iso(now)})
        req = urllib.request.Request(url, headers={"Authorization": f"Bearer {self.token}"}, method="GET")
        try:
            with urllib.request.urlopen(req, timeout=60.0) as resp:
                ms = int(resp.headers.get("X-Strip-From", "0") or 0)
        except Exception as e:
            raise ApiError(0, str(e)) from e
        return datetime.fromtimestamp(ms / 1000, tz=timezone.utc) if ms > 0 else None

    def thumbnails_more(self, camera_id: str, start: datetime.datetime, end: datetime.datetime) -> bool:
        """Whether a span holds more pictures than one /thumbnails answer does (its X-Thumbnail-More header)."""
        url = self.base_url + "/thumbnails?" + urllib.parse.urlencode(
            {"camera_id": camera_id, "start_time": iso(start), "end_time": iso(end)})
        req = urllib.request.Request(url, headers={"Authorization": f"Bearer {self.token}"}, method="GET")
        try:
            with urllib.request.urlopen(req, timeout=60.0) as resp:
                return resp.headers.get("X-Thumbnail-More", "0") == "1"
        except Exception as e:
            raise ApiError(0, str(e)) from e

    def contents(self, camera_id: str, start: datetime.datetime, end: datetime.datetime) -> list[tuple[datetime.datetime, datetime.datetime]]:
        """GET /contents; returns sorted list of (start, end) datetimes."""
        query = {
            "camera_id": camera_id,
            "start_time": iso(start),
            "end_time": iso(end),
        }
        data = self.get_json("/contents", **query)
        segments = data.get("segments", [])
        result = []
        for seg in segments:
            s = parse_iso(seg["start_time"])
            e = parse_iso(seg["end_time"])
            result.append((s, e))
        return sorted(result, key=lambda x: x[0])

    def detected_classes(self, camera_id: str, start: datetime.datetime, end: datetime.datetime) -> set[str]:
        """GET /analytics; the class names of every detection the recorder stored in the period."""
        query = {"camera_id": camera_id, "start_time": iso(start), "end_time": iso(end)}
        data = self.get_json("/analytics", **query)
        names: set[str] = set()
        for entry in data.get("analytics", []):
            for detection in entry.get("detections", []):
                if isinstance(detection.get("class_name"), str):
                    names.add(detection["class_name"])
        return names

    def motion_events(self, camera_id: str, start: datetime.datetime, end: datetime.datetime) -> list[dict]:
        """GET /motion_events; returns the 'motion_events' list."""
        query = {
            "camera_id": camera_id,
            "start_time": iso(start),
            "end_time": iso(end),
        }
        data = self.get_json("/motion_events", **query)
        return data.get("motion_events", [])


def gaps(segments: list[tuple[datetime.datetime, datetime.datetime]]) -> list[tuple[datetime.datetime, float]]:
    """For consecutive segments: (end of the earlier one, seconds until the next one starts)."""
    if len(segments) < 2:
        return []
    result = []
    for i in range(len(segments) - 1):
        end_curr = segments[i][1]
        start_next = segments[i + 1][0]
        delta = (start_next - end_curr).total_seconds()
        if delta > 0:
            result.append((end_curr, delta))
    return result


def unpack_thumbnails(body: bytes) -> list[tuple[datetime.datetime, bytes]]:
    """A /thumbnails body: for each picture its time (8 bytes, ms since the epoch, big-endian), what is known of it
    (2 bytes of length, big-endian, then that much JSON), its length (4 bytes, big-endian) and its image (a WebP).
    Stops at a record that is cut short."""
    out = []
    at = 0
    while at + 10 <= len(body):
        ts_ms = int.from_bytes(body[at:at + 8], "big")
        about = int.from_bytes(body[at + 8:at + 10], "big")
        at += 10
        if about > len(body) - at or len(body) - at - about < 4:
            break
        at += about
        size = int.from_bytes(body[at:at + 4], "big")
        at += 4
        if size > len(body) - at:
            break
        out.append((datetime.fromtimestamp(ts_ms / 1000, tz=timezone.utc), body[at:at + size]))
        at += size
    return out
