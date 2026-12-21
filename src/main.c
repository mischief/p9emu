// SPDX-License-Identifier: ISC
#include <err.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/p9emu.h"
#include "lib/wire.h"
#include "banned.h"

/* The trace fd sits above the fds a Plan 9 program uses. */
#define TRACE_FD 100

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
load_fd(int fd, const char *path, struct p9emu_layout *ret)
{
	uint8_t hdr[P9_HDRSZ];
	struct p9emu_aout a;
	int r;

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

static int
fd_arg(const char *s)
{
	char *end;
	const long v = strtol(s, &end, 10);

	if (*end != '\0' || v < 0 || v > INT32_MAX)
		usage();
	return (int)v;
}

/*
 * The server holds the host stdio for fds 0, 1 and 2. The client puts
 * /dev/null in their place, so a daemon does not keep a host pipe open
 * after the program closes the Plan 9 fd.
 */
static void
detach_stdio(struct p9emu_proc *p)
{
	const int null = open("/dev/null", O_RDWR | O_CLOEXEC);

	p->diag_fd = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, TRACE_FD + 1);
	if (null < 0 || p->diag_fd < 0)
		err(1, "/dev/null");
	for (int fd = 0; fd < 3; fd++)
		if (dup2(null, fd) < 0)
			err(1, "dup2");
	(void)close(null);
}

/* Exec from another p9emu: the binary and the server connection are fds. */
struct exec_args {
	int bin_fd;
	int srv_fd;
	int note_fd;
	uint32_t pid;
};

static void
init_proc(struct p9emu_proc *p, const struct p9emu_layout *l, bool trace,
          const char *sock, const struct exec_args *x, char *const *argv)
{
	memset(p, 0, sizeof(*p));
	p->brk = l->ebss;
	p->bss = l->ebss;
	p->text_end = l->text_end;
	p->srv_fd = -1;
	p->trace_fd = -1;
	p->diag_fd = -1;
	p->note_fd = -1;
	p->mem_fd = -1;
	p->data = l->adata;
	if (x->srv_fd >= 0) {
		p->msg = malloc(P9EMU_WIRE_MSGMAX);
		if (p->msg == NULL)
			err(1, "malloc");
		if (fcntl(x->srv_fd, F_SETFD, FD_CLOEXEC) < 0)
			err(1, "server fd");
		p->srv_fd = x->srv_fd;
		p->note_fd = x->note_fd;
		p->pid = x->pid;
	} else {
		int r = p9emu_remote_connect(p, sock);
		if (r < 0)
			fail(r, sock);
		r = p9emu_note_register(p);
		if (r < 0)
			fail(r, "note socket");
		/* The server names the process after the binary. */
		if (p9emu_exec_commit(p, argv[0], argv) < 0)
			errx(1, "%s", p->err);
	}
	/* The trace fd stays open across fork and exec. */
	if (trace && x->srv_fd >= 0)
		p->trace_fd = fcntl(TRACE_FD, F_GETFD) >= 0 ? TRACE_FD : -1;
	else if (trace && dup2(STDERR_FILENO, TRACE_FD) < 0)
		err(1, "dup trace fd");
	else if (trace)
		p->trace_fd = TRACE_FD;
	if (x->srv_fd < 0)
		detach_stdio(p);
}

int
main(int argc, char *argv[])
{
	static struct p9emu_proc proc;
	struct p9emu_layout l;
	bool trace = false;
	const char *sock_arg = NULL;
	struct exec_args x = {.bin_fd = -1, .srv_fd = -1, .note_fd = -1};
	int ch;
	int r;

	while ((ch = getopt(argc, argv, "+c:n:p:s:tx:")) != -1) {
		switch (ch) {
		case 'n':
			x.note_fd = fd_arg(optarg);
			break;
		case 'c':
			x.srv_fd = fd_arg(optarg);
			break;
		case 'p':
			x.pid = (uint32_t)fd_arg(optarg);
			break;
		case 's':
			sock_arg = optarg;
			break;
		case 'x':
			x.bin_fd = fd_arg(optarg);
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
	if (argc < 1 || (x.bin_fd >= 0) != (x.srv_fd >= 0))
		usage();

	/* Plan 9 processes do not wait for Linux children; the server keeps
	 * waits. */
	(void)signal(SIGCHLD, SIG_IGN);

	char *sock = NULL;
	if (x.bin_fd >= 0) {
		load_fd(x.bin_fd, argv[0], &l);
	} else {
		const int fd = open(argv[0], O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			err(1, "%s", argv[0]);
		load_fd(fd, argv[0], &l);
		sock = sock_path(sock_arg);
		if (sock == NULL)
			err(1, "strdup");
		/* From Linux, argv[0] is the last path element, as rc gives it.
		 */
		const char *slash = strrchr(argv[0], '/');
		argv[0] = slash != NULL ? (char *)slash + 1 : argv[0];
	}
	init_proc(&proc, &l, trace, sock, &x, argv);
	free(sock);

	uint8_t *stk;
	uint64_t sp;
	uint64_t tos;
	r = p9emu_stack_map(&stk);
	if (r < 0)
		fail(r, "map stack");
	r = p9emu_stack_build(stk, P9_STKSIZE, argv, proc.pid, &sp, &tos);
	if (r < 0)
		fail(r, "build stack");
	p9emu_run(&proc, l.entry, sp, tos);
}
