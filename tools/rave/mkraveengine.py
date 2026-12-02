#!/usr/bin/env python3
"""mkraveengine.py OUT

Write "SheepShaver RAVE", the guest half of SheepShaver's host RAVE engine:
a Mac OS shared library (file type 'shlb', creator 'tnsl', a PEF fragment in
the data fork described by a 'cfrg' resource). Put it in the System Folder's
Extensions folder, next to QuickDraw 3D.

The RAVE manager ("QuickDraw(TM) 3D Accelerator", file "QuickDraw(TM) 3D
RAVE") keeps its data per application. When an application first uses it,
it loads every 'shlb'/'tnsl' file in the Extensions folder (Mac OS 9.0.4:
code at +0x14e4 of the manager), and the files' initialization routines
register their engines. This file's initialization routine reads the guest
TVECT of the emulator's getMethod routine from low memory (XLM_RAVE_GETMETHOD)
and calls QARegisterEngine with it. If it is 0 (the engine is off, or another
emulator) it registers nothing and the manager unloads the file again.

Run on macOS: the resource fork goes to OUT/..namedfork/rsrc and the type
and creator to the com.apple.FinderInfo attribute. Check the result with
tools/usb/pef.py OUT."""
import struct, sys, subprocess

FRAG_NAME = b'SheepShaver RAVE'
MANAGER = 'QuickDraw™ 3D Accelerator'.encode('mac_roman')
IMPORTS = [b'QARegisterEngine']
XLM_RAVE_GETMETHOD = 0x28e0        # must match SheepShaver/src/include/xlowmem.h
VERSION = 0x01008000               # 1.0.0 final

def align16(x): return (x + 15) & ~15

# ---- data: TVECT of the init routine, then one TOC slot per import ----
INIT_TVECT = 0
IMPORT_SLOT = 8                    # TOC (r2) = data base, so the slot is at 8(r2)
data = bytearray(12)

# ---- code: OSErr init(const CFragInitBlock *) ----
words = [
    0x7c0802a6,                    #  0  mflr    r0
    0x90010008,                    #  1  stw     r0,8(r1)
    0x9421ffc0,                    #  2  stwu    r1,-64(r1)
    0x90410014,                    #  3  stw     r2,20(r1)
    0x80600000 | XLM_RAVE_GETMETHOD,  # 4  lwz   r3,XLM_RAVE_GETMETHOD(0)
    0x2c030000,                    #  5  cmpwi   r3,0
    0x41820000 | (13 - 6) * 4,     #  6  beq     done
    0x81820000 | IMPORT_SLOT,      #  7  lwz     r12,QARegisterEngine(r2)
    0x800c0000,                    #  8  lwz     r0,0(r12)
    0x804c0004,                    #  9  lwz     r2,4(r12)
    0x7c0903a6,                    # 10  mtctr   r0
    0x4e800421,                    # 11  bctrl   QARegisterEngine(getMethod)
    0x80410014,                    # 12  lwz     r2,20(r1)
    0x38600000,                    # 13  done: li r3,0 (noErr)
    0x80010048,                    # 14  lwz     r0,72(r1)
    0x38210040,                    # 15  addi    r1,r1,64
    0x7c0803a6,                    # 16  mtlr    r0
    0x4e800020,                    # 17  blr
]
code = struct.pack('>%dI' % len(words), *words)

# ---- loader section ----
# relocations of the data section: TVECT code address, TVECT TOC, the import slot
ri = [0x4000,                      # RelocBySectC, 1 word (offset 0)
      0x4200,                      # RelocBySectD, 1 word (offset 4)
      0x6000 | 0]                  # RelocSmByImport, symbol 0 (offset 8)
strings = MANAGER + b'\0' + b''.join(n + b'\0' for n in IMPORTS)
lib_name_off = 0
sym_name_offs, o = [], len(MANAGER) + 1
for n in IMPORTS:
    sym_name_offs.append(o)
    o += len(n) + 1
lib_off = 56
syms_off = lib_off + 24
reloc_hdr_off = syms_off + 4 * len(IMPORTS)
reloc_instr_off = reloc_hdr_off + 12
strings_off = (reloc_instr_off + 2 * len(ri) + 3) & ~3
hash_off = (strings_off + len(strings) + 3) & ~3
loader = bytearray(hash_off + 4)   # one empty hash bucket: no exports
struct.pack_into('>iIiIiIIIIIIIII', loader, 0,
                 -1, 0,                         # no main symbol
                 1, INIT_TVECT,                 # init routine: TVECT in section 1
                 -1, 0,                         # no term routine
                 1, len(IMPORTS),               # imported libraries / symbols
                 1, reloc_instr_off,            # relocated sections, instructions
                 strings_off, hash_off, 0, 0)   # hash table power 0, no exports
struct.pack_into('>IIIIIBBH', loader, lib_off,
                 lib_name_off, 0, 0,            # name, old implementation / current version (any)
                 len(IMPORTS), 0, 0, 0, 0)      # symbols, first symbol, options (strong)
for k in range(len(IMPORTS)):
    struct.pack_into('>I', loader, syms_off + 4 * k, (2 << 24) | sym_name_offs[k])   # kTVectorCFragSymbol
struct.pack_into('>HHII', loader, reloc_hdr_off, 1, 0, len(ri), 0)  # data section's relocations
for k, w in enumerate(ri):
    struct.pack_into('>H', loader, reloc_instr_off + 2 * k, w)
loader[strings_off:strings_off + len(strings)] = strings

# ---- PEF container: code (shared), data (per application), loader ----
sec_hdr_off = 40
code_pos = align16(sec_hdr_off + 3 * 28)
data_pos = align16(code_pos + len(code))
loader_pos = align16(data_pos + len(data))
pef = bytearray(loader_pos + len(loader))
struct.pack_into('>4s4s4sIIIIIHHI', pef, 0, b'Joy!', b'peff', b'pwpc', 1, 0,
                 0, 0, VERSION, 3, 2, 0)
for k, (kind, share, p, body) in enumerate([(0, 4, code_pos, code), (1, 1, data_pos, data), (4, 4, loader_pos, loader)]):
    l = len(body) if kind != 4 else 0
    struct.pack_into('>iIIIIIBBBB', pef, sec_hdr_off + 28 * k,
                     -1, 0, l, l, len(body), p, kind, share, 4, 0)
    pef[p:p + len(body)] = body

# ---- 'cfrg' 0: one import library, the whole data fork ----
name = bytes([len(FRAG_NAME)]) + FRAG_NAME
member_size = (42 + len(name) + 3) & ~3
member = bytearray(member_size)
struct.pack_into('>4sHBBIIIHBBIIIHHH', member, 0, b'pwpc', 0, 0, 0,
                 VERSION, 0, 0, 0,
                 0, 1, 0, 0,                    # usage: import library; where: data fork; offset, length (all)
                 0, 0, 0, member_size)
member[42:42 + len(name)] = name
cfrg = struct.pack('>III16sI', 0, 0, 1, bytes(16), 1) + bytes(member)

# ---- resource fork with that one resource ----
res_data = struct.pack('>I', len(cfrg)) + cfrg
type_list = struct.pack('>H4sHH', 0, b'cfrg', 0, 10)          # 1 type, 1 resource, refs at +10
ref_list = struct.pack('>hHI4s', 0, 0xffff, 0, bytes(4))      # id 0, no name, data offset 0
map_body = type_list + ref_list
map_len = 28 + len(map_body)
data_off = 256
map_off = data_off + len(res_data)
header = struct.pack('>IIII', data_off, map_off, len(res_data), map_len)
res_map = header + bytes(4) + struct.pack('>hHHH', 0, 0, 28, map_len) + map_body
rsrc = header + bytes(data_off - 16) + res_data + res_map

out = sys.argv[1]
open(out, 'wb').write(pef)
open(out + '/..namedfork/rsrc', 'wb').write(rsrc)
finder = b'shlb' + b'tnsl' + bytes(24)
subprocess.run(['/usr/bin/xattr', '-wx', 'com.apple.FinderInfo', finder.hex(), out], check=True)
print(f'{out}: PEF {len(pef)} bytes, imports {MANAGER.decode("mac_roman")}: ' + ', '.join(i.decode() for i in IMPORTS))
