// SPDX-License-Identifier: MIT
/*
 * A mount of /srv/boot attaches the host root directly, with no 9P.
 * A program that reads /srv/boot itself still talks to exportfs.
 */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"
#include "server.h"

static Chan *bootchan;
static char *bootroot;

/* Mount specs start with this byte, which a user spec cannot hold. */
#define BOOTMARK '\001'

void
bootmntinit(int fd, char *root)
{
	if(waserror())
		panic("bootmntinit: %s", up->errstr);
	bootchan = fdtochan(fd, -1, 0, 1);
	poperror();
	bootroot = smprint("#U%s", root);
}

/* The fd is the boot service: 1 yes, 0 no, -1 an error. */
static int
isboot(int fd)
{
	Chan *c;
	int r;

	if(waserror())
		return syserr();
	c = fdtochan(fd, ORDWR, 0, 1);
	r = c == bootchan;
	cclose(c);
	poperror();
	return r;
}

static int
bootmount(char *new, int flag, char *spec)
{
	Chan *volatile c0, *volatile c1;
	char *volatile s;
	int r;

	c0 = c1 = nil;
	s = nil;
	if(waserror()){
		if(c1 != nil)
			cclose(c1);
		if(c0 != nil)
			cclose(c0);
		free(s);
		return syserr();
	}
	if((flag&~MMASK) || (flag&MORDER) == (MBEFORE|MAFTER))
		error(Ebadarg);
	if(up->pgrp->noattach)
		error(Enoattach);
	s = validnamedup(spec, 1);
	free(s);
	s = smprint("%c%s", BOOTMARK, spec);
	c0 = namec(bootroot, Abind, 0, 0);
	c1 = namec(new, Amount, 0, 0);
	r = cmount(c0, c1, flag, s);
	poperror();
	cclose(c1);
	cclose(c0);
	free(s);
	return r;
}

int
sysmount9(int fd, int afd, char *new, int flag, char *spec)
{
	int r;

	r = isboot(fd);
	if(r < 0)
		return -1;
	if(r == 0)
		return sysmount(fd, afd, new, flag, spec);
	r = bootmount(new, flag, spec);
	if(r >= 0)
		sysclose(fd);
	return r;
}

/* The spec of a boot mount, or nil for other mounts. */
char *
bootspec(Mount *m)
{
	if(m->spec == nil || m->spec[0] != BOOTMARK)
		return nil;
	return m->spec + 1;
}
