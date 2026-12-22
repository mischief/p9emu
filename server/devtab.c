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
extern Dev srvdevtab;
extern Dev shrdevtab;
extern Dev dupdevtab;
extern Dev procdevtab;
extern Dev tlsdevtab;
extern Dev capdevtab;
extern Dev capdevtab;
extern Dev sddevtab;
extern Dev drawdevtab;
extern Dev mousedevtab;
extern Dev kbddevtab;
extern Dev audiodevtab;

Dev *devtab[] = {
	&rootdevtab,
	&consdevtab,
	&pipedevtab,
	&ipdevtab,
	&fsdevtab,
	&mntdevtab,
	&envdevtab,
	&lfddevtab,
	&srvdevtab,
	&shrdevtab,
	&dupdevtab,
	&procdevtab,
	&tlsdevtab,
	&capdevtab,
	&capdevtab,
	&sddevtab,
	&drawdevtab,
	&mousedevtab,
	&kbddevtab,
	&audiodevtab,
	0,
};
