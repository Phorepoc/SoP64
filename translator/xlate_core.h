// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate_core.h -- the translator without a C or C++ library (the in-process runtime's form): every buffer comes from
// the caller's arena, an untranslatable word is reported through a callback. See xlate.h for the model.
#ifndef SOP64_XLATE_CORE_H
#define SOP64_XLATE_CORE_H

#if __has_include(<stdint.h>)
#include <stddef.h>
#include <stdint.h>
#else
// a kernel build (-nostdinc): the compiler's own type names (redeclaring a typedef to the same type is valid C++)
typedef __SIZE_TYPE__ size_t;
typedef __INT8_TYPE__ int8_t;
typedef __INT16_TYPE__ int16_t;
typedef __INT32_TYPE__ int32_t;
typedef __INT64_TYPE__ int64_t;
typedef __UINT8_TYPE__ uint8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __INTPTR_TYPE__ intptr_t;
#endif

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
// The same for a Thumb code section (aCount halfwords): entry[i] = halfword i; its dispatcher takes Thumb addresses
// (bit 0 set), anything else (A32 code) leaves through the exit.
int TranslateT32Raw(const uint16_t* aHalves, size_t aCount, uint32_t aBase, void* aArena, size_t aArenaBytes, XlateOut& aOut);

} // namespace sop64

#endif
