// SPDX-License-Identifier: ISC
/*
 * Plan 9 memory between processes. rfork with RFMEM shares data, bss and
 * heap; the stack stays private. The first RFMEM moves these segments to
 * a shared memfd, and a fork without RFMEM copies them to a new one.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "lib/p9emu.h"
#include "lib/sock.h"
#include "banned.h"

/* The segments can grow to the stack. One more page holds the brk. */
#define HEAP_TOP (P9_STKTOP - P9_STKSIZE)

/*
 * The shared page: the brk, a lock, and the Linux pids of the processes
 * that share the memfd. A fork without RFMEM stops them while it copies.
 */
enum { NMEMBER = (P9_PGSIZE - 16) / 4 };
struct shpage {
	uint64_t brk;
	int32_t lock; /* the Linux pid that holds it, or 0 */
	int32_t pad;
	int32_t pid[NMEMBER];
};
_Static_assert(sizeof(struct shpage) <= P9_PGSIZE, "the shared page");

static long futex(int32_t *addr, int op, int32_t val,
                  const struct timespec *ts);

static struct shpage *
shpage(const struct p9emu_proc *p)
{
	return (struct shpage *)(uintptr_t)p->shbrk;
}

static void
group_lock(struct shpage *s)
{
	const int32_t me = getpid();

	for (;;) {
		int32_t h = 0;
		if (__atomic_compare_exchange_n(&s->lock, &h, me, 0,
		                                __ATOMIC_SEQ_CST,
		                                __ATOMIC_SEQ_CST))
			return;
		/* A holder that died leaves the lock free. */
		if (kill(h, 0) < 0 && errno == ESRCH) {
			(void)__atomic_compare_exchange_n(&s->lock, &h, 0, 0,
			                                  __ATOMIC_SEQ_CST,
			                                  __ATOMIC_SEQ_CST);
			continue;
		}
		const struct timespec ts = {.tv_sec = 0, .tv_nsec = 10000000};
		(void)futex(&s->lock, FUTEX_WAIT, h, &ts);
	}
}

static void
group_unlock(struct shpage *s)
{
	__atomic_store_n(&s->lock, 0, __ATOMIC_SEQ_CST);
	(void)futex(&s->lock, FUTEX_WAKE, INT_MAX, NULL);
}

/* Replace pid old with new in one slot. Returns 0 if no slot has old. */
static int
member_swap(struct shpage *s, int32_t old, int32_t new)
{
	for (int i = 0; i < NMEMBER; i++) {
		int32_t v = old;
		if (__atomic_compare_exchange_n(&s->pid[i], &v, new, 0,
		                                __ATOMIC_SEQ_CST,
		                                __ATOMIC_SEQ_CST))
			return 1;
	}
	return 0;
}

static void
member_add(struct shpage *s, int32_t pid)
{
	for (int i = 0; i < NMEMBER; i++)
		if (__atomic_load_n(&s->pid[i], __ATOMIC_SEQ_CST) == pid)
			return;
	if (member_swap(s, 0, pid))
		return;
	/* Full: drop the processes that exited, then try again. */
	for (int i = 0; i < NMEMBER; i++) {
		int32_t v = __atomic_load_n(&s->pid[i], __ATOMIC_SEQ_CST);
		if (v != 0 && kill(v, 0) < 0 && errno == ESRCH)
			(void)__atomic_compare_exchange_n(&s->pid[i], &v, 0, 0,
			                                  __ATOMIC_SEQ_CST,
			                                  __ATOMIC_SEQ_CST);
	}
	(void)member_swap(s, 0, pid);
}

/* The state letter in /proc/pid/stat, or 0 if the process is gone. */
static char
proc_state(pid_t pid)
{
	char path[64], buf[512];

	(void)snprintf(path, sizeof(path), "/proc/%d/stat", pid);
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	const ssize_t n = read(fd, buf, sizeof(buf) - 1);
	(void)close(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';
	const char *e = strrchr(buf, ')');
	return e != NULL && e[1] == ' ' ? e[2] : 0;
}

/* Does pid map the memfd with inode ino? A pid can be used again. */
static int
maps_memfd(pid_t pid, uint64_t ino)
{
	char path[64], want[32], buf[1024];

	(void)snprintf(path, sizeof(path), "/proc/%d/maps", pid);
	const int w =
	    snprintf(want, sizeof(want), " %llu ", (unsigned long long)ino);
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	size_t have = 0;
	int found = 0;
	for (;;) {
		const ssize_t n = read(fd, buf + have, sizeof(buf) - 1 - have);
		if (n <= 0)
			break;
		have += (size_t)n;
		buf[have] = '\0';
		if (strstr(buf, want) != NULL) {
			found = 1;
			break;
		}
		/* Keep the end: a match can cross two reads. */
		const size_t keep = (size_t)w - 1;
		if (have > keep) {
			memmove(buf, buf + have - keep, keep);
			have = keep;
		}
	}
	(void)close(fd);
	return found;
}

static int
is_stopped(char st)
{
	return st == 0 || st == 'T' || st == 't' || st == 'Z' || st == 'X';
}

/*
 * Stop the other processes of the group, as 9front's fork makes them
 * fault before they write. Returns the number put in stopped.
 */
static int
freeze(const struct p9emu_proc *p, struct shpage *s, pid_t *stopped)
{
	struct stat st;
	const pid_t me = getpid();
	int n = 0;

	if (fstat(p->mem_fd, &st) < 0)
		return 0;
	for (int i = 0; i < NMEMBER; i++) {
		const int32_t pid =
		    __atomic_load_n(&s->pid[i], __ATOMIC_SEQ_CST);
		if (pid == 0 || pid == me)
			continue;
		const char c = proc_state(pid);
		if (c == 0 || c == 'Z' || c == 'X' ||
		    !maps_memfd(pid, st.st_ino)) {
			(void)member_swap(s, pid, 0);
			continue;
		}
		/* A process stopped by others stays stopped. */
		if (c == 'T' || c == 't')
			continue;
		if (kill(pid, SIGSTOP) == 0)
			stopped[n++] = pid;
	}
	/* kill only sends the signal: wait up to 1 s for each stop. */
	for (int i = 0; i < n; i++)
		for (int t = 0;
		     t < 10000 && !is_stopped(proc_state(stopped[i])); t++) {
			const struct timespec ts = {.tv_sec = 0,
			                            .tv_nsec = 100000};
			(void)nanosleep(&ts, NULL);
		}
	return n;
}

static void
thaw(const pid_t *stopped, int n)
{
	for (int i = 0; i < n; i++)
		(void)kill(stopped[i], SIGCONT);
}

uint64_t
p9emu_mem_brk(const struct p9emu_proc *p)
{
	return p->shbrk != NULL ? *p->shbrk : p->brk;
}

/* A memfd with a copy of the segments up to brk, and the brk page. */
static int
snapshot(const struct p9emu_proc *p)
{
	const uint64_t brk = p9emu_mem_brk(p);
	const size_t all = HEAP_TOP - p->data;

	const int fd = p9emu_memfd("p9emu-mem");
	if (fd < 0)
		return fd;
	if (ftruncate(fd, (off_t)(all + P9_PGSIZE)) < 0 ||
	    p9emu_fd_pwrite_all(fd, (const void *)p->data, brk - p->data, 0) <
	        0 ||
	    p9emu_fd_pwrite_all(fd, &brk, sizeof(brk), (off_t)all) < 0) {
		const int e = -errno;
		(void)close(fd);
		return e;
	}
	return fd;
}

/*
 * Map memfd fd at the segments. Above brk, take the free space up to the
 * stack, or replace the mapping of the old memfd.
 */
static int
map_memfd(struct p9emu_proc *p, int fd)
{
	const size_t all = HEAP_TOP - p->data;
	uint64_t brk;

	if (pread(fd, &brk, sizeof(brk), (off_t)all) != (ssize_t)sizeof(brk))
		return -EIO;
	const size_t used = brk - p->data;
	volatile uint64_t *sb = mmap(NULL, P9_PGSIZE, PROT_READ | PROT_WRITE,
	                             MAP_SHARED, fd, (off_t)all);
	if (sb == MAP_FAILED)
		return -errno;
	const int up = p->mem_fd >= 0 ? MAP_FIXED : MAP_FIXED_NOREPLACE;
	if (mmap((void *)p->data, used, PROT_READ | PROT_WRITE,
	         MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED ||
	    (all > used &&
	     mmap((void *)brk, all - used, PROT_READ | PROT_WRITE,
	          MAP_SHARED | up, fd, (off_t)used) == MAP_FAILED)) {
		const int e = -errno;
		(void)munmap((void *)sb, P9_PGSIZE);
		return e;
	}
	if (p->mem_fd >= 0)
		(void)close(p->mem_fd);
	if (p->shbrk != NULL)
		(void)munmap((void *)p->shbrk, P9_PGSIZE);
	p->mem_fd = fd;
	p->shbrk = sb;
	p->brk = brk;
	member_add(shpage(p), getpid());
	return 0;
}

int
p9emu_mem_share(struct p9emu_proc *p)
{
	if (p->mem_fd >= 0)
		return 0;
	const int fd = snapshot(p);
	if (fd < 0)
		return fd;
	const int r = map_memfd(p, fd);
	if (r < 0)
		(void)close(fd);
	return r;
}

/*
 * Before a fork without RFMEM: a copy of shared segments, made now, while
 * the parent still owns them. Returns -1 if the memory is private.
 */
int
p9emu_mem_snapshot(const struct p9emu_proc *p)
{
	static pid_t stopped[NMEMBER];

	if (p->mem_fd < 0)
		return -1;
	struct shpage *s = shpage(p);
	group_lock(s);
	const int n = freeze(p, s, stopped);
	const int fd = snapshot(p);
	thaw(stopped, n);
	group_unlock(s);
	return fd;
}

/*
 * Around the Linux fork of an RFMEM child: the child joins the group
 * before a snapshot can run, so a snapshot stops it too.
 */
void
p9emu_mem_fork_begin(const struct p9emu_proc *p)
{
	if (p->shbrk != NULL)
		group_lock(shpage(p));
}

void
p9emu_mem_fork_end(const struct p9emu_proc *p, pid_t child)
{
	if (p->shbrk == NULL)
		return;
	if (child > 0)
		member_add(shpage(p), child);
	group_unlock(shpage(p));
}

/* In the child: map the copy from p9emu_mem_snapshot. */
int
p9emu_mem_use(struct p9emu_proc *p, int fd)
{
	return fd < 0 ? 0 : map_memfd(p, fd);
}

int
p9emu_mem_setbrk(struct p9emu_proc *p, uint64_t want)
{
	const uint64_t brk = p9emu_mem_brk(p);

	if (want < p->bss || want > HEAP_TOP)
		return -ENOMEM;
	if (p->shbrk != NULL) {
		/* The memfd covers all of the space up to the stack. */
		*p->shbrk = want;
		p->brk = want;
		return 0;
	}
	if (want > brk) {
		if (p9emu_map_fixed(brk, want - brk, PROT_READ | PROT_WRITE,
		                    MAP_PRIVATE | MAP_ANONYMOUS, -1) == NULL)
			return -ENOMEM;
	} else if (want < brk) {
		(void)munmap((void *)want, brk - want);
	}
	p->brk = want;
	return 0;
}

static long
futex(int32_t *addr, int op, int32_t val, const struct timespec *ts)
{
	return syscall(SYS_futex, addr, op, val, ts, NULL, 0);
}

/*
 * semacquire(2) with Linux futexes, which also work between processes on
 * shared memory. ms < 0 waits without a limit. A wait wakes every 100 ms
 * to read the note socket, because SIGIO is blocked in the SIGSYS handler.
 */
int64_t
p9emu_semacquire(struct p9emu_proc *p, int32_t *addr, int block, int64_t ms)
{
	struct timespec end;

	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	if (ms >= 0) {
		end.tv_sec += ms / 1000;
		end.tv_nsec += (ms % 1000) * 1000000L;
		if (end.tv_nsec >= 1000000000L) {
			end.tv_sec++;
			end.tv_nsec -= 1000000000L;
		}
	}
	for (;;) {
		int32_t v = __atomic_load_n(addr, __ATOMIC_SEQ_CST);
		while (v > 0)
			if (__atomic_compare_exchange_n(addr, &v, v - 1, 0,
			                                __ATOMIC_SEQ_CST,
			                                __ATOMIC_SEQ_CST))
				return 1;
		if (!block)
			return 0;
		int64_t wait = 100;
		if (ms >= 0) {
			struct timespec now;
			(void)clock_gettime(CLOCK_MONOTONIC, &now);
			const int64_t left =
			    (end.tv_sec - now.tv_sec) * 1000 +
			    (end.tv_nsec - now.tv_nsec) / 1000000;
			if (left <= 0)
				return 0;
			if (left < wait)
				wait = left;
		}
		const struct timespec ts = {.tv_sec = 0,
		                            .tv_nsec = wait * 1000000L};
		(void)futex(addr, FUTEX_WAIT, v, &ts);
		if (p->note_fd >= 0)
			p9emu_note_drain(p);
		if (p->nnote > 0 && !p->notified) {
			(void)strlcpy(p->err, "interrupted", sizeof(p->err));
			return -1;
		}
	}
}

int64_t
p9emu_semrelease(struct p9emu_proc *p, int32_t *addr, int32_t count)
{
	(void)p;
	const int32_t v = __atomic_add_fetch(addr, count, __ATOMIC_SEQ_CST);
	(void)futex(addr, FUTEX_WAKE, count < 1 ? 1 : count, NULL);
	return v;
}
