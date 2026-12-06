// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate.h -- SoP64's AArch32 -> AArch64 translator, rung 1: one A32 function at a time.
//
// The guest's registers live in the host's: r0-r14 in w0-w14 (writes to a w register clear the upper half, so every
// guest value is also a valid zero-extended 64-bit address -- a 32-bit process's memory is the low 4 GB, guest address
// == host address). x16/x17 are scratch. The guest NZCV is the host NZCV: A32 and AArch64 agree on N, Z, C (carry =
// NOT borrow for subtraction in both) and V for add/subtract; logical flag-setting instructions differ (AArch64 clears
// C and V) and are fixed up. A32 condition codes have the AArch64 encodings.
//
// What rung 1 translates: data processing (immediate, register, register shifted by an immediate), MUL/MLA, LDR/STR
// (word, byte; immediate and register offsets, pre/post-indexed), LDM/STM (all modes, writeback), B within the
// function, BX register, and loads of pc (pop {..., pc}, ldr pc). Anything else stops the translation with a message:
// nothing is guessed.
#ifndef SOP64_XLATE_H
#define SOP64_XLATE_H

#include <cstdint>
#include <string>
#include <vector>

namespace sop64 {

struct XlateResult
	{
	std::vector<uint32_t> code;		// AArch64 instructions
	std::string error;			// empty = translated
	uint32_t errorAt = 0;			// the guest address of the instruction that stopped it
	};

// Translates the A32 function at guest address aBase (aWords instructions). Branches must stay inside the function.
XlateResult TranslateA32(const uint32_t* aWords, size_t aCount, uint32_t aBase);

} // namespace sop64

#endif
