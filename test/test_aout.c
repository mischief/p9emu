// SPDX-License-Identifier: ISC
#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "lib/p9emu.h"
#include "banned.h"
#include "tap.h"

#define CHECK(cond, msg) TAP_CHECK((cond), (msg))

static void
put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* The header of 9front amd64 cat, with the entry moved to this CPU's text. */
#define ENTRY (P9_UTZERO + 0x16a)

static void
cat_header(uint8_t *h)
{
	memset(h, 0, P9_HDRSZ);
	put_be32(h, P9_MAGIC);
	put_be32(h + 4, 0x41b5);
	put_be32(h + 8, 0xad0);
	put_be32(h + 12, 0x408);
	put_be32(h + 16, 0x2b8b);
	put_be32(h + 20, (uint32_t)ENTRY);
	put_be32(h + 28, 0xc48);
	put_be32(h + 36, (uint32_t)ENTRY);
}

static int
test_parse(void *arg)
{
	uint8_t h[P9_HDRSZ];
	struct p9emu_aout a;

	(void)arg;
	cat_header(h);
	CHECK(p9emu_aout_parse(h, sizeof(h), &a) == 0, "parse cat header");
	CHECK(a.text == 0x41b5 && a.data == 0xad0 && a.bss == 0x408,
	      "segment sizes");
	CHECK(a.syms == 0x2b8b && a.pcsz == 0xc48, "symbol sizes");
	CHECK(a.entry == ENTRY, "64-bit entry");
	return 0;
}

static int
test_parse_bad(void *arg)
{
	uint8_t h[P9_HDRSZ];
	struct p9emu_aout a;

	(void)arg;
	cat_header(h);
	CHECK(p9emu_aout_parse(h, P9_HDRSZ - 1, &a) == -ENOEXEC,
	      "short header");
	put_be32(h, 0x01eb); /* 386 */
	CHECK(p9emu_aout_parse(h, sizeof(h), &a) == -ENOEXEC, "wrong magic");
	CHECK(p9emu_aout_parse(NULL, sizeof(h), &a) == -EINVAL, "NULL buffer");
	return 0;
}

static int
test_layout(void *arg)
{
	uint8_t h[P9_HDRSZ];
	struct p9emu_aout a;
	struct p9emu_layout l;

	(void)arg;
	cat_header(h);
	CHECK(p9emu_aout_parse(h, sizeof(h), &a) == 0, "parse");
	CHECK(p9emu_aout_layout(&a, &l) == 0, "layout");
	CHECK(l.text_end == P9_UTZERO + 40 + 0x41b5, "text end");
	CHECK(l.adata == P9_UTZERO + P9_DATA_ALIGN + 1,
	      "data on the next alignment boundary");
	CHECK(l.ebss == l.adata + 0x1000, "bss end rounded to a page");
	return 0;
}

static int
test_layout_bad(void *arg)
{
	uint8_t h[P9_HDRSZ];
	struct p9emu_aout a;
	struct p9emu_layout l;

	(void)arg;
	cat_header(h);
	CHECK(p9emu_aout_parse(h, sizeof(h), &a) == 0, "parse");
	a.entry = P9_UTZERO + 8;
	CHECK(p9emu_aout_layout(&a, &l) == -ENOEXEC, "entry inside the header");
	a.entry = P9_UTZERO + P9_HDRSZ + a.text;
	CHECK(p9emu_aout_layout(&a, &l) == -ENOEXEC, "entry at text end");
	a.entry = ENTRY;
	a.text = 0xfffffff0u;
	CHECK(p9emu_aout_layout(&a, &l) == -ENOEXEC, "text reaches the stack");
	a.text = 0x41b5;
	a.bss = 0xfffffff0u;
	CHECK(p9emu_aout_layout(&a, &l) == -ENOEXEC, "bss reaches the stack");
	return 0;
}

int
main(void)
{
	TAP_ADD("parse", test_parse, NULL);
	TAP_ADD("parse bad", test_parse_bad, NULL);
	TAP_ADD("layout", test_layout, NULL);
	TAP_ADD("layout bad", test_layout_bad, NULL);
	return tap_run();
}
