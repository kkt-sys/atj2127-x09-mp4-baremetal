"""
Python ADFU client for Actions Semiconductor ATJ2127 (MIPS) / ATJ2157 (ARM),
ported directly from ilyakurdyukov/actions_flash (actions_dump.c).
"""

import struct
import sys
import time
import usb.core
import usb.util
import libusb_package

USBC_SIG = 0x43425355
USBS_SIG = 0x53425355
USBS_LEN = 13

CMD_ADFU_FLASH = 0x10
CMD_ADFU_WRITERAM = 0x13
CMD_ADFU_READRAM = 0x93
CMD_ADFU_SWITCH = 0x20
CMD_ADFU_EXEC = 0x21
CMD_ADFU_RETSIZE = 0x22
CMD_ADFU_READRET = 0x23


def hexdump(data: bytes, prefix: str = "") -> str:
    lines = []
    for i in range(0, len(data), 16):
        chunk = data[i : i + 16]
        hex_part = " ".join(f"{b:02x}" for b in chunk).ljust(47)
        asc_part = "".join(chr(b) if 0x20 <= b < 0x7F else "." for b in chunk)
        lines.append(f"{prefix}{i:04x}: {hex_part}  |{asc_part}|")
    return "\n".join(lines)


class AdfuDevice:
    def __init__(self, vid=0x10D6, pid=0x10D6, timeout=10000):
        backend = libusb_package.get_libusb1_backend()
        dev = usb.core.find(idVendor=vid, idProduct=pid, backend=backend)
        if dev is None:
            raise RuntimeError(
                f"Device {vid:04x}:{pid:04x} not found. "
                "Make sure the MP4 is in ADFU mode and WinUSB driver is installed via Zadig."
            )
        self.dev = dev
        self.timeout = timeout
        self.scsi_tag = 0
        self.blk_size = 0x200
        self.chip = 0

        try:
            dev.set_configuration()
        except usb.core.USBError:
            pass

        cfg = dev.get_active_configuration()
        self.ep_in = None
        self.ep_out = None
        self.intf_num = None
        for intf in cfg:
            ep_in = None
            ep_out = None
            for ep in intf:
                if usb.util.endpoint_type(ep.bmAttributes) == usb.util.ENDPOINT_TYPE_BULK:
                    if usb.util.endpoint_direction(ep.bEndpointAddress) == usb.util.ENDPOINT_IN:
                        ep_in = ep.bEndpointAddress
                    else:
                        ep_out = ep.bEndpointAddress
            if ep_in is not None and ep_out is not None:
                self.ep_in = ep_in
                self.ep_out = ep_out
                self.intf_num = intf.bInterfaceNumber
                break

        if self.ep_in is None or self.ep_out is None:
            raise RuntimeError("Could not find bulk IN/OUT endpoints")

        usb.util.claim_interface(self.dev, self.intf_num)

    def close(self):
        try:
            usb.util.release_interface(self.dev, self.intf_num)
        except Exception:
            pass
        try:
            usb.util.dispose_resources(self.dev)
        except Exception:
            pass

    def send(self, data: bytes):
        written = self.dev.write(self.ep_out, data, timeout=self.timeout)
        if written != len(data):
            raise RuntimeError(f"Short write: {written}/{len(data)}")

    def recv(self, length: int) -> bytes:
        buf = bytearray()
        while len(buf) < length:
            chunk = self.dev.read(self.ep_in, max(1024, length - len(buf)), timeout=self.timeout)
            if not chunk:
                break
            buf.extend(chunk)
        return bytes(buf[:length])

    def _send_usbc(self, data_len: int, flags: int, cdb: bytes):
        cdb16 = cdb.ljust(16, b"\x00")[:16]
        pkt = struct.pack(
            "<IIIBBB16s",
            USBC_SIG,
            self.scsi_tag,
            data_len,
            flags,
            0,
            16,
            cdb16,
        )
        self.send(pkt)

    def _check_usbs(self, raw: bytes | None = None):
        if raw is None:
            raw = self.recv(USBS_LEN)
        if len(raw) != USBS_LEN:
            raise RuntimeError(f"Bad USBS length: {len(raw)}")
        sig, tag, residue, status = struct.unpack("<IIIB", raw)
        expected_tag = self.scsi_tag
        self.scsi_tag += 1
        if sig != USBS_SIG or tag != expected_tag:
            raise RuntimeError(
                f"Unexpected USBS: sig=0x{sig:08x} tag={tag} (exp {expected_tag}) status={status}"
            )
        return status

    def actions_cmd(self, cmd: int, length: int, addr: int, recv: int, data_len: int):
        self.scsi_tag = 0
        cdb = struct.pack("<BIII3x", 0xCD, cmd, length, addr)
        self._send_usbc(data_len, recv << 7, cdb)

    def adfu_info(self) -> tuple[str | None, bytes]:
        self.scsi_tag = 0
        length = 0x12
        cdb = bytearray(16)
        cdb[0] = 0xCC
        cdb[7] = length
        self._send_usbc(length, 0x80, bytes(cdb))
        data = self.recv(length)
        self._check_usbs()
        chip_name = None
        if len(data) >= 9 and data[:7] == b"\x00CADFUD":
            chip_id = (data[7] << 8) | data[8]
            chip_map = {
                0x10D6: "ATJ2127 (MIPS32/MIPS16)",
                0x3051: "ATJ2157 (ARM)",
            }
            chip_name = chip_map.get(chip_id, f"Unknown Actions ID 0x{chip_id:04x}")
            if chip_id == 0x10D6:
                self.chip = 2127
            elif chip_id == 0x3051:
                self.chip = 2157
        return chip_name, data

    def read_mem(self, addr: int, size: int) -> bytes:
        out = bytearray()
        i = 0
        while i < size:
            n = min(size - i, self.blk_size)
            self.actions_cmd(CMD_ADFU_READRAM, n, addr + i, 1, n)
            raw = self.recv(n + USBS_LEN)
            if len(raw) != n + USBS_LEN:
                raise RuntimeError(f"Short read_mem: {len(raw)}/{n + USBS_LEN}")
            self._check_usbs(raw[n:])
            out.extend(raw[:n])
            i += n
        return bytes(out)

    def write_mem(self, addr: int, data: bytes):
        i = 0
        size = len(data)
        while i < size:
            n = min(size - i, self.blk_size)
            self.actions_cmd(CMD_ADFU_WRITERAM, n, addr + i, 0, n)
            self.send(data[i : i + n])
            self._check_usbs()
            i += n

    def adfu_switch(self, addr: int):
        if not self.chip:
            if (addr >> 20) == 0xBFC:
                self.chip = 2127
            elif (addr >> 20) == 1:
                self.chip = 2157
        self.actions_cmd(CMD_ADFU_SWITCH, 0, addr, 0, 0)
        self._check_usbs()
        self.blk_size = 0x4000
        time.sleep(0.02)

    def reset(self):
        self.scsi_tag = 0
        cdb = bytearray(16)
        cdb[0] = 0xB0
        self._send_usbc(0, 0, bytes(cdb))
        self._check_usbs()

    def exec_ret(self, addr: int, ret_size: int = -1) -> bytes:
        self.actions_cmd(CMD_ADFU_EXEC, 0, addr, 0, 0)
        self._check_usbs()

        if ret_size == -1:
            self.actions_cmd(CMD_ADFU_RETSIZE, 4, 0, 1, 4)
            raw = self.recv(4 + USBS_LEN)
            if len(raw) < 4:
                raise RuntimeError(f"Unexpected RETSIZE len: {len(raw)}")
            if len(raw) == 4:
                self._check_usbs()
            else:
                self._check_usbs(raw[4:])
            (ret_size,) = struct.unpack("<I", raw[:4])

        if ret_size > 0x40000:
            raise RuntimeError(f"Requested ret_size too large: 0x{ret_size:x}")

        if ret_size > 0:
            self.actions_cmd(CMD_ADFU_READRET, ret_size, 0, 1, ret_size)
            raw = self.recv(ret_size + USBS_LEN)
            if len(raw) < ret_size:
                raise RuntimeError(f"Unexpected READRET len: {len(raw)}/{ret_size}")
            if len(raw) == ret_size:
                self._check_usbs()
            else:
                self._check_usbs(raw[ret_size:])
            return raw[:ret_size]
        return b""


def main():
    if len(sys.argv) < 2:
        print(
            "Usage:\n"
            "  python adfu_client.py info\n"
            "  python adfu_client.py read_mem <hex_addr> <size> <out_file>\n"
            "  python adfu_client.py simple_exec <hex_addr> <bin_file> [ret_size=-1]\n"
            "  python adfu_client.py simple_switch <hex_addr> <adfus_bin>\n"
            "  python adfu_client.py reset"
        )
        sys.exit(1)

    cmd = sys.argv[1]
    dev = AdfuDevice()
    try:
        if cmd == "info":
            chip_name, data = dev.adfu_info()
            print(f"Detected Chip: {chip_name}")
            print("Raw ADFU info (18 bytes):")
            print(hexdump(data, "  "))
        elif cmd == "read_mem":
            addr = int(sys.argv[2], 0)
            size = int(sys.argv[3], 0)
            out_path = sys.argv[4]
            data = dev.read_mem(addr, size)
            with open(out_path, "wb") as f:
                f.write(data)
            print(f"Saved {len(data)} bytes from 0x{addr:08x} to {out_path}")
        elif cmd == "simple_exec":
            addr = int(sys.argv[2], 0)
            bin_path = sys.argv[3]
            ret_size = int(sys.argv[4], 0) if len(sys.argv) >= 5 else -1
            with open(bin_path, "rb") as f:
                code = f.read()
            print(f"Uploading {len(code)} bytes to 0x{addr & ~1:08x} ...")
            dev.write_mem(addr & ~1, code)
            print(f"Executing at 0x{addr:08x} (ret_size={ret_size}) ...")
            result = dev.exec_ret(addr, ret_size)
            print(f"Returned {len(result)} bytes:")
            print(hexdump(result, "  "))
            try:
                text = result.rstrip(b"\x00").decode("utf-8", errors="replace")
                print(f"Decoded text: {text}")
            except Exception:
                pass
        elif cmd == "simple_switch":
            addr = int(sys.argv[2], 0)
            bin_path = sys.argv[3]
            with open(bin_path, "rb") as f:
                code = f.read()
            print(f"Uploading adfus ({len(code)} bytes) to 0x{addr & ~1:08x} ...")
            dev.write_mem(addr & ~1, code)
            print(f"Switching to 0x{addr:08x} ...")
            dev.adfu_switch(addr)
            print("Switched successfully.")
        elif cmd == "run_payload":
            adfus_path = sys.argv[2]
            payload_path = sys.argv[3]
            ret_size = int(sys.argv[4], 0) if len(sys.argv) >= 5 else -1
            with open(adfus_path, "rb") as f:
                adfus_code = f.read()
            with open(payload_path, "rb") as f:
                payload_code = f.read()
            print(f"[1/3] Uploading adfus ({len(adfus_code)} bytes) to 0xbfc18000 ...")
            dev.write_mem(0xBFC18000, adfus_code)
            print("[2/3] Switching CPU to adfus at 0xbfc18000 ...")
            dev.adfu_switch(0xBFC18000)
            print(f"[3/3] Uploading & executing payload ({len(payload_code)} bytes) at 0xbfc1e000 ...")
            dev.write_mem(0xBFC1E000, payload_code)
            result = dev.exec_ret(0xBFC1E000, ret_size)
            print(f"\n=== ATJ2127 OUTPUT ({len(result)} bytes) ===")
            print(hexdump(result, "  "))
            text = result.rstrip(b"\x00").decode("utf-8", errors="replace")
            print(f"\n>>> {text}")
        elif cmd == "reset":
            dev.reset()
            print("Reset sent.")
        else:
            print(f"Unknown command: {cmd}")
            sys.exit(1)
    finally:
        dev.close()


if __name__ == "__main__":
    main()
