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
- **Translation**: AArch32 code translated to AArch64 for cores without AArch32. The kernel translates a code
  section when a thread first enters it (E32Images are relocatable and their code sections are explicit); a JIT
  fallback for generated code is not written yet. Guest registers r0-r14 map to w0-w14; the low-4 GB alias makes a
  guest address equal to the host address. A translated `svc` reaches the same exec thunks as the native path.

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

## Translated execution

How the translation path works (it runs real apps; see the README's status):

- **Sections**: A32 and Thumb sections are both translated; bit 0 of a branch target picks the kind, and calls between
  the two go through the kernel's dispatch miss. Thumb-2 is not translated yet.
- **Leaving and re-entering**: a section keeps a small cache of guest-to-host targets in its exit trampoline, so most
  returns into already translated code stay in user mode.

- **Where the translator runs**: in the kernel. Its core (`translator/xlate.cpp`) needs no library, and the kernel
  already knows every code segment (run address, size, relocated code). A translated code section is mapped into the
  process like a vDSO (a code chunk, user read/execute). The kernel side is this repository's `kernel/` sources,
  compiled into the arm64 kernel through adaptation-arm64's `PHOREPOC_KERNEL_ADDONS` behind weak hooks (the kernel
  layer never names this repository).
- **Thread start**: a translated process's thread enters AArch64 EL0 at its entry point's translation, x30 = the
  section's trampoline (`svc #0x5A65`: "dispatch miss", w16 = the guest address the guest went to).
- **Exec calls**: a translated A32 `svc #n` becomes `mov w16, #n; svc #<SoP64 marker>`. For a SoP64 process the
  kernel hands such a call to the same 32-bit exec handling the native path uses (guest registers in x0-x14 of the
  exception frame, the exec number from w16 instead of the instruction at ELR-4).
- **Leaving translated code**: a branch to an address outside every translated section (a callback into a code
  section translated later, or a computed address) returns to the runtime with the guest address in w16; the runtime
  translates or looks it up and re-enters.
- **Kernel-set pc**: where the exec handlers set a 32-bit thread's pc (thread start, exception handlers) they set it
  through the runtime for a translated process.
