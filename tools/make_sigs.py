"""Builds the byte signatures EU4Perf uses to find its addresses and build-dependent field offsets in eu4.exe 1.37.5.

The game's source differs a little per store (GOG is the later release_1.37.5-gog-fix branch, Steam release_1.37.5,
with store-specific code: an extra call in CApplication::UpdateOneFrame, extra fields in the idler classes). So every
pattern is made from the GOG eu4.exe (whose eu4.pdb src/Game.h was written against) and must fit the Steam eu4.exe too:
match exactly once in each and give there the value in STEAM below (checked by hand: whole functions compared
instruction by instruction, strings and tables byte by byte, field offsets in the aligned instructions).

A pattern is a run of whole instructions with the build-dependent bytes masked (rel32 of calls and jumps, RIP-relative
and image-base displacements; the stack frame: sub/add rsp sizes, the frame pointer's place, [rsp+x]/[rbp+x] offsets of
locals). The window around the instruction of interest grows until it fits both builds, then by up to two instructions
of margin while it still does. It never crosses the end of the function. An instruction whose encoding itself changes
(disp8 -> disp32 when the frame grows past 0x80) is not covered. Writes src/SigTable.inc, which src/Sig.cpp includes.

  python -I tools/make_sigs.py <GOG eu4.exe> <Steam eu4.exe> src/SigTable.inc

Kinds:
  Func  the function's start: pattern from its first instruction.
  Ret   the return address of a call inside a function (how the patches recognise their caller): pattern around the
        call; at run time the call's target must also be the expected callee.
  Rip   a global (pointer, table, string literal) found through an instruction of a known function that addresses it
        RIP-relative: target = end of that instruction + its displacement.
  Rva   the same for an instruction that indexes a static array from the image base ([reg + idx*4 + rva], reg loaded
        with the image base): target = image base + the displacement.
  Call  a function found through a call to it: target = end of the call + its rel32.
  Disp  a field offset that differs between builds, read from an instruction that accesses the field: the
        instruction's 32-bit displacement (masked in the pattern).
"""
import re
import struct
import sys

from capstone import CS_ARCH_X86, CS_MODE_64, CS_GRP_CALL, CS_GRP_JUMP, Cs
from capstone.x86 import (X86_INS_ADD, X86_INS_LEA, X86_INS_SUB, X86_OP_IMM, X86_OP_MEM, X86_OP_REG, X86_REG_RBP,
                          X86_REG_RIP, X86_REG_RSP)

IMAGE_BASE = 0x140000000

FUNCS = [
    ('GameState_HandleDailyTick', 0x1407575F0),
    ('GameState_DailyUpdate', 0x14075ADA0),
    ('GameState_DailyUpdateSerialCountry', 0x14075A290),
    ('GameState_DailyUpdateAI', 0x14075A670),
    ('GameState_DailyUpdateProvinces', 0x14075A490),
    ('GameState_MonthlyUpdate', 0x14075C850),
    ('GameState_Tick', 0x140756C90),
    ('InGameIdler_Idle', 0x140812B20),
    ('EU4Application_Update', 0x14020F7D0),
    ('GameSpeed_IsActuallyPaused', 0x1407DF520),
    ('EU3Idler_IsMultiplayerWithPlayers', 0x1406EA3D0),
    ('Country_DailyUpdateSerial', 0x1402EE230),
    ('Country_CalculateModifier', 0x140327D50),
    ('Country_SetArmyTradition', 0x1403570A0),
    ('Country_SetNavyTradition', 0x140357170),
    ('Country_CheckDiplomacyChange', 0x1402EE020),
    ('Country_UpdateEstates', 0x14037C600),
    ('EstateType_IsValidForCountry', 0x1407223F0),
    ('Country_HasEstate', 0x14037BD90),
    ('Country_MonthlyUpdateSerial', 0x1402F3670),
]
RETS = [   # name, return address, function containing the call, expected callee
    ('Ret_DailyUpdateSerial_UpdateEstates', 0x1402EF520, 0x1402EE230, 'Country_UpdateEstates'),
    ('Ret_MonthlyUpdate_CountrySerial', 0x14075CF08, 0x14075C850, 'Country_MonthlyUpdateSerial'),
    ('Ret_DailyUpdateSerialCountry_Country', 0x14075A3D0, 0x14075A290, 'Country_DailyUpdateSerial'),
]
RIPS = [   # name, target, function with an instruction that addresses it
    ('CurrentGameState_pInstance', 0x142323CF8, 0x14075A670),   # DailyUpdateAI
    ('RenderIntervalTable', 0x141C1CBE8, 0x140769060),          # RenderFrameIfNeeded, its only reader
    ('Str_SetArmyTraditionFileline', 0x141C45900, 0x1403570A0),
    ('Str_SetNavyTraditionFileline', 0x141C45950, 0x140357170),
]
CALLS = [   # name, target, the call instruction, function containing it
    # its start differs on Steam (an extra call); RenderFrameIfNeeded calls it
    ('Application_UpdateOneFrame', 0x1414BC400, 0x140769172, 0x140769060),
]
DISPS = [   # name, GOG offset, function with an instruction [reg + offset] (the first one is used)
    ('Idler_pGameSpeed', 0x408, 0x140812B20),     # CInGameIdler::Idle, this = r13
    ('Idler_pApplication', 0x328, 0x140769060),   # RenderFrameIfNeeded: graphics owner -> application
]
# The values in the Steam build (TimeDateStamp 0x66FE6AB9, release_1.37.5).
STEAM = {
    'GameState_HandleDailyTick': 0x140758430, 'GameState_DailyUpdate': 0x14075BBE0,
    'GameState_DailyUpdateSerialCountry': 0x14075B0D0, 'GameState_DailyUpdateAI': 0x14075B4B0,
    'GameState_DailyUpdateProvinces': 0x14075B2D0, 'GameState_MonthlyUpdate': 0x14075D690,
    'GameState_Tick': 0x140757AD0, 'InGameIdler_Idle': 0x1408137C0, 'EU4Application_Update': 0x14020F810,
    'GameSpeed_IsActuallyPaused': 0x1407E01B0, 'EU3Idler_IsMultiplayerWithPlayers': 0x1406EAA10,
    'Country_DailyUpdateSerial': 0x1402EE280, 'Country_CalculateModifier': 0x140327DC0,
    'Country_SetArmyTradition': 0x1403571D0, 'Country_SetNavyTradition': 0x1403572A0,
    'Country_CheckDiplomacyChange': 0x1402EE070, 'Country_UpdateEstates': 0x14037C730,
    'EstateType_IsValidForCountry': 0x140723120, 'Country_HasEstate': 0x14037BEC0,
    'Country_MonthlyUpdateSerial': 0x1402F36C0,
    'Ret_DailyUpdateSerial_UpdateEstates': 0x1402EF570, 'Ret_MonthlyUpdate_CountrySerial': 0x14075DD48,
    'Ret_DailyUpdateSerialCountry_Country': 0x14075B210,
    'CurrentGameState_pInstance': 0x14233FE78, 'RenderIntervalTable': 0x141C33E18,
    'Str_SetArmyTraditionFileline': 0x141C5CBA8, 'Str_SetNavyTraditionFileline': 0x141C5C9F0,
    'Application_UpdateOneFrame': 0x1414C25A0,
    'Idler_pGameSpeed': 0x418, 'Idler_pApplication': 0x330,
}
MIN_BYTES = 12       # shortest pattern accepted even when shorter ones are unique
MARGIN_INSNS = 2     # instructions added after the fit, so the pattern stays unique in a slightly different build
MAX_INSNS = 40


class Image:
    def __init__(self, path):
        self.data = open(path, 'rb').read()
        pe = struct.unpack_from('<I', self.data, 0x3C)[0]
        nsec = struct.unpack_from('<H', self.data, pe + 6)[0]
        opt = struct.unpack_from('<H', self.data, pe + 20)[0]
        self.stamp = struct.unpack_from('<I', self.data, pe + 8)[0]
        self.sections = []
        for i in range(nsec):
            o = pe + 24 + opt + i * 40
            name = self.data[o:o + 8].rstrip(b'\0').decode()
            vsize, va, rsize, raw = struct.unpack_from('<IIII', self.data, o + 8)
            self.sections.append((name, va, vsize, raw, rsize))
        name, va, vsize, raw, rsize = next(s for s in self.sections if s[0] == '.text')
        self.text_rva, self.text = va, self.data[raw:raw + min(vsize, rsize)]
        # function ranges from the exception directory (leaf functions without unwind data are missing)
        _, pva, pvsize, praw, _ = next(s for s in self.sections if s[0] == '.pdata')
        self.func_end = {}
        for o in range(praw, praw + pvsize - 11, 12):
            b, e, _ = struct.unpack_from('<III', self.data, o)
            if b:
                self.func_end.setdefault(IMAGE_BASE + b, IMAGE_BASE + e)

    def read(self, va, n):
        rva = va - IMAGE_BASE
        for _, sva, vsize, raw, rsize in self.sections:
            if sva <= rva < sva + vsize:
                return self.data[raw + rva - sva: raw + rva - sva + n]
        raise ValueError(hex(va))


def function(img, cs, start):
    """The function's instructions: up to its .pdata end, or (a leaf function) up to the int3 padding after it."""
    end = img.func_end.get(start)
    out = []
    for ins in cs.disasm(img.read(start, (end - start) if end else 0x2000), start):
        if end is None and ins.bytes == b'\xcc':
            break
        out.append(ins)
    return out


def masked(ins):
    """The instruction's bytes, None where they depend on where code and data sit or on the size of the stack frame."""
    b = list(ins.bytes)
    ops = ins.operands
    # sub/add rsp, imm: the frame size, which depends on what the compiler inlined
    if ins.id in (X86_INS_SUB, X86_INS_ADD) and len(ops) == 2 and ops[0].type == X86_OP_REG and \
            ops[0].reg == X86_REG_RSP and ops[1].type == X86_OP_IMM:
        for k in range(ins.imm_offset, ins.imm_offset + ins.imm_size):
            b[k] = None
    # lea rbp, [rax - 0x138] after mov rax, rsp: where the frame pointer sits inside the frame
    if ins.id == X86_INS_LEA and ops[0].type == X86_OP_REG and ops[0].reg == X86_REG_RBP:
        for k in range(ins.disp_offset, ins.disp_offset + ins.disp_size):
            b[k] = None
    for op in ops:
        if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
            for k in range(ins.disp_offset, ins.disp_offset + ins.disp_size):
                b[k] = None
        # [rsp + x], [rbp + x]: locals and spills, laid out differently in a differently sized frame. Offsets from
        # other registers are struct fields and stay (the few that differ between builds are DISPS).
        if op.type == X86_OP_MEM and op.mem.base in (X86_REG_RSP, X86_REG_RBP):
            for k in range(ins.disp_offset, ins.disp_offset + ins.disp_size):
                b[k] = None
        # [base + index*scale + rva]: a static array indexed from the image base (struct offsets here are < 64 KB)
        if op.type == X86_OP_MEM and op.mem.base != X86_REG_RIP and ins.disp_size == 4 and abs(op.mem.disp) >= 0x100000:
            for k in range(ins.disp_offset, ins.disp_offset + 4):
                b[k] = None
        if op.type == X86_OP_IMM and (ins.group(CS_GRP_CALL) or ins.group(CS_GRP_JUMP)) and ins.imm_size == 4:
            for k in range(ins.imm_offset, ins.imm_offset + 4):
                b[k] = None
    return b


def matches(img, pattern, limit=2):
    """Offsets in .text of the first `limit` matches."""
    rx = re.compile(b''.join(b'.' if x is None else re.escape(bytes([x])) for x in pattern), re.DOTALL)
    out = []
    for m in rx.finditer(img.text):
        out.append(m.start())
        if len(out) >= limit:
            break
    return out


def result(img, pos, kind, off, end):
    """What Sig.cpp computes from a match at .text offset pos."""
    va = IMAGE_BASE + img.text_rva + pos
    if kind in ('Func', 'Ret'):
        return va + off
    if kind in ('Rip', 'Call'):
        return va + end + struct.unpack_from('<i', img.text, pos + off)[0]
    if kind == 'Rva':
        return IMAGE_BASE + struct.unpack_from('<I', img.text, pos + off)[0]
    if kind == 'Disp':
        return struct.unpack_from('<I', img.text, pos + off)[0]
    raise ValueError(kind)


def text(pattern):
    return ' '.join('??' if x is None else f'{x:02X}' for x in pattern)


def fit(gog, others, seq, i, kind, want_gog, want_others, fixed_start=False):
    """The shortest window of seq around seq[i] (from seq[0] when fixed_start) that matches exactly once in the GOG
    build at its own place and exactly once in each other build with the expected value there; then the margin.
    Returns (pattern, off, end)."""
    def pat(lo, hi):
        out = []
        for k in range(lo, hi + 1):
            b = masked(seq[k])
            if k == i and kind == 'Disp':
                for j in range(seq[k].disp_offset, seq[k].disp_offset + 4):
                    b[j] = None
            out += b
        return out

    def offsets(lo):
        pre = sum(len(ins.bytes) for ins in seq[lo:i])
        ins = seq[i]
        if kind == 'Func':
            return 0, 0
        if kind == 'Ret':
            return pre + ins.size, 0
        if kind == 'Call':
            return pre + 1, pre + 5
        return pre + ins.disp_offset, pre + ins.size   # Rip, Rva, Disp

    def ok(lo, hi):
        p = pat(lo, hi)
        if len(p) < MIN_BYTES:
            return False
        off, end = offsets(lo)
        g = matches(gog, p)
        if g != [seq[lo].address - IMAGE_BASE - gog.text_rva]:
            return False
        assert result(gog, g[0], kind, off, end) == want_gog
        for img, want in zip(others, want_others):
            m = matches(img, p)
            if len(m) != 1 or result(img, m[0], kind, off, end) != want:
                return False
        return True

    for n in range(1, MAX_INSNS + 1):
        los = [0] if fixed_start else range(i, max(-1, i - n), -1)   # forward first, then shift back
        found = next(((lo, lo + n - 1) for lo in los if lo + n - 1 < len(seq) and lo + n - 1 >= i and ok(lo, lo + n - 1)),
                     None)
        if found:
            break
    else:
        raise SystemExit(f'no pattern fits both builds around 0x{seq[i].address:X}')
    lo, hi = found
    for _ in range(MARGIN_INSNS):
        if hi + 1 < len(seq) and ok(lo, hi + 1):
            hi += 1
        elif not fixed_start and lo > 0 and ok(lo - 1, hi):
            lo -= 1
        else:
            break
    return (pat(lo, hi),) + offsets(lo)


def main(gog_exe, steam_exe, out):
    gog, steam = Image(gog_exe), Image(steam_exe)
    cs = Cs(CS_ARCH_X86, CS_MODE_64)
    cs.detail = True
    rows = []   # name, kind, pattern, off, end, GOG value, Steam value, callee

    def add(name, kind, seq, i, want, callee=None, fixed_start=False):
        p, off, end = fit(gog, [steam], seq, i, kind, want, [STEAM[name]], fixed_start)
        rows.append((name, kind, p, off, end, want, STEAM[name], callee))

    for name, va in FUNCS:
        add(name, 'Func', function(gog, cs, va), 0, va, fixed_start=True)
    for name, ret, within, callee in RETS:
        seq = function(gog, cs, within)
        i = next(k for k, ins in enumerate(seq) if ins.address + ins.size == ret)
        assert seq[i].bytes[0] == 0xE8, name
        add(name, 'Ret', seq, i, ret, callee)
    for name, target, within in RIPS:
        seq = function(gog, cs, within)
        def kind(ins):
            for op in ins.operands:
                if op.type != X86_OP_MEM:
                    continue
                if op.mem.base == X86_REG_RIP and ins.address + ins.size + op.mem.disp == target:
                    return 'Rip'
                if op.mem.base != X86_REG_RIP and op.mem.disp == target - IMAGE_BASE:
                    return 'Rva'
            return None
        i = next(k for k, ins in enumerate(seq) if kind(ins))
        add(name, kind(seq[i]), seq, i, target)
    for name, target, call, within in CALLS:
        seq = function(gog, cs, within)
        i = next(k for k, ins in enumerate(seq) if ins.address == call)
        assert seq[i].bytes[0] == 0xE8, name
        add(name, 'Call', seq, i, target)
    for name, value, within in DISPS:
        seq = function(gog, cs, within)
        i = next(k for k, ins in enumerate(seq) if ins.disp_size == 4 and any(
            op.type == X86_OP_MEM and op.mem.base not in (X86_REG_RIP, X86_REG_RSP, X86_REG_RBP) and op.mem.disp == value
            for op in ins.operands))
        add(name, 'Disp', seq, i, value)

    with open(out, 'w', newline='\n') as f:
        f.write('// Generated by tools/make_sigs.py from the GOG eu4.exe 1.37.5 (TimeDateStamp 0x%08X), checked against the\n'
                '// Steam one (0x%08X). Do not edit.\n' % (gog.stamp, steam.stamp))
        f.write('// name, kind, pattern, off, end, value in the GOG build, in the Steam build, where the result goes,\n'
                '// expected callee\n')
        for name, kind, p, off, end, gv, sv, callee in rows:
            f.write('{"%s", Kind::%s, "%s", %d, %d, 0x%X, 0x%X, &addr::%s, %s},\n'
                    % (name, kind, text(p), off, end, gv, sv, name, '&addr::' + callee if callee else 'nullptr'))
    for name, kind, p, off, end, gv, sv, callee in rows:
        print(f'{kind:4} {name:40} {len(p):3} bytes')


if __name__ == '__main__':
    main(*sys.argv[1:4])
