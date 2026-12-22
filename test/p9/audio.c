// SPDX-License-Identifier: ISC
/* #A: volume, one writer, the write delay and the samples, as 9front. */
#include <u.h>
#include <libc.h>

short buf[2*22050];

void
fill(short v, int n)
{
	int i;

	for(i = 0; i < 2*n; i++)
		buf[i] = v;
}

void
main(void)
{
	char line[256];
	int fd, fd2, vfd, n;
	vlong t;

	if((vfd = open("/dev/volume", ORDWR)) < 0)
		sysfatal("volume: %r");
	n = pread(vfd, line, sizeof line - 1, 0);
	line[n > 0 ? n : 0] = 0;
	*strchr(line, '\n') = 0;
	print("%s\n", line);
	print("bad %d\n", fprint(vfd, "treble 5") < 0);

	if((fd = open("/dev/audio", OWRITE)) < 0)
		sysfatal("audio: %r");
	fd2 = open("/dev/audio", OWRITE);
	print("busy %d\n", fd2 < 0);

	/* 0.5 s: the write returns 40 ms before the end, at the delay. */
	fill(0x2222, 22050);
	t = nsec();
	if(write(fd, buf, 4*22050) != 4*22050)
		sysfatal("write: %r");
	t = (nsec() - t) / 1000000;
	print("timed %d\n", t >= 350 && t < 2000);

	/* 0.1 s at half volume, in odd pieces. */
	fprint(vfd, "master 50");
	fill(0x2222, 4410);
	write(fd, buf, 3);
	write(fd, (char*)buf + 3, 4*4410 - 3);
	close(fd);

	/* The capture starts at the first read. */
	if((fd = open("/dev/audio", OREAD)) < 0)
		sysfatal("audio read: %r");
	n = readn(fd, buf, 4096);
	print("read %d %d\n", n, ((uchar*)buf)[4095] == 0x33);
	close(fd);
	exits(nil);
}
