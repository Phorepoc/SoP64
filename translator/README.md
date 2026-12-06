# translator

The AArch32-to-AArch64 translator for cores without AArch32 (see `docs/design.md`).

Rung 3 (`xlate.cpp`): a whole A32 code section -- data processing in every operand form, multiply and long multiply,
CLZ, MRS/MSR of the flags, the ARMv6/v7 integer forms (MOVW/MOVT, bit fields, extends, REV), hints, loads/stores (word, byte, halfword, doubleword),
LDM/STM, VFP (VFPv2/v3-D16: arithmetic, compares with VMRS, conversions incl. fixed point, VMOV in all forms, VLDR/VSTR, VLDM/VSTM), B/BL/BX/BLX, loads of pc and data processing into pc (jump tables) through a dispatcher (guest address -> host code, flags untouched). Words it cannot translate (literal pools, later rungs) become traps.

Test: `test/run.sh` (in the `test/Dockerfile` image) compiles `test/guest.c` to A32, runs it under `qemu-arm`, runs the
translated code under `qemu-aarch64`, and compares the results.

    docker build -t sop64-xlate-test translator/test
    docker run --rm -v "$PWD":/s sop64-xlate-test bash /s/translator/test/run.sh

`xlate.cpp` + `xlate_core.h` is freestanding (no C or C++ library, no exceptions: arena buffers, `__builtin_setjmp` for an
untranslatable word) -- the form the in-process runtime links. `xlate_std.cpp` + `xlate.h` wrap it in STL results for
host tools and tests.
