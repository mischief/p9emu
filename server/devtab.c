// SPDX-License-Identifier: ISC
/* Kernel devices in the p9emu server. */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

extern Dev rootdevtab;
extern Dev consdevtab;
extern Dev pipedevtab;
extern Dev ipdevtab;
extern Dev fsdevtab;
extern Dev mntdevtab;
extern Dev envdevtab;
extern Dev lfddevtab;

Dev *devtab[] = {
	&rootdevtab,
	&consdevtab,
	&pipedevtab,
	&ipdevtab,
	&fsdevtab,
	&mntdevtab,
	&envdevtab,
	&lfddevtab,
	0,
};
