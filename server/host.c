// SPDX-License-Identifier: ISC
/* Host functions that drawterm's kernel calls and the GUI parts provide. */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "server.h"
#include <pwd.h>

char*
getuser(void)
{
	static char user[64];
	struct passwd *pw;

	pw = getpwuid(getuid());
	if(pw == nil)
		return "none";
	strecpy(user, user+sizeof user, pw->pw_name);
	return user;
}

/* No compose key: devcons gets each key as typed. */
long
latin1(Rune *k, int n)
{
	USED(k);
	USED(n);
	return -1;
}

/* No GUI clipboard: /dev/snarf reads as empty and drops writes. */
char*
clipread(void)
{
	return nil;
}

int
clipwrite(char *buf)
{
	USED(buf);
	return 0;
}

/*
 * drawterm reads the return address next to the argument, which ASan
 * reports. Callers use the value only to tag locks and allocations.
 */
uintptr
getcallerpc(void *x)
{
	USED(x);
	return (uintptr)__builtin_return_address(0);
}

/* drawterm's nsec reads /dev/bintime, which the server has no process for. */
vlong
hostnsec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return (vlong)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* exportfs needs this; drawterm defines it in its main program. */
char*
estrdup(char *s)
{
	char *t;

	t = strdup(s);
	if(t == nil)
		panic("out of memory");
	return t;
}

/* The absolute path of a host file, or the path if it does not exist. */
char*
hostabs(char *path)
{
	char *r;

	r = realpath(path, nil);
	return r != nil ? r : estrdup(path);
}
