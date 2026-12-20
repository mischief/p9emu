// SPDX-License-Identifier: ISC
/*
 * Plan 9 exec. The server resolves the name in the process's namespace
 * and sends the file as a memfd. The client then execs p9emu on it, and
 * keeps the server connection, so the Plan 9 process stays the same.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <unistd.h>

#include "lib/p9emu.h"
#include "lib/wire.h"
#include "banned.h"

#define MAXARGS 4096u
#define MAXINTERP 4u /* #! lines in a row */
#define SHEBANG_MAX 512u

extern char **environ;

struct args {
	const char *v[MAXARGS + 1];
	size_t n;
};

static int64_t
fail(struct p9emu_proc *p, const char *msg)
{
	(void)strlcpy(p->err, msg, sizeof(p->err));
	return -1;
}

/* Ask the server for the file. Returns a memfd, or -1 with p->err set. */
static int
exec_open(struct p9emu_proc *p, const char *name)
{
	const size_t n = strnlen(name, P9EMU_WIRE_MAXDATA);
	int fd = -1;

	if (n >= P9EMU_WIRE_MAXDATA)
		return (int)fail(p, "file name too long");
	if (p9emu_remote_call_fd(p, P9_SYS_EXEC, NULL, name, n + 1, NULL, 0,
	                         NULL, 0, NULL, &fd) < 0)
		return -1;
	if (fd < 0)
		return (int)fail(p, "p9emu: exec reply has no file");
	return fd;
}

/*
 * A #! line: put the interpreter and its arguments before the script name,
 * as sysexec does. Words point into line, which the caller keeps.
 */
static int64_t
shebang(struct p9emu_proc *p, char *line, const char *name, struct args *av)
{
	static struct args nv;
	char *save = NULL;

	nv.n = 0;
	char *nl = strchr(line, '\n');
	if (nl == NULL)
		return fail(p, "exec header invalid");
	*nl = '\0';
	for (char *w = strtok_r(line + 2, " \t", &save); w != NULL;
	     w = strtok_r(NULL, " \t", &save)) {
		if (nv.n >= MAXARGS)
			return fail(p, "too many arguments");
		nv.v[nv.n++] = w;
	}
	if (nv.n == 0)
		return fail(p, "exec header invalid");
	if (nv.n + av->n >= MAXARGS)
		return fail(p, "too many arguments");
	nv.v[nv.n++] = name;
	for (size_t i = 1; i < av->n; i++)
		nv.v[nv.n++] = av->v[i];
	*av = nv;
	return 0;
}

/* Make fd survive execve, and put its number in buf. */
static int
pass_fd(int fd, char *buf, size_t n)
{
	const int fl = fcntl(fd, F_GETFD);

	if (fl < 0 || fcntl(fd, F_SETFD, fl & ~FD_CLOEXEC) < 0)
		return -1;
	(void)snprintf(buf, n, "%d", fd);
	return 0;
}

static _Noreturn void
exec_self(struct p9emu_proc *p, int fd, const struct args *av)
{
	static const char *hv[MAXARGS + 16];
	char sfd[16];
	char snote[16];
	char sbin[16];
	char spid[16];
	size_t n = 0;

	if (pass_fd(fd, sbin, sizeof(sbin)) < 0 ||
	    pass_fd(p->srv_fd, sfd, sizeof(sfd)) < 0 ||
	    pass_fd(p->note_fd, snote, sizeof(snote)) < 0)
		_exit(127);
	(void)snprintf(spid, sizeof(spid), "%u", p->pid);
	hv[n++] = "p9emu";
	hv[n++] = "-x";
	hv[n++] = sbin;
	hv[n++] = "-c";
	hv[n++] = sfd;
	hv[n++] = "-n";
	hv[n++] = snote;
	hv[n++] = "-p";
	hv[n++] = spid;
	if (p->trace_fd >= 0)
		hv[n++] = "-t";
	hv[n++] = "--";
	for (size_t i = 0; i < av->n; i++)
		hv[n++] = av->v[i];
	hv[n] = NULL;
	/* The real path keeps the process name p9emu. */
	static char self[4096];
	const ssize_t sn = readlink("/proc/self/exe", self, sizeof(self) - 1);
	if (sn > 0) {
		self[sn] = '\0';
		(void)execve(self, (char *const *)hv, environ);
	}
	(void)execve("/proc/self/exe", (char *const *)hv, environ);
	_exit(127);
}

/* Tell the server the binary name and the args, for /proc. */
int64_t
p9emu_exec_commit(struct p9emu_proc *p, const char *name, char *const *argv)
{
	static char buf[P9EMU_WIRE_MAXDATA];
	size_t n = strlen(name) + 1;

	if (n > sizeof(buf))
		return fail(p, "file name too long");
	memcpy(buf, name, n);
	for (size_t i = 0; argv[i] != NULL; i++) {
		const size_t k = strlen(argv[i]) + 1;
		if (n + k > sizeof(buf))
			break;
		memcpy(buf + n, argv[i], k);
		n += k;
	}
	return p9emu_remote_call(p, P9EMU_WIRE_EXECCOMMIT, NULL, buf, n, NULL,
	                         0, NULL, 0, NULL);
}

int64_t
p9emu_exec(struct p9emu_proc *p, const char *name, char *const *argv)
{
	static struct args av;
	static char line[MAXINTERP][SHEBANG_MAX];
	uint8_t hdr[P9_HDRSZ];
	struct p9emu_aout a;
	struct p9emu_layout l;
	int fd = -1;

	av.n = 0;
	for (; argv[av.n] != NULL; av.n++)
		if (av.n >= MAXARGS)
			return fail(p, "too many arguments");
	memcpy(av.v, argv, av.n * sizeof(*argv));
	if (av.n == 0)
		return fail(p, "bad arg in system call");

	for (unsigned depth = 0;; depth++) {
		fd = exec_open(p, name);
		if (fd < 0)
			return -1;
		const ssize_t n =
		    pread(fd, line[depth % MAXINTERP], SHEBANG_MAX - 1, 0);
		if (n < 2) {
			(void)close(fd);
			return fail(p, "exec header invalid");
		}
		char *ln = line[depth % MAXINTERP];
		ln[n] = '\0';
		if (ln[0] != '#' || ln[1] != '!')
			break;
		(void)close(fd);
		if (depth + 1 >= MAXINTERP)
			return fail(p, "exec header invalid");
		if (shebang(p, ln, name, &av) < 0)
			return -1;
		name = av.v[0];
	}

	if (pread(fd, hdr, sizeof(hdr), 0) != (ssize_t)sizeof(hdr) ||
	    p9emu_aout_parse(hdr, sizeof(hdr), &a) < 0 ||
	    p9emu_aout_layout(&a, &l) < 0) {
		(void)close(fd);
		return fail(p, "exec header invalid");
	}
	av.v[av.n] = NULL;
	if (p9emu_exec_commit(p, name, (char *const *)av.v) < 0) {
		(void)close(fd);
		return -1;
	}
	exec_self(p, fd, &av);
}
