// SPDX-License-Identifier: ISC
/* The files that acid reads: regs, fpregs, mem, segment and text. */
#include <u.h>
#include <libc.h>
#include <ureg.h>

int flag;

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
procfd(int pid, char *file, int mode)
{
	char buf[64];

	snprint(buf, sizeof buf, "/proc/%d/%s", pid, file);
	return open(buf, mode);
}

void
spin(void)
{
	while(*(volatile int*)&flag == 0)
		;
	print("flag %d\n", flag);
	exits(nil);
}

void
jumped(void)
{
	print("jumped %d\n", flag);
	exits(nil);
}

void
main(void)
{
	char buf[1024], *f[8];
	struct Ureg u;
	int fd, pid, n, v;

	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		spin();
	}
	sleep(50);
	if(ctl(pid, "stop") < 0)
		sysfatal("stop: %r");

	/* The stopped pc is in the text segment. */
	fd = procfd(pid, "segment", OREAD);
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	n = getfields(buf, f, nelem(f), 1, " \n");
	print("segment %s %s\n", f[0], n > 4 ? f[4] : "short");
	fd = procfd(pid, "regs", OREAD);
	n = read(fd, &u, sizeof u);
	close(fd);
	print("regs %d pc in spin %d\n", n == sizeof u,
		u.pc >= (uintptr)spin && u.pc < (uintptr)main);
	fd = procfd(pid, "fpregs", OREAD);
	print("fpregs %d\n", read(fd, buf, sizeof buf) >= 512);
	close(fd);

	/* The text file is the image. */
	fd = procfd(pid, "text", OREAD);
	n = pread(fd, buf, 4, 0);
	close(fd);
	print("text %d\n", n == 4 && memcmp(buf, "\0\0\x8a\x97", 4) == 0 ||
		memcmp(buf, "\0\0\x8c\x47", 4) == 0);

	/* Write the flag of the stopped process; it ends the loop. */
	fd = procfd(pid, "mem", ORDWR);
	v = 7;
	if(pwrite(fd, &v, sizeof v, (uintptr)&flag) != sizeof v)
		sysfatal("mem write: %r");
	v = 0;
	pread(fd, &v, sizeof v, (uintptr)&flag);
	close(fd);
	print("mem %d\n", v);

	/* A new pc: the process runs jumped when it starts. */
	u.pc = (uintptr)jumped;
	fd = procfd(pid, "regs", ORDWR);
	if(pwrite(fd, &u, sizeof u, 0) != sizeof u)
		sysfatal("regs write: %r");
	close(fd);
	ctl(pid, "start");
	waitpid();
	exits(nil);
}
