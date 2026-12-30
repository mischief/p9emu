// SPDX-License-Identifier: ISC
/*
 * Plan 9 C: a note interrupts code that uses ymm0. noted must restore it.
 * With "dbg", a debugger reads and sets ymm0 by /proc/n/fpregs.
 */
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

int
procfd(int pid, char *file, int mode)
{
	char buf[64];

	snprint(buf, sizeof buf, "/proc/%d/%s", pid, file);
	return open(buf, mode);
}

/* Spin until the upper half of ymm0 changes, then print it. */
void
spin(void)
{
	uchar b[32];
	vlong i;

	ymmset();
	for(i = 0; i < 4000000000LL; i++){
		ymmstore(b);
		if(b[16] != 0xff)
			break;
	}
	print("child %ux %ux %ux\n", b[0], b[16], b[31]);
	exits(nil);
}

/* FPsave: xmm0 at 160, the xsave header at 512, ymm0 upper at 576. */
void
dbg(void)
{
	uchar f[1024];
	int fd, i, n, ff, pid;

	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		spin();
	}
	sleep(50);
	fd = procfd(pid, "ctl", OWRITE);
	if(fd < 0 || write(fd, "stop", 4) != 4)
		sysfatal("stop: %r");
	close(fd);
	fd = procfd(pid, "fpregs", ORDWR);
	n = pread(fd, f, sizeof f, 0);
	ff = 0;
	for(i = 0; i < 16; i++)
		ff += (f[160+i] == 0xff) + (f[576+i] == 0xff);
	print("fpregs %d ff %d\n", n, ff);
	memset(f+576, 0x5a, 16);
	if(pwrite(fd, f+576, 16, 576) != 16)
		sysfatal("pwrite: %r");
	close(fd);
	fd = procfd(pid, "ctl", OWRITE);
	write(fd, "start", 5);
	close(fd);
	waitpid();
	exits(nil);
}

void
main(int argc, char **argv)
{
	uchar b[32];
	vlong i;
	int n;

	if(argc > 1 && strcmp(argv[1], "dbg") == 0)
		dbg();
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
