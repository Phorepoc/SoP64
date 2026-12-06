# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# the linked guest ELF -> a C header: its .text words, their guest address and each f_* function's offset
import struct, sys
d = open(sys.argv[1], 'rb').read()
shoff, = struct.unpack_from('<I', d, 0x20); shnum, shstr = struct.unpack_from('<HH', d, 0x30)
secs = [struct.unpack_from('<IIIIIIIIII', d, shoff + 40 * i) for i in range(shnum)]
def sname(o): s = secs[shstr][4] + o; return d[s:d.index(b'\0', s)].decode()
text = next(s for s in secs if sname(s[0]) == '.text')
w = struct.unpack_from('<%dI' % (text[5] // 4), d, text[4])
print('#define TEXT_BASE 0x%08xu' % text[3])
print('static const unsigned TEXT[] = {%s};' % ','.join('0x%08x' % x for x in w))
symtab = next(s for s in secs if s[1] == 2); strtab = secs[symtab[6]]
for i in range(symtab[5] // 16):
    nm, val, size, info, oth, ndx = struct.unpack_from('<IIIBBH', d, symtab[4] + 16 * i)
    name = d[strtab[4] + nm:d.index(b'\0', strtab[4] + nm)].decode()
    if name.startswith('f_') and (info & 0xf) == 2: print('#define OFF_%s 0x%xu' % (name, (val & ~1) - text[3]))
