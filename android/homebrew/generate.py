#!/usr/bin/env python3
"""Build a tiny original PPC XEX and run the host ReXGlue code generator."""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SDK = ROOT / 'thirdparty/rexglue-sdk'
WORK = HERE / 'work'
BASE = 0x83000000

# Original function (r3=count, r4=pointer to initial u32, r5=output pointer):
#   lwz r4,0(r4); li r6,0; cmpwi r3,0; beq done
# loop: add r6,r6,r4; addi r4,r4,3; addi r3,r3,-1
#   cmpwi r3,0; bne loop
# done: stw r6,0(r5); mr r3,r6; blr
# These are actual big-endian PowerPC machine instructions, not C++ stubs.
WORDS = (
    0x80840000, 0x38C00000, 0x2C030000, 0x41820018,
    (31 << 26) | (6 << 21) | (6 << 16) | (4 << 11) | (266 << 1),
    0x38840003, 0x3863FFFF, 0x2C030000, 0x4082FFF0,
    0x90C50000, (31 << 26) | (6 << 21) | (3 << 16) | (6 << 11) | (444 << 1),
    0x4E800020,
)



# Keep the original arithmetic PPC function at SUM. Launch a second PPC
# function as the title entry. This entry calls SUM, then an imported
# KeQuerySystemTime. All output is written by PPC to a writable guest page.
SUM = BASE + 0x1000
ENTRY = SUM + 4*len(WORDS)
DATA = BASE + 0x10000
CLOCK_SLOT = DATA + 0x20
CLOCK_ORDINAL = 0x84
TITLE_ID = 0x0A11CE02

def branch(pc, target):
    offset = target-pc
    assert offset % 4 == 0 and -(1<<25) <= offset < (1<<25)
    return 0x48000001 | (offset & 0x03FFFFFC)

# r0 saves LR (64-bit), and the stack frame survives both nested calls.
# The generated leaf is also called directly by the existing five-case test.
ENTRY_WORDS = [
    0x7C0802A6,                  # mflr r0
    0x9421FF80,                  # stwu r1,-128(r1)
    0xF8010070,                  # std r0,112(r1)
    0x38600005,                  # li r3,5
    0x3C808301,                  # lis r4,0x8301 (initial)
    0x38A40004,                  # addi r5,r4,4 (guest output)
    0,                           # bl SUM
    0x3C808301,                  # lis r4,0x8301
    0x90640008,                  # stw r3,8(r4) (return value)
    0x38640010,                  # addi r3,r4,16 (clock output)
    0,                           # bl imported KeQuerySystemTime
    0x3C808301,                  # lis r4,0x8301
    0x3CA0600D,                  # lis r5,0x600D
    0x60A5CAFE,                  # ori r5,r5,0xCAFE
    0x90A4000C,                  # stw r5,12(r4) (completion flag)
    0x38600000,                  # li r3,0
    0xE8010070,                  # ld r0,112(r1)
    0x38210080,                  # addi r1,r1,128
    0x7C0803A6,                  # mtlr r0
    0x4E800020,                  # blr
]
CLOCK_THUNK = (ENTRY + 4*len(ENTRY_WORDS) + 15) & ~15
ENTRY_WORDS[6] = branch(ENTRY + 6*4, SUM)
ENTRY_WORDS[10] = branch(ENTRY + 10*4, CLOCK_THUNK)

def make_fixture():
    pe = bytearray(0x20000)
    def h(off, value): struct.pack_into('<H', pe, off, value)
    def w(off, value): struct.pack_into('<I', pe, off, value)
    def be(off, value): struct.pack_into('>I', pe, off, value)
    h(0, 0x5A4D); h(2, 0x90); w(0x3C, 0x80)
    w(0x80, 0x4550)
    h(0x84, 0x01F2); h(0x86, 3); h(0x94, 0xE0); h(0x96, 0x0102)
    opt = 0x98
    h(opt, 0x10B)
    for off, value in ((4,0x1000), (8,0x2000), (16,ENTRY-BASE),
                       (20,0x1000), (24,0x10000), (28,BASE),
                       (32,0x1000), (36,0x1000), (56,len(pe)), (60,0x1000),
                       (72,0x100000), (76,0x1000), (80,0x100000), (84,0x1000),
                       (92,16), (120,0x2000), (124,16)):
        w(opt+off, value)
    h(opt+68,14)

    def section(index, name, rva, size, flags):
        at = opt+0xE0+index*40
        pe[at:at+len(name)] = name
        w(at+8,size); w(at+12,rva); w(at+16,0x1000)
        w(at+20,rva); w(at+36,flags)
    section(0,b'.text',0x1000,CLOCK_THUNK+16-SUM,0x60000020)
    section(1,b'.pdata',0x2000,16,0x40000040)
    section(2,b'.data',0x10000,0x1000,0xC0000040)
    struct.pack_into('>'+'I'*len(WORDS),pe,SUM-BASE,*WORDS)
    struct.pack_into('>'+'I'*len(ENTRY_WORDS),pe,ENTRY-BASE,*ENTRY_WORDS)
    # XEX import record at the thunk start, followed by reserved bytes.
    be(CLOCK_THUNK-BASE,0x01000000 | CLOCK_ORDINAL)
    be(CLOCK_SLOT-BASE,CLOCK_ORDINAL)
    be(DATA-BASE,7)
    be(DATA-BASE+4,0xDEADBEEF)
    be(DATA-BASE+8,0xDEADBEEF)
    struct.pack_into('>IIII',pe,0x2000,
                     SUM,0x40000000 | (len(WORDS)<<8),
                     ENTRY,0x40000000 | (len(ENTRY_WORDS)<<8))

    # Import table uses the SDK's XEX import library layout. No guest code,
    # assets or encryption material from any existing title are used.
    fmt, execution, imports = 0x38, 0x40, 0x58
    names = b'xboxkrnl.exe\0'
    names += bytes((-len(names)) % 4)
    lib = bytearray(0x30)
    struct.pack_into('>I',lib,0,0x30)
    struct.pack_into('>HHII',lib,0x24,0,2,CLOCK_SLOT,CLOCK_THUNK)
    libs = struct.pack('>III',12+len(names)+len(lib),len(names),1)+names+lib
    security = (imports+len(libs)+3)&~3
    xex = bytearray(security+0x184+2*0x18)
    def xw(off,value): struct.pack_into('>I',xex,off,value)
    for off,value in ((0,0x58455832), (4,1), (8,len(xex)), (0x10,security),(0x14,4),
                      (0x18,0x000003FF),(0x1C,fmt),(0x20,0x00010100),(0x24,ENTRY),
                      (0x28,0x00040006),(0x2C,execution),(0x30,0x000103FF),(0x34,imports),
                      (fmt,8),(execution+0xC,TITLE_ID),(security+4,len(pe)),
                      (security+0x10C,0),(security+0x110,BASE),(security+0x180,2),
                      (security+0x184,0x11),(security+0x19C,0x12)):
        xw(off,value)
    xex[imports:imports+len(libs)] = libs
    return bytes(xex)+bytes(pe)

def write_embedded_fixture(path, fixture):
    # Exact byte-for-byte XEX reconstructed inside the APK from sparse nonzero
    # bytes. No duplicated binary asset, and no runtime external file required.
    records = [(i,b) for i,b in enumerate(fixture) if b]
    lines = ["#pragma once", "#include <cstddef>", "#include <cstdint>",
             "struct HomebrewFixtureByte { std::size_t offset; std::uint8_t value; };",
             f"inline constexpr std::size_t kHomebrewFixtureSize = {len(fixture)};",
             f"inline constexpr std::uint32_t kHomebrewSum = 0x{SUM:08X};",
             f"inline constexpr std::uint32_t kHomebrewEntry = 0x{ENTRY:08X};",
             f"inline constexpr std::uint32_t kHomebrewData = 0x{DATA:08X};",
             f"inline constexpr std::uint32_t kHomebrewClockSlot = 0x{CLOCK_SLOT:08X};",
             f"inline constexpr std::uint32_t kHomebrewClockThunk = 0x{CLOCK_THUNK:08X};",
             f"inline constexpr std::uint32_t kHomebrewTitleId = 0x{TITLE_ID:08X};",
             "inline constexpr HomebrewFixtureByte kHomebrewFixtureBytes[] = {"]
    lines += [f"    {{{i}, 0x{b:02X}}}," for i,b in records]
    lines += ["};", ""]
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text("\n".join(lines))


def write_homebrew_iso(path, executable):
    """An original GDFX image containing only this project's own PPC program."""
    sector=2048
    magic=b"MICROSOFT*XBOX*MEDIA"
    filename=b"default.xex"
    image=bytearray((34+(len(executable)+sector-1)//sector)*sector)
    descriptor=32*sector
    image[descriptor:descriptor+len(magic)]=magic
    image[33*sector-len(magic):33*sector]=magic
    struct.pack_into("<II",image,descriptor+20,33,sector)
    table=33*sector
    struct.pack_into("<HHIIBB",image,table,0,0,34,len(executable),0x20,len(filename))
    image[table+14:table+14+len(filename)]=filename
    image[34*sector:34*sector+len(executable)]=executable
    path.write_bytes(image)
    print(f"Original homebrew GDFX ISO: {path} ({len(image)} bytes)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rexglue', type=Path, help='Linux host rexglue executable')
    parser.add_argument('--fixture-only', action='store_true', help='Generate only the original PPC fixture and manifest')
    args = parser.parse_args()
    WORK.mkdir(parents=True, exist_ok=True)
    fixture = WORK/'homebrew.xex'
    manifest = WORK/'homebrew_manifest.toml'
    fixture.write_bytes(make_fixture())
    write_homebrew_iso(WORK/'homebrew.iso',fixture.read_bytes())
    manifest.write_text(f"""[project]
name = "homebrew"
[entrypoint]
file_path = "homebrew.xex"
out_directory_path = "generated"
[entrypoint.functions."0x{SUM:08X}"]
name = "homebrew_sum"
size = {len(WORDS)*4}
[entrypoint.functions."0x{ENTRY:08X}"]
size = {len(ENTRY_WORDS)*4}
""")
    print(f'Original PPC fixture: {fixture} ({fixture.stat().st_size} bytes)')
    print(f'SHA256: {hashlib.sha256(fixture.read_bytes()).hexdigest()}')
    if args.fixture_only:
        write_embedded_fixture(WORK/'generated'/'homebrew_fixture.h',fixture.read_bytes())
        return
    if args.rexglue:
        cli = args.rexglue.resolve()
    else:
        candidates = [SDK/'out/linux-amd64/Release/rexglue', SDK/'out/linux-amd64/rexglue']
        candidates += sorted((SDK/'out/build/linux-amd64').rglob('rexglue'))
        cli = next((p for p in candidates if p.is_file()), None)
        if cli is None:
            parser.error('Linux rexglue not found; build host rexglue or supply --rexglue')
    subprocess.run([str(cli), 'codegen', str(manifest), '--threads', '2', '--ignore-stamp'],
                   cwd=WORK, check=True)
    out = WORK/'generated'
    sources = sorted(out.glob('homebrew_recomp.*.cpp'))
    required = [out/'homebrew_init.h', out/'homebrew_init.cpp', out/'homebrew_register.cpp', out/'sources.cmake']
    if not sources or not all(p.is_file() for p in required):
        raise RuntimeError('ReXGlue did not emit expected C++ files')
    if not any('xstart' in p.read_text() for p in sources):
        raise RuntimeError('Generated C++ entrypoint xstart not found')
    write_embedded_fixture(out/'homebrew_fixture.h',fixture.read_bytes())
    print(f'PASS CODEGEN generated {len(sources)} C++ translation unit(s) at {out}')

if __name__ == '__main__':
    main()
