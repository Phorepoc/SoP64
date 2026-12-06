// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlate_std.cpp -- TranslateA32 / TranslateT32 (xlate.h) for host tools and tests: the raw translators with a heap arena.
#include "xlate.h"

namespace sop64 {

namespace {

template <class F> XlateResult Translate(size_t aCount, size_t aArenaBytes, F aRaw)
	{
	XlateResult r;
	std::vector<unsigned char> arena;
	XlateOut o;
	int k = -1;
	for (int attempt = 0; attempt < 4 && k != 0; attempt++, aArenaBytes *= 2)	// -1: again with twice the arena
		{
		arena.assign(aArenaBytes, 0);
		r.traps.clear();
		o = XlateOut();
		o.trap = [](void* a, uint32_t pc, const char* why) { ((XlateResult*)a)->traps.push_back({pc, why}); };
		o.trapArg = &r;
		k = aRaw(arena.data(), arena.size(), o);
		}
	if (k != 0)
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

} // namespace

XlateResult TranslateA32(const uint32_t* aWords, size_t aCount, uint32_t aBase)
	{
	return Translate(aCount, aCount * 64 + 65536, [&](void* a, size_t n, XlateOut& o)
		{ return TranslateA32Raw(aWords, aCount, aBase, a, n, o); });
	}

XlateResult TranslateT32(const uint16_t* aHalves, size_t aCount, uint32_t aBase)
	{
	return Translate(aCount, aCount * 48 + 65536, [&](void* a, size_t n, XlateOut& o)
		{ return TranslateT32Raw(aHalves, aCount, aBase, a, n, o); });
	}

} // namespace sop64
