# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# Compares fuzz.c's native (ref) and translated (xl) outputs: a case the translator skipped is not compared.
import sys
ref = dict(l.split(" ", 2)[1:] for l in open(sys.argv[1]) if l.startswith("c "))
xl = dict(l.split(" ", 2)[1:] for l in open(sys.argv[2]) if l.startswith("c "))
bad = [k for k, v in xl.items() if v.strip() != "skip" and ref.get(k, "").strip() != v.strip()]
done = sum(1 for v in xl.values() if v.strip() != "skip")
for k in bad[:10]:
    print("case", k, "\n  ref", ref.get(k, "").strip(), "\n  xl ", xl[k].strip())
print("fuzz: %d compared, %d differ" % (done, len(bad)))
sys.exit(1 if bad else 0)
