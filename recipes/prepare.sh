#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

# recipes/prepare.sh -- SoP64's 32-bit library set for a 64-bit (arm64) image: every DLL of the 32-bit ARM build,
# made RAM-loadable (tools/bin32.py), at Z:\sop64\bin32\. Writes <build>/sop64/bin32/ and <build>/sop64/rom.args (the
# p64rom args lines, `--data` per file), which the 64-bit image recipe appends to its ROM file list.
#
# The executive's user side (euser, efsrv, hal; the build's arm/device) and econs go to Z:\sop64\, where the loader takes a
# 32-bit process's first libraries from.
# The 32-bit images come from SOP64_ARM (a 32-bit build tree's arm directory: img/ + device/) or, when it is not set, from
# the published 32-bit core layer ghcr.io/phorepoc/core-arm:<SOP64_CORE> (default: the core commit the build pins,
# PHOREPOC_CORE_COMMIT, else the PHOREPOC_CORE checkout's HEAD, else main) -- the same core as the 64-bit image.
# PHOREPOC_BUILD = the build tree (default ../build), PHOREPOC_PDK = the pdk checkout (default ../pdk).
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${PHOREPOC_BUILD:-$HERE/../build}"
export PHOREPOC_PDK="${PHOREPOC_PDK:-$HERE/../pdk}"
SRC="${SOP64_ARM:-}"
if [ -z "$SRC" ]; then
  # the published 32-bit core layer, taken out on the host (where docker is) into a folder of its own
  core="${SOP64_CORE:-${PHOREPOC_CORE_COMMIT:-}}"
  [ -z "$core" ] && [ -n "${PHOREPOC_CORE:-}" ] && core=$(git -C "$PHOREPOC_CORE" rev-parse HEAD 2>/dev/null || true)
  ref="ghcr.io/phorepoc/core-arm:${core:-main}"
  TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
  SRC="$TMP/arm"; mkdir -p "$SRC/img" "$SRC/device"
  docker pull -q "$ref" >/dev/null
  id=$(docker create "$ref" true); docker cp "$id:/build/arm/img/." "$SRC/img/"; docker cp "$id:/build/arm/device/." "$SRC/device/"; docker rm "$id" >/dev/null
  echo "sop64: 32-bit images from $ref"
fi
# a build tree this user cannot write (a CI board build hands it to the toolchain container's user, root): the rest runs
# in the toolchain image, like the other repositories' prepare recipes
if [ -z "${SOP64_IN_CONTAINER:-}" ] && ! { mkdir -p "$BUILD/sop64" && [ -w "$BUILD/sop64" ]; } 2>/dev/null; then
  ROOT="$(dirname "$HERE")"
  docker run --rm -v "$ROOT:$ROOT" -v "$BUILD:$BUILD" -v "$SRC:$SRC" -w "$HERE" -e PHOREPOC_BUILD="$BUILD" -e PHOREPOC_PDK \
    -e SOP64_ARM="$SRC" -e SOP64_IN_CONTAINER=1 "${PHOREPOC_IMAGE:-ghcr.io/phorepoc/base:latest}" bash recipes/prepare.sh
  exit
fi
OUT="$BUILD/sop64"; rm -rf "$OUT"; mkdir -p "$OUT/bin32"
# Variants: <name>_sop64.dll (core's SoP64 twins: the LP64 servers' shared layouts) wins over <name>_nga.dll (the NGA
# twin: this set runs against the 64-bit image's NGA window server), which wins over <name>.dll; each is staged under
# the plain name.
pick() {	# <dir> <plain name> -> the file to stage
  local base="${2%.dll}"
  for v in "${base}_sop64.dll" "${base}_nga.dll" "$2"; do [ -f "$1/$v" ] && { echo "$1/$v"; return; }; done
}
root=" euser.dll efsrv.dll hal.dll econs.dll "
n=0; bad=0; : > "$OUT/rom.args"
for f in "$SRC"/img/*.dll "$SRC"/device/euser.dll "$SRC"/device/efsrv.dll "$SRC"/device/hal.dll; do
  b=$(basename "$f"); d="bin32\\"; case "$root" in *" $b "*) d="";; esac
  case "$f" in */img/euser.dll|*/img/efsrv.dll|*/img/hal.dll) continue;; esac
  case "$b" in *_sop64.dll|*_nga.dll)		# a twin: staged under the plain name (with the plain DLL, or alone)
    p="${b%_sop64.dll}"; p="${p%_nga.dll}"; p="${p%.dll}.dll"; [ "$p" = "$b" ] && p="${b%_nga.dll}.dll"
    [ -f "$SRC/img/$p" ] && continue
    [ "$(pick "$SRC/img" "$p")" = "$f" ] || continue; b="$p";;
  esac
  case "$f" in */img/*) [ -f "$SRC/img/$b" ] && f=$(pick "$SRC/img" "$b");; esac
  if python3 "$HERE/tools/bin32.py" "$f" "$OUT/bin32/$b" 2> "$OUT/err.txt"; then
    printf -- '--data\n%s\n' "sop64\\$d$b=$OUT/bin32/$b" >> "$OUT/rom.args"; n=$((n + 1))
  else
    echo "sop64: $b left out: $(tail -n 1 "$OUT/err.txt")"; bad=$((bad + 1))
  fi
done
# pheshell32: the 32-bit pheshell, as built (an EXE needs no change): the 64-bit pheshell runs it for a 32-bit command,
# handing on its tty (process parameter slot 3)
if [ -f "$SRC/img/pheshell.exe" ]; then
  cp "$SRC/img/pheshell.exe" "$OUT/pheshell32.exe"
  printf -- '--data\n%s\n' "sop64\\pheshell32.exe=$OUT/pheshell32.exe" >> "$OUT/rom.args"
fi
rm -f "$OUT/err.txt"; [ -d "$OUT/arm" ] && rm -rf "$OUT/arm"
# the kernel half of translated execution (docs/design.md): the arm64 image recipe compiles these into the kernel
echo "$HERE/kernel/sop64_xlate.cpp|$HERE/translator/xlate.cpp:-std=gnu++17" > "$OUT/kernel.addons"
echo "sop64: $n 32-bit DLLs, $bad left out -> $OUT/rom.args"
[ "$n" -gt 0 ]
