"""The desktop the test itself runs on, in Windows: its pictures through GDI, the mouse and keyboard through SendInput.

It can't see or click Windows' own permission question, which is on a protected desktop. Imported only on Windows."""
from __future__ import annotations

import ctypes
import time
from ctypes import wintypes

import psutil

from revere_harness.desk import Desk, DeskError
from revere_harness.image import Picture

SM_CXSCREEN, SM_CYSCREEN = 0, 1
SRCCOPY, CAPTUREBLT = 0x00CC0020, 0x40000000
INPUT_MOUSE, INPUT_KEYBOARD = 0, 1
MOVE, LEFT_DOWN, LEFT_UP, ABSOLUTE = 0x0001, 0x0002, 0x0004, 0x8000
KEY_UP = 0x0002
KEYS = {"Escape": 0x1B, "Return": 0x0D, "Tab": 0x09}
PER_MONITOR_AWARE_V2 = -4
WHOLE_WINDOW = 2                # GA_ROOT: not the button or the text in it that is at a point
CLOSE = 0x0010                  # WM_CLOSE: as a click on its X


class _MouseInput(ctypes.Structure):
    _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG), ("data", wintypes.DWORD), ("flags", wintypes.DWORD),
                ("time", wintypes.DWORD), ("extra", ctypes.c_void_p)]


class _KeyInput(ctypes.Structure):
    _fields_ = [("key", wintypes.WORD), ("scan", wintypes.WORD), ("flags", wintypes.DWORD), ("time", wintypes.DWORD), ("extra", ctypes.c_void_p)]


class _Either(ctypes.Union):
    _fields_ = [("mouse", _MouseInput), ("key", _KeyInput)]


class _Input(ctypes.Structure):
    _fields_ = [("kind", wintypes.DWORD), ("of", _Either)]


class _BitmapHeader(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("width", wintypes.LONG), ("height", wintypes.LONG), ("planes", wintypes.WORD), ("bits", wintypes.WORD),
                ("compression", wintypes.DWORD), ("image_size", wintypes.DWORD), ("x_ppm", wintypes.LONG), ("y_ppm", wintypes.LONG),
                ("used", wintypes.DWORD), ("important", wintypes.DWORD)]


class WindowsDesk(Desk):
    def __init__(self) -> None:
        self._user32 = ctypes.WinDLL("user32", use_last_error=True)
        self._gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
        # Handles are pointers: without this they are cut to 32 bits.
        for library, name, result, arguments in (
                (self._user32, "GetDC", wintypes.HDC, [wintypes.HWND]),
                (self._user32, "ReleaseDC", ctypes.c_int, [wintypes.HWND, wintypes.HDC]),
                (self._user32, "SetProcessDpiAwarenessContext", wintypes.BOOL, [ctypes.c_void_p]),
                (self._user32, "WindowFromPoint", wintypes.HWND, [wintypes.POINT]),
                (self._user32, "GetWindowThreadProcessId", wintypes.DWORD, [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]),
                (self._user32, "GetAncestor", wintypes.HWND, [wintypes.HWND, wintypes.UINT]),
                (self._user32, "GetWindowTextW", ctypes.c_int, [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]),
                (self._user32, "PostMessageW", wintypes.BOOL, [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]),
                (self._user32, "MapVirtualKeyW", wintypes.UINT, [wintypes.UINT, wintypes.UINT]),
                (self._user32, "SendInput", wintypes.UINT, [wintypes.UINT, ctypes.POINTER(_Input), ctypes.c_int]),
                (self._gdi32, "CreateCompatibleDC", wintypes.HDC, [wintypes.HDC]),
                (self._gdi32, "CreateDIBSection", wintypes.HBITMAP, [wintypes.HDC, ctypes.POINTER(_BitmapHeader), wintypes.UINT, ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE, wintypes.DWORD]),
                (self._gdi32, "SelectObject", wintypes.HGDIOBJ, [wintypes.HDC, wintypes.HGDIOBJ]),
                (self._gdi32, "BitBlt", wintypes.BOOL, [wintypes.HDC] + [ctypes.c_int] * 4 + [wintypes.HDC, ctypes.c_int, ctypes.c_int, wintypes.DWORD]),
                (self._gdi32, "DeleteObject", wintypes.BOOL, [wintypes.HGDIOBJ]),
                (self._gdi32, "DeleteDC", wintypes.BOOL, [wintypes.HDC])):
            function = getattr(library, name)
            function.restype, function.argtypes = result, arguments
        # Real pixels, whatever the display's scaling. Refused when it was set before, which is as good.
        self._user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(PER_MONITOR_AWARE_V2))
        self.width, self.height = self._user32.GetSystemMetrics(SM_CXSCREEN), self._user32.GetSystemMetrics(SM_CYSCREEN)
        if self.width <= 0 or self.height <= 0:
            raise DeskError("this program has no desktop to look at")

    def picture(self) -> Picture:
        screen = self._user32.GetDC(None)
        if not screen:
            raise DeskError("this program has no desktop to look at")
        memory = self._gdi32.CreateCompatibleDC(screen)
        header = _BitmapHeader(size=ctypes.sizeof(_BitmapHeader), width=self.width, height=-self.height, planes=1, bits=32)
        bits = ctypes.c_void_p()
        bitmap = self._gdi32.CreateDIBSection(memory, ctypes.byref(header), 0, ctypes.byref(bits), None, 0)
        try:
            if not bitmap or not bits.value:
                raise DeskError(f"no memory for a picture of the screen (Windows error {ctypes.get_last_error()})")
            before = self._gdi32.SelectObject(memory, bitmap)
            done = self._gdi32.BitBlt(memory, 0, 0, self.width, self.height, screen, 0, 0, SRCCOPY | CAPTUREBLT)
            taken = time.time()
            data = ctypes.string_at(bits.value, self.width * self.height * 4)
            self._gdi32.SelectObject(memory, before)
            if not done:
                raise DeskError(f"Windows refused a picture of the screen (error {ctypes.get_last_error()})")
        finally:
            if bitmap:
                self._gdi32.DeleteObject(bitmap)
            self._gdi32.DeleteDC(memory)
            self._user32.ReleaseDC(None, screen)
        return Picture(self.width, self.height, data, "BGRX", taken_at=taken)

    def program_at(self, x: int, y: int) -> psutil.Process | None:
        """Whose window is there."""
        number = wintypes.DWORD()
        window = self._user32.WindowFromPoint(wintypes.POINT(x, y))
        if not window or not self._user32.GetWindowThreadProcessId(window, ctypes.byref(number)):
            return None
        try:
            return psutil.Process(number.value)
        except psutil.NoSuchProcess:
            return None

    def _window_at(self, x: int, y: int) -> int | None:
        window = self._user32.WindowFromPoint(wintypes.POINT(x, y))
        return self._user32.GetAncestor(window, WHOLE_WINDOW) if window else None

    def title_at(self, x: int, y: int) -> str:
        """What the window there says it is, "" when it says nothing."""
        text = ctypes.create_unicode_buffer(512)
        if window := self._window_at(x, y):
            self._user32.GetWindowTextW(window, text, len(text))
        return text.value

    def close_at(self, x: int, y: int) -> None:
        """Ask the window there to close, as a click on its X does."""
        if window := self._window_at(x, y):
            self._user32.PostMessageW(window, CLOSE, 0, 0)

    def _send(self, item: _Input) -> None:
        if self._user32.SendInput(1, ctypes.byref(item), ctypes.sizeof(_Input)) != 1:
            raise DeskError(f"Windows didn't take the mouse or keyboard input (error {ctypes.get_last_error()}); a protected window may be open")

    def _mouse(self, flags: int, x: int = 0, y: int = 0) -> None:
        item = _Input(kind=INPUT_MOUSE)
        item.of.mouse = _MouseInput(dx=x, dy=y, flags=flags)
        self._send(item)

    def move(self, x: int, y: int) -> None:
        # The whole screen is 0 to 65535 both ways; the half pixel makes the way back exact.
        self._mouse(MOVE | ABSOLUTE, (2 * x + 1) * 65536 // (2 * self.width), (2 * y + 1) * 65536 // (2 * self.height))

    def button(self, down: bool) -> None:
        self._mouse(LEFT_DOWN if down else LEFT_UP)

    def key(self, name: str) -> None:
        code = KEYS.get(name) or (ord(name.upper()) if len(name) == 1 and name.isalnum() and name.isascii() else None)
        if code is None:
            raise DeskError(f"no key named {name!r}")
        # A real key also says where it is on the keyboard. View goes by that: SDL drops a key press without it.
        scan = self._user32.MapVirtualKeyW(code, 0)
        if not scan:
            raise DeskError(f"this keyboard has no key {name!r}")
        for flags in (0, KEY_UP):
            item = _Input(kind=INPUT_KEYBOARD)
            item.of.key = _KeyInput(key=code, scan=scan, flags=flags)
            self._send(item)
            time.sleep(0.1)
