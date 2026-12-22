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

/* The process that booted the server. New processes copy its namespace. */
Proc *bootproc;

/* Return the next NUL-terminated string in the request data, or nil. */
/* The arguments of HOSTPID and NOTEFD: the Linux process of c. */
static void
sethostpid(Conn *c, uint64_t *a)
{
	c->hostpid = a[0];
	c->sysureg = a[1];
	c->sysureglen = a[2] <= 512 ? a[2] : 0;
}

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
int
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
rforkgroups(Conn *c, ulong flag)
{
	Fgrp *ofg;
	Pgrp *opg;
	Rgrp *org;
	Egrp *oeg;

	if(waserror())
		return syserr();
	if((flag & (P9_RFFDG|P9_RFCFDG)) == (P9_RFFDG|P9_RFCFDG)
	|| (flag & (P9_RFNAMEG|P9_RFCNAMEG)) == (P9_RFNAMEG|P9_RFCNAMEG)
	|| (flag & (P9_RFENVG|P9_RFCENVG)) == (P9_RFENVG|P9_RFCENVG)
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
		pgrpcpy(up->pgrp, opg, flag & P9_RFNAMEG ? RFNAMEG : 0);
		closepgrp(opg);
	}
	if(flag & P9_RFREND){
		org = up->rgrp;
		up->rgrp = newrgrp();
		closergrp(org);
	}
	if(flag & (P9_RFENVG|P9_RFCENVG)){
		oeg = up->egrp;
		up->egrp = newegrp();
		if(flag & P9_RFENVG)
			envcpy(up->egrp, oeg);
		closeegrp(oeg);
	}
	if(flag & P9_RFNOMNT)
		devmask(up->pgrp, 1, nomntdevs);
	if(flag & P9_RFNOTEG)
		up->noteid = up->pid;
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
dispatch(Conn *c, Wreq *q, char *d, char *e, uchar *out, uint *outlen, int *outfd)
{
	char *s1, *s2;
	int fd[2];
	vlong r;

	s1 = nextstr(&d, e);
	switch(q->nr){
	case P9_SYS_EXEC:
		return s1 ? execopen(s1, out, outfd) : badarg();
	case P9EMU_WIRE_EXECCOMMIT:
		return execcommit(c, s1, d, e);
	case P9EMU_WIRE_HOSTPID:
		sethostpid(c, q->a);
		return 0;
	case P9EMU_WIRE_STOP:
		return stopreq(c, q->a[0], q->a[1], (char*)(q + 1), e, out, outlen);
	case P9EMU_WIRE_BROKEN:
		return brokenreq(c, q->a[0], q->a[1], (char*)(q + 1), e);
	case P9EMU_WIRE_ARGS:
		s1 = procargs(up);
		r = strlen(s1);
		if(r > P9EMU_WIRE_MAXDATA)
			r = P9EMU_WIRE_MAXDATA;
		memmove(out, s1, r);
		free(s1);
		*outlen = r;
		return r;
	case P9_SYS_EXITS:
		setexits(c, s1 ? s1 : "", q->a[0], q->a[1]);
		return 0;
	case P9_SYS_RENDEZVOUS:
		return rendezvous(q->a[0], q->a[1], out, outlen);
	case P9_SYS_AWAIT:
		r = await(c, (char*)out, clampcount(q->a[0]));
		if(r > 0)
			*outlen = r;
		return r;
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
	case P9_SYS_FAUTH:
		return s1 ? sysfauth((int)q->a[0], s1) : badarg();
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
		return sysmount9((int)q->a[0], (int)q->a[1], s1, (int)q->a[2], s2);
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
		if((ulong)q->a[0] & P9_RFPROC)
			return forkproc(c, (ulong)q->a[0], outfd);
		return rforkgroups(c, (ulong)q->a[0]);
	default:
		snprint(up->syserrstr, ERRMAX, "p9emu server: syscall %ud not implemented", q->nr);
		return -1;
	}
}

/* Send the reply, with the fds that are not -1. The reply closes them. */
static int
reply(Conn *c, vlong ret, uint len, int *fd)
{
	Wrep *rp;
	int r, nfd;

	rp = (Wrep*)c->out;
	memset(rp, 0, sizeof *rp);
	rp->ret = ret;
	rp->len = len;
	/* The client reads the note socket only when told. */
	lock(&c->notelk);
	if(c->notesent || c->stopsent)
		rp->flags |= P9EMU_WIRE_RNOTE;
	c->notesent = 0;
	c->stopsent = 0;
	unlock(&c->notelk);
	if(c->proc != nil && c->proc->argsnew)
		rp->flags |= P9EMU_WIRE_RARGS;
	if(ret < 0)
		kstrcpy(rp->err, up->syserrstr, sizeof rp->err);
	nfd = fd[0] < 0 ? 0 : fd[1] < 0 ? 1 : 2;
	if(nfd == 0)
		return p9emu_sock_send(c->fd, c->out, sizeof *rp + len) < 0 ? -1 : 0;
	r = p9emu_sock_send_fds(c->fd, c->out, sizeof *rp + len, fd, nfd);
	while(nfd > 0)
		close(fd[--nfd]);
	return r < 0 ? -1 : 0;
}

/* Receive HELLO with fds 0, 1 and 2, and make them this process's fds. */
static int
hello(Conn *c)
{
	Wreq q;
	Chan *ch;
	int hfd[3], nofd[2], i;

	if(p9emu_sock_recv_fds(c->fd, &q, sizeof q, hfd, 3) != sizeof q || q.nr != P9EMU_WIRE_HELLO)
		return -1;
	for(i = 0; i < 3; i++){
		ch = lfdchan((void*)(uintptr)hfd[i]);
		/* rc and others take a fd whose path ends in /dev/cons as the console. */
		if(isatty(hfd[i])){
			pathclose(ch->path);
			ch->path = addelem(addelem(newpath("/"), "dev", nil), "cons", nil);
		}
		if(newfd(ch, 0) != i)
			return -1;
	}
	nofd[0] = nofd[1] = -1;
	return reply(c, up->pid, 0, nofd);
}

/*
 * The namespace and environment that processes started from Linux copy,
 * if a process set them with "bootns" in its ctl file. Else they copy
 * bootproc's.
 */
static struct {
	QLock	lk;
	Pgrp	*pgrp;
	Egrp	*egrp;
	Chan	*slash;
	Chan	*dot;
} bootns;

/* Make the namespace and environment of p the ones later clients copy. */
void
setbootns(Proc *p)
{
	Pgrp *pg, *opg;
	Egrp *eg, *oeg;
	Chan *slash, *dot, *oslash, *odot;

	pg = newpgrp();
	pgrpcpy(pg, p->pgrp, RFNAMEG);
	eg = newegrp();
	envcpy(eg, p->egrp);
	slash = cclone(p->slash);
	dot = cclone(p->dot);
	qlock(&bootns.lk);
	opg = bootns.pgrp;
	oeg = bootns.egrp;
	oslash = bootns.slash;
	odot = bootns.dot;
	bootns.pgrp = pg;
	bootns.egrp = eg;
	bootns.slash = slash;
	bootns.dot = dot;
	qunlock(&bootns.lk);
	if(opg != nil){
		closepgrp(opg);
		closeegrp(oeg);
		cclose(oslash);
		cclose(odot);
	}
}

/* A process started from Linux: a copy of the boot namespace. */
static Proc*
newbootchild(Conn *c)
{
	Proc *p;

	p = newproc();
	p->fgrp = dupfgrp(nil);
	p->rgrp = newrgrp();
	p->pgrp = newpgrp();
	p->egrp = newegrp();
	qlock(&bootns.lk);
	if(bootns.pgrp != nil){
		pgrpcpy(p->pgrp, bootns.pgrp, RFNAMEG);
		envcpy(p->egrp, bootns.egrp);
		p->slash = cclone(bootns.slash);
		p->dot = cclone(bootns.dot);
	}else{
		pgrpcpy(p->pgrp, bootproc->pgrp, RFNAMEG);
		envcpy(p->egrp, bootproc->egrp);
		p->slash = cclone(bootproc->slash);
		p->dot = cclone(bootproc->dot);
	}
	qunlock(&bootns.lk);
	p->arg = c;
	p->sess = mallocz(sizeof *p->sess, 1);
	if(p->sess == nil)
		panic("no memory for a session");
	p->sess->ref = 1;
	return p;
}

static int nconn;	/* connections that have not ended */

static void*
connproc(void *v)
{
	Conn *c;
	Wreq *q;
	ssize_t n;
	uint outlen;
	int outfd[2], infd;
	vlong r;

	c = v;
	c->thr = pthread_self();
	if(c->proc == nil){
		_setproc(bootproc);
		c->proc = newbootchild(c);
		c->proc->time[TReal] = msnow();
		c->proc->noteid = c->proc->pid;
		_setproc(c->proc);
		procadd(c);
		if(hello(c) < 0)
			goto out;
	}else
		_setproc(c->proc);
	q = (Wreq*)c->in;
	for(;;){
		n = p9emu_sock_recv_fd(c->fd, c->in, P9EMU_WIRE_MSGMAX, &infd);
		if(n < (ssize_t)sizeof *q || q->len != n - sizeof *q){
			if(infd >= 0)
				close(infd);
			break;
		}
		outlen = 0;
		outfd[0] = outfd[1] = -1;
		if(q->nr == P9EMU_WIRE_NOTEFD){
			sethostpid(c, q->a);
			r = notestart(c, infd);
		}
		else{
			if(infd >= 0)
				close(infd);
			notebegin(c, q->nr, q->flags, q->seq);
			r = dispatch(c, q, (char*)(q + 1), (char*)c->in + n,
				c->out + sizeof(Wrep), &outlen, outfd);
			noteend(c);
		}
		if(reply(c, r, outlen, outfd) < 0)
			break;
	}
out:
	procdel(c);
	notestop(c);
	connexit(c);
	close(c->fd);
	free(c->in);
	free(c->out);
	free(c);
	__atomic_sub_fetch(&nconn, 1, __ATOMIC_SEQ_CST);
	return nil;
}

/* The connections that have not ended, for the idle exit. */
int
connections(void)
{
	return __atomic_load_n(&nconn, __ATOMIC_SEQ_CST);
}

Conn*
newconn(int fd)
{
	Conn *c;

	__atomic_add_fetch(&nconn, 1, __ATOMIC_SEQ_CST);
	c = mallocz(sizeof *c, 1);
	c->fd = fd;
	c->notefd = -1;
	c->basepri = 10;	/* PriNormal */
	c->wired = -1;
	c->in = malloc(P9EMU_WIRE_MSGMAX);
	c->out = malloc(P9EMU_WIRE_MSGMAX);
	if(c->in == nil || c->out == nil)
		panic("out of memory for a connection");
	return c;
}

void
startconn(Conn *c)
{
	pthread_attr_t attr;
	pthread_t t;

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	if(pthread_create(&t, &attr, connproc, c) != 0)
		panic("cannot start a connection thread");
	pthread_attr_destroy(&attr);
}

/* Accept connections forever. */
void
serve(int lfd)
{
	int fd;

	for(;;){
		fd = p9emu_sock_accept(lfd);
		if(fd < 0)
			panic("accept: %s", strerror(-fd));
		startconn(newconn(fd));
	}
}
