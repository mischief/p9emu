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
	p9emu_dprintf(
	    STDERR_FILENO,
	    "usage: p9emu [-t] [-s socket] program [arg ...]\n"
	    "       p9emu [-t] [-s socket] -b terminal|cpu [arg ...]\n");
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

static void
connect_proc(struct p9emu_proc *p, const char *sock)
{
	memset(p, 0, sizeof(*p));
	p->srv_fd = -1;
	p->trace_fd = -1;
	p->diag_fd = -1;
	p->note_fd = -1;
	p->mem_fd = -1;
	int r = p9emu_remote_connect(p, sock);
	if (r < 0)
		fail(r, sock);
	r = p9emu_note_register(p);
	if (r < 0)
		fail(r, "note socket");
}

/*
 * The binary, from the namespace as exec finds it: a name without a slash
 * is in /bin. A host path works too, if the namespace has no such file.
 */
static int
open_binary(struct p9emu_proc *p, const char *name)
{
	char path[256];

	if (strchr(name, '/') == NULL) {
		if ((size_t)snprintf(path, sizeof(path), "/bin/%s", name) >=
		    sizeof(path))
			errx(1, "%s: name too long", name);
	} else if (strlen(name) < sizeof(path))
		memcpy(path, name, strlen(name) + 1);
	else
		errx(1, "%s: name too long", name);
	int fd = p9emu_exec_open(p, path);
	if (fd >= 0)
		return fd;
	fd = open(name, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		errx(1, "%s: %s", path, p->err);
	return fd;
}

static void
init_proc(struct p9emu_proc *p, const struct p9emu_layout *l, bool trace,
          char *const *argv)
{
	p->brk = l->ebss;
	p->bss = l->ebss;
	p->text_end = l->text_end;
	p->data = l->adata;
	/* The server names the process after the binary. */
	if (p9emu_exec_commit(p, argv[0], argv) < 0)
		errx(1, "%s", p->err);
	/* The trace fd stays open across fork. */
	if (trace && dup2(STDERR_FILENO, TRACE_FD) < 0)
		err(1, "dup trace fd");
	else if (trace)
		p->trace_fd = TRACE_FD;
	detach_stdio(p);
}

/* As 9front's bootrc: set $service, then run termrc or cpurc with init. */
static char **
boot_argv(const char *service, int argc, char **argv)
{
	char **v = calloc((size_t)argc + 5, sizeof(*v));

	if (v == NULL)
		err(1, "calloc");
	v[0] = "rc";
	v[1] = "-c";
	v[2] = "service=$1; shift; exec p9emuboot $*";
	v[3] = (char *)service;
	for (int i = 0; i < argc; i++)
		v[4 + i] = argv[i];
	return v;
}

int
main(int argc, char *argv[])
{
	static struct p9emu_proc proc;
	struct p9emu_layout l;
	bool trace = false;
	const char *sock_arg = NULL;
	const char *service = NULL;
	int ch;
	int r;

	while ((ch = getopt(argc, argv, "+b:s:t")) != -1) {
		switch (ch) {
		case 'b':
			service = optarg;
			break;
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
	if (service != NULL) {
		if (strcmp(service, "terminal") != 0 &&
		    strcmp(service, "cpu") != 0)
			usage();
		argv = boot_argv(service, argc, argv);
		argc += 4;
	}
	if (argc < 1)
		usage();

	/* Plan 9 processes do not wait for Linux children; the server keeps
	 * waits. */
	(void)signal(SIGCHLD, SIG_IGN);

	char *sock = sock_path(sock_arg);
	if (sock == NULL)
		err(1, "strdup");
	connect_proc(&proc, sock);
	free(sock);
	load_fd(open_binary(&proc, argv[0]), argv[0], &l);
	/* argv[0] is the last path element, as rc gives it. */
	const char *slash = strrchr(argv[0], '/');
	argv[0] = slash != NULL ? (char *)slash + 1 : argv[0];
	init_proc(&proc, &l, trace, argv);

	uint8_t *stk;
	uint64_t sp;
	uint64_t tos;
	r = p9emu_stack_map(&stk);
	if (r < 0)
		fail(r, "map stack");
	r = p9emu_stack_build(stk, P9_STKSIZE, argv, proc.pid, &sp, &tos);
	if (r < 0)
		fail(r, "build stack");
	/* The title overwrites the strings of argv: set it after the stack. */
	p9emu_title_init();
	p9emu_title_set(argv);
	p9emu_run(&proc, l.entry, sp, tos);
}
