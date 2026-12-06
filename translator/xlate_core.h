// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate_core.h -- the translator without a C or C++ library (the in-process runtime's form): every buffer comes from
// the caller's arena, an untranslatable word is reported through a callback. See xlate.h for the model.
#ifndef SOP64_XLATE_CORE_H
#define SOP64_XLATE_CORE_H

#include <stddef.h>
#include <stdint.h>

namespace sop64 {

struct XlateOut
	{
	// in
	void (*trap)(void* aArg, uint32_t aGuestPc, const char* aWhy) = 0;	// each untranslatable word (optional)
	void* trapArg = 0;
	// out (pointing into the arena)
	const uint32_t* code = 0;		// AArch64 code (position independent), then the dispatch table
	size_t codeWords = 0;
	const size_t* entry = 0;		// guest word i -> its host code's word index in code
	size_t untranslated = 0;		// words that became brk traps
	const char* error = 0;			// the first of them: why
	uint32_t errorAt = 0;			// ... and its guest address
	};

// Translates the A32 code section at guest address aBase (aCount words). 0 = done; -1 = the arena was too small
// (24 bytes per guest word of bookkeeping, the rest is code: 64 bytes per guest word is ample for real code).
int TranslateA32Raw(const uint32_t* aWords, size_t aCount, uint32_t aBase, void* aArena, size_t aArenaBytes, XlateOut& aOut);

} // namespace sop64

#endif
