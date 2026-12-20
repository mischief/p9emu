// SPDX-License-Identifier: ISC
#include <err.h>
#include <errno.h>
#include <grp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <pwd.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/p9emu.h"
#include "banned.h"

/* The trace fd sits above the fds a Plan 9 program uses. */
#define TRACE_FD_MIN 100

static _Noreturn void
usage(void)
{
	p9emu_dprintf(STDERR_FILENO, "usage: p9emu [-t] binary [arg ...]\n");
	exit(2);
}

static _Noreturn void
fail(int r, const char *what)
{
	errno = -r;
	err(1, "%s", what);
}

static void
load_binary(const char *path, struct p9emu_layout *ret)
{
	uint8_t hdr[P9_HDRSZ];
	struct p9emu_aout a;
	int r;

	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		err(1, "%s", path);
	const ssize_t n = pread(fd, hdr, sizeof(hdr), 0);
	if (n < 0)
		err(1, "%s", path);
	r = p9emu_aout_parse(hdr, (size_t)n, &a);
	if (r < 0)
		errx(1, "%s: not a Plan 9 amd64 binary", path);
	r = p9emu_aout_layout(&a, ret);
	if (r < 0)
		errx(1, "%s: bad segment sizes or entry", path);
	r = p9emu_load(fd, &a, ret);
	if (r < 0)
		fail(r, path);
	(void)close(fd);
}

static void
init_proc(struct p9emu_proc *p, const struct p9emu_layout *l, bool trace)
{
	const struct passwd *pw = getpwuid(getuid());
	const struct group *gr = getgrgid(getgid());

	memset(p, 0, sizeof(*p));
	p->brk = l->ebss;
	p->bss = l->ebss;
	p->text_end = l->text_end;
	p->user = pw != NULL ? strdup(pw->pw_name) : NULL;
	p->group = gr != NULL ? strdup(gr->gr_name) : NULL;
	p->trace_fd = -1;
	if (trace) {
		p->trace_fd = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, TRACE_FD_MIN);
		if (p->trace_fd < 0)
			err(1, "dup trace fd");
	}
}

int
main(int argc, char *argv[])
{
	static struct p9emu_proc proc;
	struct p9emu_layout l;
	bool trace = false;
	int ch;
	int r;

	while ((ch = getopt(argc, argv, "+t")) != -1) {
		switch (ch) {
		case 't':
			trace = true;
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc < 1)
		usage();

	load_binary(argv[0], &l);
	init_proc(&proc, &l, trace);

	/* Plan 9 argv[0] is the last path element, as exec gives it in rc. */
	const char *slash = strrchr(argv[0], '/');
	argv[0] = slash != NULL ? (char *)slash + 1 : argv[0];

	uint8_t *stk;
	uint64_t sp;
	uint64_t tos;
	r = p9emu_stack_map(&stk);
	if (r < 0)
		fail(r, "map stack");
	r = p9emu_stack_build(stk, P9_STKSIZE, argv, (uint32_t)getpid(), &sp, &tos);
	if (r < 0)
		fail(r, "build stack");
	p9emu_run(&proc, l.entry, sp, tos);
}
