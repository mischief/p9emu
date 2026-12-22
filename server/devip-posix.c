// SPDX-License-Identifier: MIT
/*
 * drawterm kern/devip-posix.c. An announce on all addresses listens on
 * loopback only, unless the server runs with -A.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>

#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"
#include "ip.h"

#include "devip.h"

#undef listen
#undef accept
#undef bind

static int
family(unsigned char *addr)
{
	if(isv4(addr))
		return AF_INET;
	return AF_INET6;
}

static int
addrlen(struct sockaddr_storage *ss)
{
	switch(ss->ss_family){
	case AF_INET:
		return sizeof(struct sockaddr_in);
	case AF_INET6:
		return sizeof(struct sockaddr_in6);
	}
	return 0;
}

void
osipinit(void)
{
	char buf[1024];
	gethostname(buf, sizeof(buf));
	kstrdup(&sysname, buf);

}

int
so_socket(int type, unsigned char *addr)
{
	int fd, one;

	switch(type) {
	default:
		error("bad protocol type");
	case S_TCP:
		type = SOCK_STREAM;
		break;
	case S_UDP:
		type = SOCK_DGRAM;
		break;
	}

	fd = socket(family(addr), type, 0);
	if(fd < 0)
		oserror();
	/* An IPv6 socket reaches IPv4 too, through v4-mapped addresses. */
	one = 0;
	if(family(addr) == AF_INET6)
		setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);

	one = 1;
	if(setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof(one)) > 0){
		oserrstr();
		print("setsockopt: %r");
	}

	return fd;
}

void
so_connect(int fd, unsigned char *raddr, unsigned short rport)
{
	struct sockaddr_storage ss;

	memset(&ss, 0, sizeof(ss));

	ss.ss_family = family(raddr);

	switch(ss.ss_family){
	case AF_INET:
		hnputs(&((struct sockaddr_in*)&ss)->sin_port, rport);
		v6tov4((unsigned char*)&((struct sockaddr_in*)&ss)->sin_addr.s_addr, raddr);
		break;
	case AF_INET6:
		hnputs(&((struct sockaddr_in6*)&ss)->sin6_port, rport);
		memcpy(&((struct sockaddr_in6*)&ss)->sin6_addr.s6_addr, raddr, sizeof(struct in6_addr));
		break;
	}

	if(connect(fd, (struct sockaddr*)&ss, addrlen(&ss)) < 0)
		oserror();
}

void
so_getsockname(int fd, unsigned char *laddr, unsigned short *lport)
{
	socklen_t len;
	struct sockaddr_storage ss;

	len = sizeof(ss);
	if(getsockname(fd, (struct sockaddr*)&ss, &len) < 0)
		oserror();

	switch(ss.ss_family){
	case AF_INET:
		v4tov6(laddr, (unsigned char*)&((struct sockaddr_in*)&ss)->sin_addr.s_addr);
		*lport = nhgets(&((struct sockaddr_in*)&ss)->sin_port);
		break;
	case AF_INET6:
		memcpy(laddr, &((struct sockaddr_in6*)&ss)->sin6_addr.s6_addr, sizeof(struct in6_addr));
		*lport = nhgets(&((struct sockaddr_in6*)&ss)->sin6_port);
		break;
	default:
		error("not AF_INET or AF_INET6");
	}
}

int netany;

/* Move a socket bound to the wildcard address to loopback, same port. */
static void
toloopback(int fd)
{
	struct sockaddr_storage ss;
	socklen_t len;
	int nfd, one;

	len = sizeof ss;
	if(getsockname(fd, (struct sockaddr*)&ss, &len) < 0)
		oserror();
	switch(ss.ss_family){
	case AF_INET:
		if(((struct sockaddr_in*)&ss)->sin_addr.s_addr != htonl(INADDR_ANY))
			return;
		((struct sockaddr_in*)&ss)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		break;
	case AF_INET6:
		if(memcmp(&((struct sockaddr_in6*)&ss)->sin6_addr, &in6addr_any, sizeof in6addr_any) != 0)
			return;
		((struct sockaddr_in6*)&ss)->sin6_addr = in6addr_loopback;
		break;
	default:
		return;
	}
	nfd = socket(ss.ss_family, SOCK_STREAM, 0);
	if(nfd < 0)
		oserror();
	one = 1;
	setsockopt(nfd, SOL_SOCKET, SO_REUSEADDR, (char*)&one, sizeof one);
	if(bind(nfd, (struct sockaddr*)&ss, len) < 0 || dup2(nfd, fd) < 0){
		close(nfd);
		oserror();
	}
	close(nfd);
}

void
so_listen(int fd)
{
	if(!netany)
		toloopback(fd);
	if(listen(fd, 5) < 0)
		oserror();
}

int
so_accept(int fd, unsigned char *raddr, unsigned short *rport)
{
	int nfd;
	socklen_t len;
	struct sockaddr_storage ss;

	len = sizeof(ss);
	nfd = accept(fd, (struct sockaddr*)&ss, &len);
	if(nfd < 0)
		oserror();

	switch(ss.ss_family){
	case AF_INET:
		v4tov6(raddr, (unsigned char*)&((struct sockaddr_in*)&ss)->sin_addr.s_addr);
		*rport = nhgets(&((struct sockaddr_in*)&ss)->sin_port);
		break;
	case AF_INET6:
		memcpy(raddr, &((struct sockaddr_in6*)&ss)->sin6_addr.s6_addr, sizeof(struct in6_addr));
		*rport = nhgets(&((struct sockaddr_in6*)&ss)->sin6_port);
		break;
	default:
		error("not AF_INET or AF_INET6");
	}
	return nfd;
}

void
so_bind(int fd, int su, unsigned short port, unsigned char *addr)
{
	int i, one;
	struct sockaddr_storage ss;

	one = 1;
	if(setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (char*)&one, sizeof(one)) < 0){
		oserrstr();
		print("setsockopt: %r");
	}

	if(su) {
		for(i = 600; i < 1024; i++) {
			memset(&ss, 0, sizeof(ss));
			ss.ss_family = family(addr);

			switch(ss.ss_family){
			case AF_INET:
				((struct sockaddr_in*)&ss)->sin_port = i;
				break;
			case AF_INET6:
				((struct sockaddr_in6*)&ss)->sin6_port = i;
				break;
			}

			if(bind(fd, (struct sockaddr*)&ss, addrlen(&ss)) >= 0)	
				return;
		}
		oserror();
	}

	memset(&ss, 0, sizeof(ss));
	ss.ss_family = family(addr);

	/* The address too, so that tcp!127.0.0.1!564 listens on loopback only. */
	switch(ss.ss_family){
	case AF_INET:
		hnputs(&((struct sockaddr_in*)&ss)->sin_port, port);
		memcpy(&((struct sockaddr_in*)&ss)->sin_addr, addr+IPv4off, IPv4addrlen);
		break;
	case AF_INET6:
		hnputs(&((struct sockaddr_in6*)&ss)->sin6_port, port);
		memcpy(&((struct sockaddr_in6*)&ss)->sin6_addr, addr, IPaddrlen);
		break;
	}

	if(bind(fd, (struct sockaddr*)&ss, addrlen(&ss)) < 0)
		oserror();
}

int
so_gethostbyname(char *host, char **hostv, int n)
{
	char buf[INET6_ADDRSTRLEN];
	struct addrinfo *r, *p;
	int i;

	r = NULL;
	if(getaddrinfo(host, NULL, NULL, &r))
		return 0;
	for(i = 0, p = r; i < n && p != NULL; p = p->ai_next){
		switch (p->ai_family) {
		default:
			continue;
		case AF_INET:
			inet_ntop(AF_INET, &((struct sockaddr_in*)p->ai_addr)->sin_addr, buf, sizeof(buf));
			break;
		case AF_INET6:
			inet_ntop(AF_INET6, &((struct sockaddr_in6*)p->ai_addr)->sin6_addr, buf, sizeof(buf));
			break;
		}
		hostv[i++] = strdup(buf);
	}
	freeaddrinfo(r);
	return i;
}

int
so_getservbyname(char *service, char *net, char *port)
{
	struct servent *s;

	s = getservbyname(service, net);
	if(s == 0)
		return -1;

	sprint(port, "%d", nhgets(&s->s_port));
	return 0;
}

int
so_send(int fd, void *d, int n, int f)
{
	return send(fd, d, n, f);
}

int
so_recv(int fd, void *d, int n, int f)
{
	return recv(fd, d, n, f);
}

/* An interface address in 9front's 16-byte form, or -1 if not IP. */
static int
ifcaddr(struct sockaddr *sa, uchar *ip)
{
	if(sa == nil)
		return -1;
	switch(sa->sa_family){
	case AF_INET:
		v4tov6(ip, (uchar*)&((struct sockaddr_in*)sa)->sin_addr);
		return 0;
	case AF_INET6:
		memmove(ip, &((struct sockaddr_in6*)sa)->sin6_addr, IPaddrlen);
		return 0;
	}
	return -1;
}

/*
 * The status file of host interface i, as 9front's ipifc writes it:
 * the length, or -1 if there is no interface i.
 */
int
so_ifcstatus(int i, char *buf, int n)
{
	struct ifaddrs *ifa, *a;
	char *names[64], dev[64];
	uchar ip[IPaddrlen], mask[IPaddrlen], net[IPaddrlen];
	int j, k, m, nn, plen, nether;

	if(getifaddrs(&ifa) < 0)
		return -1;
	nn = 0;
	for(a = ifa; a != nil; a = a->ifa_next){
		if(ifcaddr(a->ifa_addr, ip) < 0)
			continue;
		for(j = 0; j < nn; j++)
			if(strcmp(names[j], a->ifa_name) == 0)
				break;
		if(j == nn && nn < nelem(names))
			names[nn++] = a->ifa_name;
	}
	if(i < 0 || i >= nn){
		freeifaddrs(ifa);
		return -1;
	}
	nether = 0;
	for(j = 0; j < i; j++)
		if(strcmp(names[j], "lo") != 0)
			nether++;
	if(strcmp(names[i], "lo") == 0)
		strcpy(dev, "/dev/null");
	else
		snprint(dev, sizeof dev, "/net/ether%d", nether);
	m = snprint(buf, n, "device %s maxtu 1500 sendra 0 recvra 0 mflag 0 oflag 0"
		" maxraint 600000 minraint 600000 linkmtu 0 reachtime 0 rxmitra 0 ttl 255 routerlt 0"
		" pktin 0 pktout 0 errin 0 errout 0 speed 0 delay 0\n", dev);
	for(a = ifa; a != nil; a = a->ifa_next){
		if(strcmp(a->ifa_name, names[i]) != 0 || ifcaddr(a->ifa_addr, ip) < 0)
			continue;
		if(ifcaddr(a->ifa_netmask, mask) < 0)
			memset(mask, 0xff, IPaddrlen);
		if(a->ifa_addr->sa_family == AF_INET)
			memset(mask, 0xff, IPv4off);
		plen = 0;
		for(k = 0; k < IPaddrlen; k++){
			net[k] = ip[k] & mask[k];
			plen += __builtin_popcount(mask[k]);
		}
		m += snprint(buf+m, n-m, "\t%-40I /%-9d %-40I %-12d %-12d\n", ip, plen, net, 0, 0);
	}
	freeifaddrs(ifa);
	return m;
}

/*
 * A UDP announce. A port of 0 is a client, such as dns, and binds all
 * addresses. A fixed port on all addresses binds loopback without -A.
 */
int
so_udpannounce(uchar *laddr, ushort lport)
{
	uchar addr[IPaddrlen];
	int fd;

	ipmove(addr, laddr);
	if(!netany && lport != 0 && ipcmp(addr, IPnoaddr) == 0)
		parseip(addr, "127.0.0.1");
	fd = so_socket(S_UDP, addr);
	if(waserror()){
		close(fd);
		nexterror();
	}
	so_bind(fd, 0, lport, addr);
	poperror();
	return fd;
}

static void
tosockaddr(struct sockaddr_storage *ss, int fam, uchar *ip, ushort port)
{
	memset(ss, 0, sizeof *ss);
	ss->ss_family = fam;
	if(fam == AF_INET){
		hnputs(&((struct sockaddr_in*)ss)->sin_port, port);
		v6tov4((uchar*)&((struct sockaddr_in*)ss)->sin_addr.s_addr, ip);
	}else{
		hnputs(&((struct sockaddr_in6*)ss)->sin6_port, port);
		memmove(&((struct sockaddr_in6*)ss)->sin6_addr, ip, IPaddrlen);
	}
}

/* One datagram, and its sender in 9front's 16-byte form. */
int
so_recvfrom(int fd, void *d, int n, uchar *raddr, ushort *rport)
{
	struct sockaddr_storage ss;
	socklen_t len;
	int r;

	len = sizeof ss;
	r = recvfrom(fd, d, n, 0, (struct sockaddr*)&ss, &len);
	if(r < 0)
		return r;
	ipmove(raddr, IPnoaddr);
	*rport = 0;
	if(ss.ss_family == AF_INET){
		v4tov6(raddr, (uchar*)&((struct sockaddr_in*)&ss)->sin_addr.s_addr);
		*rport = nhgets(&((struct sockaddr_in*)&ss)->sin_port);
	}else if(ss.ss_family == AF_INET6){
		memmove(raddr, &((struct sockaddr_in6*)&ss)->sin6_addr, IPaddrlen);
		*rport = nhgets(&((struct sockaddr_in6*)&ss)->sin6_port);
	}
	return r;
}

int
so_sendto(int fd, void *d, int n, uchar *raddr, ushort rport)
{
	struct sockaddr_storage ss;
	socklen_t len;
	int fam;

	len = sizeof fam;
	if(getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &fam, &len) < 0)
		return -1;
	tosockaddr(&ss, fam, raddr, rport);
	return sendto(fd, d, n, 0, (struct sockaddr*)&ss, addrlen(&ss));
}
