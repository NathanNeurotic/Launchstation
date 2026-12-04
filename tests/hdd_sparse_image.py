"""Sparse, regular-file disk images for the HDD host tests."""

import os


def resize_sparse_image(fd, size):
    if os.name == "nt":
        import ctypes as c
        from ctypes import wintypes
        import msvcrt

        kernel = c.WinDLL("kernel32", use_last_error=True)
        handle = msvcrt.get_osfhandle(fd)
        device_io_control = kernel.DeviceIoControl
        device_io_control.argtypes = [wintypes.HANDLE, wintypes.DWORD, c.c_void_p,
                                      wintypes.DWORD, c.c_void_p, wintypes.DWORD,
                                      c.POINTER(wintypes.DWORD), c.c_void_p]
        device_io_control.restype = wintypes.BOOL
        returned = wintypes.DWORD()
        fsctl_set_sparse = 0x900C4
        if not device_io_control(handle, fsctl_set_sparse, None, 0,
                                 None, 0, c.byref(returned), None):
            raise c.WinError(c.get_last_error())
        # The CRT's ftruncate fills the extension with zeros on Windows.
        # SetEndOfFile grows NTFS sparse files without writing that range.
        set_end_of_file = kernel.SetEndOfFile
        set_end_of_file.argtypes = [wintypes.HANDLE]
        set_end_of_file.restype = wintypes.BOOL
        offset = os.lseek(fd, 0, os.SEEK_CUR)
        try:
            os.lseek(fd, size, os.SEEK_SET)
            if not set_end_of_file(handle):
                raise c.WinError(c.get_last_error())
        finally:
            os.lseek(fd, offset, os.SEEK_SET)
    else:
        os.ftruncate(fd, size)


def read_at(fd, size, offset):
    if hasattr(os, "pread"):
        return os.pread(fd, size, offset)
    os.lseek(fd, offset, os.SEEK_SET)
    return os.read(fd, size)


def write_at(fd, data, offset):
    if hasattr(os, "pwrite"):
        return os.pwrite(fd, data, offset)
    os.lseek(fd, offset, os.SEEK_SET)
    return os.write(fd, data)
