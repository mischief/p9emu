// SPDX-License-Identifier: ISC
/* Process creation, exec and wait, as sysrfork, sysexec and sysawait do. */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include "lib/p9sys.h"
#include "lib/sock.h"
#include "server.h"

enum {
	Maxexec = 256*1024*1024,	/* largest binary exec reads */
	Execio = 8192,
};

/* Guards the parent, child and wait fields of every Conn. */
static Lock waitlk;

static void
setgroups(Conn *nc, Proc *p, ulong flag)
{
	if(flag & P9_RFFDG)
		p->fgrp = dupfgrp(up->fgrp);
	else if(flag & P9_RFCFDG)
		p->fgrp = dupfgrp(nil);
	else{
		incref(&up->fgrp->ref);
		p->fgrp = up->fgrp;
	}
	if(flag & (P9_RFNAMEG|P9_RFCNAMEG)){
		p->pgrp = newpgrp();
		p->pgrp->noattach = up->pgrp->noattach;
		if(flag & P9_RFNAMEG)
			pgrpcpy(p->pgrp, up->pgrp);
	}else{
		incref(&up->pgrp->ref);
		p->pgrp = up->pgrp;
	}
	if(flag & P9_RFREND)
		p->rgrp = newrgrp();
	else{
		incref(&up->rgrp->ref);
		p->rgrp = up->rgrp;
	}
	if(flag & (P9_RFENVG|P9_RFCENVG)){
		nc->egrp = newegrp();
		if(flag & P9_RFENVG)
			envcpy(nc->egrp, curegrp());
	}else{
		nc->egrp = curegrp();
		incref(&nc->egrp->ref);
	}
	if(flag & P9_RFNOMNT)
		p->pgrp->noattach = 1;
	p->slash = cclone(up->slash);
	p->dot = cclone(up->dot);
}

/*
 * Make the child process, a connection and a note socket for it. The
 * parent's client gets the other ends in ret_fd[0] and ret_fd[1], and
 * forks a Linux process to use them.
 */
vlong
forkproc(Conn *c, ulong flag, int *ret_fd)
{
	Conn *nc;
	Proc *p;
	int sv[2], nv[2];

	if((flag & (P9_RFFDG|P9_RFCFDG)) == (P9_RFFDG|P9_RFCFDG)
	|| (flag & (P9_RFNAMEG|P9_RFCNAMEG)) == (P9_RFNAMEG|P9_RFCNAMEG)
	|| (flag & (P9_RFENVG|P9_RFCENVG)) == (P9_RFENVG|P9_RFCENVG)){
		kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
		return -1;
	}
	if(p9emu_sock_pair(sv) < 0){
		kstrcpy(up->syserrstr, Enovmem, ERRMAX);
		return -1;
	}
	if(p9emu_sock_pair(nv) < 0){
		close(sv[0]);
		close(sv[1]);
		kstrcpy(up->syserrstr, Enovmem, ERRMAX);
		return -1;
	}
	p = newproc();
	nc = newconn(sv[0]);
	if(waserror()){
		close(sv[0]);
		close(sv[1]);
		close(nv[0]);
		close(nv[1]);
		return syserr();
	}
	setgroups(nc, p, flag);
	poperror();
	if(notestart(nc, nv[0]) < 0){
		close(nv[1]);
		nv[1] = -1;
	}

	nc->proc = p;
	p->arg = nc;
	kstrcpy(p->text, up->text, KNAMELEN);
	kstrcpy(p->user, up->user, KNAMELEN);
	nc->noteid = flag & P9_RFNOTEG ? p->pid : c->noteid;
	if(c->args != nil)
		nc->args = strdup(c->args);
	nc->start = hostnsec();
	lock(&waitlk);
	if((flag & P9_RFNOWAIT) == 0){
		nc->parent = c;
		nc->sib = c->child;
		c->child = nc;
		c->nchild++;
	}
	unlock(&waitlk);
	procadd(nc);
	startconn(nc);
	ret_fd[0] = sv[1];
	ret_fd[1] = nv[1];
	return p->pid;
}

/*
 * Copy the file that name resolves to into a memfd, for the client to
 * load. This changes nothing in the process: exec can still fail.
 */
vlong
execopen(char *name, uchar *buf, int *ret_fd)
{
	Chan *volatile c;
	volatile int fd;
	vlong off;
	long n;

	c = nil;
	fd = -1;
	if(waserror()){
		if(c != nil)
			cclose(c);
		if(fd >= 0)
			close(fd);
		return syserr();
	}
	c = namec(name, Aopen, OEXEC, 0);
	fd = p9emu_memfd("p9emu-exec");
	if(fd < 0)
		error(Enovmem);
	for(off = 0;; off += n){
		n = devtab[c->type]->read(c, buf, Execio, off);
		if(n <= 0)
			break;
		if(off + n > Maxexec)
			error(Etoobig);
		if(p9emu_fd_write_all(fd, buf, n) < 0)
			error(Eio);
	}
	poperror();
	cclose(c);
	*ret_fd = fd;
	return 0;
}

/* Exec goes ahead: close the fds opened with OCEXEC. */
int
execcommit(Conn *c, char *name, char *args, char *e)
{
	char *a, *q;
	Fmt fmt;

	Fgrp *f;
	Chan *ch;
	int i;

	if(name != nil){
		q = strrchr(name, '/');
		kstrcpy(up->text, q != nil ? q+1 : name, KNAMELEN);
	}
	/* The args follow the name, each with a NUL, as in /proc/n/args. */
	fmtstrinit(&fmt);
	for(a = args; a != nil && a < e; a += strlen(a)+1){
		if(memchr(a, 0, e - a) == nil)
			break;
		fmtprint(&fmt, a == args ? "%q" : " %q", a);
	}
	q = fmtstrflush(&fmt);
	lock(&c->notelk);
	free(c->args);
	c->args = q;
	unlock(&c->notelk);
	f = up->fgrp;
	for(i = 0; i <= f->maxfd; i++){
		ch = f->fd[i];
		if(ch != nil && (ch->flag & CCEXEC))
			sysclose(i);
	}
	return 0;
}

void
setexits(Conn *c, char *msg, ulong utime, ulong stime)
{
	c->utime = utime;
	c->stime = stime;
	free(c->exitmsg);
	c->exitmsg = strdup(msg);
}

static int
haswait(void *v)
{
	return ((Conn*)v)->wq != nil;
}

vlong
await(Conn *c, char *buf, long n)
{
	Wq *w;
	long len;

	lock(&waitlk);
	if(c->wq == nil && c->nchild == 0){
		unlock(&waitlk);
		kstrcpy(up->syserrstr, Enochild, ERRMAX);
		return -1;
	}
	unlock(&waitlk);
	if(waserror())
		return syserr();
	sleep(&c->waitr, haswait, c);
	poperror();

	lock(&waitlk);
	w = c->wq;
	c->wq = w->next;
	unlock(&waitlk);
	len = strlen(w->msg);
	if(len > n)
		len = n;
	memmove(buf, w->msg, len);
	free(w->msg);
	free(w);
	return len;
}

static void
queuewait(Conn *par, char *msg)
{
	Wq *w, **l;

	w = mallocz(sizeof *w, 1);
	w->msg = msg;
	for(l = &par->wq; *l != nil; l = &(*l)->next)
		;
	*l = w;
}

static void
unlinkchild(Conn *par, Conn *c)
{
	Conn **l;

	for(l = &par->child; *l != nil; l = &(*l)->sib)
		if(*l == c){
			*l = c->sib;
			break;
		}
}

/* The client is gone: send the wait message and free the process. */
void
connexit(Conn *c)
{
	Conn *ch;
	Wq *w;
	Proc *p;
	char *msg, *st;
	ulong ms, ut, syst;

	p = c->proc;
	ms = (hostnsec() - c->start) / 1000000;
	/* As in 9front's pexit: a status names the process. */
	st = nil;
	if(c->exitmsg == nil || c->exitmsg[0] != 0)
		st = smprint("%s %lud: %s", p->text, p->pid,
			c->exitmsg != nil ? c->exitmsg : "killed");

	/* As in 9front, the times include the children that exited. */
	lock(&waitlk);
	ut = c->utime + c->cutime;
	syst = c->stime + c->cstime;
	unlock(&waitlk);
	msg = smprint("%d %lud %lud %lud %q", p->pid, ut, syst, ms, st != nil ? st : "");
	free(st);

	lock(&waitlk);
	for(ch = c->child; ch != nil; ch = ch->sib)
		ch->parent = nil;
	c->child = nil;
	if(c->parent != nil){
		unlinkchild(c->parent, c);
		queuewait(c->parent, msg);
		c->parent->cutime += ut;
		c->parent->cstime += syst;
		c->parent->creal += ms;
		c->parent->nchild--;
		wakeup(&c->parent->waitr);
		msg = nil;
	}
	unlock(&waitlk);
	free(msg);

	while((w = c->wq) != nil){
		c->wq = w->next;
		free(w->msg);
		free(w);
	}
	free(c->exitmsg);
	free(c->args);
	closefgrp(p->fgrp);
	closepgrp(p->pgrp);
	closergrp(p->rgrp);
	closeegrp(c->egrp);
	cclose(p->slash);
	cclose(p->dot);
	free(p);
}

/* A line of /fd and /proc/n/fd, as 9front's procfdprint. */
int
fdprint(Chan *c, int fd, char *s, int ns)
{
	return snprint(s, ns, "%3d %.2s %C %4lud (%.16llux %lud %.2uX) %5lud %8lld %s\n",
		fd, &"r w rw"[(c->mode&3)<<1], devtab[c->type]->dc, c->dev,
		c->qid.path, c->qid.vers, c->qid.type, c->iounit, c->offset,
		c->path != nil ? c->path->s : "?");
}
