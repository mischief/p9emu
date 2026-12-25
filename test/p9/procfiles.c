// SPDX-License-Identifier: ISC
/* /proc/n/proc, wait, profile and syscall, as 9front has them. */
#include <u.h>
#include <libc.h>

volatile ulong x;

int
procfd(int pid, char *file, int mode)
{
	char buf[64];

	snprint(buf, sizeof buf, "/proc/%d/%s", pid, file);
	return open(buf, mode);
}

/* A CPU loop with no syscalls inside, for the profile. */
void
spin(void)
{
	vlong end;
	int i;

	end = nsec() + 300*1000000LL;
	while(nsec() < end)
		for(i = 0; i < 1000000; i++)
			x++;
}

/* The base of the text segment, from /proc/n/segment. */
uintptr
textbase(void)
{
	char buf[512], *l, *e, *f[6];
	int fd, n;

	fd = procfd(getpid(), "segment", OREAD);
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	for(l = buf; l != nil && *l != 0; l = e){
		if((e = strchr(l, '\n')) != nil)
			*e++ = 0;
		if(tokenize(l, f, nelem(f)) >= 4 && strcmp(f[0], "Text") == 0)
			return strtoull(f[2], nil, 16);
	}
	sysfatal("no text segment");
	return 0;
}

/* The text of /proc/pid/syscall at the next stop. */
void
trace(int ctl, int pid, char *buf, int n)
{
	int fd, m;

	if(write(ctl, "startsyscall", 12) != 12)
		sysfatal("startsyscall: %r");
	fd = procfd(pid, "syscall", OREAD);
	m = read(fd, buf, n - 1);
	close(fd);
	buf[m > 0 ? m : 0] = 0;
}

void
main(void)
{
	char buf[512];
	ulong *c;
	uintptr lo;
	int fd, n, pid, ctl, i, insp;
	Dir *d;

	fd = procfd(getpid(), "proc", OREAD);
	n = read(fd, buf, 64);
	close(fd);
	print("proc %d\n", n == 64);

	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		exits("bye");
	}
	fd = procfd(getpid(), "wait", OREAD);
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	print("wait %d %d\n", atoi(buf) == pid, strstr(buf, ": bye") != nil);

	ctl = procfd(getpid(), "ctl", OWRITE);
	if(write(ctl, "profile", 7) != 7)
		sysfatal("profile: %r");
	close(ctl);
	spin();
	fd = procfd(getpid(), "profile", OREAD);
	if((d = dirfstat(fd)) == nil)
		sysfatal("dirfstat: %r");
	c = malloc(d->length);
	n = read(fd, c, d->length);
	close(fd);
	lo = ((uintptr)spin - textbase()) >> 3;
	insp = 0;
	for(i = lo; i < lo + 32 && i < n/4; i++)
		insp += c[i];
	print("profile %d %d %d\n", n == d->length && n > 0, c[0] > 0, insp > 0);
	free(c);
	free(d);

	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		for(;;)
			sleep(10);
	}
	ctl = procfd(pid, "ctl", OWRITE);
	if(write(ctl, "stop", 4) != 4)
		sysfatal("stop: %r");
	trace(ctl, pid, buf, sizeof buf);
	snprint(buf + 256, 64, "%d procfiles sleep ", pid);
	print("entry %d\n", strncmp(buf, buf + 256, strlen(buf + 256)) == 0);
	trace(ctl, pid, buf, sizeof buf);
	n = strlen(buf);
	print("return %d\n", strncmp(buf, " = 0 \"\" ", 8) == 0 && n > 0 && buf[n-1] == '\n');
	write(ctl, "kill", 4);
	close(ctl);
	exits(nil);
}
