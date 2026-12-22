// SPDX-License-Identifier: ISC
/* The mount cache (mount -C) is not kept: devmnt always asks the server. */
#include	"u.h"
#include	"lib.h"
#include	"dat.h"
#include	"fns.h"

void cinit(void) {}
int copen(Chan *c) { USED(c); return 0; }
int cread(Chan *c, uchar *b, int n, vlong o) { USED(c); USED(b); USED(n); USED(o); return 0; }
void cwrite(Chan *c, uchar *b, int n, vlong o) { USED(c); USED(b); USED(n); USED(o); }
void cupdate(Chan *c, uchar *b, int n, vlong o) { USED(c); USED(b); USED(n); USED(o); }
void ctrunc(Chan *c) { USED(c); }
void cclunk(Chan *c) { USED(c); }
