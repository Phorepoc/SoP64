// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate_std.cpp -- TranslateA32 (xlate.h) for host tools and tests: TranslateA32Raw with a heap arena.
#include "xlate.h"

namespace sop64 {

XlateResult TranslateA32(const uint32_t* aWords, size_t aCount, uint32_t aBase)
	{
	XlateResult r;
	std::vector<unsigned char> arena(aCount * 256 + 65536);
	XlateOut o;
	o.trap = [](void* a, uint32_t pc, const char* why) { ((XlateResult*)a)->traps.push_back({pc, why}); };
	o.trapArg = &r;
	if (TranslateA32Raw(aWords, aCount, aBase, arena.data(), arena.size(), o) != 0)
		{
		r.error = "arena too small";
		return r;
		}
	r.code.assign(o.code, o.code + o.codeWords);
	for (size_t i = 0; i < aCount; i++) r.entry.push_back((uint32_t)o.entry[i] * 4);
	r.untranslated = o.untranslated;
	if (o.error) r.error = o.error;
	r.errorAt = o.errorAt;
	return r;
	}

} // namespace sop64
