# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# Random A32 sequences, native (qemu-arm) vs translated (qemu-aarch64): fuzz.c, compared by fuzz_cmp.py.
set -eu
cd "$(dirname "$0")"; B=${B:-/tmp/xf}; mkdir -p $B
arm-linux-gnueabi-gcc -march=armv7-a -mfloat-abi=softfp -mfpu=vfpv3-d16 -O1 -static -DREF fuzz.c -o $B/ref
aarch64-linux-gnu-g++ -O1 -static -std=c++17 -I.. -x c++ fuzz.c -x none ../xlate.cpp ../xlate_std.cpp -o $B/xl
qemu-arm $B/ref > $B/ref.txt; qemu-aarch64 $B/xl > $B/xl.txt
python3 fuzz_cmp.py $B/ref.txt $B/xl.txt
