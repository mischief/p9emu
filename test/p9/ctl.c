// SPDX-License-Identifier: ISC
/* The ctl messages of /proc/n/ctl, as /rc/bin/stop and start use them. */
#include <u.h>
#include <libc.h>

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

/* Field i of /proc/pid/status. */
char*
status(int pid, int i)
{
	static char buf[256];
	char *f[12];
	int fd, n;

	snprint(buf, sizeof buf, "/proc/%d/status", pid);
	if((fd = open(buf, OREAD)) < 0)
		return "gone";
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if(n <= 0)
		return "gone";
	buf[n] = 0;
	if(tokenize(buf, f, nelem(f)) <= i)
		return "short";
	return f[i];
}

int
child(void (*f)(void))
{
	int pid;

	switch(pid = fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		f();
		exits(nil);
	}
	return pid;
}

void
spin(void)
{
	volatile ulong x;

	for(x = 0;; x++)
		;
}

void
naps(void)
{
	for(;;)
		sleep(10);
}

void
hung(void)
{
	ctl(getpid(), "hang");
	execl("/bin/echo", "echo", "hung", nil);
}

void
main(void)
{
	char err[ERRMAX];
	int pid;

	/* A process in Plan 9 code stops, then runs again. */
	pid = child(spin);
	sleep(50);
	if(ctl(pid, "stop") < 0)
		sysfatal("stop: %r");
	print("spin %s", status(pid, 2));
	ctl(pid, "start");
	sleep(50);
	print(" %s\n", status(pid, 2));

	/* kill ends a stopped process. */
	ctl(pid, "stop");
	ctl(pid, "kill");
	waitpid();
	print("killed %s\n", status(pid, 2));

	/* A process in syscalls stops, and startsyscall stops it again. */
	pid = child(naps);
	ctl(pid, "stop");
	print("naps %s", status(pid, 2));
	if(ctl(pid, "startsyscall") < 0)
		sysfatal("startsyscall: %r");
	print(" %s\n", status(pid, 2));
	ctl(pid, "kill");
	waitpid();

	/* hang stops a process at exec. */
	pid = child(hung);
	ctl(pid, "waitstop");
	print("hang %s\n", status(pid, 2));
	ctl(pid, "start");
	waitpid();

	/* close shuts one fd of the process. */
	dup(open("/dev/null", OREAD), 7);
	ctl(getpid(), "close 7");
	print("close %d\n", fd2path(7, err, sizeof err) < 0);

	/* pri sets the base priority that status shows. */
	ctl(getpid(), "pri 5");
	print("pri %s\n", status(getpid(), 10));

	/* No real-time scheduler: admit fails, the parameters do not. */
	print("period %d", ctl(getpid(), "period 10ms") > 0);
	ctl(getpid(), "admit");
	rerrstr(err, sizeof err);
	print(" admit %s\n", err);

	if(ctl(getpid(), "bogus") < 0)
		print("bogus fails\n");
	exits(nil);
}
