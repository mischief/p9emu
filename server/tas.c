// SPDX-License-Identifier: ISC
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"

/* Test and set with a compiler builtin, for each CPU. */
int
tas(int *x)
{
	int v;

	v = __atomic_exchange_n(x, 1, __ATOMIC_ACQUIRE);
	switch(v) {
	case 0:
	case 1:
		return v;
	default:
		print("canlock: corrupted 0x%ux\n", v);
		return 1;
	}
}
