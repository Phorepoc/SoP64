#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

# recipes/prepare.sh -- SoP64's 32-bit library set for a 64-bit (arm64) image: every DLL of the 32-bit ARM build,
# made RAM-loadable (tools/bin32.py), at Z:\sop64\bin32\. Writes <build>/sop64/bin32/ and <build>/sop64/rom.args (the
# p64rom args lines, `--data` per file), which the 64-bit image recipe appends to its ROM file list.
#
# The 32-bit images come from SOP64_ARM_IMG (a 32-bit component build's arm/img directory) or, when it is not set, from
# the published 32-bit core layer ghcr.io/phorepoc/core-arm:<SOP64_CORE> (default: the core commit the build pins,
# PHOREPOC_CORE_COMMIT, else the PHOREPOC_CORE checkout's HEAD, else main) -- the same core as the 64-bit image.
# PHOREPOC_BUILD = the build tree (default ../build), PHOREPOC_PDK = the pdk checkout (default ../pdk).
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${PHOREPOC_BUILD:-$HERE/../build}"
export PHOREPOC_PDK="${PHOREPOC_PDK:-$HERE/../pdk}"
OUT="$BUILD/sop64"; rm -rf "$OUT"; mkdir -p "$OUT/bin32"
SRC="${SOP64_ARM_IMG:-}"
if [ -z "$SRC" ]; then
  core="${SOP64_CORE:-${PHOREPOC_CORE_COMMIT:-}}"
  [ -z "$core" ] && [ -n "${PHOREPOC_CORE:-}" ] && core=$(git -C "$PHOREPOC_CORE" rev-parse HEAD 2>/dev/null || true)
  ref="ghcr.io/phorepoc/core-arm:${core:-main}"
  SRC="$OUT/arm-img"; mkdir -p "$SRC"
  docker pull -q "$ref" >/dev/null
  id=$(docker create "$ref" true); docker cp "$id:/build/arm/img/." "$SRC/"; docker rm "$id" >/dev/null
  echo "sop64: 32-bit images from $ref"
fi
# euser, efsrv and hal are SoP64's own 32-bit builds (the 64-bit kernel's 32-bit executive), not the 32-bit image's
skip=" euser.dll efsrv.dll hal.dll "
n=0; bad=0; : > "$OUT/rom.args"
for f in "$SRC"/*.dll; do
  b=$(basename "$f"); case "$skip" in *" $b "*) continue;; esac
  if python3 "$HERE/tools/bin32.py" "$f" "$OUT/bin32/$b" 2> "$OUT/err.txt"; then
    printf -- '--data\n%s\n' "sop64\\bin32\\$b=$OUT/bin32/$b" >> "$OUT/rom.args"; n=$((n + 1))
  else
    echo "sop64: $b left out: $(tail -n 1 "$OUT/err.txt")"; bad=$((bad + 1))
  fi
done
rm -f "$OUT/err.txt"; [ -d "$OUT/arm-img" ] && rm -rf "$OUT/arm-img"
echo "sop64: $n 32-bit DLLs, $bad left out -> $OUT/rom.args"
[ "$n" -gt 0 ]
