// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate.h -- SoP64's AArch32 -> AArch64 translator, rung 3: one A32 code section at a time.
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
#include <utility>
#include <vector>

#include "xlate_core.h"

namespace sop64 {

// the host-side form (tests, tools): STL results over TranslateA32Raw
struct XlateResult
	{
	std::vector<uint32_t> code;		// AArch64 instructions (position independent), then the dispatch table
	std::vector<uint32_t> entry;		// guest word i -> its host code's byte offset in code
	size_t untranslated = 0;		// words that became traps (brk #i): literal pools, later rungs' instructions
	std::string error;			// the first of them: why
	uint32_t errorAt = 0;			// ... and its guest address
	std::vector<std::pair<uint32_t, std::string>> traps;	// every trap: guest address, why
	};

// Translates the A32 code section at guest address aBase (aCount words). Entry: br to code + entry[i] with x30 = the
// host return address; the guest returns (or leaves the section) by "ret" with w16 = the guest address it went to.
// The section's words must be mapped at aBase too (literal pools, pc-relative data are read there).
XlateResult TranslateA32(const uint32_t* aWords, size_t aCount, uint32_t aBase);
// The same for a Thumb section (aCount halfwords; entry[i] = halfword i, entered with Thumb addresses: bit 0 set).
XlateResult TranslateT32(const uint16_t* aHalves, size_t aCount, uint32_t aBase);

} // namespace sop64

#endif
