# SoP64 design

SoP64 runs 32-bit ARM Symbian binaries (E32Images for ARMv5/ARMv6, A32 and Thumb) under Phorepoc's 64-bit (LP64)
arm64 kernel. It is to Phorepoc what WoW64 is to 64-bit Windows: a compatibility layer, not a second operating system.

## Layers

| Part | Where | What it does |
|---|---|---|
| CPU entry/exit | kernel (adaptation-arm64) | AArch32 EL0 exceptions enter through the "lower EL, AArch32" vectors into the same frame as AArch64 ones; an A32 `svc` carries the 32-bit EKA2 exec number in its immediate. |
| Address space | kernel | A 32-bit process sees its memory in the low 4 GB; the LP64 user map lives at 4 GB + x, and the low window aliases it, so 32-bit address x and the kernel's 4 GB + x are the same memory. |
| Exec calls | kernel | The 32-bit exec ABI (arguments in r0-r3, EF_A* blocks from r4) is mapped onto the LP64 handlers by thunks generated from the exec table; pointer arguments move to the 4 GB alias. |
| Descriptors and IPC | kernel (kernel-lp64) | Descriptor headers are read in the ILP32 layout for a 32-bit thread; servers that reply with pointer-sized data check `KProcessFlagSop64`. |
| Loader | core (file server) | A 32-bit E32Image is flagged as a 32-bit code segment; a 32-bit process takes its DLLs from its own library set (`sys\bin32`). |
| Library set | this repository | Every DLL of the 32-bit ARM build, made RAM-loadable (`tools/bin32.py`), with the SoP64 and NGA twins under their plain names. |
| Shared-memory clients | core (`*_sop64` twins) | The 32-bit font/bitmap clients and the skin-server client read the LP64 servers' shared heaps and chunks with 8-byte pointer slots. |

## Two execution paths

- **Native AArch32**: the app's code runs on the CPU in AArch32 EL0. Only SoCs whose cores keep AArch32 at EL0 can
  do this (`ID_AA64PFR0_EL1.EL0 = 2`).
- **Translation** (planned): AArch32 code translated to AArch64 for cores without AArch32. Ahead of time per code
  segment where the code is known (E32Images are relocatable and their code sections are explicit), with a JIT
  fallback for generated code. Guest registers r0-r14 map to w0-w14; the low-4 GB alias makes a guest address equal
  to the host address. A translated `svc` reaches the same exec thunks as the native path.

On SoCs with both, the native path is the reference the translator is checked against (the same tests run both
ways and the results are compared).

## The mode setting

The kernel publishes, in the system P&S category, what the SoC offers (`0xE7015A64`: bit 0 native AArch32, bit 1
translation) and the live mode (`0xE7015A65`: 0 Auto, 1 Native, 2 Translate). The developer menu's "32-bit apps"
item sets the mode (and saves it in CenRep, restored at boot); the loader checks it for every 32-bit image and refuses
an image the SoC cannot run in that mode.

## Packaging

The kernel half (vectors, the address-space alias, thunks, descriptor handling) is part of the image; it is small and
dormant without 32-bit processes. The 32-bit library set is built from the published 32-bit layer at the core commit
the image pins (`recipes/prepare.sh`) and placed in the image at `Z:\sop64\`.
