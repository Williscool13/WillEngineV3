"""with locked_file(path) as doc: text = doc.read_text(); doc.write_text(new). Raises DocumentLocked before writing anything."""
import contextlib
import ctypes
import ctypes.wintypes as wt
import os

GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
FILE_SHARE_READ = 0x1
OPEN_EXISTING = 3
FILE_ATTRIBUTE_NORMAL = 0x80
INVALID_HANDLE_VALUE = wt.HANDLE(-1).value
ERROR_SHARING_VIOLATION = 32
FILE_BEGIN = 0

_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD, wt.LPVOID, wt.DWORD, wt.DWORD, wt.HANDLE]
_k32.CreateFileW.restype = wt.HANDLE
_k32.ReadFile.argtypes = [wt.HANDLE, wt.LPVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]
_k32.WriteFile.argtypes = [wt.HANDLE, wt.LPCVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]
_k32.SetFilePointerEx.argtypes = [wt.HANDLE, ctypes.c_longlong, ctypes.POINTER(ctypes.c_longlong), wt.DWORD]
_k32.SetEndOfFile.argtypes = [wt.HANDLE]
_k32.GetFileSizeEx.argtypes = [wt.HANDLE, ctypes.POINTER(ctypes.c_longlong)]
_k32.CloseHandle.argtypes = [wt.HANDLE]


class DocumentLocked(RuntimeError):
    pass


class LockedDocument:
    def __init__(self, handle, path):
        self._handle = handle
        self.path = path

    def read_bytes(self):
        size = ctypes.c_longlong(0)
        if not _k32.GetFileSizeEx(self._handle, ctypes.byref(size)):
            raise ctypes.WinError(ctypes.get_last_error())
        _k32.SetFilePointerEx(self._handle, 0, None, FILE_BEGIN)
        buf = ctypes.create_string_buffer(size.value)
        read = wt.DWORD(0)
        if size.value and not _k32.ReadFile(self._handle, buf, size.value, ctypes.byref(read), None):
            raise ctypes.WinError(ctypes.get_last_error())
        return buf.raw[:read.value]

    def read_text(self):
        return self.read_bytes().decode("utf8")

    def write_bytes(self, data):
        _k32.SetFilePointerEx(self._handle, 0, None, FILE_BEGIN)
        written = wt.DWORD(0)
        if data and not _k32.WriteFile(self._handle, data, len(data), ctypes.byref(written), None):
            raise ctypes.WinError(ctypes.get_last_error())
        if written.value != len(data) or not _k32.SetEndOfFile(self._handle):
            raise ctypes.WinError(ctypes.get_last_error())

    def write_text(self, text):
        self.write_bytes(text.encode("utf8"))


@contextlib.contextmanager
def locked_file(path):
    path = os.path.abspath(path)
    handle = _k32.CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, None, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, None)
    if handle == INVALID_HANDLE_VALUE:
        err = ctypes.get_last_error()
        if err == ERROR_SHARING_VIOLATION:
            raise DocumentLocked(f"{path} is open in the editor with unsaved edits; save or discard there first. Nothing was written.")
        raise ctypes.WinError(err)
    try:
        yield LockedDocument(handle, path)
    finally:
        _k32.CloseHandle(handle)
