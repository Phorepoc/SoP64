# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# A real compiled object, native vs translated: objdiff.sh "<object.o ...>" <driver.c> [cases]. Cases = a C macro
# body CASES(RUN) for objrun.c's main loop (default: the paletted-texture cases). The driver defines f_run and stubs the
# object's imports; both are linked into one flat image at 0x20000000 (text, data, bss together), translated whole and
# run under qemu-aarch64; the same objects linked natively run under qemu-arm. The outputs must match.
set -eu
cd "$(dirname "$0")"; B=${B:-/tmp/xo}; mkdir -p $B; O=$1; D=$2; C=${3:-}
CC="arm-linux-gnueabi-gcc -marm -march=armv7-a -mfloat-abi=softfp -mfpu=vfpv3-d16 -O2 -fno-builtin"
$CC -ffreestanding -c $D -o $B/drv.o
printf 'SECTIONS { . = 0x20000000; .text : { *(.text*) } .rodata : { *(.rodata*) } .data : { *(.data*) } .bss : { *(.bss*) *(COMMON) } _end = .; /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) } }\n' > $B/flat.ld
arm-linux-gnueabi-ld -T $B/flat.ld -e f_run $B/drv.o $O $(arm-linux-gnueabi-gcc -print-libgcc-file-name) -o $B/img.elf
arm-linux-gnueabi-objcopy -O binary $B/img.elf $B/img.bin
end=$(arm-linux-gnueabi-nm $B/img.elf | awk '$3 == "_end" {print $1}')
run=$(arm-linux-gnueabi-nm $B/img.elf | awk '$3 == "f_run" {print $1}')
python3 - $B/img.bin $run $end > $B/blob.h <<'PY'
import struct, sys
d = open(sys.argv[1], 'rb').read(); d += b'\0' * (-len(d) % 4)
size = max(int(sys.argv[3], 16) - 0x20000000 + 0x10000, len(d)); size = (size + 0xFFFF) & ~0xFFFF
print('#define TEXT_BASE 0x20000000u\n#define IMAGE_SIZE 0x%xu\n#define OFF_RUN 0x%xu' % (size, int(sys.argv[2], 16) - 0x20000000))
print('static const unsigned BLOB[] = {%s};' % ','.join('0x%08x' % x for x in struct.unpack('<%dI' % (len(d) // 4), d)))
PY
# native: the object's malloc / free / memcpy renamed (the driver's bump allocator must not serve libc's stdio)
R="--redefine-sym malloc=g_malloc --redefine-sym free=g_free --redefine-sym memcpy=g_memcpy"
OR=; for o in $O; do arm-linux-gnueabi-objcopy $R $o $B/ref_$(basename $o); OR="$OR $B/ref_$(basename $o)"; done; arm-linux-gnueabi-objcopy $R $B/drv.o $B/drv_ref.o
arm-linux-gnueabi-gcc -marm -march=armv7-a -mfloat-abi=softfp -mfpu=vfpv3-d16 -O1 -static ${C:+"-DCASES(RUN)=$C"} -DREF objrun.c $B/drv_ref.o $OR -o $B/ref
aarch64-linux-gnu-g++ -O1 -static -std=c++17 -I../.. -I$B ${C:+"-DCASES(RUN)=$C"} -x c++ objrun.c -x none ../../xlate.cpp ../../xlate_std.cpp -o $B/xl
qemu-arm $B/ref > $B/ref.txt; qemu-aarch64 $B/xl > $B/xl.txt
diff $B/ref.txt $B/xl.txt > $B/diff.txt && echo "objdiff: $(grep -c . $B/ref.txt) results match" || { echo "objdiff: $(grep -c '^<' $B/diff.txt) of $(grep -c . $B/ref.txt) differ"; head -6 $B/diff.txt; exit 1; }
