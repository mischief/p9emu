// SPDX-License-Identifier: ISC
/* Map a Plan 9 binary and build its initial stack. */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "include/useful.h"
#include "lib/p9emu.h"
#include "banned.h"

/* Cap on argument bytes, a small part of the 16 MiB stack. */
#define ARG_MAX_BYTES (256u * 1024u)

void *
p9emu_map_fixed(uint64_t addr, size_t len, int prot, int flags, int fd)
{
	void *want = (void *)addr;
	void *p = mmap(want, len, prot, flags | MAP_FIXED_NOREPLACE, fd, 0);

	if (p == MAP_FAILED)
		return NULL;
	/* Kernels older than 4.17 ignore the flag and can place the map
	 * elsewhere. */
	if (p != want) {
		(void)munmap(p, len);
		errno = EEXIST;
		return NULL;
	}
	return p;
}

static int
read_full(int fd, uint8_t *buf, size_t len, off_t off)
{
	size_t done = 0;

	while (done < len) {
		const ssize_t n =
		    pread(fd, buf + done, len - done, off + (off_t)done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return -errno;
		if (n == 0)
			return -ENOEXEC;
		done += (size_t)n;
	}
	return 0;
}

/*
 * Text maps from the file at offset 0, with the header, as in the kernel.
 * Data is not page-aligned in the file, so it is copied into anonymous memory.
 */
int
p9emu_load(int fd, const struct p9emu_aout *a, const struct p9emu_layout *l)
{
	ASSERT_RETURN(a != NULL, -EINVAL);
	ASSERT_RETURN(l != NULL, -EINVAL);

	struct stat st;
	if (fstat(fd, &st) < 0)
		return -errno;
	const uint64_t need = (uint64_t)P9_HDRSZ + a->text + a->data;
	if (st.st_size < 0 || (uint64_t)st.st_size < need)
		return -ENOEXEC;

	const size_t tsz = p9emu_pg_round(l->text_end - P9_UTZERO);
	if (p9emu_map_fixed(P9_UTZERO, tsz, PROT_READ | PROT_EXEC, MAP_PRIVATE,
	                    fd) == NULL)
		return -errno;

	const size_t dsz = l->ebss - l->adata;
	if (dsz == 0)
		return 0;
	uint8_t *d = p9emu_map_fixed(l->adata, dsz, PROT_READ | PROT_WRITE,
	                             MAP_PRIVATE | MAP_ANONYMOUS, -1);
	if (d == NULL)
		return -errno;
	return read_full(fd, d, a->data, (off_t)(P9_HDRSZ + a->text));
}

int
p9emu_stack_map(uint8_t **ret_base)
{
	ASSERT_RETURN(ret_base != NULL, -EINVAL);

	uint8_t *p = p9emu_map_fixed(P9_STKTOP - P9_STKSIZE, P9_STKSIZE,
	                             PROT_READ | PROT_WRITE,
	                             MAP_PRIVATE | MAP_ANONYMOUS, -1);
	if (p == NULL)
		return -errno;
	*ret_base = p;
	return 0;
}

/*
 * Lay out the stack as sysexec and execregs do. From the top down: Tos,
 * the argument strings, argv[] with a nil end, and argc at sp.
 */
int
p9emu_stack_build(uint8_t *base, size_t size, char *const *argv, uint32_t pid,
                  uint64_t *ret_sp, uint64_t *ret_tos)
{
	ASSERT_RETURN(base != NULL, -EINVAL);
	ASSERT_RETURN(argv != NULL && argv[0] != NULL, -EINVAL);
	ASSERT_RETURN(ret_sp != NULL && ret_tos != NULL, -EINVAL);

	size_t argc = 0;
	size_t nbytes = 0;
	for (; argv[argc] != NULL; argc++) {
		nbytes += strlen(argv[argc]) + 1;
		if (nbytes > ARG_MAX_BYTES ||
		    argc >= ARG_MAX_BYTES / sizeof(uint64_t))
			return -E2BIG;
	}
	const size_t need = P9_TOS_SIZE + nbytes + 8 * (argc + 2) + 16;
	if (need > size)
		return -E2BIG;

	uint8_t *tos = base + size - P9_TOS_SIZE;
	memset(tos, 0, P9_TOS_SIZE);
	memcpy(tos + P9_TOS_PID, &pid, sizeof(pid));

	char *s = (char *)tos - nbytes;
	/* sp, at argc below argv, is 16-byte aligned, as arm64 needs. */
	const uintptr_t av =
	    (((uintptr_t)s - 8 * (argc + 2)) & ~(uintptr_t)15) + 8;
	uint8_t *vec = (uint8_t *)av;
	for (size_t i = 0; i < argc; i++) {
		const size_t n = strlen(argv[i]) + 1;
		const uint64_t ptr = (uint64_t)s;
		memcpy(s, argv[i], n);
		memcpy(vec + 8 * i, &ptr, 8);
		s += n;
	}
	memset(vec + 8 * argc, 0, 8);

	const uint64_t argc64 = argc;
	memcpy(vec - 8, &argc64, 8);
	*ret_sp = av - 8;
	*ret_tos = (uint64_t)tos;
	return 0;
}
