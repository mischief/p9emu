// SPDX-License-Identifier: ISC
/* Convert a Dir to the machine-independent form that stat(2) returns. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/p9emu.h"
#include "banned.h"

/* Fixed part of a packed Dir, without the size field and the strings. */
#define DIR_FIXED (2u + 4u + 13u + 4u + 4u + 4u + 8u)

static size_t
str_len(const char *s)
{
	return s != NULL ? strlen(s) : 0;
}

static uint8_t *
put_le(uint8_t *p, uint64_t v, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		p[i] = (uint8_t)(v >> (8 * i));
	return p + n;
}

static uint8_t *
put_str(uint8_t *p, const char *s)
{
	const size_t n = str_len(s);

	p = put_le(p, n, 2);
	if (n > 0)
		memcpy(p, s, n);
	return p + n;
}

/* Total packed size, with the 2-byte size field. */
size_t
p9emu_dir_size(const struct p9emu_dir *d)
{
	return P9_BIT16SZ + DIR_FIXED + 4 * 2 + str_len(d->name) + str_len(d->uid) +
	       str_len(d->gid) + str_len(d->muid);
}

/*
 * Pack d into buf. Returns the packed size, or 0 if it does not fit in n
 * bytes or a string is longer than 9P allows.
 */
size_t
p9emu_dir_pack(const struct p9emu_dir *d, uint8_t *buf, size_t n)
{
	const size_t size = p9emu_dir_size(d);

	if (size > n || size - P9_BIT16SZ > UINT16_MAX)
		return 0;

	uint8_t *p = buf;
	p = put_le(p, size - P9_BIT16SZ, 2);
	p = put_le(p, d->type, 2);
	p = put_le(p, d->dev, 4);
	p = put_le(p, d->qtype, 1);
	p = put_le(p, d->qvers, 4);
	p = put_le(p, d->qpath, 8);
	p = put_le(p, d->mode, 4);
	p = put_le(p, d->atime, 4);
	p = put_le(p, d->mtime, 4);
	p = put_le(p, d->length, 8);
	p = put_str(p, d->name);
	p = put_str(p, d->uid);
	p = put_str(p, d->gid);
	p = put_str(p, d->muid);
	return (size_t)(p - buf);
}
