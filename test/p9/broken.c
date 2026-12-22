// SPDX-License-Identifier: ISC
/* A fault with no note handler leaves the process Broken until kill. */
#include <u.h>
#include <libc.h>
#include <ureg.h>

int flag;

int
procfd(int pid, char *file, int mode)
{
	char buf[64];

	snprint(buf, sizeof buf, "/proc/%d/%s", pid, file);
	return open(buf, mode);
}

/* The pid of a child that faulted, after its wait message. */
int
crash(void)
{
	Waitmsg *w;
	int pid;

	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		flag = 5;
		*(volatile int*)nil = 1;
		exits("not reached");
	}
	if((w = wait()) == nil || w->pid != pid)
		sysfatal("wait: %r");
	if(strstr(w->msg, "sys: trap: fault write addr=0x0") == nil)
		print("wait %s\n", w->msg);
	free(w);
	return pid;
}

/* Wait up to 2 s for the process to leave /proc. */
int
gone(int pid)
{
	int fd, i;

	for(i = 0; i < 100; i++){
		if((fd = procfd(pid, "status", OREAD)) < 0)
			return 1;
		close(fd);
		sleep(20);
	}
	return 0;
}

void
main(void)
{
	char buf[256], *f[4];
	struct Ureg u;
	int fd, n, pid[5], i;

	pid[0] = crash();
	fd = procfd(pid[0], "status", OREAD);
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	n = tokenize(buf, f, nelem(f));
	print("state %s\n", n > 2 ? f[2] : "short");

	fd = procfd(pid[0], "regs", OREAD);
	n = read(fd, &u, sizeof u);
	close(fd);
	print("regs %d pc in crash %d\n", n == sizeof u,
		u.pc >= (uintptr)crash && u.pc < (uintptr)gone);
	fd = procfd(pid[0], "mem", OREAD);
	n = pread(fd, &i, sizeof i, (uintptr)&flag);
	close(fd);
	print("mem %d\n", n == sizeof i ? i : -1);

	/* Notes do not end it; kill does, or four newer Broken processes. */
	fd = procfd(pid[0], "note", OWRITE);
	write(fd, "kill", 4);
	close(fd);
	sleep(100);
	fd = procfd(pid[0], "status", OREAD);
	print("after note %d\n", fd >= 0);
	close(fd);
	for(i = 1; i < 5; i++)
		pid[i] = crash();
	print("oldest gone %d\n", gone(pid[0]));
	for(i = 1; i < 5; i++){
		fd = procfd(pid[i], "ctl", OWRITE);
		write(fd, "kill", 4);
		close(fd);
	}
	for(i = 1; i < 5; i++)
		if(!gone(pid[i]))
			print("pid %d not gone\n", i);
	exits(nil);
}
