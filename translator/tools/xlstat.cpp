// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xlstat -- what the translator cannot translate yet in a real binary: an ARM ELF (the build's intermediate of an
// E32Image) -> its code section through the translator, the traps inside A32 code ($a mapping symbols; $t Thumb and
// $d data ranges are counted apart) grouped by reason.
#include "xlate.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <vector>

struct Sh { uint32_t name, type, flags, addr, off, size, link, info, align, entsize; };

int main(int argc, char** argv)
	{
	std::map<std::string, size_t> total;
	size_t a32 = 0, t32 = 0, data = 0, ok = 0;
	for (int f = 1; f < argc; f++)
		{
		std::ifstream in(argv[f], std::ios::binary);
		std::vector<char> d((std::istreambuf_iterator<char>(in)), {});
		if (d.size() < 52 || memcmp(d.data(), "\x7f" "ELF", 4)) { fprintf(stderr, "%s: not an ELF\n", argv[f]); continue; }
		uint32_t shoff; uint16_t shnum, shstr;
		memcpy(&shoff, &d[0x20], 4); memcpy(&shnum, &d[0x30], 2); memcpy(&shstr, &d[0x32], 2);
		std::vector<Sh> s(shnum);
		for (unsigned i = 0; i < shnum; i++) memcpy(&s[i], &d[shoff + 40 * i], 40);
		// the code section: the first allocated, executable PROGBITS
		int code = -1;
		for (unsigned i = 0; i < shnum; i++) if (s[i].type == 1 && (s[i].flags & 6) == 6) { code = (int)i; break; }
		if (code < 0) continue;
		const Sh& c = s[code];
		std::vector<uint32_t> w(c.size / 4);
		memcpy(w.data(), &d[c.off], w.size() * 4);
		// mapping symbols: the kind of each word ('a', 't', 'd'; default 'a')
		std::vector<char> kind(w.size(), 0);
		std::map<uint32_t, char> marks;
		for (unsigned i = 0; i < shnum; i++)
			{
			if (s[i].type != 2) continue;
			const Sh& st = s[s[i].link];
			for (uint32_t k = 0; k < s[i].size / 16; k++)
				{
				uint32_t nm, val; uint16_t ndx;
				memcpy(&nm, &d[s[i].off + 16 * k], 4); memcpy(&val, &d[s[i].off + 16 * k + 4], 4); memcpy(&ndx, &d[s[i].off + 16 * k + 14], 2);
				const char* n = &d[st.off + nm];
				if (ndx == code && n[0] == '$' && (n[1] == 'a' || n[1] == 't' || n[1] == 'd') && (!n[2] || n[2] == '.'))
					marks[val] = n[1];
				}
			}
		char cur = 'a'; auto m = marks.begin();
		for (size_t i = 0; i < w.size(); i++)
			{
			const uint32_t a = c.addr + 4 * (uint32_t)i;
			while (m != marks.end() && m->first <= a) cur = (m++)->second;
			kind[i] = cur;
			}
		const sop64::XlateResult r = sop64::TranslateA32(w.data(), w.size(), c.addr);
		if (r.code.empty()) { printf("%s: %s\n", argv[f], r.error.c_str()); continue; }
		std::map<std::string, size_t> why;
		for (const auto& t : r.traps)
			{
			const char k = kind[(t.first - c.addr) / 4];
			if (k == 'a')
				{
				why[t.second]++;
				static std::map<std::string, int> shown;
				if (getenv("XLSTAT_SAMPLE") && shown[t.second]++ < 4)
					printf("  sample %-40s %08x at %08x\n", t.second.c_str(), w[(t.first - c.addr) / 4], t.first);
				}
			}
		size_t fa = 0, ft = 0, fd = 0;
		for (char k : kind) (k == 'a' ? fa : k == 't' ? ft : fd)++;
		size_t traps = 0; for (auto& x : why) { total[x.first] += x.second; traps += x.second; }
		printf("%-28s A32 %6zu words, %5zu traps (%5.1f%% translated); Thumb %zu, data %zu\n", argv[f] + (strrchr(argv[f], '/') ? strrchr(argv[f], '/') - argv[f] + 1 : 0),
		       fa, traps, fa ? 100.0 * (fa - traps) / fa : 0.0, ft, fd);
		a32 += fa; t32 += ft; data += fd; ok += fa - traps;
		}
	printf("\nall: A32 %zu words, %.2f%% translated; Thumb %zu, data %zu\n", a32, a32 ? 100.0 * ok / a32 : 0.0, t32, data);
	std::multimap<size_t, std::string, std::greater<size_t>> top;
	for (auto& x : total) top.insert({x.second, x.first});
	for (auto& x : top) printf("%8zu  %s\n", x.first, x.second.c_str());
	return 0;
	}
