#!/usr/bin/env python3
"""Checks that the FFmpeg in a finished package can send live view over SRT.

Usage: check_srt.py <folder with the package's libavformat>

A build without SRT compiles, starts and records like any other, and fails only
when somebody opens a live view. So this loads the package's own FFmpeg and
sends an encrypted stream to a receiver on this computer. A receiver with
another passphrase must get nothing.
"""
import ctypes
import glob
import os
import socket
import sys
import threading

READ, WRITE = 1, 2
PASSPHRASE = "a passphrase for this test"
DATA = bytes(range(256)) * 94 * 7   # 128 packets of 1316 bytes


def load(folder):
    if sys.platform == "win32":
        os.add_dll_directory(folder)
        names = ["avutil-*.dll", "avformat-*.dll"]
    else:
        # libavformat finds the libraries beside it only through this variable,
        # which counts from a program's start.
        mac = sys.platform == "darwin"
        variable = "DYLD_LIBRARY_PATH" if mac else "LD_LIBRARY_PATH"
        paths = [p for p in os.environ.get(variable, "").split(":") if p]
        if paths[:1] != [folder] and "CHECK_SRT_RESTARTED" not in os.environ:
            env = {**os.environ, variable: ":".join([folder, *paths]), "CHECK_SRT_RESTARTED": "1"}
            os.execve(sys.executable, [sys.executable, *sys.argv], env)
        names = [f"lib{n}.[0-9]*.dylib" if mac else f"lib{n}.so.[0-9]*" for n in ("avutil", "avformat")]
    found = [sorted(glob.glob(os.path.join(folder, n))) for n in names]
    if not all(found):
        sys.exit(f"::error::no FFmpeg in {folder}")
    return [ctypes.CDLL(f[0]) for f in found]


folder = os.path.abspath(sys.argv[1])
avutil, avformat = load(folder)
avformat.avio_enum_protocols.restype = ctypes.c_char_p
avformat.avformat_configuration.restype = ctypes.c_char_p
avformat.avio_write.restype = avformat.avio_flush.restype = None

protocols, state = [], ctypes.c_void_p()
while name := avformat.avio_enum_protocols(ctypes.byref(state), 1):
    protocols.append(name.decode())
print("FFmpeg's output protocols:", " ".join(protocols))
if "srt" not in protocols:
    print("Built with:", avformat.avformat_configuration().decode())
    sys.exit("::error::this FFmpeg can't send SRT")


def error_text(code):
    text = ctypes.create_string_buffer(128)
    avutil.av_strerror(code, text, len(text))
    return text.value.decode()


def open_url(url, flags):
    io = ctypes.c_void_p()
    code = avformat.avio_open2(ctypes.byref(io), url.encode(), flags, None, None)
    return (io, None) if code >= 0 else (None, error_text(code))


def send(receiver_passphrase):
    """Sends DATA to a receiver. Returns what arrived, and the sender's error."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    got = bytearray()

    def receive():
        io, why = open_url(f"srt://127.0.0.1:{port}?mode=listener&listen_timeout=8000000&timeout=5000000&passphrase={receiver_passphrase}", READ)
        if not io:
            return
        buffer = ctypes.create_string_buffer(1316)
        while len(got) < len(DATA) and (n := avformat.avio_read(io, buffer, len(buffer))) > 0:
            got.extend(buffer.raw[:n])
        avformat.avio_closep(ctypes.byref(io))

    receiver = threading.Thread(target=receive, daemon=True)
    receiver.start()
    why = None
    for _ in range(5):   # the receiver may not listen yet
        io, why = open_url(f"srt://127.0.0.1:{port}?mode=caller&connect_timeout=1000&pbkeylen=16&streamid=test&passphrase={PASSPHRASE}", WRITE)
        if io:
            for i in range(0, len(DATA), 1316):
                avformat.avio_write(io, DATA[i:i + 1316], 1316)
                avformat.avio_flush(io)
            receiver.join(10)
            avformat.avio_closep(ctypes.byref(io))
            break
    receiver.join(10)
    return bytes(got), why


got, why = send(PASSPHRASE)
if got != DATA:
    sys.exit(f"::error::sent {len(DATA)} bytes over encrypted SRT, {len(got)} arrived ({why or 'connected'})")
got, why = send("some other passphrase")
if got:
    sys.exit("::error::a receiver with another passphrase could read the stream: it isn't encrypted")
print(f"OK: {len(DATA)} bytes arrived over encrypted SRT; with another passphrase nothing did ({why})")
