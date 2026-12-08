# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# Mesa's matrix code (math_m_matrix.c.o + util's u_math.c.o for the inverse), native vs translated. $1 = the 32-bit Mesa
# build's object directory (.../mesa-build/arm/obj).
cd "$(dirname "$0")"
exec bash objdiff.sh "$1/libmesa/math_m_matrix.c.o $1/libmesa_util/u_math.c.o" matrix_drv.c \
	'for (u32 k = 0; k < 3000; k++) printf("%u = %08x\n", k, RUN(k * 2246822519u, k, 0));'
