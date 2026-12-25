// SPDX-License-Identifier: ISC
/* Process creation, exec and wait, as sysrfork, sysexec and sysawait do. */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include "lib/p9sys.h"
#include "server.h"

enum {
	Maxexec = 256*1024*1024,	/* largest binary exec reads */
	Execio = 8192,
};

/* The process that booted the server. New processes copy its namespace. */
Proc *bootproc;

/* Guards the parent, child and wait fields of every Proc. */
static Lock waitlk;

/* Milliseconds, for Proc.time[]. */
ulong
msnow(void)
{
	return hostnsec() / 1000000;
}

static void
setgroups(Conn *nc, Proc *p, ulong flag)
{
	if(flag & P9_RFFDG)
		p->fgrp = dupfgrp(up->fgrp);
	else if(flag & P9_RFCFDG)
		p->fgrp = dupfgrp(nil);
	else{
		incref(up->fgrp);
		p->fgrp = up->fgrp;
	}
	if(flag & (P9_RFNAMEG|P9_RFCNAMEG)){
		p->pgrp = newpgrp();
		pgrpcpy(p->pgrp, up->pgrp, flag & P9_RFNAMEG ? RFNAMEG : 0);
	}else{
		incref(up->pgrp);
		p->pgrp = up->pgrp;
	}
	if(flag & P9_RFREND)
		p->rgrp = newrgrp();
	else{
		incref(up->rgrp);
		p->rgrp = up->rgrp;
	}
	if(flag & (P9_RFENVG|P9_RFCENVG)){
		p->egrp = newegrp();
		if(flag & P9_RFENVG)
			envcpy(p->egrp, up->egrp);
	}else{
		p->egrp = up->egrp;
		incref(p->egrp);
	}

	if(flag & P9_RFNOMNT)
		devmask(p->pgrp, 1, nomntdevs);
	p->slash = cclone(up->slash);
	p->dot = cclone(up->dot);
}

/*
 * Make the child of an rfork with RFPROC, as sysrfork does, in the new
 * connection nc. The transport starts it. Returns the pid, or -1.
 */
vlong
forkchild(Conn *c, Conn *nc, ulong flag)
{
	Proc *p;

	if((flag & (P9_RFFDG|P9_RFCFDG)) == (P9_RFFDG|P9_RFCFDG)
	|| (flag & (P9_RFNAMEG|P9_RFCNAMEG)) == (P9_RFNAMEG|P9_RFCNAMEG)
	|| (flag & (P9_RFENVG|P9_RFCENVG)) == (P9_RFENVG|P9_RFCENVG)){
		kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
		return -1;
	}
	p = newproc();
	if(waserror())
		return syserr();
	setgroups(nc, p, flag);
	poperror();

	nc->proc = p;
	p->arg = nc;
	kstrcpy(p->text, up->text, KNAMELEN);
	kstrcpy(p->user, up->user, KNAMELEN);
	p->noteid = flag & P9_RFNOTEG ? p->pid : up->noteid;
	nc->hang = c->hang;
	nc->basepri = c->basepri;
	nc->fixedpri = c->fixedpri;
	nc->wired = c->wired;
	nc->noswap = c->noswap;
	nc->privatemem = c->privatemem;
	if(c->text != nil){
		incref(c->text);
		nc->text = c->text;
	}
	memmove(nc->hdr, c->hdr, sizeof nc->hdr);
	if(up->args != nil)
		p->args = strdup(up->args);
	p->time[TReal] = msnow();
	p->parentpid = up->pid;
	if((p->sess = up->sess) != nil)
		incref(p->sess);
	lock(&waitlk);
	if((flag & P9_RFNOWAIT) == 0){
		p->parent = up;
		p->sib = up->child;
		up->child = p;
		up->nchild++;
	}
	unlock(&waitlk);
	procadd(nc);
	return p->pid;
}

/*
 * Read the file that name resolves to, and give it to put in pieces of
 * at most Execio bytes, with buf to hold them. This changes nothing in
 * the process: exec can still fail.
 */
vlong
execread(char *name, uchar *buf, int (*put)(void*, uchar*, long), void *arg)
{
	Conn *cn = up->arg;
	Chan *volatile c;
	vlong off;
	long n;

	c = nil;
	if(waserror()){
		if(c != nil)
			cclose(c);
		return syserr();
	}
	c = namec(name, Aopen, OEXEC, 0);
	memset(cn->nhdr, 0, sizeof cn->nhdr);
	for(off = 0;; off += n){
		n = devtab[c->type]->read(c, buf, Execio, off);
		if(n <= 0)
			break;
		if(off == 0)
			memmove(cn->nhdr, buf, n < sizeof cn->nhdr ? n : sizeof cn->nhdr);
		if(off + n > Maxexec)
			error(Etoobig);
		if(put(arg, buf, n) < 0)
			error(Eio);
	}
	poperror();
	/* Keep the image for /proc/n/text, as 9front's text segment does. */
	if(cn->ntext != nil)
		cclose(cn->ntext);
	cn->ntext = c;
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
	free(up->args);
	up->args = q;
	unlock(&c->notelk);
	/* As 9front's sysexec: hang stops the new image before it runs. */
	c->privatemem = 0;
	c->noswap = 0;
	if(c->hang){
		c->procctl = PCstop;
		ctlsend(c, "stop");
	}
	settext(c);
	f = up->fgrp;
	for(i = 0; i <= f->maxfd; i++){
		ch = f->fd[i];
		if(ch != nil && (f->flag[i] & CCEXEC))
			sysclose(i);
	}
	return 0;
}

void
setexits(Conn *c, char *msg, ulong utime, ulong stime)
{
	c->proc->time[TUser] = utime;
	c->proc->time[TSys] = stime;
	free(c->exitmsg);
	c->exitmsg = strdup(msg);
}

static int
haswait(void *v)
{
	return ((Proc*)v)->waitq != nil;
}

vlong
await(Conn *c, char *buf, long n)
{
	Waitq *w;
	long len;

	USED(c);
	lock(&waitlk);
	if(up->waitq == nil && up->nchild == 0){
		unlock(&waitlk);
		kstrcpy(up->syserrstr, Enochild, ERRMAX);
		return -1;
	}
	unlock(&waitlk);
	if(waserror())
		return syserr();
	sleep(&up->waitr, haswait, up);
	poperror();

	lock(&waitlk);
	w = up->waitq;
	up->waitq = w->next;
	unlock(&waitlk);
	len = strlen(w->msg);
	if(len > n)
		len = n;
	memmove(buf, w->msg, len);
	free(w->msg);
	free(w);
	return len;
}

/*
 * Take the oldest wait message of p for /proc/n/wait, or nil. Then *none
 * says whether p has no children to wait for.
 */
char*
waitpop(Proc *p, int *none)
{
	Waitq *w;
	char *msg;

	lock(&waitlk);
	w = p->waitq;
	if(w != nil)
		p->waitq = w->next;
	*none = w == nil && p->nchild == 0;
	unlock(&waitlk);
	if(w == nil)
		return nil;
	msg = w->msg;
	free(w);
	return msg;
}

/* The count of wait messages of p. */
int
waitcount(Proc *p)
{
	Waitq *w;
	int n;

	n = 0;
	lock(&waitlk);
	for(w = p->waitq; w != nil; w = w->next)
		n++;
	unlock(&waitlk);
	return n;
}

static void
queuewait(Proc *par, char *msg)
{
	Waitq *w, **l;

	w = mallocz(sizeof *w, 1);
	w->msg = msg;
	for(l = &par->waitq; *l != nil; l = &(*l)->next)
		;
	*l = w;
}

static void
unlinkchild(Proc *par, Proc *p)
{
	Proc **l;

	for(l = &par->child; *l != nil; l = &(*l)->sib)
		if(*l == p){
			*l = p->sib;
			break;
		}
}

/* Send the wait message to the parent, once. */
void
exitwait(Conn *c)
{
	Proc *p, *ch, *par;
	char *msg, *st;
	ulong t[3];

	if(c->waitsent)
		return;
	c->waitsent = 1;
	p = c->proc;
	/* As in 9front's pexit: a status names the process. */
	st = nil;
	if(c->exitmsg == nil || c->exitmsg[0] != 0)
		st = smprint("%s %lud: %s", p->text, p->pid,
			c->exitmsg != nil ? c->exitmsg : "killed");

	/* As in 9front, the times include the children that exited. */
	lock(&waitlk);
	t[TUser] = p->time[TUser] + p->time[TCUser];
	t[TSys] = p->time[TSys] + p->time[TCSys];
	t[TReal] = msnow() - p->time[TReal];
	unlock(&waitlk);
	msg = smprint("%d %lud %lud %lud %q", p->pid, t[TUser], t[TSys], t[TReal],
		st != nil ? st : "");
	free(st);

	lock(&waitlk);
	for(ch = p->child; ch != nil; ch = ch->sib)
		ch->parent = nil;
	p->child = nil;
	if((par = p->parent) != nil){
		unlinkchild(par, p);
		queuewait(par, msg);
		par->time[TCUser] += t[TUser];
		par->time[TCSys] += t[TSys];
		par->time[TCReal] += t[TReal];
		par->nchild--;
		wakeup(&par->waitr);
		msg = nil;
	}
	unlock(&waitlk);
	free(msg);
}

/* The client is gone: send the wait message and free the process. */
void
connexit(Conn *c)
{
	Proc *p;
	Waitq *w;

	exitwait(c);
	p = c->proc;
	while((w = p->waitq) != nil){
		p->waitq = w->next;
		free(w->msg);
		free(w);
	}
	free(c->exitmsg);
	free(p->args);
	/* A Broken process closed these already. */
	if(p->fgrp != nil)
		closefgrp(p->fgrp);
	if(p->pgrp != nil)
		closepgrp(p->pgrp);
	if(p->rgrp != nil)
		closergrp(p->rgrp);
	if(p->egrp != nil)
		closeegrp(p->egrp);
	closesession(p->sess);
	if(p->slash != nil)
		cclose(p->slash);
	if(p->dot != nil)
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

/* Put the error of a failed call into up->syserrstr, as the wrappers do. */
int
syserr(void)
{
	kstrcpy(up->syserrstr, up->errstr, ERRMAX);
	return -1;
}

/* rfork without RFPROC: replace this process's groups, as sysrfork does. */
int
rforkgroups(ulong flag)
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
Proc*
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
