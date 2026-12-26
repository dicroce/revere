"""A second, standard Windows account, and programs started in it, as a household has one for somebody without
administrator rights. Made for this run, with a password nobody sees."""
from __future__ import annotations

import ctypes
import pathlib
import secrets
import subprocess
from ctypes import wintypes

from revere_harness.windows.command import run

LOGON_WITH_PROFILE = 1
CREATE_UNICODE_ENVIRONMENT = 0x400
DACL_SECURITY_INFORMATION = 4
SECURITY_DESCRIPTOR_REVISION = 1


class _StartupInfo(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("reserved", wintypes.LPWSTR), ("desktop", wintypes.LPWSTR), ("title", wintypes.LPWSTR),
                ("x", wintypes.DWORD), ("y", wintypes.DWORD), ("w", wintypes.DWORD), ("h", wintypes.DWORD), ("chars_w", wintypes.DWORD), ("chars_h", wintypes.DWORD),
                ("fill", wintypes.DWORD), ("flags", wintypes.DWORD), ("show", wintypes.WORD), ("reserved2_size", wintypes.WORD), ("reserved2", ctypes.c_void_p),
                ("stdin", wintypes.HANDLE), ("stdout", wintypes.HANDLE), ("stderr", wintypes.HANDLE)]


class _ProcessInfo(ctypes.Structure):
    _fields_ = [("process", wintypes.HANDLE), ("thread", wintypes.HANDLE), ("pid", wintypes.DWORD), ("tid", wintypes.DWORD)]


class StandardAccount:
    def __init__(self, name: str = "harness-user") -> None:
        self.name = name
        self._password = "Aa1!" + secrets.token_urlsafe(6)     # 12 characters: above 14, net user asks a question

    @property
    def local_app_data(self) -> pathlib.Path:
        return pathlib.Path("C:/Users") / self.name / "AppData" / "Local"

    def create(self) -> None:
        run("net", "user", self.name, self._password, "/add", secret=self._password)
        if self.name.lower() in run("net", "localgroup", "Administrators").lower():
            raise RuntimeError(f"{self.name} is an administrator, so it can't show what a standard account may do")
        self._share_desktop()

    def _share_desktop(self) -> None:
        """Let the account's programs draw on this desktop. Everybody may then, which is only right on a throwaway machine."""
        user32, advapi32 = ctypes.WinDLL("user32", use_last_error=True), ctypes.WinDLL("advapi32", use_last_error=True)
        kernel32 = ctypes.WinDLL("kernel32")
        user32.GetProcessWindowStation.restype = user32.GetThreadDesktop.restype = wintypes.HANDLE
        user32.GetThreadDesktop.argtypes = [wintypes.DWORD]
        user32.SetUserObjectSecurity.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
        advapi32.InitializeSecurityDescriptor.argtypes = [ctypes.c_void_p, wintypes.DWORD]
        advapi32.SetSecurityDescriptorDacl.argtypes = [ctypes.c_void_p, wintypes.BOOL, ctypes.c_void_p, wintypes.BOOL]
        descriptor = ctypes.create_string_buffer(64)
        if not advapi32.InitializeSecurityDescriptor(descriptor, SECURITY_DESCRIPTOR_REVISION) or not advapi32.SetSecurityDescriptorDacl(descriptor, True, None, False):
            raise ctypes.WinError(ctypes.get_last_error())
        what = wintypes.DWORD(DACL_SECURITY_INFORMATION)
        for handle in (user32.GetProcessWindowStation(), user32.GetThreadDesktop(kernel32.GetCurrentThreadId())):
            if not user32.SetUserObjectSecurity(handle, ctypes.byref(what), descriptor):
                raise ctypes.WinError(ctypes.get_last_error())

    def start(self, program: pathlib.Path, *arguments: str) -> int:
        """Start a program in the account, on this desktop. Returns its process id."""
        advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
        advapi32.CreateProcessWithLogonW.argtypes = [
            wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPWSTR, wintypes.DWORD, ctypes.c_void_p,
            wintypes.LPCWSTR, ctypes.POINTER(_StartupInfo), ctypes.POINTER(_ProcessInfo)]
        line = ctypes.create_unicode_buffer(subprocess.list2cmdline([str(program), *arguments]))
        startup, started = _StartupInfo(size=ctypes.sizeof(_StartupInfo)), _ProcessInfo()
        # "." is this computer. The account's own environment comes with its profile.
        if not advapi32.CreateProcessWithLogonW(self.name, ".", self._password, LOGON_WITH_PROFILE, str(program), line, CREATE_UNICODE_ENVIRONMENT, None,
                                                str(program.parent), ctypes.byref(startup), ctypes.byref(started)):
            raise ctypes.WinError(ctypes.get_last_error())
        kernel32 = ctypes.WinDLL("kernel32")
        kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
        kernel32.CloseHandle(started.thread)
        kernel32.CloseHandle(started.process)
        return started.pid
