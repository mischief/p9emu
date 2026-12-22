// SPDX-License-Identifier: ISC
/* The ctl messages interrupt and nointerrupt, as libthread's ioproc uses them. */
#include <u.h>
#include <libc.h>
#include <thread.h>

int p[2];
Channel *res;

int
ctl(int pid, char *msg)
{
	char buf[64];
	int fd, n;

	snprint(buf, sizeof buf, "/proc/%d/ctl", pid);
	if((fd = open(buf, OWRITE)) < 0)
		return -1;
	n = write(fd, msg, strlen(msg));
	close(fd);
	return n;
}

int
rd(void)
{
	char c;

	return read(p[0], &c, 1);
}

void
reader(void*)
{
	sendul(res, rd());
}

void
later(void*)
{
	sleep(300);
	write(p[1], "x", 1);
}

void
threadmain(int, char**)
{
	char err[ERRMAX];
	int id, n;

	pipe(p);
	res = chancreate(sizeof(ulong), 0);

	/* A proc blocked in read returns interrupted. */
	id = proccreate(reader, nil, 8192);
	sleep(200);
	if(ctl(threadpid(id), "interrupt") < 0)
		sysfatal("ctl: %r");
	n = recvul(res);
	print("blocked %d\n", n);

	/* The interrupt stays until a sleep takes it. */
	ctl(getpid(), "interrupt");
	n = rd();
	rerrstr(err, sizeof err);
	print("pending %d %s\n", n, err);

	/* nointerrupt cancels it. */
	ctl(getpid(), "interrupt");
	ctl(getpid(), "nointerrupt");
	proccreate(later, nil, 8192);
	print("cleared %d\n", rd());
	threadexitsall(nil);
}
