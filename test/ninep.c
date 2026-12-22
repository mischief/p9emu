// SPDX-License-Identifier: ISC
/* ninep SOCKET PATH: read a file over 9P2000 from a unix socket, to stdout. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum {
	Tversion = 100,
	Tattach = 104,
	Rerror = 107,
	Twalk = 110,
	Topen = 112,
	Tread = 116,
	Msize = 8192,
	Maxwalk = 16,
};

static uint8_t msg[Msize];
static size_t len;

static void
put(uint64_t v, int n)
{
	for (int i = 0; i < n; i++)
		msg[len++] = (uint8_t)(v >> (8 * i));
}

static void
putstr(const char *s)
{
	const size_t n = strlen(s);

	put(n, 2);
	memcpy(msg + len, s, n);
	len += n;
}

static uint64_t
get(const uint8_t *p, int n)
{
	uint64_t v = 0;

	for (int i = n - 1; i >= 0; i--)
		v = v << 8 | p[i];
	return v;
}

static int
readn(int fd, uint8_t *p, size_t n)
{
	while (n > 0) {
		const ssize_t r = read(fd, p, n);
		if (r <= 0)
			return -1;
		p += r;
		n -= (size_t)r;
	}
	return 0;
}

/* Send the message built from msg+7, and read the reply into msg. */
static size_t
rpc(int fd, int type)
{
	const size_t n = len;

	len = 0;
	put(n, 4);
	put((uint64_t)type, 1);
	put(type == Tversion ? 0xFFFF : 1, 2);
	if (write(fd, msg, n) != (ssize_t)n || readn(fd, msg, 4) < 0) {
		fprintf(stderr, "ninep: io: %s\n", strerror(errno));
		exit(1);
	}
	const size_t m = get(msg, 4);
	if (m < 7 || m > Msize || readn(fd, msg + 4, m - 4) < 0) {
		fprintf(stderr, "ninep: bad reply\n");
		exit(1);
	}
	if (msg[4] == Rerror) {
		fprintf(stderr, "ninep: %.*s\n", (int)get(msg + 7, 2), msg + 9);
		exit(1);
	}
	if (msg[4] != type + 1) {
		fprintf(stderr, "ninep: reply type %d to %d\n", msg[4], type);
		exit(1);
	}
	len = 7;
	return m;
}

int
main(int argc, char **argv)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	char *wname[Maxwalk], *s;
	int nw = 0;

	if (argc != 3 || strlen(argv[1]) >= sizeof(sa.sun_path)) {
		fprintf(stderr, "usage: ninep socket path\n");
		return 2;
	}
	memcpy(sa.sun_path, argv[1], strlen(argv[1]));
	const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		fprintf(stderr, "ninep: %s: %s\n", argv[1], strerror(errno));
		return 1;
	}
	for (s = strtok(argv[2], "/"); s != NULL && nw < Maxwalk;
	     s = strtok(NULL, "/"))
		wname[nw++] = s;

	len = 7;
	put(Msize, 4);
	putstr("9P2000");
	(void)rpc(fd, Tversion);
	put(0, 4);
	put(0xFFFFFFFF, 4);
	putstr("glenda");
	putstr("");
	(void)rpc(fd, Tattach);
	put(0, 4);
	put(1, 4);
	put((uint64_t)nw, 2);
	for (int i = 0; i < nw; i++)
		putstr(wname[i]);
	(void)rpc(fd, Twalk);
	if ((int)get(msg + 7, 2) != nw) {
		fprintf(stderr, "ninep: %s: not found\n", argv[2]);
		return 1;
	}
	put(1, 4);
	put(0, 1);
	(void)rpc(fd, Topen);
	for (uint64_t off = 0;;) {
		put(1, 4);
		put(off, 8);
		put(Msize - 11, 4);
		(void)rpc(fd, Tread);
		const size_t n = get(msg + 7, 4);
		if (n == 0)
			break;
		if (fwrite(msg + 11, 1, n, stdout) != n)
			return 1;
		off += n;
	}
	return 0;
}
