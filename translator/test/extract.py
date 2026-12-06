# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# guest.o -> a C header of each f_* function's A32 words (from the ELF symbol table; no relocations expected)
import struct, sys
d = open(sys.argv[1], 'rb').read()
sh, shn = struct.unpack_from('<IxxxxxxxxxxH', d, 0x20)[0], struct.unpack_from('<H', d, 0x30)[0]
secs = [struct.unpack_from('<IIIIIIIIII', d, sh + 40 * i) for i in range(shn)]
symtab = next(s for s in secs if s[1] == 2); strtab = secs[symtab[6]]
for i in range(symtab[5] // 16):
    nm, val, size, info, oth, ndx = struct.unpack_from('<IIIBBH', d, symtab[4] + 16 * i)
    e = d.index(b'\0', strtab[4] + nm); name = d[strtab[4] + nm:e].decode()
    if not name.startswith('f_') or (info & 0xf) != 2: continue
    off = secs[ndx][4] + val
    w = struct.unpack_from('<%dI' % (size // 4), d, off)
    print('static const unsigned A32_%s[] = {%s};' % (name, ','.join('0x%08x' % x for x in w)))
