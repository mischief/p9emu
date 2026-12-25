// SPDX-License-Identifier: ISC
/*
 * The text of /proc/n/syscall, as 9front's syscallfmt and sysretfmt
 * write it. The server adds the pid and the name in front of the entry.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#include "lib/p9emu.h"
#include "lib/p9sys.h"
#include "banned.h"

struct buf {
	char *s;
	size_t n;
	size_t len;
};

static void
put(struct buf *b, const char *fmt, ...)
{
	va_list ap;

	if (b->len + 1 >= b->n)
		return;
	va_start(ap, fmt);
	const int r = vsnprintf(b->s + b->len, b->n - b->len, fmt, ap);
	va_end(ap);
	if (r > 0)
		b->len +=
		    (size_t)r < b->n - b->len ? (size_t)r : b->n - b->len - 1;
}

/* Copy guest memory. A bad address gives a short copy, not a fault. */
static size_t
peek(uint64_t addr, void *dst, size_t n)
{
	if (addr == 0 || n == 0)
		return 0;
	const struct iovec l = {dst, n};
	const struct iovec r = {(void *)addr, n};
	const ssize_t got = process_vm_readv(getpid(), &l, 1, &r, 1, 0);
	return got > 0 ? (size_t)got : 0;
}

/* As fmtuserstring: the address, then the string in quotes. */
static void
ustr(struct buf *b, uint64_t a, const char *suffix)
{
	char t[256];

	if (a == 0) {
		put(b, "0/\"\"%s", suffix);
		return;
	}
	const size_t n = peek(a, t, sizeof(t) - 1);
	t[n] = '\0';
	put(b, "0x%llx/\"%s\"%s", (unsigned long long)a, t, suffix);
}

/* As fmtrwdata: up to n bytes, with dots for bytes that do not print. */
static void
rwdata(struct buf *b, uint64_t a, int64_t n, const char *suffix)
{
	char t[65];

	if (a == 0) {
		put(b, "0x0%s", suffix);
		return;
	}
	if (n > 64)
		n = 64;
	if (n < 0)
		n = 0;
	const size_t got = peek(a, t, (size_t)n);
	for (size_t i = 0; i < got; i++)
		if (t[i] <= 0x20 || t[i] >= 0x7f)
			t[i] = '.';
	t[got] = '\0';
	put(b, " 0x%llx/\"%s\"%s", (unsigned long long)a, t, suffix);
}

#define I(n) ((int32_t)a[n])
#define U(n) ((uint32_t)a[n])
#define P(n) ((unsigned long long)a[n])
#define L(n) ((long long)(int64_t)a[n])

size_t
p9emu_sysfmt_entry(char *s, size_t n, uint64_t nr, uint64_t pc,
                   const uint64_t *a)
{
	struct buf b = {s, n, 0};
	const char *name = p9emu_sysname(nr);

	s[0] = '\0';
	if (name == NULL)
		put(&b, " %llu ", (unsigned long long)nr);
	else
		put(&b, "%s ", name);
	put(&b, "%llx ", (unsigned long long)pc);
	switch (nr) {
	case P9_SYS_ERRSTR_OLD:
	case P9_SYS_CHDIR:
	case P9_SYS_EXITS:
	case P9_SYS_REMOVE:
		ustr(&b, a[0], "");
		break;
	case P9_SYS_BIND:
		ustr(&b, a[0], " ");
		ustr(&b, a[1], " ");
		put(&b, "0x%x", U(2));
		break;
	case P9_SYS_CLOSE:
	case P9_SYS_NOTED:
		put(&b, "%d", I(0));
		break;
	case P9_SYS_DUP:
		put(&b, "%d %d", I(0), I(1));
		break;
	case P9_SYS_ALARM:
		put(&b, "%u ", U(0));
		break;
	case P9_SYS_EXEC: {
		ustr(&b, a[0], "");
		uint64_t av = a[1];
		for (int i = 0; i < 64; i++, av += 8) {
			uint64_t s1 = 0;
			if (peek(av, &s1, sizeof(s1)) != sizeof(s1) || s1 == 0)
				break;
			put(&b, " ");
			ustr(&b, s1, "");
		}
		break;
	}
	case P9_SYS_FAUTH:
		put(&b, "%d", I(0));
		ustr(&b, a[1], "");
		break;
	case P9_SYS_RENDEZVOUS:
		put(&b, "0x%llx 0x%llx", P(0), P(1));
		break;
	case P9_SYS_OPEN:
		ustr(&b, a[0], " ");
		put(&b, "0x%x", U(1));
		break;
	case P9_SYS_SLEEP:
		put(&b, "%d", I(0));
		break;
	case P9_SYS_RFORK:
		put(&b, "0x%x", U(0));
		break;
	case P9_SYS_PIPE:
	case P9_SYS_BRK:
	case P9_SYS_NOTIFY:
		put(&b, "0x%llx", P(0));
		break;
	case P9_SYS_CREATE:
		ustr(&b, a[0], " ");
		put(&b, "0x%x 0x%x", U(1), U(2));
		break;
	case P9_SYS_FD2PATH:
	case P9_SYS_FSTAT:
	case P9_SYS_FWSTAT:
		put(&b, "%d 0x%llx %u", I(0), P(1), U(2));
		break;
	case P9_SYS_UNMOUNT:
		ustr(&b, a[0], " ");
		ustr(&b, a[1], "");
		break;
	case P9_SYS_SEMACQUIRE:
	case P9_SYS_SEMRELEASE:
		put(&b, "0x%llx %d", P(0), I(1));
		break;
	case P9_SYS_TSEMACQUIRE:
		put(&b, "0x%llx %u", P(0), U(1));
		break;
	case P9_SYS_SEEK:
		put(&b, "0x%llx %d 0x%llx %d", P(0), I(1), P(2), I(3));
		break;
	case P9_SYS_FVERSION:
		put(&b, "%d %d ", I(0), I(1));
		ustr(&b, a[2], " ");
		put(&b, "%u", U(3));
		break;
	case P9_SYS_WSTAT:
	case P9_SYS_STAT:
		ustr(&b, a[0], " ");
		a++;
		/* fall through */
	case P9_SYS_ERRSTR:
	case P9_SYS_AWAIT:
		put(&b, "0x%llx %u", P(0), U(1));
		break;
	case P9_SYS_MOUNT:
		put(&b, "%d %d ", I(0), I(1));
		ustr(&b, a[2], " ");
		put(&b, "0x%x ", U(3));
		ustr(&b, a[4], "");
		break;
	case P9_SYS_PREAD:
		put(&b, "%d 0x%llx %d %lld", I(0), P(1), I(2), L(3));
		break;
	case P9_SYS_PWRITE:
		put(&b, "%d ", I(0));
		rwdata(&b, a[1], I(2), " ");
		put(&b, "%d %lld", I(2), L(3));
		break;
	default:
		break;
	}
	return b.len;
}

size_t
p9emu_sysfmt_ret(char *s, size_t n, uint64_t nr, const uint64_t *a, int64_t ret,
                 const char *err, uint64_t start, uint64_t stop)
{
	struct buf b = {s, n, 0};
	const char *e = "\"\"";

	s[0] = '\0';
	switch (nr) {
	case P9_SYS_EXEC:
	case P9_SYS_RENDEZVOUS:
		if (ret == -1)
			e = err;
		put(&b, " = 0x%llx", (unsigned long long)ret);
		break;
	case P9_SYS_AWAIT:
	case P9_SYS_ERRSTR:
	case P9_SYS_ERRSTR_OLD:
	case P9_SYS_FD2PATH: {
		const int k = nr == P9_SYS_FD2PATH ? 1 : 0;
		const unsigned l = nr == P9_SYS_ERRSTR_OLD ? 64 : U(k + 1);
		if (ret > 0) {
			ustr(&b, a[k], " ");
			put(&b, "%u = %lld", l, (long long)ret);
		} else {
			if (nr == P9_SYS_AWAIT)
				put(&b, "0x%llx/\"\" %u = %lld", P(k), l,
				    (long long)ret);
			else
				put(&b, "\"\" %u = %lld", l, (long long)ret);
			e = err;
		}
		break;
	}
	case P9_SYS_PREAD:
		if (ret > 0) {
			rwdata(&b, a[1], ret, "");
		} else {
			put(&b, "/\"\"");
			e = err;
		}
		put(&b, " %d %lld = %lld", I(2), L(3), (long long)ret);
		break;
	case P9_SYS_NSEC:
		put(&b, " = %lld", (long long)ret);
		break;
	default:
		if (ret == -1)
			e = err;
		put(&b, " = %lld", (long long)ret);
		break;
	}
	put(&b, " %s %llu %llu\n", e, (unsigned long long)start,
	    (unsigned long long)stop);
	return b.len;
}
