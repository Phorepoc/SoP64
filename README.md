# SoP64

SoP64 runs 32-bit ARM Symbian apps (SIS packages built for ARMv5/ARMv6/ARMv7 phones) on the 64-bit (arm64, LP64)
edition of Phorepoc OS.

Two execution paths:

- **Native AArch32**: on SoCs whose cores still run AArch32 at EL0 (for example Cortex-A53 and Cortex-A72 cores), the
  app's own code runs directly on the CPU. The 64-bit kernel converts only at the boundary: executive calls, descriptors,
  IPC payloads and HAL structures that hold pointers.
- **Translation**: on SoCs without AArch32 (AArch64-only cores such as Cortex-X2 and later, Cortex-A715 and later, and Cortex-A520), AArch32 code is translated to AArch64 (ARMv8-A and later).
  This is the main path for most phones; native AArch32 is the fast path where it exists.

On devices that support both, Developer options select **Auto**, **Native** or **Translate** per device, for
benchmarking the two paths against each other and for diagnosing an SoC that behaves differently.

## Status

- Native AArch32 path: real 32-bit apps run on a Cortex-A53 phone with the arm64 image (Calculator; SkyForce Reloaded
  installs from its signed SIS and plays). The kernel side lives in Phorepoc `adaptation-arm64` and `kernel-lp64`; the loader and
  descriptor handling in `core`.
- Translation: real 32-bit apps run translated on the same phone with the mode set to Translate: SkyForce Reloaded
  through its menus into gameplay, Super Miners. The kernel translates each code section when it is first entered
  (A32 for ARMv5 to ARMv7 with VFPv2/v3, and Thumb-1 sections with BL/BLX interworking); Thumb-2 is not translated yet.
  The translator's differential test runs every case natively and translated and compares the results, in three
  modes (A32 ARMv7, A32 ARMv5, Thumb ARMv5).

## Building

`recipes/prepare.sh` makes the 32-bit library set for a 64-bit image: every DLL of the 32-bit ARM build (the published
`core-arm` layer at the core commit the image pins, or a local build's `arm` directory with `SOP64_ARM=`), turned into
RAM-loadable images by `tools/bin32.py`, plus the 32-bit shell. It writes `build/sop64/rom.args`, which a board's 64-bit
image recipe passes to the ROM file list (pdk `p64romfiles.sh`, `P64_EXTRA_ARGS`). A board lists this repository in its
64-bit board file to get it.

## Developer options

On an SoC that runs AArch32 natively, the developer menu shows **32-bit apps**: Auto, Native or Translate. The choice
applies to apps started afterwards and survives a reboot. A mode the SoC cannot serve makes the loader refuse the app
with a line on the debug port rather than start it.

## Layout

This repository holds the SoP64 components that are not part of the kernel or the core OS: the translator, the
32-bit runtime payload recipe (derived from the released 32-bit Phorepoc image) and the documentation.

## Licence

Copyright The Phorepoc Authors. EPL-2.0 OR GPL-2.0-or-later; see NOTICE and LICENSES/.
Third-party apps and SIS packages are never part of this repository.
