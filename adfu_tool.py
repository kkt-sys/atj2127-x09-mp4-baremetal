import ctypes
from ctypes import wintypes
import sys

# Windows API constants
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
FILE_SHARE_READ = 0x00000001
FILE_SHARE_WRITE = 0x00000002
OPEN_EXISTING = 3
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

IOCTL_SCSI_PASS_THROUGH_DIRECT = 0x0004D014
SCSI_IOCTL_DATA_OUT = 0
SCSI_IOCTL_DATA_IN = 1
SCSI_IOCTL_DATA_UNSPECIFIED = 2


class SCSI_PASS_THROUGH_DIRECT(ctypes.Structure):
    _fields_ = [
        ("Length", wintypes.USHORT),
        ("ScsiStatus", ctypes.c_ubyte),
        ("PathId", ctypes.c_ubyte),
        ("TargetId", ctypes.c_ubyte),
        ("Lun", ctypes.c_ubyte),
        ("CdbLength", ctypes.c_ubyte),
        ("SenseInfoLength", ctypes.c_ubyte),
        ("DataIn", ctypes.c_ubyte),
        ("DataTransferLength", wintypes.ULONG),
        ("TimeOutValue", wintypes.ULONG),
        ("DataBuffer", ctypes.c_void_p),
        ("SenseInfoOffset", wintypes.ULONG),
        ("Cdb", ctypes.c_ubyte * 16),
    ]


class SPTD_WITH_SENSE(ctypes.Structure):
    _fields_ = [
        ("sptd", SCSI_PASS_THROUGH_DIRECT),
        ("filler", wintypes.ULONG),
        ("sense", ctypes.c_ubyte * 32),
    ]


kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.CreateFileW.argtypes = [
    wintypes.LPCWSTR,
    wintypes.DWORD,
    wintypes.DWORD,
    wintypes.LPVOID,
    wintypes.DWORD,
    wintypes.DWORD,
    wintypes.HANDLE,
]
kernel32.CreateFileW.restype = wintypes.HANDLE

kernel32.DeviceIoControl.argtypes = [
    wintypes.HANDLE,
    wintypes.DWORD,
    wintypes.LPVOID,
    wintypes.DWORD,
    wintypes.LPVOID,
    wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD),
    wintypes.LPVOID,
]
kernel32.DeviceIoControl.restype = wintypes.BOOL
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]


def scsi_in(handle, cdb_bytes, recv_len, timeout=5):
    data_buf = (ctypes.c_ubyte * recv_len)()
    pkt = SPTD_WITH_SENSE()
    pkt.sptd.Length = ctypes.sizeof(SCSI_PASS_THROUGH_DIRECT)
    pkt.sptd.CdbLength = len(cdb_bytes)
    pkt.sptd.SenseInfoLength = 32
    pkt.sptd.DataIn = SCSI_IOCTL_DATA_IN
    pkt.sptd.DataTransferLength = recv_len
    pkt.sptd.TimeOutValue = timeout
    pkt.sptd.DataBuffer = ctypes.cast(data_buf, ctypes.c_void_p)
    pkt.sptd.SenseInfoOffset = SPTD_WITH_SENSE.sense.offset
    for i, b in enumerate(cdb_bytes):
        pkt.sptd.Cdb[i] = b

    bytes_returned = wintypes.DWORD(0)
    ok = kernel32.DeviceIoControl(
        handle,
        IOCTL_SCSI_PASS_THROUGH_DIRECT,
        ctypes.byref(pkt),
        ctypes.sizeof(pkt),
        ctypes.byref(pkt),
        ctypes.sizeof(pkt),
        ctypes.byref(bytes_returned),
        None,
    )
    if not ok:
        err = ctypes.get_last_error()
        raise OSError(err, f"DeviceIoControl failed with WinError {err}")
    return pkt.sptd.ScsiStatus, bytes(data_buf)


def open_drive(path):
    h = kernel32.CreateFileW(
        path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        None,
        OPEN_EXISTING,
        0,
        None,
    )
    if h == INVALID_HANDLE_VALUE:
        err = ctypes.get_last_error()
        raise OSError(err, f"CreateFileW({path}) failed with WinError {err}")
    return h


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in ("probe", "reboot"):
        print("Usage: python adfu_tool.py <probe|reboot> [drive_path, default \\\\.\\E:]")
        sys.exit(1)

    cmd = sys.argv[1]
    drive = sys.argv[2] if len(sys.argv) >= 3 else r"\\.\E:"

    print(f"Opening {drive} ...")
    h = open_drive(drive)
    try:
        # 1. SCSI INQUIRY (standard, read-only)
        cdb_inq = bytearray(6)
        cdb_inq[0] = 0x12
        cdb_inq[4] = 0x24
        st, data = scsi_in(h, cdb_inq, 0x24)
        print(f"[INQUIRY] status={st} ascii={data[8:36]!r}")

        # 2. Actions probe 0xCC (read-only)
        cdb_cc = bytearray(16)
        cdb_cc[0] = 0xCC
        cdb_cc[7] = 11
        st, data = scsi_in(h, cdb_cc, 11)
        print(f"[ACTIONS 0xCC] status={st} hex={data.hex()} ascii={data!r}")

        if data != b"ACTIONSUSBD":
            print("Unexpected response to 0xCC; aborting.")
            sys.exit(2)

        if cmd == "reboot":
            print("Sending ADFU reboot command (0xCB 0x21) ...")
            cdb_cb = bytearray(16)
            cdb_cb[0] = 0xCB
            cdb_cb[1] = 0x21
            cdb_cb[7] = 2
            st, data = scsi_in(h, cdb_cb, 2)
            print(f"[ADFU REBOOT] status={st} hex={data.hex()}")
    finally:
        kernel32.CloseHandle(h)


if __name__ == "__main__":
    main()
