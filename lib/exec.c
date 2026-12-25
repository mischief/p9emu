// SPDX-License-Identifier: ISC
/*
 * Plan 9 exec. The server resolves the name in the process's namespace
 * and sends the file as a memfd. The client maps it in place of the old
 * image, in the same Linux process, so the Plan 9 process stays the same.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include "lib/arch.h"
#include "lib/p9emu.h"
#include "lib/wire.h"
#include "banned.h"

#define MAXARGS 4096u
#define MAXINTERP 4u /* #! lines in a row */
#define SHEBANG_MAX 512u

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
int
p9emu_exec_open(struct p9emu_proc *p, const char *name)
{
	const size_t n = strnlen(name, P9EMU_WIRE_MAXDATA);
	int fd = -1;

	if (n >= P9EMU_WIRE_MAXDATA)
		return (int)fail(p, "file name too long");
	if (p9emu_remote_call_fd(p, P9_SYS_EXEC, NULL, name, n + 1, NULL, 0,
	                         NULL, 0, NULL, &fd, 1) < 0)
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

/* Copy the arguments out of Plan 9 memory, which exec unmaps. */
static char **
copy_args(const struct args *av)
{
	size_t len = 0;

	for (size_t i = 0; i < av->n; i++)
		len += strlen(av->v[i]) + 1;
	char **v = malloc((av->n + 1) * sizeof(*v) + len);
	if (v == NULL)
		return NULL;
	char *s = (char *)(v + av->n + 1);
	for (size_t i = 0; i < av->n; i++) {
		const size_t k = strlen(av->v[i]) + 1;
		memcpy(s, av->v[i], k);
		v[i] = s;
		s += k;
	}
	v[av->n] = NULL;
	return v;
}

/* Drop the old image: text, data, heap, RFMEM memory and stack. */
static void
unmap_image(struct p9emu_proc *p)
{
	p9emu_prof_stop(p);
	(void)munmap((void *)P9_UTZERO, P9_STKTOP - P9_UTZERO);
	if (p->shbrk != NULL)
		(void)munmap((void *)p->shbrk, P9_PGSIZE);
	if (p->mem_fd >= 0)
		(void)close(p->mem_fd);
	p->shbrk = NULL;
	p->mem_fd = -1;
}

/* After the old image is gone, a failure ends the process. */
static _Noreturn void
load_fail(struct p9emu_proc *p, const char *what, int r)
{
	char msg[P9_ERRMAX];

	(void)snprintf(msg, sizeof(msg), "exec: %s: %s", what, strerror(-r));
	p9emu_exits(p, msg);
}

/*
 * Replace the image in this Linux process. exec runs in the SIGSYS
 * handler: the return from the handler starts the new program.
 */
static int64_t
exec_here(struct p9emu_proc *p, int fd, const struct p9emu_aout *a,
          const struct p9emu_layout *l, const struct args *av)
{
	char **argv = copy_args(av);
	uint8_t *stk;
	uint64_t sp, tos;

	if (argv == NULL)
		p9emu_exits(p, "exec: out of memory");
	unmap_image(p);
	p->brk = l->ebss;
	p->bss = l->ebss;
	p->text_end = l->text_end;
	p->data = l->adata;
	p->notify = 0;
	p->notified = 0;
	p->noteureg = 0;
	p->nnote = 0;
	p->lastnote[0] = '\0';
	p->err[0] = '\0';
	int r = p9emu_load(fd, a, l);
	if (r < 0)
		load_fail(p, "load", r);
	if ((r = p9emu_stack_map(&stk)) < 0)
		load_fail(p, "map stack", r);
	r = p9emu_stack_build(stk, P9_STKSIZE, argv, p->pid, &sp, &tos);
	if (r < 0)
		load_fail(p, "build stack", r);
	(void)close(fd);
	p9emu_title_set(argv);
	free(argv);
	p9emu_trap_enable(p);
	arch_exec_regs(p->uc, l->entry, sp, tos);
	p->regs_set = 1;
	return 0;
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
		fd = p9emu_exec_open(p, name);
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
	return exec_here(p, fd, &a, &l, &av);
}
