# translator

The AArch32-to-AArch64 translator for cores without AArch32 (see `docs/design.md`).

Rung 1 (`xlate.cpp`): one A32 function at a time -- data processing, multiply, loads/stores (word, byte, halfword),
LDM/STM, branches inside the function and returns. Anything else stops the translation with a reason.

Test: `test/run.sh` (in the `test/Dockerfile` image) compiles `test/guest.c` to A32, runs it under `qemu-arm`, runs the
translated code under `qemu-aarch64`, and compares the results.

    docker build -t sop64-xlate-test translator/test
    docker run --rm -v "$PWD":/s sop64-xlate-test bash /s/translator/test/run.sh
