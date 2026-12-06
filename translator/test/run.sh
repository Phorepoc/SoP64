# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# Translates each guest function and compares its results with the A32 original (both under qemu user mode).
set -eu
cd "$(dirname "$0")"; B=${B:-/tmp/xl}; mkdir -p $B
arm-linux-gnueabi-gcc -marm -march=${GUEST_ARCH:-armv7-a} -mfloat-abi=${GUEST_FLOAT:-softfp} -mfpu=${GUEST_FPU:-vfpv3-d16} -O2 -fno-builtin -c guest.c -o $B/guest.o
arm-linux-gnueabi-ld -Ttext=0x20000000 -e 0 $B/guest.o -o $B/guest.elf
python3 extract.py $B/guest.elf > $B/guest_fns.h
arm-linux-gnueabi-gcc -marm -march=${GUEST_ARCH:-armv7-a} -mfloat-abi=${GUEST_FLOAT:-softfp} -mfpu=${GUEST_FPU:-vfpv3-d16} -O2 -static -DREF -I$B check.c guest.c -o $B/ref
aarch64-linux-gnu-g++ -O1 -static -std=c++17 -I.. -I$B -x c++ check.c -x none ../xlate.cpp ../xlate_std.cpp -o $B/xl
qemu-arm $B/ref > $B/ref.txt; qemu-aarch64 $B/xl > $B/xl.txt
diff $B/ref.txt $B/xl.txt && echo "translator: $(grep -c . $B/ref.txt) results match"
