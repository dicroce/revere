from __future__ import annotations

import gi

gi.require_version("Gst", "1.0")
gi.require_version("GstRtspServer", "1.0")
from gi.repository import GLib, Gst, GstRtspServer  # noqa: E402


SELECTOR = "sel"
CLIP_DECODER = "clipdec"
CLIP_PACER = "clippace"
SCENES = {"moving": "sink_0", "static": "sink_1", "scrolling": "sink_2", "noise": "sink_3", "clip": "sink_4"}


def launch_string(
    video: str,
    audio: str,
    width: int,
    height: int,
    fps: int,
    bitrate_kbps: int,
    scene: str,
    clip: str | None = None,
) -> str:
    """Build a GStreamer launch string for the fake camera stream."""
    bits_per_second = bitrate_kbps * 1000

    # Both pictures feed a selector, so the scene can change while clients stay connected.
    caps = f"video/x-raw,width={width},height={height},framerate={fps}/1"
    moving = f"videotestsrc is-live=true pattern=ball background-color=0xff202020 ! {caps} ! sel.sink_0"
    still = f"videotestsrc is-live=true pattern=bar ! {caps} ! sel.sink_1"
    scrolling = f"videotestsrc is-live=true pattern=smpte horizontal-speed=12 ! {caps} ! sel.sink_2"
    noise = f"videotestsrc is-live=true pattern=snow ! {caps} ! sel.sink_3"
    pipeline_parts = [
        moving,
        still,
        scrolling,
        noise,
    ]
    if clip:
        pipeline_parts.append(clip_branch(clip, caps))
    pipeline_parts += [
        f"input-selector name={SELECTOR} sync-streams=false",
        # The running-time stamp is small and changes every frame; tests read it back from recordings.
        "! timeoverlay halignment=left valignment=top font-desc=\"Sans 10\"",
        "! videoconvert ! video/x-raw,format=I420",
    ]

    if video == "h264":
        pipeline_parts.append(
            f"! openh264enc bitrate={bits_per_second} gop-size={fps} complexity=low "
            f"! h264parse config-interval=-1 ! rtph264pay name=pay0 pt=96"
        )
    elif video == "h265":
        pipeline_parts.append(
            f"! x265enc bitrate={bitrate_kbps} key-int-max={fps} tune=zerolatency "
            f"speed-preset=ultrafast ! h265parse config-interval=-1 ! rtph265pay name=pay0 pt=96"
        )

    if audio == "aac":
        pipeline_parts.append(
            "audiotestsrc is-live=true wave=ticks "
            "! audio/x-raw,rate=16000,channels=1 ! audioconvert "
            "! avenc_aac bitrate=32000 ! aacparse ! rtpmp4gpay name=pay1 pt=97"
        )
    elif audio == "mulaw":
        pipeline_parts.append(
            "audiotestsrc is-live=true wave=ticks "
            "! audio/x-raw,rate=8000,channels=1 ! mulawenc "
            "! rtppcmupay name=pay1 pt=0"
        )

    return "( " + " ".join(pipeline_parts) + " )"


def clip_branch(clip: str, caps: str) -> str:
    """A recorded clip as one more picture: decoded, brought to the camera's size and rate, paced like a live source."""
    return (
        f'filesrc location="{clip}" ! decodebin name={CLIP_DECODER} ! videoconvert ! videoscale ! videorate '
        f"! {caps} ! identity name={CLIP_PACER} sync=true ! queue ! sel.sink_4"
    )


class RtspServer:
    """One GStreamer RTSP server: a shared encoder per stream, optional basic auth."""

    ROLE = "user"

    def __init__(self, port: int, username: str, password: str) -> None:
        self._username = username
        self._password = password
        self._server = GstRtspServer.RTSPServer.new()
        self._server.set_address("0.0.0.0")
        self._server.set_service(str(port))
        self._source_id: int | None = None
        self._medias: list[GstRtspServer.RTSPMedia] = []
        self._scene = "moving"
        if username:
            token = GstRtspServer.RTSPToken.new()
            token.set_string("media.factory.role", self.ROLE)
            auth = GstRtspServer.RTSPAuth.new()
            auth.add_basic(GstRtspServer.RTSPAuth.make_basic(username, password), token)
            self._server.set_auth(auth)

    def add_stream(self, path: str, launch: str) -> None:
        factory = GstRtspServer.RTSPMediaFactory.new()
        factory.set_launch(launch)
        # Shared: one encoder per stream however many clients connect.
        factory.set_shared(True)
        if self._username:
            perms = GstRtspServer.RTSPPermissions.new()
            perms.add_role(self.ROLE)
            perms.add_permission_for_role(self.ROLE, "media.factory.access", True)
            perms.add_permission_for_role(self.ROLE, "media.factory.construct", True)
            factory.set_permissions(perms)
        factory.connect("media-configure", self._on_media_configure)
        self._server.get_mount_points().add_factory(path, factory)

    def start(self) -> None:
        if self._source_id is None:
            self._source_id = self._server.attach(None)

    def stop(self) -> None:
        if self._source_id is not None:
            GLib.source_remove(self._source_id)
            self._source_id = None
        # Close every client so recorders see the stream go away, not just stop.
        self._server.client_filter(lambda server, client, data: GstRtspServer.RTSPFilterResult.REMOVE, None)

    def stall(self, on: bool) -> None:
        state = Gst.State.PAUSED if on else Gst.State.PLAYING
        for media in list(self._medias):
            media.get_element().set_state(state)

    def set_scene(self, scene: str) -> None:
        """Switch every stream, now and for later clients, to "moving" or "static"."""
        if scene not in SCENES:
            raise ValueError(f"unknown scene {scene!r}; expected one of {sorted(SCENES)}")
        self._scene = scene
        for media in list(self._medias):
            self._apply_scene(media)

    def _apply_scene(self, media: GstRtspServer.RTSPMedia) -> None:
        selector = media.get_element().get_by_name(SELECTOR)
        if selector is not None:
            pad = selector.get_static_pad(SCENES[self._scene])
            if pad is not None:  # the "clip" scene has an input only on a camera given a clip
                selector.set_property("active-pad", pad)

    def _on_media_configure(self, factory: GstRtspServer.RTSPMediaFactory, media: GstRtspServer.RTSPMedia) -> None:
        self._medias.append(media)
        self._apply_scene(media)
        self._loop_clip(media)
        media.connect("unprepared", self._on_unprepared)

    def _loop_clip(self, media: GstRtspServer.RTSPMedia) -> None:
        """Start the clip again each time it ends, so the camera never runs dry.

        Only the clip's branch is rewound. Two things keep the rest of the camera running through it. The rewind's flush is
        stopped where the branch leaves the pacer: let through, it restarts the whole pipeline's time, and every sink then
        waits a clip's length for the next frame. And the branch's time is pushed on by the length of what it has played,
        on the way into the pacer, so the pacer goes on pacing and the stream's timestamps keep rising.
        """
        pipeline = media.get_element()
        pacer = pipeline.get_by_name(CLIP_PACER)
        if pacer is None:
            return
        into, out = pacer.get_static_pad("sink"), pacer.get_static_pad("src")
        played = {"end": 0, "offset": 0}  # the end of the last frame of this pass, and the time already played before it

        def note_frame(pad: Gst.Pad, info: Gst.PadProbeInfo) -> Gst.PadProbeReturn:
            buf = info.get_buffer()
            if buf is not None and buf.pts != Gst.CLOCK_TIME_NONE:
                played["end"] = buf.pts + (buf.duration if buf.duration != Gst.CLOCK_TIME_NONE else 0)
            return Gst.PadProbeReturn.OK

        def at_end(pad: Gst.Pad, info: Gst.PadProbeInfo) -> Gst.PadProbeReturn:
            event = info.get_event()
            if event is None or event.type != Gst.EventType.EOS:
                return Gst.PadProbeReturn.OK
            played["offset"] += played["end"]
            GLib.idle_add(self._rewind, pacer, into, played["offset"])
            return Gst.PadProbeReturn.DROP  # the end of the clip is not the end of the stream

        def keep_flush_here(pad: Gst.Pad, info: Gst.PadProbeInfo) -> Gst.PadProbeReturn:
            event = info.get_event()
            if event is not None and event.type in (Gst.EventType.FLUSH_START, Gst.EventType.FLUSH_STOP):
                return Gst.PadProbeReturn.DROP
            return Gst.PadProbeReturn.OK

        out.add_probe(Gst.PadProbeType.BUFFER, note_frame)
        out.add_probe(Gst.PadProbeType.EVENT_DOWNSTREAM, at_end)
        out.add_probe(Gst.PadProbeType.EVENT_FLUSH, keep_flush_here)

    @staticmethod
    def _rewind(pacer: Gst.Element, into: Gst.Pad, offset: int) -> bool:
        into.set_offset(offset)
        pacer.seek_simple(Gst.Format.TIME, Gst.SeekFlags.FLUSH | Gst.SeekFlags.KEY_UNIT, 0)
        return False  # once

    def _on_unprepared(self, media: GstRtspServer.RTSPMedia) -> None:
        if media in self._medias:
            self._medias.remove(media)
