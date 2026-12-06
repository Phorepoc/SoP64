// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// rawstat -- translate a raw code section (an E32Image's decompressed text) both ways, A32 and Thumb, and count the
// untranslatable words / halfwords by reason. Usage: rawstat <file> <run address (hex)>. Code that is in fact the
// other kind counts too: the numbers are a list of what to look at, not a coverage figure (xlstat has ELF symbols).
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "xlate.h"

int main(int argc, char** argv)
	{
	if (argc < 3) { fprintf(stderr, "usage: rawstat <file> <base>\n"); return 1; }
	FILE* f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	std::vector<unsigned char> d;
	for (int c; (c = fgetc(f)) != EOF;) d.push_back((unsigned char)c);
	fclose(f);
	d.resize((d.size() + 3) & ~(size_t)3);
	const uint32_t base = (uint32_t)strtoul(argv[2], 0, 16);
	for (int thumb = 0; thumb < 2; thumb++)
		{
		const sop64::XlateResult r = thumb
			? sop64::TranslateT32((const uint16_t*)d.data(), d.size() / 2, base)
			: sop64::TranslateA32((const uint32_t*)d.data(), d.size() / 4, base);
		std::map<std::string, size_t> why;
		std::map<std::string, uint32_t> at;
		for (auto& t : r.traps) { if (!why[t.second]++) at[t.second] = t.first; }
		printf("%s: %zu units, %zu host words, %zu traps%s%s\n", thumb ? "Thumb" : "A32", d.size() / (thumb ? 2 : 4),
			r.code.size(), r.untranslated, r.error == "arena too small" ? " (ARENA)" : "", "");
		for (auto& w : why) printf("  %8zu  %s (first at %08x)\n", w.second, w.first.c_str(), at[w.first]);
		if (argc > 3)		// a host byte offset (a fault): the guest unit whose host code holds it
			{
			const uint32_t off = (uint32_t)strtoul(argv[3], 0, 16);
			size_t best = 0;
			for (size_t i = 0; i < r.entry.size(); i++) if (r.entry[i] <= off && r.entry[i] >= r.entry[best]) best = i;
			printf("  host +%x = guest %08x (unit %zu at host +%x)\n", off, base + (uint32_t)best * (thumb ? 2 : 4), best, r.entry[best]);
			}
		}
	return 0;
	}
