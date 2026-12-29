// SPDX-License-Identifier: ISC
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <stdio.h>
#include <stdlib.h>

#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>

#include "include/useful.h"
#include "lib/hostproc.h"
#include "lib/p9emu.h"
#include "banned.h"

static int
open_proc(int pid, const char *file, int flags)
{
	char path[64];

	(void)snprintf(path, sizeof(path), "/proc/%d/%s", pid, file);
	const int fd = open(path, flags | O_CLOEXEC);
	return fd < 0 ? -errno : fd;
}

static int64_t
mem_io(int pid, uint64_t addr, void *buf, size_t n, int write)
{
	if (pid <= 0)
		return -ESRCH;
	const int fd = open_proc(pid, "mem", write ? O_RDWR : O_RDONLY);
	if (fd < 0)
		return fd;
	const ssize_t r = write ? pwrite(fd, buf, n, (off_t)addr)
	                        : pread(fd, buf, n, (off_t)addr);
	const int err = errno;
	(void)close(fd);
	return r < 0 ? -err : r;
}

int64_t
p9emu_host_mem(int pid, uint64_t addr, void *buf, size_t n, int write)
{
	ASSERT_RETURN(buf != NULL, -EINVAL);

	if (addr < P9_UTZERO || addr >= P9_STKTOP)
		return -EFAULT;
	if (n > P9_STKTOP - addr)
		n = P9_STKTOP - addr;
	return mem_io(pid, addr, buf, n, write);
}

int64_t
p9emu_host_vmread(int pid, uint64_t addr, void *buf, size_t n)
{
	ASSERT_RETURN(buf != NULL, -EINVAL);

	if (pid <= 0)
		return -ESRCH;
	if (addr < P9_UTZERO || addr >= P9_STKTOP || n > P9_STKTOP - addr)
		return -EFAULT;
	const struct iovec l = {.iov_base = buf, .iov_len = n};
	const struct iovec r = {.iov_base = (void *)addr, .iov_len = n};
	const ssize_t got = process_vm_readv(pid, &l, 1, &r, 1, 0);
	return got < 0 ? -errno : got;
}

int64_t
p9emu_host_read(int pid, uint64_t addr, void *buf, size_t n)
{
	ASSERT_RETURN(buf != NULL, -EINVAL);

	return mem_io(pid, addr, buf, n, 0);
}

/* Parse "start-end " at the start of a maps line. */
static int
map_range(const char *s, uint64_t *start, uint64_t *end)
{
	char *e;

	*start = strtoull(s, &e, 16);
	if (*e != '-')
		return 0;
	*end = strtoull(e + 1, &e, 16);
	return *e == ' ';
}

/*
 * Call fn for each line of /proc/pid/file, with the newline removed. Stop
 * when fn returns nonzero. Skip a line too long for the buffer.
 */
static int
each_line(int pid, const char *file, int (*fn)(char *, void *), void *arg)
{
	char buf[1024];
	size_t have = 0;

	const int fd = open_proc(pid, file, O_RDONLY);
	if (fd < 0)
		return fd;
	for (;;) {
		const ssize_t n = read(fd, buf + have, sizeof(buf) - 1 - have);
		if (n <= 0)
			break;
		have += (size_t)n;
		buf[have] = '\0';
		char *line = buf, *nl;
		while ((nl = strchr(line, '\n')) != NULL) {
			*nl = '\0';
			if (fn(line, arg))
				goto out;
			line = nl + 1;
		}
		have = (size_t)(buf + have - line);
		memmove(buf, line, have);
		if (have == sizeof(buf) - 1)
			have = 0;
	}
out:
	(void)close(fd);
	return 0;
}

struct run {
	uint64_t addr;
	uint64_t end;
};

static int
run_line(char *line, void *arg)
{
	struct run *r = arg;
	uint64_t s, e;

	if (!map_range(line, &s, &e))
		return 0;
	if (r->end == 0 && s <= r->addr && r->addr < e)
		r->end = e;
	else if (r->end != 0 && s == r->end)
		r->end = e;
	else if (r->end != 0 && s > r->end)
		return 1;
	return 0;
}

/*
 * The end of the run of adjacent mappings that holds addr, or 0 if addr
 * is not mapped. Linux lists the mappings in address order.
 */
static uint64_t
run_end(int pid, uint64_t addr)
{
	struct run r = {addr, 0};

	(void)each_line(pid, "maps", run_line, &r);
	return r.end;
}

struct rss {
	int guest; /* the current mapping is in the guest range */
	uint64_t kb;
};

static int
rss_line(char *line, void *arg)
{
	struct rss *r = arg;
	uint64_t s, e;

	if (map_range(line, &s, &e))
		r->guest = s >= P9_UTZERO && e <= P9_STKTOP;
	else if (r->guest && strncmp(line, "Rss:", 4) == 0)
		r->kb += strtoull(line + 4, NULL, 10);
	return 0;
}

int64_t
p9emu_host_rss(int pid)
{
	struct rss r = {0, 0};

	if (pid <= 0)
		return -ESRCH;
	const int e = each_line(pid, "smaps", rss_line, &r);
	if (e < 0)
		return e;
	return (int64_t)(r.kb * 1024);
}

int
p9emu_host_times(int pid, uint64_t *user, uint64_t *sys)
{
	char buf[1024];

	ASSERT_RETURN(user != NULL && sys != NULL, -EINVAL);
	if (pid <= 0)
		return -ESRCH;
	const int fd = open_proc(pid, "stat", O_RDONLY);
	if (fd < 0)
		return fd;
	const ssize_t n = read(fd, buf, sizeof(buf) - 1);
	(void)close(fd);
	if (n <= 0)
		return -EIO;
	buf[n] = '\0';
	/* The name can hold spaces: count the fields after its ')'. */
	char *f = strrchr(buf, ')');
	if (f == NULL)
		return -EIO;
	/* After the name: state is field 3, utime 14, stime 15. */
	for (int i = 2; i < 14 && f != NULL; i++)
		f = strchr(f + 1, ' ');
	if (f == NULL)
		return -EIO;
	char *e;
	const uint64_t ut = strtoull(f + 1, &e, 10);
	const uint64_t st = strtoull(e, NULL, 10);
	const long hz = sysconf(_SC_CLK_TCK);
	if (hz <= 0)
		return -EIO;
	*user = ut * 1000 / (uint64_t)hz;
	*sys = st * 1000 / (uint64_t)hz;
	return 0;
}

int
p9emu_host_segs(int pid, const uint8_t *hdr, size_t hdrlen,
                struct p9emu_hostseg *seg)
{
	struct p9emu_aout a;
	struct p9emu_layout l;

	ASSERT_RETURN(hdr != NULL && seg != NULL, -EINVAL);

	int r = p9emu_aout_parse(hdr, hdrlen, &a);
	if (r == 0)
		r = p9emu_aout_layout(&a, &l);
	if (r < 0)
		return r;
	const uint64_t stack = P9_STKTOP - P9_STKSIZE;
	const uint64_t edata = p9emu_pg_round(l.adata + a.data);
	uint64_t ebss = run_end(pid, l.ebss - 1);
	if (ebss < l.ebss)
		ebss = l.ebss;
	if (ebss > stack)
		ebss = stack;
	seg[P9EMU_SEG_STACK] = (struct p9emu_hostseg){stack, P9_STKTOP};
	seg[P9EMU_SEG_TEXT] =
	    (struct p9emu_hostseg){P9_UTZERO, p9emu_pg_round(l.text_end)};
	seg[P9EMU_SEG_DATA] = (struct p9emu_hostseg){l.adata, edata};
	seg[P9EMU_SEG_BSS] = (struct p9emu_hostseg){edata, ebss};
	return 0;
}
