// SPDX-License-Identifier: ISC
/*
 * Plan 9 memory between processes. rfork with RFMEM shares data, bss and
 * heap; the stack stays private. The first RFMEM moves these segments to
 * a shared memfd, and a fork without RFMEM copies them to a new one.
 */
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "lib/p9emu.h"
#include "lib/sock.h"
#include "banned.h"

/* The segments can grow to the stack. One more page holds the brk. */
#define HEAP_TOP (P9_STKTOP - P9_STKSIZE)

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
	    (all > used && mmap((void *)brk, all - used, PROT_READ | PROT_WRITE,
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
	return p->mem_fd < 0 ? -1 : snapshot(p);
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
			const int64_t left = (end.tv_sec - now.tv_sec) * 1000 +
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
	const int32_t v =
	    __atomic_add_fetch(addr, count, __ATOMIC_SEQ_CST);
	(void)futex(addr, FUTEX_WAKE, count < 1 ? 1 : count, NULL);
	return v;
}
