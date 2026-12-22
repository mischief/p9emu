// SPDX-License-Identifier: ISC
/* libc nsec reads /dev/bintime: it must have more than 1 s resolution. */
#include <u.h>
#include <libc.h>

void
main(void)
{
	vlong a, b;

	a = nsec();
	sleep(20);
	b = nsec();
	print("step %d\n", b - a >= 10000000LL && b - a < 900000000LL);
	exits(nil);
}
