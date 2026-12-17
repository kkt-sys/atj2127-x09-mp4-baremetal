import struct
import sys

R3 = ["$s0", "$s1", "$v0", "$v1", "$a0", "$a1", "$a2", "$a3"]
R5 = [
    "$zero", "$at", "$v0", "$v1", "$a0", "$a1", "$a2", "$a3",
    "$t0", "$t1", "$t2", "$t3", "$t4", "$t5", "$t6", "$t7",
    "$s0", "$s1", "$s2", "$s3", "$s4", "$s5", "$s6", "$s7",
    "$t8", "$t9", "$k0", "$k1", "$gp", "$sp", "$fp", "$ra",
]


def sxt(val, bits):
    if val & (1 << (bits - 1)):
        return val - (1 << bits)
    return val


def disasm_region(data: bytes, base_addr: int, start_off: int, end_off: int):
    i = start_off
    while i + 2 <= end_off:
        pc = base_addr + (i - start_off)
        hw = struct.unpack_from("<H", data, i)[0]
        op = hw >> 11
        ext = None
        orig_pc = pc
        raw_hex = f"{hw:04x}"
        step = 2

        if op == 0x1E:  # EXTEND
            if i + 4 > end_off:
                break
            hw2 = struct.unpack_from("<H", data, i + 2)[0]
            ext = hw
            hw = hw2
            op = hw >> 11
            raw_hex = f"{ext:04x} {hw:04x}"
            step = 4

        rx = R3[(hw >> 8) & 7]
        ry = R3[(hw >> 5) & 7]
        rz = R3[(hw >> 2) & 7]
        imm5 = hw & 0x1F
        imm8 = hw & 0xFF
        imm11 = hw & 0x7FF

        def ext_imm16(signed=True):
            # standard MIPS16 EXTEND: ext[4:0] -> bits 15:11, ext[10:5] -> bits 10:5, hw[4:0] -> bits 4:0
            v = ((ext & 0x1F) << 11) | (((ext >> 5) & 0x3F) << 5) | (hw & 0x1F)
            return sxt(v, 16) if signed else v

        note = ""
        text = f".half 0x{hw:04x}"

        if op == 0x00:
            imm = ext_imm16(True) if ext is not None else imm8 * 4
            text = f"addiu   {rx}, $sp, {imm:#x}"
        elif op == 0x01:
            imm = ext_imm16(True) if ext is not None else imm8 * 4
            target = (orig_pc & ~3) + imm if ext is None else orig_pc + 4 + imm
            text = f"addiu   {rx}, $pc, {imm:#x}"
            note = f"-> 0x{target:08x}"
        elif op == 0x02:
            off = ext_imm16(True) * 2 if ext is not None else sxt(imm11, 11) * 2
            target = orig_pc + step + off
            text = f"b       0x{target:08x}"
        elif op == 0x03 and ext is None:
            if i + 4 > end_off:
                break
            hw2 = struct.unpack_from("<H", data, i + 2)[0]
            raw_hex = f"{hw:04x} {hw2:04x}"
            step = 4
            is_x = (hw >> 10) & 1
            t26 = ((hw & 0x1F) << 21) | (((hw >> 5) & 0x1F) << 16) | hw2
            target = ((orig_pc + 2) & 0xF0000000) | (t26 << 2)
            text = f"{'jalx' if is_x else 'jal':7s} 0x{target:08x}"
        elif op == 0x04:
            off = ext_imm16(True) * 2 if ext is not None else sxt(imm8, 8) * 2
            text = f"beqz    {rx}, 0x{orig_pc + step + off:08x}"
        elif op == 0x05:
            off = ext_imm16(True) * 2 if ext is not None else sxt(imm8, 8) * 2
            text = f"bnez    {rx}, 0x{orig_pc + step + off:08x}"
        elif op == 0x06:
            f = hw & 3
            sa = ((ext >> 6) & 0x1F) if ext is not None else (((hw >> 2) & 7) or 8)
            mn = {0: "sll", 2: "srl", 3: "sra"}.get(f, f"sh{f}")
            text = f"{mn:7s} {rx}, {ry}, {sa}"
        elif op == 0x08:
            imm = ext_imm16(True) if ext is not None else sxt(hw & 0xF, 4)
            text = f"addiu   {ry}, {rx}, {imm}"
        elif op == 0x09:
            imm = ext_imm16(True) if ext is not None else sxt(imm8, 8)
            text = f"addiu   {rx}, {imm}"
        elif op == 0x0A:
            imm = ext_imm16(True) if ext is not None else imm8
            text = f"slti    {rx}, {imm}"
        elif op == 0x0B:
            imm = ext_imm16(False) if ext is not None else imm8
            text = f"sltiu   {rx}, {imm:#x}"
        elif op == 0x0C:
            f = (hw >> 8) & 7
            if f == 0:
                off = ext_imm16(True) * 2 if ext is not None else sxt(imm8, 8) * 2
                text = f"bteqz   0x{orig_pc + step + off:08x}"
            elif f == 1:
                off = ext_imm16(True) * 2 if ext is not None else sxt(imm8, 8) * 2
                text = f"btnez   0x{orig_pc + step + off:08x}"
            elif f == 2:
                imm = ext_imm16(True) if ext is not None else imm8 * 4
                text = f"sw      $ra, {imm:#x}($sp)"
            elif f == 3:
                imm = ext_imm16(True) if ext is not None else sxt(imm8, 8) * 8
                text = f"addiu   $sp, {imm}"
            elif f == 4:
                s = (hw >> 7) & 1
                ra = (hw >> 6) & 1
                s0 = (hw >> 5) & 1
                s1 = (hw >> 4) & 1
                fs = (hw & 0xF) * 8 or 128
                regs = []
                if ra: regs.append("$ra")
                if s0: regs.append("$s0")
                if s1: regs.append("$s1")
                text = f"{'save' if s else 'restore':7s} {fs}, {','.join(regs)}"
            elif f == 5:
                r32 = ((hw & 0x7) << 2) | ((hw >> 3) & 0x3)  # check move encoding
                # actually MOV32R: hw[7:5]=r32_lo? Standard: r32 = ((hw>>3)&3)<<3? Wait:
                # MIPS16 MOV32R: 01100 101 r32[2:0] r32[4:3] rz[2:0]
                r32 = (((hw >> 3) & 3) << 3) | ((hw >> 5) & 7)
                r3 = R3[hw & 7]
                text = f"move    {R5[r32]}, {r3}"
            elif f == 7:
                # MOVR32: 01100 111 ry[2:0] r32[4:0]
                text = f"move    {R3[(hw >> 5) & 7]}, {R5[hw & 0x1F]}"
        elif op == 0x0D:
            imm = ext_imm16(False) if ext is not None else imm8
            text = f"li      {rx}, {imm:#x}"
        elif op == 0x0E:
            imm = ext_imm16(False) if ext is not None else imm8
            text = f"cmpi    {rx}, {imm:#x}"
        elif op in (0x10, 0x11, 0x13, 0x14, 0x15, 0x18, 0x19, 0x1B):
            mn_map = {
                0x10: ("lb", 1), 0x11: ("lh", 2), 0x13: ("lw", 4),
                0x14: ("lbu", 1), 0x15: ("lhu", 2),
                0x18: ("sb", 1), 0x19: ("sh", 2), 0x1B: ("sw", 4),
            }
            mn, sc = mn_map[op]
            imm = ext_imm16(True) if ext is not None else imm5 * sc
            text = f"{mn:7s} {ry}, {imm:#x}({rx})"
        elif op == 0x12:
            imm = ext_imm16(True) if ext is not None else imm8 * 4
            text = f"lw      {rx}, {imm:#x}($sp)"
        elif op == 0x1A:
            imm = ext_imm16(True) if ext is not None else imm8 * 4
            text = f"sw      {rx}, {imm:#x}($sp)"
        elif op == 0x16:  # LWPC
            imm = ext_imm16(True) if ext is not None else imm8 * 4
            target = (orig_pc & ~3) + imm if ext is None else ((orig_pc + 4) & ~3) + imm
            text = f"lw      {rx}, {imm:#x}($pc)"
            foff = start_off + (target - base_addr)
            if start_off <= foff <= len(data) - 4:
                val = struct.unpack_from("<I", data, foff)[0]
                note = f"[0x{target:08x}] = 0x{val:08x}"
        elif op == 0x1C:
            f = hw & 3
            mn = {1: "addu", 3: "subu"}.get(f, f"rrr{f}")
            text = f"{mn:7s} {rz}, {rx}, {ry}"
        elif op == 0x1D:
            f = hw & 0x1F
            sub = (hw >> 5) & 7
            if f == 0:
                jm = {0: f"jr      {rx}", 1: "jr      $ra", 2: f"jalr    {rx}",
                      4: f"jrc     {rx}", 5: "jrc     $ra", 6: f"jalrc   {rx}"}
                text = jm.get(sub, f"jr?({sub}) {rx}")
            elif f == 0x11:
                em = {0: "zeb", 1: "zeh", 4: "seb", 5: "seh"}
                text = f"{em.get(sub, f'ext{sub}'):7s} {rx}"
            else:
                rm = {
                    2: "slt", 3: "sltu", 4: "sllv", 6: "srlv", 7: "srav",
                    0x0A: "cmp", 0x0B: "neg", 0x0C: "and", 0x0D: "or",
                    0x0E: "xor", 0x0F: "not", 0x10: "mfhi", 0x12: "mflo",
                    0x18: "mult", 0x19: "multu", 0x1A: "div", 0x1B: "divu",
                }
                mn = rm.get(f, f"rr{f:02x}")
                if f in (0x10, 0x12):
                    text = f"{mn:7s} {rx}"
                elif f in (4, 6, 7):
                    text = f"{mn:7s} {ry}, {rx}"
                else:
                    text = f"{mn:7s} {rx}, {ry}"

        print(f"  0x{orig_pc:08x} (f:{i:04x}): {raw_hex:9s}  {text:28s} {note}")
        i += step


if __name__ == "__main__":
    fn = sys.argv[1]
    data = open(fn, "rb").read()
    regions = [
        ("MAIN CODE (0xbfc21000..0xbfc21290)", 0xBFC21000, 0x0800, 0x0A90),
        ("BANK 0 INIT (0x17024c00)", 0x17024C00, 0x2000, 0x2040),
        ("BANK 1 BL/HW INIT (0x17044c00)", 0x17044C00, 0x2400, 0x2610),
        ("BANK 2 LCD INIT/SEQ (0x17064c00)", 0x17064C00, 0x2800, 0x29AC),
    ]
    for title, base, s, e in regions:
        print(f"\n================ {title} ================")
        disasm_region(data, base, s, e)
