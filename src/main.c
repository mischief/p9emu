// SPDX-License-Identifier: ISC
#include <err.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/p9emu.h"
#include "banned.h"

/* The trace fd sits above the fds a Plan 9 program uses. */
#define TRACE_FD_MIN 100

static _Noreturn void
usage(void)
{
	p9emu_dprintf(STDERR_FILENO,
	              "usage: p9emu [-t] [-s socket] binary [arg ...]\n");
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

/* The server socket: -s, then $P9EMU_SOCK, then $XDG_RUNTIME_DIR/p9emu.sock. */
static char *
sock_path(const char *arg)
{
	const char *env = getenv("P9EMU_SOCK");
	const char *run = getenv("XDG_RUNTIME_DIR");
	char buf[256];

	if (arg != NULL)
		return strdup(arg);
	if (env != NULL && env[0] != '\0')
		return strdup(env);
	if (run == NULL || run[0] == '\0')
		errx(1, "no server socket: use -s, or set P9EMU_SOCK or "
		        "XDG_RUNTIME_DIR");
	(void)snprintf(buf, sizeof(buf), "%s/p9emu.sock", run);
	return strdup(buf);
}

static void
init_proc(struct p9emu_proc *p, const struct p9emu_layout *l, bool trace,
          const char *sock)
{
	memset(p, 0, sizeof(*p));
	p->brk = l->ebss;
	p->bss = l->ebss;
	p->text_end = l->text_end;
	p->srv_fd = -1;
	p->trace_fd = -1;
	const int r = p9emu_remote_connect(p, sock);
	if (r < 0)
		fail(r, sock);
	if (trace) {
		p->trace_fd =
		    fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, TRACE_FD_MIN);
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
	const char *sock_arg = NULL;
	int ch;
	int r;

	while ((ch = getopt(argc, argv, "+s:t")) != -1) {
		switch (ch) {
		case 's':
			sock_arg = optarg;
			break;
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
	char *sock = sock_path(sock_arg);
	if (sock == NULL)
		err(1, "strdup");
	init_proc(&proc, &l, trace, sock);
	free(sock);

	/* Plan 9 argv[0] is the last path element, as exec gives it in rc. */
	const char *slash = strrchr(argv[0], '/');
	argv[0] = slash != NULL ? (char *)slash + 1 : argv[0];

	uint8_t *stk;
	uint64_t sp;
	uint64_t tos;
	r = p9emu_stack_map(&stk);
	if (r < 0)
		fail(r, "map stack");
	r = p9emu_stack_build(stk, P9_STKSIZE, argv, (uint32_t)getpid(), &sp,
	                      &tos);
	if (r < 0)
		fail(r, "build stack");
	p9emu_run(&proc, l.entry, sp, tos);
}
