// SPDX-License-Identifier: ISC
/* Plan 9 C: a note interrupts code that uses ymm0. noted must restore it. */
#include <u.h>
#include <libc.h>

void ymmset(void);
void ymmclear(void);
void ymmstore(uchar*);

static int got;

int
handler(void*, char *msg)
{
	if(strcmp(msg, "alarm") != 0)
		return 0;
	ymmclear();
	got = 1;
	return 1;
}

void
main(void)
{
	uchar b[32];
	vlong i;
	int n;

	atnotify(handler, 1);
	ymmset();
	alarm(50);
	for(i = 0; !*(volatile int*)&got && i < 4000000000LL; i++)
		;
	ymmstore(b);
	n = 0;
	for(i = 0; i < 32; i++)
		if(b[i] == 0xff)
			n++;
	print("got %d ff %d\n", got, n);
	exits(nil);
}
