// SPDX-License-Identifier: ISC
/* A debugger stopped at a note reads /proc/n/note: the handler does not run. */
#include <u.h>
#include <libc.h>

static int readyfd;

int
procfd(int pid, char *file, int mode)
{
	char buf[64];

	snprint(buf, sizeof buf, "/proc/%d/%s", pid, file);
	return open(buf, mode);
}

static void
postnote1(int pid, char *s)
{
	int fd;

	fd = procfd(pid, "note", OWRITE);
	if(fd < 0 || write(fd, s, strlen(s)) != strlen(s))
		sysfatal("note %s: %r", s);
	close(fd);
}

static void
handler(void *v, char *s)
{
	USED(v);
	if(write(readyfd, s, 1) != 1)
		exits("handler write");
	noted(NCONT);
}

void
main(void)
{
	char buf[64], c;
	int ctlfd, fd, pid, n, p[2];

	if(pipe(p) < 0)
		sysfatal("pipe: %r");
	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		close(p[0]);
		readyfd = p[1];
		notify(handler);
		c = 'I';
		if(write(readyfd, &c, 1) != 1)
			exits("init write");
		for(;;)
			sleep(100);
	}
	close(p[1]);
	if(read(p[0], &c, 1) != 1 || c != 'I')
		sysfatal("child not ready");
	ctlfd = procfd(pid, "ctl", OWRITE);
	if(write(ctlfd, "stop", 4) != 4)
		sysfatal("stop: %r");
	switch(rfork(RFPROC|RFFDG)){
	case -1:
		sysfatal("rfork: %r");
	case 0:
		sleep(300);
		postnote1(pid, "hello");
		exits(nil);
	}
	if(write(ctlfd, "startstop", 9) != 9)
		sysfatal("startstop: %r");
	fd = procfd(pid, "note", OREAD);
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	print("stopped note %s\n", buf);
	if(write(ctlfd, "start", 5) != 5)
		sysfatal("start: %r");
	postnote1(pid, "bye");
	if(read(p[0], &c, 1) != 1)
		sysfatal("handler did not run");
	print("next note %c\n", c);
	write(ctlfd, "kill", 4);
	close(ctlfd);
	waitpid();
	exits(nil);
}
