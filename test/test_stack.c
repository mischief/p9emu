// SPDX-License-Identifier: ISC
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/p9emu.h"
#include "banned.h"
#include "tap.h"

#define CHECK(cond, msg) TAP_CHECK((cond), (msg))
#define STK 4096u

static uint64_t
word(uint64_t addr)
{
	uint64_t v;

	memcpy(&v, (const void *)addr, sizeof(v));
	return v;
}

static int
test_build(void *arg)
{
	char *argv[] = {"cat", "-u", "file name", NULL};
	uint64_t sp;
	uint64_t tos;
	uint32_t pid;
	uint8_t *base = calloc(1, STK);

	(void)arg;
	CHECK(base != NULL, "calloc");
	CHECK(p9emu_stack_build(base, STK, argv, 42, &sp, &tos) == 0, "build");
	CHECK(tos == (uintptr_t)base + STK - P9_TOS_SIZE, "Tos at the top");
	memcpy(&pid, (const void *)(tos + P9_TOS_PID), sizeof(pid));
	CHECK(pid == 42, "pid in Tos");
	CHECK(sp % 16 == 0, "sp aligned");
	CHECK(word(sp) == 3, "argc at sp");
	for (unsigned i = 0; i < 3; i++) {
		const char *s = (const char *)word(sp + 8 + 8 * i);
		CHECK(strcmp(s, argv[i]) == 0, "argv string");
		CHECK((uintptr_t)s < tos && (uintptr_t)s > sp,
		      "string between sp and Tos");
	}
	CHECK(word(sp + 32) == 0, "argv ends with nil");
	free(base);
	return 0;
}

static int
test_too_big(void *arg)
{
	char *big = malloc(STK);
	char *argv[] = {big, NULL};
	uint64_t sp;
	uint64_t tos;
	uint8_t *base = calloc(1, STK);

	(void)arg;
	CHECK(big != NULL && base != NULL, "malloc");
	memset(big, 'x', STK - 1);
	big[STK - 1] = '\0';
	CHECK(p9emu_stack_build(base, STK, argv, 1, &sp, &tos) == -E2BIG,
	      "args do not fit");
	free(base);
	free(big);
	return 0;
}

int
main(void)
{
	TAP_ADD("build", test_build, NULL);
	TAP_ADD("too big", test_too_big, NULL);
	return tap_run();
}
