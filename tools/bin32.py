#!/usr/bin/env python3
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

"""bin32.py <in> <out> [--caps HEX] -- makes a 32-bit Phorepoc E32Image loadable from SoP64's 32-bit library set.

The 32-bit component build (the pdk emitter) writes a DLL's export table after the code, with link addresses, and
leaves the capabilities to rombuild (0 in the file) unless the mmp states them. SoP64 loads these images with the RAM loader, which expects:
  * the export table inside the code section, one text relocation per export (the layout of a RAM-loaded image);
  * the capabilities in the header: a RAM loader refuses a process whose DLLs do not cover its capabilities (-46).
    An EXE keeps its own capabilities (none = all of them). A DLL gets all of them: a DLL may not link a DLL with fewer
    capabilities, so a DLL left to rombuild (none -> all: stdnew) refused one whose mmp states "All -TCB" (libc), and
    every 32-bit app linking both failed (-5).
The import section, the data section and its relocations are carried through unchanged; an exported variable (an
export in the data section) gets a data relocation. Compressed images are refused.
Needs PHOREPOC_PDK (the pdk checkout: tools/emitter/e32image.py).
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.environ.get("PHOREPOC_PDK", ""), "tools", "emitter"))
from e32image import set_header_crc  # noqa: E402

ALL_CAPS = 0xFFFFF


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def exports_in_code(b):
    codesz, datasz = u32(b, 0x30), u32(b, 0x34)
    codebase, expoff, expcnt = u32(b, 0x4C), u32(b, 0x58), u32(b, 0x5C)
    codeoff, dataoff, impoff, crelo, drelo = u32(b, 0x64), u32(b, 0x68), u32(b, 0x6C), u32(b, 0x70), u32(b, 0x74)
    if u32(b, 0x1C):
        raise ValueError("compressed image")
    if not expcnt or expoff < codeoff + codesz:
        return b                                    # no exports, or already in the code
    exports = struct.unpack_from("<%dI" % expcnt, b, expoff)
    database, bsssz = u32(b, 0x50), u32(b, 0x38)
    in_code = lambda x: codebase <= x < codebase + codesz
    in_data = lambda x: database <= x < database + datasz + bsssz      # an exported variable
    bad = [i + 1 for i, x in enumerate(exports) if not (in_code(x) or in_data(x))]
    if bad:
        raise ValueError("exports outside the code and the data: %s" % bad[:8])
    code = bytes(b[codeoff:codeoff + codesz])
    code += b"\0" * (-len(code) % 4)
    exp_at = len(code)
    code += struct.pack("<%dI" % expcnt, *exports)
    rel = {}
    if crelo:
        size, count = struct.unpack_from("<II", b, crelo)
        p, end = crelo + 8, crelo + 8 + size
        while p < end:
            page, bs = struct.unpack_from("<II", b, p)
            for k in range((bs - 8) // 2):
                v = struct.unpack_from("<H", b, p + 8 + 2 * k)[0]
                if v:
                    rel[page + (v & 0xFFF)] = v >> 12
            p += bs
        if len(rel) != count:
            raise ValueError("code relocation count %d, %d read" % (count, len(rel)))
    for i, x in enumerate(exports):
        rel[exp_at + 4 * i] = 1 if in_code(x) else 2    # a text relocation per export; a data one for a variable
    blocks = b""
    for page in sorted({o & ~0xFFF for o in rel}):
        ents = [(rel[o] << 12) | (o & 0xFFF) for o in sorted(rel) if o & ~0xFFF == page]
        if len(ents) & 1:
            ents.append(0)
        blocks += struct.pack("<II", page, 8 + 2 * len(ents)) + struct.pack("<%dH" % len(ents), *ents)
    relsec = struct.pack("<II", len(blocks), len(rel)) + blocks
    imports = bytes(b[impoff:impoff + u32(b, impoff)]) if impoff else b""
    out = bytearray(b[:codeoff]) + code
    new_data = 0
    if dataoff:
        new_data = len(out)
        out += b[dataoff:dataoff + datasz]
    new_imp = len(out) if imports else 0
    out += imports
    out += b"\0" * (-len(out) % 4)
    new_crelo = len(out)
    out += relsec
    new_drelo = 0
    if drelo:
        out += b"\0" * (-len(out) % 4)
        new_drelo = len(out)
        out += b[drelo:drelo + 8 + u32(b, drelo)]
    for off, val in ((0x30, len(code)), (0x58, codeoff + exp_at), (0x68, new_data), (0x6C, new_imp),
                     (0x70, new_crelo), (0x74, new_drelo)):
        struct.pack_into("<I", out, off, val)
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--caps", type=lambda s: int(s, 16), default=None,
                    help="capabilities to set (default: the image's own, or all when the build left them to rombuild)")
    a = ap.parse_args(argv)
    img = bytearray(open(a.src, "rb").read())
    probe = bytearray(img)
    set_header_crc(probe)
    if probe[0x14:0x18] != img[0x14:0x18]:
        sys.exit("bin32: %s: header CRC does not verify (not an E32Image?)" % a.src)
    out = bytearray(exports_in_code(img))
    caps = a.caps
    if caps is None:
        # an EXE that states its capabilities (its mmp CAPABILITY) keeps them: raising an EXE to all capabilities needs
        # TCB from every DLL it links. Every DLL gets all of them, so no DLL refuses another (or an EXE).
        is_dll = struct.unpack_from("<I", img, 0)[0] == 0x10000079
        caps = ALL_CAPS if is_dll else (struct.unpack_from("<Q", img, 0x88)[0] or ALL_CAPS)
    struct.pack_into("<Q", out, 0x88, caps)
    set_header_crc(out)
    open(a.dst, "wb").write(bytes(out))


if __name__ == "__main__":
    main()
