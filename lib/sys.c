// SPDX-License-Identifier: ISC
/*
 * Plan 9 syscalls, run in the emulated process. Plan 9 fds are host fds,
 * and names are host paths: there is no namespace yet.
 */
#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/p9emu.h"
#include "banned.h"

/* Syscall numbers from /sys/src/libc/9syscall/sys.h. */
enum {
	SYS_ERRSTR_OLD = 1,
	SYS_CHDIR = 3,
	SYS_CLOSE = 4,
	SYS_DUP = 5,
	SYS_ALARM = 6,
	SYS_EXITS = 8,
	SYS_OPEN = 14,
	SYS_SLEEP = 17,
	SYS_RFORK = 19,
	SYS_CREATE = 22,
	SYS_FD2PATH = 23,
	SYS_BRK = 24,
	SYS_REMOVE = 25,
	SYS_NOTIFY = 28,
	SYS_SEEK = 39,
	SYS_ERRSTR = 41,
	SYS_STAT = 42,
	SYS_FSTAT = 43,
	SYS_PREAD = 50,
	SYS_PWRITE = 51,
	SYS_NSEC = 53,
	NSYS,
};

#define RFPROC 16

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

static int64_t
fail_errno(struct p9emu_proc *p, int e)
{
	return fail_str(p, p9emu_errno_str(e));
}

static int64_t
host_result(struct p9emu_proc *p, int64_t r)
{
	return r < 0 ? fail_errno(p, errno) : r;
}

const char *
p9emu_errno_str(int e)
{
	switch (e) {
	case ENOENT:
		return "file does not exist";
	case EACCES:
	case EPERM:
		return "permission denied";
	case EEXIST:
		return "file already exists";
	case EISDIR:
		return "file is a directory";
	case ENOTDIR:
		return "not a directory";
	case EBADF:
		return "fd out of range or not open";
	case ENOTEMPTY:
		return "directory not empty";
	case ENOSPC:
		return "file system full";
	case EINVAL:
		return "bad arg in system call";
	case EPIPE:
		return "i/o on hungup channel";
	case EINTR:
		return "interrupted";
	case ENOMEM:
		return "virtual memory allocation failed";
	case ENAMETOOLONG:
		return "file name too long";
	default:
		return strerror(e);
	}
}

/* Plan 9 open mode to Linux open flags, or -1 for a bad mode. */
static int
open_flags(int32_t mode)
{
	static const int acc[] = {O_RDONLY, O_WRONLY, O_RDWR, O_RDONLY};
	const int32_t known = 3 | P9_OTRUNC | P9_OCEXEC | P9_ORCLOSE | P9_OEXCL;

	if ((mode & ~known) != 0)
		return -1;
	/* O_CLOEXEC only on OCEXEC: Plan 9 fds stay open across exec. */
	int f = acc[mode & 3];
	if (mode & P9_OTRUNC)
		f |= O_TRUNC;
	if (mode & P9_OCEXEC)
		f |= O_CLOEXEC;
	if (mode & P9_OEXCL)
		f |= O_EXCL;
	/* TODO: ORCLOSE. */
	return f;
}

static int64_t
sys_open(struct p9emu_proc *p, const uint64_t *a)
{
	const int f = open_flags(arg_int(a[1]));

	if (f < 0)
		return fail_errno(p, EINVAL);
	return host_result(p, open(arg_ptr(a[0]), f));
}

static int64_t
sys_create(struct p9emu_proc *p, const uint64_t *a)
{
	const char *name = arg_ptr(a[0]);
	const int f = open_flags(arg_int(a[1]));
	const uint32_t perm = (uint32_t)a[2];

	if (f < 0)
		return fail_errno(p, EINVAL);
	if (perm & P9_DMDIR) {
		if (mkdir(name, perm & 0777) < 0)
			return fail_errno(p, errno);
		return host_result(p, open(name, O_RDONLY | O_DIRECTORY));
	}
	return host_result(p, open(name, f | O_CREAT | O_TRUNC, perm & 0777));
}

static int64_t
sys_close(struct p9emu_proc *p, const uint64_t *a)
{
	return host_result(p, close(arg_int(a[0])));
}

static int64_t
sys_dup(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t oldfd = arg_int(a[0]);
	const int32_t newfd = arg_int(a[1]);

	if (newfd == -1)
		return host_result(p, dup(oldfd));
	return host_result(p, dup2(oldfd, newfd));
}

static int64_t
sys_pread(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t fd = arg_int(a[0]);
	const int32_t n = arg_int(a[2]);
	const int64_t off = (int64_t)a[3];

	if (n < 0 || off < -1)
		return fail_errno(p, EINVAL);
	if (off == -1)
		return host_result(p, read(fd, arg_ptr(a[1]), (size_t)n));
	return host_result(p, pread(fd, arg_ptr(a[1]), (size_t)n, off));
}

static int64_t
sys_pwrite(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t fd = arg_int(a[0]);
	const int32_t n = arg_int(a[2]);
	const int64_t off = (int64_t)a[3];

	if (n < 0 || off < -1)
		return fail_errno(p, EINVAL);
	if (off == -1)
		return host_result(p, write(fd, arg_ptr(a[1]), (size_t)n));
	return host_result(p, pwrite(fd, arg_ptr(a[1]), (size_t)n, off));
}

/* seek(vlong *ret, int fd, vlong off, int type), from the libc _seek stub. */
static int64_t
sys_seek(struct p9emu_proc *p, const uint64_t *a)
{
	static const int whence[] = {SEEK_SET, SEEK_CUR, SEEK_END};
	const int32_t type = arg_int(a[3]);

	if (type < 0 || type > 2)
		return fail_errno(p, EINVAL);
	const off_t r = lseek(arg_int(a[1]), (off_t)a[2], whence[type]);
	if (r < 0)
		return fail_errno(p, errno);
	const int64_t v = r;
	memcpy(arg_ptr(a[0]), &v, sizeof(v));
	return 0;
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

static int64_t
sys_exits(struct p9emu_proc *p, const uint64_t *a)
{
	const char *msg = arg_ptr(a[0]);

	if (msg == NULL || msg[0] == '\0')
		exit(0);
	if (p->trace_fd >= 0)
		p9emu_dprintf(p->trace_fd, "p9emu: exits: %s\n", msg);
	exit(1);
}

/* brk_ sets the end of the bss and heap. It never goes below the loaded bss. */
static int64_t
sys_brk(struct p9emu_proc *p, const uint64_t *a)
{
	const uint64_t want = p9emu_pg_round(a[0]);

	if (want < p->bss || want > P9_STKTOP - P9_STKSIZE)
		return fail_errno(p, ENOMEM);
	if (want > p->brk) {
		if (p9emu_map_fixed(p->brk, want - p->brk, PROT_READ | PROT_WRITE,
		                    MAP_PRIVATE | MAP_ANONYMOUS, -1) == NULL)
			return fail_errno(p, errno);
	} else if (want < p->brk) {
		(void)munmap(arg_ptr(want), p->brk - want);
	}
	p->brk = want;
	return 0;
}

static int64_t
sys_chdir(struct p9emu_proc *p, const uint64_t *a)
{
	return host_result(p, chdir(arg_ptr(a[0])));
}

static int64_t
sys_remove(struct p9emu_proc *p, const uint64_t *a)
{
	const char *name = arg_ptr(a[0]);

	if (unlink(name) == 0)
		return 0;
	if (errno != EISDIR)
		return fail_errno(p, errno);
	return host_result(p, rmdir(name));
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
	const struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L};
	(void)nanosleep(&ts, NULL);
	return 0;
}

/* Read the host path of fd into a malloc'd string, or NULL. */
static char *
fd_path(int fd)
{
	char link[64];
	char *buf = malloc(PATH_MAX);

	if (buf == NULL)
		return NULL;
	(void)snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	const ssize_t n = readlink(link, buf, PATH_MAX - 1);
	if (n < 0) {
		free(buf);
		return NULL;
	}
	buf[n] = '\0';
	return buf;
}

static int64_t
sys_fd2path(struct p9emu_proc *p, const uint64_t *a)
{
	char *path = fd_path(arg_int(a[0]));
	const int32_t n = arg_int(a[2]);

	if (path == NULL)
		return fail_errno(p, EBADF);
	if (n > 0)
		(void)strlcpy(arg_ptr(a[1]), path, (size_t)n);
	free(path);
	return 0;
}

/* Last element of path, as in a Plan 9 Dir. Points into path. */
static const char *
path_elem(const char *path)
{
	const char *s = strrchr(path, '/');

	if (s == NULL)
		return path;
	if (s[1] == '\0')
		return s == path ? "/" : "?";
	return s + 1;
}

static const char *
id_name(char *buf, size_t n, unsigned id, unsigned own, const char *own_name)
{
	if (id == own && own_name != NULL)
		return own_name;
	(void)snprintf(buf, n, "%u", id);
	return buf;
}

/* Pack st as a Dir. If it does not fit, return its size in 2 bytes, as Plan 9 does. */
static int64_t
stat_reply(struct p9emu_proc *p, const struct stat *st, const char *name, const uint64_t *a)
{
	uint8_t *buf = arg_ptr(a[1]);
	const int32_t n = arg_int(a[2]);
	char ubuf[16];
	char gbuf[16];

	if (n < (int32_t)P9_BIT16SZ)
		return fail_str(p, "i/o count too small");
	const bool dir = S_ISDIR(st->st_mode);
	const struct p9emu_dir d = {
	    .type = 'M',
	    .dev = (uint32_t)st->st_dev,
	    .qtype = dir ? P9_QTDIR : 0,
	    .qvers = (uint32_t)st->st_mtime,
	    .qpath = st->st_ino,
	    .mode = (st->st_mode & 0777) | (dir ? P9_DMDIR : 0),
	    .atime = (uint32_t)st->st_atime,
	    .mtime = (uint32_t)st->st_mtime,
	    .length = dir ? 0 : (uint64_t)st->st_size,
	    .name = path_elem(name),
	    .uid = id_name(ubuf, sizeof(ubuf), st->st_uid, getuid(), p->user),
	    .gid = id_name(gbuf, sizeof(gbuf), st->st_gid, getgid(), p->group),
	    .muid = id_name(ubuf, sizeof(ubuf), st->st_uid, getuid(), p->user),
	};
	const size_t size = p9emu_dir_size(&d);
	if (size > (size_t)n) {
		buf[0] = (uint8_t)(size - P9_BIT16SZ);
		buf[1] = (uint8_t)((size - P9_BIT16SZ) >> 8);
		return P9_BIT16SZ;
	}
	if (p9emu_dir_pack(&d, buf, (size_t)n) == 0)
		return fail_str(p, "file name too long");
	return (int64_t)size;
}

static int64_t
sys_stat(struct p9emu_proc *p, const uint64_t *a)
{
	const char *name = arg_ptr(a[0]);
	struct stat st;

	if (stat(name, &st) < 0)
		return fail_errno(p, errno);
	return stat_reply(p, &st, name, a);
}

static int64_t
sys_fstat(struct p9emu_proc *p, const uint64_t *a)
{
	const int32_t fd = arg_int(a[0]);
	struct stat st;

	if (fstat(fd, &st) < 0)
		return fail_errno(p, errno);
	char *path = fd_path(fd);
	const int64_t r = stat_reply(p, &st, path != NULL ? path : "?", a);
	free(path);
	return r;
}

/* TODO: fork. Without RFPROC, rfork changes only groups that do not exist yet. */
static int64_t
sys_rfork(struct p9emu_proc *p, const uint64_t *a)
{
	if (arg_int(a[0]) & RFPROC)
		return fail_str(p, "p9emu: rfork RFPROC not implemented");
	return 0;
}

/* TODO: notes. A handler is accepted and never called. */
static int64_t
sys_notify(struct p9emu_proc *p, const uint64_t *a)
{
	(void)p;
	(void)a;
	return 0;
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

static const struct sys_entry systab[NSYS] = {
    [SYS_ERRSTR_OLD] = {"errstr", NULL},
    [SYS_CHDIR] = {"chdir", sys_chdir},
    [SYS_CLOSE] = {"close", sys_close},
    [SYS_DUP] = {"dup", sys_dup},
    [SYS_ALARM] = {"alarm", NULL},
    [SYS_EXITS] = {"exits", sys_exits},
    [SYS_OPEN] = {"open", sys_open},
    [SYS_SLEEP] = {"sleep", sys_sleep},
    [SYS_RFORK] = {"rfork", sys_rfork},
    [SYS_CREATE] = {"create", sys_create},
    [SYS_FD2PATH] = {"fd2path", sys_fd2path},
    [SYS_BRK] = {"brk_", sys_brk},
    [SYS_REMOVE] = {"remove", sys_remove},
    [SYS_NOTIFY] = {"notify", sys_notify},
    [SYS_SEEK] = {"seek", sys_seek},
    [SYS_ERRSTR] = {"errstr", sys_errstr},
    [SYS_STAT] = {"stat", sys_stat},
    [SYS_FSTAT] = {"fstat", sys_fstat},
    [SYS_PREAD] = {"pread", sys_pread},
    [SYS_PWRITE] = {"pwrite", sys_pwrite},
    [SYS_NSEC] = {"nsec", sys_nsec},
};

int64_t
p9emu_syscall(struct p9emu_proc *p, uint64_t nr, const uint64_t *a)
{
	const struct sys_entry *e = nr < NSYS ? &systab[nr] : NULL;
	int64_t r;

	if (e == NULL || e->fn == NULL) {
		char msg[64];
		(void)snprintf(msg, sizeof(msg), "p9emu: syscall %llu not implemented",
		               (unsigned long long)nr);
		r = fail_str(p, msg);
	} else {
		r = e->fn(p, a);
	}
	if (p->trace_fd >= 0) {
		const char *name = e != NULL && e->name != NULL ? e->name : "?";
		p9emu_dprintf(p->trace_fd, "%s(%#llx, %#llx, %#llx, %#llx) = %lld%s%s\n", name,
		              (unsigned long long)a[0], (unsigned long long)a[1],
		              (unsigned long long)a[2], (unsigned long long)a[3], (long long)r,
		              r < 0 ? " " : "", r < 0 ? p->err : "");
	}
	return r;
}
