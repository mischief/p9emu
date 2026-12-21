// SPDX-License-Identifier: ISC
/* #S with no disks: only an empty sdctl, so 9front's diskparts runs. */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

enum {
	Qdir,
	Qctl,
};

static Dirtab sddir[] = {
	".",		{Qdir, 0, QTDIR},	0,	DMDIR|0555,
	"sdctl",	{Qctl},			0,	0664,
};

static Chan*
sdattach(char *spec)
{
	return devattach('S', spec);
}

static Walkqid*
sdwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, sddir, nelem(sddir), devgen);
}

static int
sdstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, sddir, nelem(sddir), devgen);
}

static Chan*
sdopen(Chan *c, int omode)
{
	return devopen(c, omode, sddir, nelem(sddir), devgen);
}

static void
sdclose(Chan *c)
{
	USED(c);
}

static long
sdread(Chan *c, void *a, long n, vlong off)
{
	if(c->qid.type & QTDIR)
		return devdirread(c, a, n, sddir, nelem(sddir), devgen);
	USED(off);
	return 0;
}

static long
sdwrite(Chan *c, void *a, long n, vlong off)
{
	USED(c);
	USED(a);
	USED(n);
	USED(off);
	error(Ebadctl);
	return 0;
}

Dev sddevtab = {
	'S',
	"sd",

	devreset,
	devinit,
	devshutdown,
	sdattach,
	sdwalk,
	sdstat,
	sdopen,
	devcreate,
	sdclose,
	sdread,
	devbread,
	sdwrite,
	devbwrite,
	devremove,
	devwstat,
};
