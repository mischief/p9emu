// SPDX-License-Identifier: ISC
/* Plan 9 C: run tests build it with 6c under p9emu. */
#include <u.h>
#include <libc.h>

int
handler(void *, char *msg)
{
	print("note: %s\n", msg);
	if (strcmp(msg, "alarm") == 0 || strcmp(msg, "interrupt") == 0)
		return 1;
	if (strncmp(msg, "sys: trap: fault", 16) == 0)
		exits("fault handled");
	return 0;
}

void
main(int argc, char **argv)
{
	char buf[64];
	int p[2];

	atnotify(handler, 1);
	if (argc > 1 && strcmp(argv[1], "alarm") == 0) {
		alarm(200);
		if (sleep(5000) < 0)
			print("sleep interrupted: %r\n");
		exits(nil);
	}
	if (argc > 1 && strcmp(argv[1], "fault") == 0) {
		*(int *)8 = 1;
		exits("not reached");
	}
	if (argc > 1 && strcmp(argv[1], "block") == 0) {
		/* A read on a Plan 9 pipe sleeps in the kernel. */
		if (pipe(p) < 0)
			sysfatal("pipe: %r");
		print("ready\n");
		if (read(p[0], buf, sizeof buf) < 0)
			print("read interrupted: %r\n");
		exits(nil);
	}
	if (argc > 1 && strcmp(argv[1], "stdin") == 0) {
		print("ready\n");
		if (read(0, buf, sizeof buf) < 0)
			print("read interrupted: %r\n");
		exits(nil);
	}
	exits("usage");
}
