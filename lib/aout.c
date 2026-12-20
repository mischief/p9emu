// SPDX-License-Identifier: ISC
/* Parse and lay out a Plan 9 amd64 a.out header. */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "include/useful.h"
#include "lib/p9emu.h"
#include "banned.h"

static uint32_t
get_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

static uint64_t
get_be64(const uint8_t *p)
{
	return (uint64_t)get_be32(p) << 32 | get_be32(p + 4);
}

int
p9emu_aout_parse(const uint8_t *buf, size_t len, struct p9emu_aout *ret)
{
	ASSERT_RETURN(buf != NULL, -EINVAL);
	ASSERT_RETURN(ret != NULL, -EINVAL);

	if (len < P9_HDRSZ)
		return -ENOEXEC;
	if (get_be32(buf) != P9_S_MAGIC)
		return -ENOEXEC;
	ret->text = get_be32(buf + 4);
	ret->data = get_be32(buf + 8);
	ret->bss = get_be32(buf + 12);
	ret->syms = get_be32(buf + 16);
	ret->spsz = get_be32(buf + 24);
	ret->pcsz = get_be32(buf + 28);
	ret->entry = get_be64(buf + 32);
	return 0;
}

/* The same checks and rounding as sysexec in the 9front kernel. */
int
p9emu_aout_layout(const struct p9emu_aout *a, struct p9emu_layout *ret)
{
	ASSERT_RETURN(a != NULL, -EINVAL);
	ASSERT_RETURN(ret != NULL, -EINVAL);

	const uint64_t limit = P9_STKTOP - P9_STKSIZE;
	const uint64_t text_end = P9_UTZERO + P9_HDRSZ + a->text;

	if (a->entry < P9_UTZERO + P9_HDRSZ || a->entry >= text_end)
		return -ENOEXEC;
	if (text_end >= limit)
		return -ENOEXEC;

	/* 32-bit sizes added to an address below 2^40 cannot wrap. */
	const uint64_t adata = (text_end + P9_DATA_ALIGN) & ~P9_DATA_ALIGN;
	const uint64_t ebss =
	    (adata + a->data + a->bss + P9_PGSIZE - 1) & ~(P9_PGSIZE - 1);
	if (adata >= limit || ebss >= limit)
		return -ENOEXEC;

	ret->text_end = text_end;
	ret->adata = adata;
	ret->ebss = ebss;
	ret->entry = a->entry;
	return 0;
}
