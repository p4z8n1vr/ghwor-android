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
ENTRY = BASE + 0x1000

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


def make_fixture():
    pe = bytearray(0x10000)
    def h(off, value): struct.pack_into('<H', pe, off, value)
    def w(off, value): struct.pack_into('<I', pe, off, value)
    h(0, 0x5A4D); h(2, 0x90); w(0x3C, 0x80)
    w(0x80, 0x4550)
    h(0x84, 0x01F2); h(0x86, 2); h(0x94, 0xE0); h(0x96, 0x0102)
    opt = 0x98
    h(opt, 0x10B)
    for off, value in ((4,0x1000), (16,0x1000), (20,0x1000), (28,BASE),
                       (32,0x1000), (36,0x1000), (56,0x10000), (60,0x1000),
                       (72,0x100000), (76,0x1000), (80,0x100000), (84,0x1000), (92,16)):
        w(opt+off, value)
    h(opt+68, 14)
    w(opt+8, 0x1000)
    w(opt+24, 0x2000)
    w(opt+120, 0x2000)
    w(opt+124, 8)
    sec = opt + 0xE0
    pe[sec:sec+5] = b'.text'
    # Page-sized raw PE section; executable virtual range is just the function.
    w(sec+8, len(WORDS)*4); w(sec+12,0x1000)
    w(sec+16,0x1000); w(sec+20,0x1000); w(sec+36,0x60000020)
    struct.pack_into('>'+'I'*len(WORDS), pe, 0x1000, *WORDS)

    pdata = sec + 40
    pe[pdata:pdata+6] = b'.pdata'
    w(pdata+8, 8)
    w(pdata+12, 0x2000)
    w(pdata+16, 0x1000)
    w(pdata+20, 0x2000)
    w(pdata+36, 0x40000040)
    struct.pack_into('>II', pe, 0x2000,
                     ENTRY, 0x40000000 | (len(WORDS) << 8))

    # Minimal unsigned and unencrypted original XEX2, zero imported libraries.
    fmt, execution, imports, security = 0x38, 0x40, 0x58, 0x64
    xex = bytearray(security + 0x184 + 0x18)
    def be(off, value): struct.pack_into('>I', xex, off, value)
    for off, value in ((0,0x58455832), (4,1), (8,len(xex)), (0x10,security), (0x14,4),
                       (0x18,0x000003FF), (0x1C,fmt), (0x20,0x00010100), (0x24,ENTRY),
                       (0x28,0x00040006), (0x2C,execution), (0x30,0x000103FF), (0x34,imports),
                       (fmt,8), (execution+0xC,0x0A11CE02), (imports,12),
                       (security+4,len(pe)), (security+0x10C,0),
                       (security+0x110,BASE), (security+0x180,1), (security+0x184,0x11)):
        be(off,value)
    return bytes(xex)+bytes(pe)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rexglue', type=Path, help='Linux host rexglue executable')
    parser.add_argument('--fixture-only', action='store_true', help='Generate only the original PPC fixture and manifest')
    args = parser.parse_args()
    WORK.mkdir(parents=True, exist_ok=True)
    fixture = WORK/'homebrew.xex'
    manifest = WORK/'homebrew_manifest.toml'
    fixture.write_bytes(make_fixture())
    manifest.write_text(f"""[project]
name = "homebrew"
[entrypoint]
file_path = "homebrew.xex"
out_directory_path = "generated"
[entrypoint.functions."0x{ENTRY:08X}"]
size = {len(WORDS)*4}
""")
    print(f'Original PPC fixture: {fixture} ({fixture.stat().st_size} bytes)')
    print(f'SHA256: {hashlib.sha256(fixture.read_bytes()).hexdigest()}')
    if args.fixture_only:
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
    print(f'PASS CODEGEN generated {len(sources)} C++ translation unit(s) at {out}')

if __name__ == '__main__':
    main()
