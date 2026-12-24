// SPDX-License-Identifier: ISC
/* /proc/n/status shows the cpu time of a running process; it owns its files. */
#include <u.h>
#include <libc.h>

void
main(void)
{
	char buf[256], path[64], *f[16];
	vlong end;
	int fd, n;
	Dir *d;

	end = nsec() + 300*1000000LL;
	while(nsec() < end)
		;
	snprint(path, sizeof path, "/proc/%d/status", getpid());
	if((fd = open(path, OREAD)) < 0)
		sysfatal("open: %r");
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if(n <= 0)
		sysfatal("read: %r");
	buf[n] = 0;
	/* text, user, state, then the times: utime is field 3. */
	if(tokenize(buf, f, nelem(f)) < 10)
		sysfatal("short status");
	print("utime %d\n", atoi(f[3]) + atoi(f[4]) > 0);
	snprint(path, sizeof path, "/proc/%d/ctl", getpid());
	if((d = dirstat(path)) == nil)
		sysfatal("dirstat: %r");
	print("owner %d\n", strcmp(d->uid, getuser()) == 0);
	free(d);
	exits(nil);
}
