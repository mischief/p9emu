// SPDX-License-Identifier: ISC
/* A UDP announce with headers, as ndb/dns uses it, and a dial to it. */
#include <u.h>
#include <libc.h>
#include <ip.h>

void
main(void)
{
	char adir[40], buf[256], port[16], *p;
	uchar ip[IPaddrlen];
	int cfd, dfd, fd, n;

	if((cfd = announce("udp!*!0", adir)) < 0)
		sysfatal("announce: %r");
	if(write(cfd, "headers", 7) != 7)
		sysfatal("headers: %r");
	snprint(buf, sizeof buf, "%s/data", adir);
	if((dfd = open(buf, ORDWR)) < 0)
		sysfatal("data: %r");
	snprint(buf, sizeof buf, "%s/local", adir);
	fd = open(buf, OREAD);
	n = read(fd, buf, sizeof buf - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	p = strrchr(buf, '!');
	if(p == nil)
		sysfatal("local: %s", buf);
	strecpy(port, port + sizeof port, p + 1);
	if((p = strchr(port, '\n')) != nil)
		*p = 0;

	switch(fork()){
	case -1:
		sysfatal("fork: %r");
	case 0:
		fd = dial(netmkaddr("127.0.0.1", "udp", port), nil, nil, nil);
		if(fd < 0)
			sysfatal("dial: %r");
		write(fd, "ping", 4);
		n = read(fd, buf, sizeof buf - 1);
		buf[n > 0 ? n : 0] = 0;
		print("reply %s\n", buf);
		exits(nil);
	}
	n = read(dfd, buf, sizeof buf - 1);
	if(n < Udphdrsize)
		sysfatal("short read: %d", n);
	buf[n] = 0;
	parseip(ip, "127.0.0.1");
	print("got %s from loopback %d\n", buf + Udphdrsize,
		memcmp(buf, ip, IPaddrlen) == 0);
	memmove(buf + Udphdrsize, "pong", 4);
	if(write(dfd, buf, Udphdrsize + 4) != Udphdrsize + 4)
		sysfatal("write: %r");
	waitpid();
	exits(nil);
}
