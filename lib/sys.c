// SPDX-License-Identifier: ISC
/*
 * Plan 9 syscalls. Calls on names, fds and the namespace go to the server.
 * Calls on the process's own memory and time run here.
 */
#include <errno.h>
#include <poll.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/p9emu.h"
#include "lib/wire.h"
#include "banned.h"

/*
 * A handler reads its arguments from a[]. Each argument fills one 8-byte
 * slot. An int or long is 32 bits in the low half of its slot.
 */
typedef int64_t (*sys_fn)(struct p9emu_proc *p, const uint64_t *a);

struct sys_entry {
	const char *name;
	sys_fn fn;
};

static int32_t
arg_int(uint64_t v)
{
	return (int32_t)(uint32_t)v;
}

/* An int argument for the wire: sign-extended to 64 bits. */
static uint64_t
wire_int(uint64_t v)
{
	return (uint64_t)(int64_t)arg_int(v);
}

/* XXX: user pointers are not checked; a bad one faults the emulator. */
static void *
arg_ptr(uint64_t v)
{
	return (void *)v;
}

static int64_t
fail_str(struct p9emu_proc *p, const char *msg)
{
	(void)strlcpy(p->err, msg, sizeof(p->err));
	return -1;
}

/* Length of a user string with its NUL, or 0 if it is too long to send. */
static size_t
str_size(const char *s)
{
	const size_t n = strnlen(s, P9EMU_WIRE_MAXDATA);

	return n < P9EMU_WIRE_MAXDATA ? n + 1 : 0;
}

/* Send a call whose data is one string. */
static int64_t
call_name(struct p9emu_proc *p, uint32_t nr, const uint64_t *a,
          const char *name, void *out, size_t outmax)
{
	const size_t n = str_size(name);

	if (n == 0)
		return fail_str(p, "file name too long");
	return p9emu_remote_call(p, nr, a, name, n, NULL, 0, out, outmax, NULL);
}

static int64_t
sys_open(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[1])};

	return call_name(p, P9_SYS_OPEN, w, arg_ptr(a[0]), NULL, 0);
}

static int64_t
sys_create(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[1]), (uint32_t)a[2]};

	return call_name(p, P9_SYS_CREATE, w, arg_ptr(a[0]), NULL, 0);
}

static int64_t
sys_chdir(struct p9emu_proc *p, const uint64_t *a)
{
	return call_name(p, P9_SYS_CHDIR, NULL, arg_ptr(a[0]), NULL, 0);
}

/* fauth(int fd, char *aname) */
static int64_t
sys_fauth(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0])};

	return call_name(p, P9_SYS_FAUTH, w, arg_ptr(a[1]), NULL, 0);
}

static int64_t
sys_remove(struct p9emu_proc *p, const uint64_t *a)
{
	return call_name(p, P9_SYS_REMOVE, NULL, arg_ptr(a[0]), NULL, 0);
}

static int64_t
sys_stat(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t n = arg_int(a[2]);
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[2])};

	if (n < 0)
		return fail_str(p, "bad arg in system call");
	return call_name(p, P9_SYS_STAT, w, arg_ptr(a[0]), arg_ptr(a[1]),
	                 (size_t)n);
}

static int64_t
sys_fd_call(struct p9emu_proc *p, uint32_t nr, const uint64_t *a, unsigned nint)
{
	uint64_t w[P9EMU_WIRE_NARG] = {0};

	for (unsigned i = 0; i < nint; i++)
		w[i] = wire_int(a[i]);
	return p9emu_remote_call(p, nr, w, NULL, 0, NULL, 0, NULL, 0, NULL);
}

static int64_t
sys_close(struct p9emu_proc *p, const uint64_t *a)
{
	return sys_fd_call(p, P9_SYS_CLOSE, a, 1);
}

static int64_t
sys_dup(struct p9emu_proc *p, const uint64_t *a)
{
	return sys_fd_call(p, P9_SYS_DUP, a, 2);
}

static int64_t
sys_fstat(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t n = arg_int(a[2]);
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0]), wire_int(a[2])};

	if (n < 0)
		return fail_str(p, "bad arg in system call");
	return p9emu_remote_call(p, P9_SYS_FSTAT, w, NULL, 0, NULL, 0,
	                         arg_ptr(a[1]), (size_t)n, NULL);
}

/* A read returns at most P9EMU_WIRE_MAXDATA bytes; Plan 9 allows short reads.
 */
static int64_t
sys_pread(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t n = arg_int(a[2]);
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0]), wire_int(a[2]),
	                                     a[3]};

	if (n < 0)
		return fail_str(p, "bad arg in system call");
	return p9emu_remote_call(p, P9_SYS_PREAD, w, NULL, 0, NULL, 0,
	                         arg_ptr(a[1]), (size_t)n, NULL);
}

/*
 * A large write goes in pieces of P9EMU_WIRE_MAXDATA bytes.
 * XXX: a pipe or a 9p file then sees several writes, not one.
 */
static int64_t
sys_pwrite(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t n = arg_int(a[2]);
	const uint8_t *buf = arg_ptr(a[1]);
	int64_t off = (int64_t)a[3];
	size_t done = 0;

	if (n < 0)
		return fail_str(p, "bad arg in system call");
	/* A large write: the server reads the data, with no socket copy. */
	while (!p->nomem && (size_t)n - done >= P9EMU_WIRE_MINMEM) {
		size_t len = (size_t)n - done;
		if (len > P9EMU_WIRE_MAXMEM)
			len = P9EMU_WIRE_MAXMEM;
		const uint64_t w[P9EMU_WIRE_NARG] = {
		    wire_int(a[0]), (uint64_t)off, (uintptr_t)(buf + done),
		    len};
		const int64_t r =
		    p9emu_remote_call(p, P9EMU_WIRE_PWRITEMEM, w, NULL, 0, NULL,
		                      0, NULL, 0, NULL);
		/* A server older than PWRITEMEM does not know it. */
		if (r < 0 && (strcmp(p->err, P9EMU_WIRE_ENOMEM) == 0 ||
		              strstr(p->err, "not implemented") != NULL)) {
			p->nomem = 1;
			break;
		}
		if (r < 0)
			return r;
		done += (size_t)r;
		if (off != -1)
			off += r;
		if ((size_t)r < len)
			return (int64_t)done;
	}
	if (done == (size_t)n && n > 0)
		return (int64_t)done;
	do {
		size_t len = (size_t)n - done;
		if (len > P9EMU_WIRE_MAXDATA)
			len = P9EMU_WIRE_MAXDATA;
		const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0]),
		                                     (uint64_t)off};
		const int64_t r =
		    p9emu_remote_call(p, P9_SYS_PWRITE, w, buf + done, len,
		                      NULL, 0, NULL, 0, NULL);
		if (r < 0)
			return r;
		done += (size_t)r;
		if (off != -1)
			off += r;
		if ((size_t)r < len)
			break;
	} while (done < (size_t)n);
	return (int64_t)done;
}

/* seek(vlong *ret, int fd, vlong off, int type), from the libc _seek stub. */
static int64_t
sys_seek(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[1]), a[2],
	                                     wire_int(a[3])};
	const int64_t r = p9emu_remote_call(p, P9_SYS_SEEK, w, NULL, 0, NULL, 0,
	                                    NULL, 0, NULL);

	if (r < 0)
		return r;
	memcpy(arg_ptr(a[0]), &r, sizeof(r));
	return 0;
}

static int64_t
sys_wstat(struct p9emu_proc *p, const uint64_t *a)
{
	const char *name = arg_ptr(a[0]);
	const int32_t n = arg_int(a[2]);
	const size_t ns = str_size(name);

	if (n < 0 || ns == 0)
		return fail_str(p, "bad arg in system call");
	return p9emu_remote_call(p, P9_SYS_WSTAT, NULL, name, ns, arg_ptr(a[1]),
	                         (size_t)n, NULL, 0, NULL);
}

static int64_t
sys_fwstat(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t n = arg_int(a[2]);
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0])};

	if (n < 0)
		return fail_str(p, "bad arg in system call");
	return p9emu_remote_call(p, P9_SYS_FWSTAT, w, arg_ptr(a[1]), (size_t)n,
	                         NULL, 0, NULL, 0, NULL);
}

static int64_t
sys_fd2path(struct p9emu_proc *p, const uint64_t *a)
{
	char *buf = arg_ptr(a[1]);
	const int32_t n = arg_int(a[2]);
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0]), wire_int(a[2])};

	if (n <= 0)
		return fail_str(p, "bad arg in system call");
	const int64_t r = p9emu_remote_call(p, P9_SYS_FD2PATH, w, NULL, 0, NULL,
	                                    0, buf, (size_t)n, NULL);
	buf[n - 1] = '\0';
	return r;
}

/* Send two strings. A NULL string goes as an empty one. */
static int64_t
call_two(struct p9emu_proc *p, uint32_t nr, const uint64_t *w, const char *s1,
         const char *s2)
{
	const char *e1 = s1 != NULL ? s1 : "";
	const char *e2 = s2 != NULL ? s2 : "";
	const size_t n1 = str_size(e1);
	const size_t n2 = str_size(e2);

	if (n1 == 0 || n2 == 0)
		return fail_str(p, "file name too long");
	return p9emu_remote_call(p, nr, w, e1, n1, e2, n2, NULL, 0, NULL);
}

static int64_t
sys_bind(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[2])};

	return call_two(p, P9_SYS_BIND, w, arg_ptr(a[0]), arg_ptr(a[1]));
}

/* mount(int fd, int afd, char *old, int flag, char *aname) */
static int64_t
sys_mount(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0]), wire_int(a[1]),
	                                     wire_int(a[3])};

	return call_two(p, P9_SYS_MOUNT, w, arg_ptr(a[2]), arg_ptr(a[4]));
}

/* unmount(char *name, char *old); name can be nil. */
static int64_t
sys_unmount(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {a[0] != 0};

	return call_two(p, P9_SYS_UNMOUNT, w, arg_ptr(a[0]), arg_ptr(a[1]));
}

static int64_t
sys_pipe(struct p9emu_proc *p, const uint64_t *a)
{
	int32_t fd[2];
	size_t len = 0;
	const int64_t r = p9emu_remote_call(p, P9_SYS_PIPE, NULL, NULL, 0, NULL,
	                                    0, fd, sizeof(fd), &len);

	if (r < 0)
		return r;
	if (len != sizeof(fd))
		return fail_str(p, "p9emu: bad pipe reply");
	memcpy(arg_ptr(a[0]), fd, sizeof(fd));
	return r;
}

/* Close the fds from an rfork reply, and the memory copy. */
static void
close_fds(const int *cfd, int copy)
{
	for (int i = 0; i < 2; i++)
		if (cfd[i] >= 0)
			(void)close(cfd[i]);
	if (copy >= 0)
		(void)close(copy);
}

/* Write the Plan 9 pid where getpid(2) reads it. */
static void
set_tos_pid(uint32_t pid)
{
	memcpy(arg_ptr(P9_STKTOP - P9_TOS_SIZE + P9_TOS_PID), &pid,
	       sizeof(pid));
}

/*
 * With RFPROC, the server makes the child process and sends its connection
 * and note socket. The Linux fork gives the child a copy of all memory, as
 * Plan 9 does without RFMEM.
 */
static int64_t
sys_rfork(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[0])};
	int cfd[2] = {-1, -1};

	const int32_t flag = arg_int(a[0]);

	if ((flag & P9_RFPROC) == 0) {
		const int64_t r = sys_fd_call(p, P9_SYS_RFORK, a, 1);
		if (r >= 0 && (flag & P9_RFNOTEG) != 0)
			(void)setpgid(0, 0);
		return r;
	}
	if ((flag & P9_RFMEM) != 0 && p9emu_mem_share(p) < 0)
		return fail_str(p, "no memory for RFMEM");
	/* Without RFMEM, the child gets the shared segments as they are now. */
	const int copy = (flag & P9_RFMEM) == 0 ? p9emu_mem_snapshot(p) : -1;
	if ((flag & P9_RFMEM) == 0 && p->mem_fd >= 0 && copy < 0)
		return fail_str(p, "no memory for rfork");
	const int64_t r = p9emu_remote_call_fd(p, P9_SYS_RFORK, w, NULL, 0,
	                                       NULL, 0, NULL, 0, NULL, cfd, 2);
	if (r < 0 || cfd[0] < 0) {
		close_fds(cfd, copy);
		return r < 0 ? r
		             : fail_str(p,
		                        "p9emu: rfork reply has no connection");
	}
	const int rfmem = (flag & P9_RFMEM) != 0;
	if (rfmem)
		p9emu_mem_fork_begin(p);
	const pid_t k = fork();
	if (k != 0 && rfmem)
		p9emu_mem_fork_end(p, k);
	if (k < 0) {
		close_fds(cfd, copy);
		return fail_str(p, "p9emu: fork failed");
	}
	if (k == 0) {
		(void)close(p->srv_fd);
		p->srv_fd = cfd[0];
		/* A daemon must not keep the host stderr open. */
		if (p->diag_fd >= 0)
			(void)close(p->diag_fd);
		p->diag_fd = -1;
		p->pid = (uint32_t)r;
		p->sessint = 0;
		/* A note group is a Linux process group, so ^C reaches one
		 * group. */
		if ((flag & P9_RFNOTEG) != 0)
			(void)setpgid(0, 0);
		p->nnote = 0;
		p->notified = 0;
		p->noteureg = 0;
		set_tos_pid(p->pid);
		if (p9emu_note_use(p, cfd[1]) < 0)
			_exit(127);
		if (p9emu_mem_use(p, copy) < 0)
			_exit(127);
		p9emu_trap_enable(p);
		p9emu_prof_fork(p);
		return 0;
	}
	close_fds(cfd, copy);
	return r;
}

/* exec(char *name, char *argv[]): returns only on error. */
static int64_t
sys_exec(struct p9emu_proc *p, const uint64_t *a)
{
	return p9emu_exec(p, arg_ptr(a[0]), arg_ptr(a[1]));
}

/* await(char *buf, int n) */
static int64_t
sys_await(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t n = arg_int(a[1]);
	const uint64_t w[P9EMU_WIRE_NARG] = {wire_int(a[1])};

	if (n < 0)
		return fail_str(p, "bad arg in system call");
	return p9emu_remote_call(p, P9_SYS_AWAIT, w, NULL, 0, NULL, 0,
	                         arg_ptr(a[0]), (size_t)n, NULL);
}

/* errstr swaps the process error string and the caller's buffer. */
static int64_t
sys_errstr(struct p9emu_proc *p, const uint64_t *a)
{
	char *buf = arg_ptr(a[0]);
	uint32_t n = (uint32_t)a[1];
	char old[P9_ERRMAX];

	if (n == 0)
		return 0;
	if (n > P9_ERRMAX)
		n = P9_ERRMAX;
	memcpy(old, p->err, sizeof(old));
	const size_t ulen = strnlen(buf, n - 1);
	memcpy(p->err, buf, ulen);
	p->err[ulen] = '\0';
	(void)strlcpy(buf, old, n);
	return 0;
}

/* The server keeps the status for the parent's wait message. */
static int64_t
sys_exits(struct p9emu_proc *p, const uint64_t *a)
{
	p9emu_exits(p, arg_ptr(a[0]));
}

/* brk_ sets the end of the bss and heap. It never goes below the loaded bss. */
static int64_t
sys_brk(struct p9emu_proc *p, const uint64_t *a)
{
	if (p9emu_mem_setbrk(p, p9emu_pg_round(a[0])) < 0)
		return fail_str(p, "virtual memory allocation failed");
	return 0;
}

static int64_t
sys_sleep(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t ms = arg_int(a[0]);

	(void)p;
	if (ms <= 0) {
		(void)sched_yield();
		return 0;
	}
	/* Wait on the note socket too: a note from the server ends the sleep.
	 */
	struct timespec end;
	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	end.tv_sec += ms / 1000;
	end.tv_nsec += (ms % 1000) * 1000000L;
	if (end.tv_nsec >= 1000000000L) {
		end.tv_sec++;
		end.tv_nsec -= 1000000000L;
	}
	for (;;) {
		struct timespec now;
		(void)clock_gettime(CLOCK_MONOTONIC, &now);
		int64_t left = (end.tv_sec - now.tv_sec) * 1000 +
		               (end.tv_nsec - now.tv_nsec) / 1000000;
		if (left <= 0)
			return 0;
		struct pollfd pf = {.fd = p->note_fd, .events = POLLIN};
		const int r = poll(&pf, p->note_fd >= 0 ? 1 : 0,
		                   left > INT32_MAX ? INT32_MAX : (int)left);
		if (r > 0)
			p9emu_note_drain(p);
		if ((r > 0 || (r < 0 && errno == EINTR)) && p->nnote > 0 &&
		    !p->notified)
			return fail_str(p, "interrupted");
	}
}

/* notify(2): the handler gets (Ureg*, char*). */
static int64_t
sys_notify(struct p9emu_proc *p, const uint64_t *a)
{
	p->notify = a[0];
	return 0;
}

static int64_t
sys_noted(struct p9emu_proc *p, const uint64_t *a)
{
	return p9emu_noted(p, p->uc, arg_int(a[0]));
}

/* rendezvous(tag, value): the server matches tags in the Rgrp. */
static int64_t
sys_rendezvous(struct p9emu_proc *p, const uint64_t *a)
{
	uint64_t v = 0;
	size_t n = 0;

	if (p9emu_remote_call(p, P9_SYS_RENDEZVOUS, a, NULL, 0, NULL, 0, &v,
	                      sizeof(v), &n) < 0 ||
	    n != sizeof(v))
		return -1;
	return (int64_t)v;
}

/* semacquire(long *addr, int block); long is 32 bits. */
static int64_t
sys_semacquire(struct p9emu_proc *p, const uint64_t *a)
{
	return p9emu_semacquire(p, arg_ptr(a[0]), arg_int(a[1]), -1);
}

static int64_t
sys_tsemacquire(struct p9emu_proc *p, const uint64_t *a)
{
	return p9emu_semacquire(p, arg_ptr(a[0]), 1, (uint32_t)arg_int(a[1]));
}

static int64_t
sys_semrelease(struct p9emu_proc *p, const uint64_t *a)
{
	return p9emu_semrelease(p, arg_ptr(a[0]), arg_int(a[1]));
}

/* alarm(ms): a note "alarm" after ms. Returns the time left of the last. */
static int64_t
sys_alarm(struct p9emu_proc *p, const uint64_t *a)
{
	return p9emu_alarm(p, (uint32_t)arg_int(a[0]));
}

static int64_t
sys_nsec(struct p9emu_proc *p, const uint64_t *a)
{
	struct timespec ts;

	(void)p;
	(void)a;
	(void)clock_gettime(CLOCK_REALTIME, &ts);
	return ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static const struct sys_entry systab[P9_NSYS] = {
    [P9_SYS_ERRSTR_OLD] = {"errstr", NULL},
    [P9_SYS_BIND] = {"bind", sys_bind},
    [P9_SYS_CHDIR] = {"chdir", sys_chdir},
    [P9_SYS_CLOSE] = {"close", sys_close},
    [P9_SYS_DUP] = {"dup", sys_dup},
    [P9_SYS_ALARM] = {"alarm", sys_alarm},
    [P9_SYS_EXEC] = {"exec", sys_exec},
    [P9_SYS_EXITS] = {"exits", sys_exits},
    [P9_SYS_FAUTH] = {"fauth", sys_fauth},
    [P9_SYS_OPEN] = {"open", sys_open},
    [P9_SYS_SLEEP] = {"sleep", sys_sleep},
    [P9_SYS_RFORK] = {"rfork", sys_rfork},
    [P9_SYS_PIPE] = {"pipe", sys_pipe},
    [P9_SYS_CREATE] = {"create", sys_create},
    [P9_SYS_FD2PATH] = {"fd2path", sys_fd2path},
    [P9_SYS_BRK] = {"brk_", sys_brk},
    [P9_SYS_REMOVE] = {"remove", sys_remove},
    [P9_SYS_NOTIFY] = {"notify", sys_notify},
    [P9_SYS_NOTED] = {"noted", sys_noted},
    [P9_SYS_RENDEZVOUS] = {"rendezvous", sys_rendezvous},
    [P9_SYS_SEMACQUIRE] = {"semacquire", sys_semacquire},
    [P9_SYS_SEMRELEASE] = {"semrelease", sys_semrelease},
    [P9_SYS_TSEMACQUIRE] = {"tsemacquire", sys_tsemacquire},
    [P9_SYS_UNMOUNT] = {"unmount", sys_unmount},
    [P9_SYS_SEEK] = {"seek", sys_seek},
    [P9_SYS_FVERSION] = {"fversion", NULL},
    [P9_SYS_ERRSTR] = {"errstr", sys_errstr},
    [P9_SYS_STAT] = {"stat", sys_stat},
    [P9_SYS_FSTAT] = {"fstat", sys_fstat},
    [P9_SYS_WSTAT] = {"wstat", sys_wstat},
    [P9_SYS_FWSTAT] = {"fwstat", sys_fwstat},
    [P9_SYS_MOUNT] = {"mount", sys_mount},
    [P9_SYS_AWAIT] = {"await", sys_await},
    [P9_SYS_PREAD] = {"pread", sys_pread},
    [P9_SYS_PWRITE] = {"pwrite", sys_pwrite},
    [P9_SYS_NSEC] = {"nsec", sys_nsec},
};

const char *
p9emu_sysname(uint64_t nr)
{
	return nr < P9_NSYS ? systab[nr].name : NULL;
}

int64_t
p9emu_syscall(struct p9emu_proc *p, uint64_t nr, const uint64_t *a)
{
	const struct sys_entry *e = nr < P9_NSYS ? &systab[nr] : NULL;
	int64_t r;

	if (e == NULL || e->fn == NULL) {
		char msg[64];
		(void)snprintf(msg, sizeof(msg),
		               "p9emu: syscall %llu not implemented",
		               (unsigned long long)nr);
		r = fail_str(p, msg);
	} else {
		r = e->fn(p, a);
	}
	if (p->trace_fd >= 0) {
		const char *name = e != NULL && e->name != NULL ? e->name : "?";
		p9emu_dprintf(
		    p->trace_fd, "%s(%#llx, %#llx, %#llx, %#llx) = %lld%s%s\n",
		    name, (unsigned long long)a[0], (unsigned long long)a[1],
		    (unsigned long long)a[2], (unsigned long long)a[3],
		    (long long)r, r < 0 ? " " : "", r < 0 ? p->err : "");
	}
	return r;
}
