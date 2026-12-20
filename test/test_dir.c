// SPDX-License-Identifier: ISC
#include <stdint.h>
#include <string.h>

#include "lib/p9emu.h"
#include "banned.h"
#include "tap.h"

#define CHECK(cond, msg) TAP_CHECK((cond), (msg))

static uint64_t
get_le(const uint8_t *p, unsigned n)
{
	uint64_t v = 0;

	for (unsigned i = 0; i < n; i++)
		v |= (uint64_t)p[i] << (8 * i);
	return v;
}

static const struct p9emu_dir sample = {
    .type = 'M',
    .dev = 7,
    .qtype = P9_QTDIR,
    .qvers = 3,
    .qpath = 0x1122334455667788u,
    .mode = P9_DMDIR | 0755,
    .atime = 100,
    .mtime = 200,
    .length = 0,
    .name = "usr",
    .uid = "glenda",
    .gid = "sys",
    .muid = NULL,
};

static int
test_pack(void *arg)
{
	uint8_t buf[256];

	(void)arg;
	const size_t n = p9emu_dir_pack(&sample, buf, sizeof(buf));
	CHECK(n == 49 + 3 + 6 + 3, "packed size: STATFIXLEN plus strings");
	CHECK(n == p9emu_dir_size(&sample), "size matches dir_size");
	CHECK(get_le(buf, 2) == n - 2, "size field excludes itself");
	CHECK(get_le(buf + 2, 2) == 'M', "type");
	CHECK(get_le(buf + 4, 4) == 7, "dev");
	CHECK(buf[8] == P9_QTDIR, "qid type");
	CHECK(get_le(buf + 9, 4) == 3, "qid vers");
	CHECK(get_le(buf + 13, 8) == 0x1122334455667788u, "qid path");
	CHECK(get_le(buf + 21, 4) == (P9_DMDIR | 0755), "mode");
	CHECK(get_le(buf + 25, 4) == 100 && get_le(buf + 29, 4) == 200, "times");
	CHECK(get_le(buf + 41, 2) == 3 && memcmp(buf + 43, "usr", 3) == 0, "name");
	CHECK(get_le(buf + 46, 2) == 6 && memcmp(buf + 48, "glenda", 6) == 0, "uid");
	CHECK(get_le(buf + n - 2, 2) == 0, "NULL muid packs as empty");
	return 0;
}

static int
test_too_small(void *arg)
{
	uint8_t buf[256];

	(void)arg;
	const size_t need = p9emu_dir_size(&sample);
	CHECK(p9emu_dir_pack(&sample, buf, need - 1) == 0, "one byte short");
	CHECK(p9emu_dir_pack(&sample, buf, need) == need, "exact fit");
	return 0;
}

int
main(void)
{
	TAP_ADD("pack", test_pack, NULL);
	TAP_ADD("too small", test_too_small, NULL);
	return tap_run();
}
