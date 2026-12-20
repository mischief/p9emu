// SPDX-License-Identifier: ISC
/*
 * One client connection is one Plan 9 process. A thread for each
 * connection reads requests, runs them as that process, and replies.
 */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include "lib/p9sys.h"
#include "lib/sock.h"
#include "lib/wire.h"
#include "server.h"

typedef struct p9emu_wire_req Wreq;
typedef struct p9emu_wire_rep Wrep;

typedef struct Conn Conn;
struct Conn {
	int fd;
	uchar *in;
	uchar *out;
};

/* The process that booted the server. New processes copy its namespace. */
Proc *bootproc;

/* Return the next NUL-terminated string in the request data, or nil. */
static char*
nextstr(char **p, char *e)
{
	char *s, *z;

	s = *p;
	if(s >= e)
		return nil;
	z = memchr(s, 0, e - s);
	if(z == nil)
		return nil;
	*p = z + 1;
	return s;
}

static long
clampcount(uvlong n)
{
	return n > P9EMU_WIRE_MAXDATA ? P9EMU_WIRE_MAXDATA : (long)n;
}

/* Put the error of a failed call into up->syserrstr, as the wrappers do. */
static int
syserr(void)
{
	kstrcpy(up->syserrstr, up->errstr, ERRMAX);
	return -1;
}

static int
fd2path(int fd, char *buf, uint n)
{
	if(waserror())
		return syserr();
	_sysfd2path(fd, buf, n);
	poperror();
	return 0;
}

/* rfork without RFPROC: replace this process's groups, as sysrfork does. */
static int
rforkgroups(ulong flag)
{
	Fgrp *ofg;
	Pgrp *opg;
	Rgrp *org;

	if(waserror())
		return syserr();
	if((flag & (P9_RFFDG|P9_RFCFDG)) == (P9_RFFDG|P9_RFCFDG)
	|| (flag & (P9_RFNAMEG|P9_RFCNAMEG)) == (P9_RFNAMEG|P9_RFCNAMEG)
	|| (flag & (P9_RFPROC|P9_RFMEM|P9_RFNOWAIT)) != 0)
		error(Ebadarg);
	if(flag & (P9_RFFDG|P9_RFCFDG)){
		ofg = up->fgrp;
		up->fgrp = dupfgrp(flag & P9_RFFDG ? ofg : nil);
		closefgrp(ofg);
	}
	if(flag & (P9_RFNAMEG|P9_RFCNAMEG)){
		opg = up->pgrp;
		up->pgrp = newpgrp();
		if(flag & P9_RFNAMEG)
			pgrpcpy(up->pgrp, opg);
		closepgrp(opg);
	}
	if(flag & P9_RFREND){
		org = up->rgrp;
		up->rgrp = newrgrp();
		closergrp(org);
	}
	/* TODO: RFENVG, RFCENVG and RFNOMNT; drawterm has one environment. */
	poperror();
	return 0;
}

static vlong
badarg(void)
{
	kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
	return -1;
}

static vlong
dispatch(Wreq *q, char *d, char *e, uchar *out, uint *outlen)
{
	char *s1, *s2;
	int fd[2];
	vlong r;

	s1 = nextstr(&d, e);
	switch(q->nr){
	case P9_SYS_OPEN:
		return s1 ? sysopen(s1, (int)q->a[0]) : badarg();
	case P9_SYS_CREATE:
		return s1 ? syscreate(s1, (int)q->a[0], (ulong)q->a[1]) : badarg();
	case P9_SYS_CLOSE:
		return sysclose((int)q->a[0]);
	case P9_SYS_DUP:
		return sysdup((int)q->a[0], (int)q->a[1]);
	case P9_SYS_PREAD:
		r = syspread((int)q->a[0], out, clampcount(q->a[1]), (vlong)q->a[2]);
		if(r > 0)
			*outlen = r;
		return r;
	case P9_SYS_PWRITE:
		/* Data is not a string: take all of it. */
		d = (char*)(q + 1);
		return syspwrite((int)q->a[0], d, e - d, (vlong)q->a[1]);
	case P9_SYS_SEEK:
		return sysseek((int)q->a[0], (vlong)q->a[1], (int)q->a[2]);
	case P9_SYS_STAT:
		if(s1 == nil)
			return badarg();
		r = sysstat(s1, out, clampcount(q->a[0]));
		if(r > 0)
			*outlen = r;
		return r;
	case P9_SYS_FSTAT:
		r = sysfstat((int)q->a[0], out, clampcount(q->a[1]));
		if(r > 0)
			*outlen = r;
		return r;
	case P9_SYS_WSTAT:
		return s1 ? syswstat(s1, (uchar*)d, e - d) : badarg();
	case P9_SYS_FWSTAT:
		d = (char*)(q + 1);
		return sysfwstat((int)q->a[0], (uchar*)d, e - d);
	case P9_SYS_CHDIR:
		return s1 ? syschdir(s1) : badarg();
	case P9_SYS_REMOVE:
		return s1 ? sysremove(s1) : badarg();
	case P9_SYS_FD2PATH:
		r = fd2path((int)q->a[0], (char*)out, clampcount(q->a[1]));
		if(r == 0)
			*outlen = strlen((char*)out) + 1;
		return r;
	case P9_SYS_BIND:
		s2 = nextstr(&d, e);
		return s1 && s2 ? sysbind(s1, s2, (int)q->a[0]) : badarg();
	case P9_SYS_MOUNT:
		s2 = nextstr(&d, e);
		if(s1 == nil || s2 == nil)
			return badarg();
		return sysmount((int)q->a[0], (int)q->a[1], s1, (int)q->a[2], s2);
	case P9_SYS_UNMOUNT:
		s2 = nextstr(&d, e);
		if(s1 == nil || s2 == nil)
			return badarg();
		return sysunmount(q->a[0] ? s1 : nil, s2);
	case P9_SYS_PIPE:
		r = syspipe(fd);
		if(r == 0){
			memmove(out, fd, sizeof fd);
			*outlen = sizeof fd;
		}
		return r;
	case P9_SYS_RFORK:
		return rforkgroups((ulong)q->a[0]);
	default:
		snprint(up->syserrstr, ERRMAX, "p9emu server: syscall %ud not implemented", q->nr);
		return -1;
	}
}

static int
reply(Conn *c, vlong ret, uint len)
{
	Wrep *rp;

	rp = (Wrep*)c->out;
	memset(rp, 0, sizeof *rp);
	rp->ret = ret;
	rp->len = len;
	if(ret < 0)
		kstrcpy(rp->err, up->syserrstr, sizeof rp->err);
	return p9emu_sock_send(c->fd, c->out, sizeof *rp + len) < 0 ? -1 : 0;
}

/* Receive HELLO with fds 0, 1 and 2, and make them this process's fds. */
static int
hello(Conn *c)
{
	Wreq q;
	int hfd[3], i;

	if(p9emu_sock_recv_fds(c->fd, &q, sizeof q, hfd, 3) != sizeof q || q.nr != P9EMU_WIRE_HELLO)
		return -1;
	for(i = 0; i < 3; i++)
		if(newfd(lfdchan((void*)(uintptr)hfd[i])) != i)
			return -1;
	return reply(c, 0, 0);
}

static Proc*
newclientproc(void)
{
	Proc *p;

	p = newproc();
	_setproc(p);
	p->fgrp = dupfgrp(nil);
	p->rgrp = newrgrp();
	p->pgrp = newpgrp();
	pgrpcpy(p->pgrp, bootproc->pgrp);
	p->slash = cclone(bootproc->slash);
	p->dot = cclone(bootproc->dot);
	return p;
}

static void
freeclientproc(Proc *p)
{
	closefgrp(p->fgrp);
	closepgrp(p->pgrp);
	closergrp(p->rgrp);
	cclose(p->slash);
	cclose(p->dot);
	free(p);
}

static void*
connproc(void *v)
{
	Conn *c;
	Wreq *q;
	Proc *p;
	ssize_t n;
	uint outlen;
	vlong r;

	c = v;
	p = newclientproc();
	if(hello(c) < 0)
		goto out;
	q = (Wreq*)c->in;
	for(;;){
		n = p9emu_sock_recv(c->fd, c->in, P9EMU_WIRE_MSGMAX);
		if(n < (ssize_t)sizeof *q || q->len != n - sizeof *q)
			break;
		outlen = 0;
		r = dispatch(q, (char*)(q + 1), (char*)c->in + n, c->out + sizeof(Wrep), &outlen);
		if(reply(c, r, outlen) < 0)
			break;
	}
out:
	freeclientproc(p);
	close(c->fd);
	free(c->in);
	free(c->out);
	free(c);
	return nil;
}

/* Accept connections forever. */
void
serve(int lfd)
{
	pthread_attr_t attr;
	pthread_t t;
	Conn *c;
	int fd;

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	for(;;){
		fd = p9emu_sock_accept(lfd);
		if(fd < 0)
			panic("accept: %s", strerror(-fd));
		c = mallocz(sizeof *c, 1);
		c->fd = fd;
		c->in = malloc(P9EMU_WIRE_MSGMAX);
		c->out = malloc(P9EMU_WIRE_MSGMAX);
		if(c->in == nil || c->out == nil || pthread_create(&t, &attr, connproc, c) != 0)
			panic("out of memory for a connection");
	}
}
