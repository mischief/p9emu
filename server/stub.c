// SPDX-License-Identifier: MIT
/* drawterm kern/stub.c without postnote, which server/note.c has. */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"
#include <authsrv.h>

int
iseve(void)
{
	return 1;
}

void
splx(int x)
{
	USED(x);
}

int
splhi(void)
{
	return 0;
}

int
spllo(void)
{
	return 0;
}

/* As 9front's: the hostowner sets the authentication domain. */
long
hostdomainwrite(char *a, int n)
{
	char buf[DOMLEN];

	if(!iseve())
		error(Eperm);
	if(n <= 0 || n >= sizeof buf)
		error(Ebadarg);
	memmove(buf, a, n);
	buf[n] = 0;
	if(strchr(buf, '\n') != nil)
		error(Ebadarg);
	kstrcpy(hostdomain, buf, DOMLEN);
	return n;
}

/* As 9front's: factotum -S names the hostowner from nvram. */
long
hostownerwrite(char *a, int n)
{
	char buf[ANAMELEN];

	if(!iseve())
		error(Eperm);
	if(n <= 0 || n >= sizeof buf)
		error(Ebadarg);
	memmove(buf, a, n);
	buf[n] = 0;
	if(strcmp(buf, eve) != 0){
		srvrenameuser(eve, buf);
		kstrdup(&eve, buf);
	}
	kstrcpy(up->user, buf, sizeof up->user);
	return n;
}

void
setmalloctag(void *v, uintptr tag)
{
	USED(v);
	USED(tag);
}

void
setrealloctag(void *v, uintptr tag)
{
	USED(v);
	USED(tag);
}

void
exhausted(char *s)
{
	panic("out of %s", s);
}
