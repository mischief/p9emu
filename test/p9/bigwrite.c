// SPDX-License-Identifier: ISC
#include <u.h>
#include <libc.h>

/* Large writes to a file and to a pipe keep their data and their order. */
enum { N = 3*1024*1024 + 17 };

static uchar *buf, *got;

static int
readn2(int fd, uchar *p, int n)
{
	int r, t;

	for(t = 0; t < n; t += r)
		if((r = read(fd, p + t, n - t)) <= 0)
			break;
	return t;
}

void
main(void)
{
	int fd, p[2], i;

	buf = malloc(N);
	got = malloc(N);
	for(i = 0; i < N; i++)
		buf[i] = i*131 + (i>>16);
	fd = create("/tmp/bigwrite", ORDWR, 0666);
	if(fd < 0)
		sysfatal("create: %r");
	print("file %d", write(fd, buf, N) == N);
	seek(fd, 0, 0);
	print(" %d\n", readn2(fd, got, N) == N && memcmp(buf, got, N) == 0);
	close(fd);
	remove("/tmp/bigwrite");
	if(pipe(p) < 0)
		sysfatal("pipe: %r");
	switch(rfork(RFPROC|RFFDG|RFMEM)){
	case -1:
		sysfatal("rfork: %r");
	case 0:
		close(p[1]);
		memset(got, 0, N);
		print("pipe %d\n", readn2(p[0], got, N) == N && memcmp(buf, got, N) == 0);
		exits(nil);
	}
	close(p[0]);
	if(write(p[1], buf, N) != N)
		print("short pipe write\n");
	close(p[1]);
	waitpid();
	exits(nil);
}
