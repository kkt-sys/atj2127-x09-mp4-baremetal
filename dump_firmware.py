"""
Read-only ATJ2127 NAND firmware extractor (mbrec, brec, and LFI firmware dump),
ported 1:1 from ilyakurdyukov/actions_flash (actions_dump.c).
Assumes adfus.bin is already running at 0xbfc18000.
"""

import os
import struct
import sys
from adfu_client import AdfuDevice, CMD_ADFU_EXEC

CODE_ADDR = 0xBFC1E000
BUF_ADDR = 0xBFC1A000
ARGS_ADDR = 0x9FC1FFF0
NAND_ARGS = 0xBFC341E0


def adfu_checksum(buf: bytes) -> int:
    words = struct.unpack(f"<{len(buf) // 2}H", buf)
    return words[0] ^ ((sum(words[1:]) + 0x1234) & 0xFFFF)


def main():
    base_dir = os.path.dirname(os.path.abspath(__file__))
    nandread_path = os.path.join(base_dir, "nandread.bin")
    mbrec_path = os.path.join(base_dir, "mbrec.bin")
    brec_path = os.path.join(base_dir, "brec.bin")
    lfi_raw_path = os.path.join(base_dir, "lfi_raw.bin")

    with open(nandread_path, "rb") as f:
        nandread_code = f.read()

    dev = AdfuDevice(timeout=5000)
    dev.blk_size = 0x4000
    dev.chip = 2127

    def exec_nand():
        dev.actions_cmd(CMD_ADFU_EXEC, 0, CODE_ADDR, 0, 0)
        dev._check_usbs()

    def nand_psize(cur_psize, new_psize):
        if cur_psize == new_psize:
            return cur_psize
        nand_conf = NAND_ARGS + 0x14
        buf = bytearray(dev.read_mem(nand_conf, 12))
        buf[0] = new_psize >> 9
        struct.pack_into("<H", buf, 10, new_psize)
        dev.write_mem(nand_conf, bytes(buf))
        return new_psize

    def nand_readmsk(n):
        msk = ((2 << (n - 1)) - 1) & 0xFFFFFFFF
        dev.write_mem(NAND_ARGS + 8, struct.pack("<I", msk))

    def nand_read(rowaddr, size=0):
        dev.write_mem(NAND_ARGS, struct.pack("<I", rowaddr))
        exec_nand()
        if size:
            return dev.read_mem(BUF_ADDR, size)
        return b""

    try:
        print(f"[1/4] Uploading nandread.bin ({len(nandread_code)} bytes) to 0x{CODE_ADDR:08x} ...")
        dev.write_mem(CODE_ADDR, nandread_code)
        dev.write_mem(ARGS_ADDR, struct.pack("<II", 3, BUF_ADDR))
        exec_nand()

        magic = struct.unpack("<I", dev.read_mem(ARGS_ADDR - 8, 4))[0]
        if magic != 0x12345678:
            raise RuntimeError(f"read mbrec failed! magic=0x{magic:08x}")

        mbrec = bytearray(dev.read_mem(BUF_ADDR, 0x400))
        if mbrec[2] == 0xA5:
            mbrec_len = 0x200
        elif mbrec[2] == 0x5A:
            mbrec_len = 0x400
        else:
            raise RuntimeError(f"bad mbrec marker: 0x{mbrec[2]:02x}")

        with open(mbrec_path, "wb") as f:
            f.write(mbrec[:mbrec_len])

        psize = struct.unpack_from("<H", mbrec, 0x0E)[0]
        npages = struct.unpack_from("<H", mbrec, 0x0C)[0]
        print(f"[2/4] mbrec OK! len=0x{mbrec_len:x}, brec psize=0x{psize:x}, npages=0x{npages:x}")
        if (psize & (psize - 1)) or (psize & ~0x7E00) or npages == 0:
            raise RuntimeError(f"unexpected nand config psize=0x{psize:x} npages=0x{npages:x}")

        # Read brec (idx 0)
        if mbrec[2] != 0x5A:
            raise RuntimeError("unsupported mbrec size for brec dump")

        n = 0x10000 // psize
        npages2 = 0x100 if npages == 0xC0 else npages
        addr = mbrec[3] * npages2
        brec_buf = bytearray()
        fw_size = 0
        n2 = n
        last = psize
        i = 0
        while i < n2:
            k = last if (i + 1 == n2) else psize
            chunk = nand_read(addr, k)
            brec_buf.extend(chunk)
            if i + 1 == n:
                brec_sec, brec2_sec, fw_size = struct.unpack_from("<HHI", brec_buf, 4)
                chk_len = min(brec_sec << 9, 0x10000)
                if adfu_checksum(bytes(brec_buf[:chk_len])) != 0:
                    raise RuntimeError("bad brec checksum")
                if brec2_sec < brec_sec:
                    raise RuntimeError("unexpected brec size")
                print(
                    f"[3/4] brec OK! brec_sec=0x{brec_sec:x}, brec2_sec=0x{brec2_sec:x}, "
                    f"fw_size=0x{fw_size:x} sectors ({(fw_size << 9) / (1024*1024):.2f} MB)"
                )
                total_k = brec2_sec << 9
                last = ((total_k - 1) & (psize - 1)) + 1
                n2 = (total_k + psize - 1) // psize
            if mbrec[0x3C0] == 0:
                addr += 1
            else:
                addr += mbrec[0x3C5 + i] - mbrec[0x3C4 + i]
            i += 1

        with open(brec_path, "wb") as f:
            f.write(brec_buf)

        # Find and dump LFI chain
        lfi_psize = brec_buf[0x89] << 9
        nblock = struct.unpack_from("<H", brec_buf, 0x8E)[0]
        print(f"[4/4] Scanning {nblock} blocks for LFI chain (lfi_psize=0x{lfi_psize:x}) ...")
        psize = nand_psize(psize, lfi_psize)

        scan_n = 1
        if mbrec[9] <= 0x0C:
            scan_n <<= 1
        if mbrec[9] >= 0x18:
            scan_n <<= 1
        nand_readmsk(scan_n)

        tab = [None] * 256
        dup = False
        for blk in range(nblock):
            nand_read(blk * npages2, 0)
            udata = dev.read_mem(NAND_ARGS + 12, 8)
            if udata[0] != 0xFF or udata[1] != 0x40:
                continue
            print(f"  block 0x{blk:04x} (row 0x{blk * npages2:x}): {udata.hex()}")
            if udata[3] != 0 or struct.unpack_from("<I", udata, 4)[0] != 0:
                continue
            idx = udata[2]
            if tab[idx] is not None:
                dup = True
            tab[idx] = blk

        if dup:
            raise RuntimeError("duplicate LFI tags found")
        k = 256
        while k > 0 and tab[k - 1] is None:
            k -= 1
        if k == 0:
            raise RuntimeError("no LFI nodes found")
        if any(tab[j] is None for j in range(k)):
            raise RuntimeError("LFI chain has gaps")

        total_bytes = k * npages * lfi_psize
        print(f"Found {k} contiguous LFI blocks! Dumping {total_bytes / (1024*1024):.2f} MB to lfi_raw.bin ...")
        nand_readmsk(lfi_psize >> 9)

        with open(lfi_raw_path, "wb") as f:
            for idx in range(k):
                base_row = tab[idx] * npages2
                for pg in range(npages):
                    f.write(nand_read(base_row + pg, lfi_psize))
                print(f"  dumped block {idx + 1}/{k}", flush=True)

        print("DONE! Run repair command:")
        print(f"  fwhelper.exe lfi_raw.bin lfi_repair 0x{fw_size:x} 0x{npages:x} 0x{lfi_psize:x} lfi_out.bin")

        # Cleanup nand
        dev.write_mem(ARGS_ADDR, struct.pack("<I", 0x80))
        exec_nand()
    finally:
        dev.close()


if __name__ == "__main__":
    main()
