// SPDX-License-Identifier: ISC
/* /proc/n/note pops a pending note, even while the handler is blocked. */
#include <u.h>
#include <libc.h>

static int readyfd;
static int blockfd;

int
procfd(int pid, char *file, int mode)
{
	char buf[64];

	snprint(buf, sizeof buf, "/proc/%d/%s", pid, file);
	return open(buf, mode);
}

static void
handler(void *v, char *s)
{
	char c = 'H';

	USED(v, s);
	if(write(readyfd, &c, 1) != 1)
		exits("handler write");
	while(read(blockfd, &c, 1) < 0)
		;
	noted(NCONT);
}

void
main(void)
{
	char buf[64], c;
	int ctlfd, i, fd, pid, n, p[2], bp[2];

	if(pipe(p) < 0 || pipe(bp) < 0)
		sysfatal("pipe: %r");
	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		close(p[0]);
		close(bp[1]);
		readyfd = p[1];
		blockfd = bp[0];
		notify(handler);
		c = 'I';
		if(write(readyfd, &c, 1) != 1)
			exits("init write");
		sleep(5000);
		exits("child done");
	}
	close(p[1]);
	close(bp[0]);
	if(read(p[0], &c, 1) != 1 || c != 'I')
		sysfatal("child not ready");
	fd = procfd(pid, "note", OWRITE);
	if(write(fd, "start", 5) != 5)
		sysfatal("start note: %r");
	close(fd);
	if(read(p[0], &c, 1) != 1 || c != 'H')
		sysfatal("handler did not start");
	fd = procfd(pid, "note", OWRITE);
	if(write(fd, "hello", 5) != 5)
		sysfatal("hello note: %r");
	close(fd);
	fd = procfd(pid, "note", OREAD);
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	print("note %d %s\n", n, buf);
	fd = procfd(pid, "note", OREAD);
	n = read(fd, buf, sizeof buf);
	close(fd);
	print("empty %d\n", n);
	ctlfd = procfd(pid, "ctl", OWRITE);
	write(ctlfd, "kill", 4);
	close(ctlfd);
	for(i = 0; i < 100; i++){
		if((fd = procfd(pid, "status", OREAD)) < 0)
			break;
		close(fd);
		sleep(20);
	}
	print("gone %d\n", i < 100);
	close(bp[1]);
	close(p[0]);
	exits(nil);
}
