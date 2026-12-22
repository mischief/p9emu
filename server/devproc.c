// SPDX-License-Identifier: ISC
/*
 * #p: a part of 9front's devproc for the client processes. The formats
 * of status, fd and ns are the same as in 9front.
 */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include "server.h"

enum {
	Qdir,
	Qpdir,
	Qargs,
	Qctl,
	Qfd,
	Qnote,
	Qnoteid,
	Qnotepg,
	Qns,
	Qppid,
	Qstatus,
};

#define QTYPE(q)	((ulong)(q).path & 0xff)
#define QPID(q)	((ulong)((q).path >> 8))
#define PATH(pid, t)	(((uvlong)(pid) << 8) | (t))

static Dirtab procdir[] = {
	"args",	{Qargs},	0,	0660,
	"ctl",	{Qctl},	0,	0000,
	"fd",	{Qfd},	0,	0444,
	"note",	{Qnote},	0,	0000,
	"noteid",	{Qnoteid},	0,	0664,
	"notepg",	{Qnotepg},	0,	0000,
	"ns",	{Qns},	0,	0444,
	"ppid",	{Qppid},	0,	0444,
	"status",	{Qstatus},	0,	0444,
};

static Lock tablk;
static Conn *tab;

void
procadd(Conn *c)
{
	lock(&tablk);
	c->tabnext = tab;
	tab = c;
	/* A child forked while its session is killed ends too. */
	if(c->proc->sess != nil && c->proc->sess->dying)
		postnote(c->proc, 0, "kill", NExit);
	unlock(&tablk);
}

void
procdel(Conn *c)
{
	Conn **l;

	lock(&tablk);
	for(l = &tab; *l != nil; l = &(*l)->tabnext)
		if(*l == c){
			*l = c->tabnext;
			break;
		}
	unlock(&tablk);
}

/* End each process of session s, as 9front's Proc_exitme does. */
void
killsession(Session *s)
{
	Conn *pc;

	if(s == nil)
		return;
	lock(&tablk);
	s->dying = 1;
	for(pc = tab; pc != nil; pc = pc->tabnext)
		if(pc->proc->sess == s)
			postnote(pc->proc, 0, "kill", NExit);
	unlock(&tablk);
}

/* The window of t closed: end its session, as a machine powers off. */
void
killterm(struct Term *t)
{
	Conn *pc;

	lock(&tablk);
	for(pc = tab; pc != nil; pc = pc->tabnext)
		if(pc->proc->sess != nil && pc->proc->sess->term == t){
			pc->proc->sess->dying = 1;
			postnote(pc->proc, 0, "kill", NExit);
		}
	unlock(&tablk);
}

/* Under tablk. */
static Conn*
findpid(ulong pid)
{
	Conn *c;

	for(c = tab; c != nil; c = c->tabnext)
		if(c->proc->pid == pid)
			return c;
	return nil;
}

static int
procgen(Chan *c, char *name, Dirtab *_1, int _2, int s, Dir *dp)
{
	Qid q;
	Conn *pc;
	ulong pid;
	int i;
	char *e;

	USED(_1);
	USED(_2);
	if(s == DEVDOTDOT){
		devdir(c, (Qid){PATH(0, Qdir), 0, QTDIR}, "#p", 0, eve, DMDIR|0555, dp);
		return 1;
	}
	if(QTYPE(c->qid) == Qdir){
		lock(&tablk);
		if(name != nil){
			pid = strtoul(name, &e, 10);
			pc = *e == 0 ? findpid(pid) : nil;
		}else
			for(pc = tab, i = 0; pc != nil && i < s; pc = pc->tabnext)
				i++;
		if(pc == nil){
			unlock(&tablk);
			return -1;
		}
		pid = pc->proc->pid;
		snprint(up->genbuf, sizeof up->genbuf, "%lud", pid);
		q = (Qid){PATH(pid, Qpdir), 0, QTDIR};
		devdir(c, q, up->genbuf, 0, pc->proc->user, DMDIR|0555, dp);
		unlock(&tablk);
		return 1;
	}
	if(s >= nelem(procdir))
		return -1;
	pid = QPID(c->qid);
	q = (Qid){PATH(pid, procdir[s].qid.path), 0, QTFILE};
	/* As 9front: perm 0 means the process mode, 0640. */
	devdir(c, q, procdir[s].name, 0, up->user, procdir[s].perm ? procdir[s].perm : 0640, dp);
	return 1;
}

static Chan*
procattach(char *spec)
{
	return devattach('p', spec);
}

static Walkqid*
procwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, nil, 0, procgen);
}

static int
procstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, nil, 0, procgen);
}

static Chan*
procopen(Chan *c, int omode)
{
	if(QTYPE(c->qid) >= Qpdir && QTYPE(c->qid) != Qpdir){
		lock(&tablk);
		if(findpid(QPID(c->qid)) == nil){
			unlock(&tablk);
			error(Eprocdied);
		}
		unlock(&tablk);
	}
	return devopen(c, omode, nil, 0, procgen);
}

static void
procclose(Chan *c)
{
	USED(c);
}

static void
int2flag(int flag, char *s)
{
	if(flag == 0){
		*s = 0;
		return;
	}
	*s++ = '-';
	if(flag & MAFTER)
		*s++ = 'a';
	if(flag & MBEFORE)
		*s++ = 'b';
	if(flag & MCREATE)
		*s++ = 'c';
	if(flag & MCACHE)
		*s++ = 'C';
	*s = 0;
}

/* The namespace as bind and mount lines, in mount order, as 9front's readns. */
static char*
nstext(Pgrp *pg)
{
	Mount *t, *cm;
	Mhead *f, *mh;
	uvlong minid, best;
	char flag[10], *s, *l, *u, *srv;
	int i, j;

	s = smprint("");
	rlock(&pg->ns);
	for(minid = 0;; minid = best+1){
		best = ~(uvlong)0;
		cm = nil;
		mh = nil;
		for(i = 0; i < MNTHASH; i++)
			for(f = pg->mnthash[i]; f != nil; f = f->hash)
				for(j = 0; j < f->nmount; j++){
					t = f->mount[j];
					if(t->id >= minid && t->id < best){
						best = t->id;
						cm = t;
						mh = f;
					}
				}
		if(cm == nil)
			break;
		int2flag(cm->mflag, flag);
		if(bootspec(cm) != nil)
			l = smprint(*bootspec(cm) ? "mount %s '#s/boot' %q %q\n" : "mount %s '#s/boot' %q\n",
				flag, mh->from->path->s, bootspec(cm));
		else if(strcmp(cm->to->path->s, "#M") == 0){
			srv = cm->to->mchan->srvname;
			if(srv == nil)
				srv = cm->to->mchan->path->s;
			l = smprint(*cm->spec ? "mount %s %q %q %q\n" : "mount %s %q %q\n",
				flag, srv, mh->from->path->s, cm->spec);
		}
		else
			l = smprint("bind %s %q %q\n", flag, cm->to->path->s, mh->from->path->s);
		u = smprint("%s%s", s, l);
		free(s);
		free(l);
		s = u;
	}
	runlock(&pg->ns);
	return s;
}

static long
procread(Chan *c, void *va, long n, vlong off)
{
	Conn *pc;
	Proc *p;
	Pgrp *pg;
	Fgrp *fg;
	Chan *dot, *f;
	char *s, *t, buf[512];
	ulong ms;
	int i;
	long r;

	if(c->qid.type & QTDIR)
		return devdirread(c, va, n, nil, 0, procgen);
	lock(&tablk);
	pc = findpid(QPID(c->qid));
	if(pc == nil){
		unlock(&tablk);
		error(Eprocdied);
	}
	s = nil;
	pg = nil;
	fg = nil;
	dot = nil;
	switch(QTYPE(c->qid)){
	case Qargs:
		s = smprint("%s", pc->proc->args != nil ? pc->proc->args : pc->proc->text);
		break;
	case Qnoteid:
		s = smprint("%lud", pc->proc->noteid);
		break;
	case Qppid:
		s = smprint("%11lud ", pc->proc->parentpid);
		break;
	case Qstatus:
		p = pc->proc;
		ms = msnow() - p->time[TReal];
		s = smprint("%-27s %-27s %-11s %11lud %11lud %11lud %11lud %11lud %11lud %11lud %11lud %11lud\n",
			p->text, p->user, pc->insyscall ? pc->psstate : "Running",
			p->time[TUser], p->time[TSys], ms, p->time[TCUser], p->time[TCSys],
			p->time[TCReal], 0UL, 10UL, 10UL);
		break;
	case Qns:
		pg = pc->proc->pgrp;
		incref(pg);
		dot = pc->proc->dot;
		incref(dot);
		break;
	case Qfd:
		fg = pc->proc->fgrp;
		incref(fg);
		dot = pc->proc->dot;
		incref(dot);
		break;
	default:
		unlock(&tablk);
		error(Egreg);
	}
	unlock(&tablk);

	if(pg != nil){
		t = nstext(pg);
		s = smprint("%scd %q\n", t, dot->path->s);
		free(t);
		closepgrp(pg);
		cclose(dot);
	}
	if(fg != nil){
		s = smprint("%s\n", dot->path->s);
		lock(fg);
		for(i = 0; i <= fg->maxfd; i++){
			if((f = fg->fd[i]) == nil)
				continue;
			fdprint(f, i, buf, sizeof buf);
			t = smprint("%s%s", s, buf);
			free(s);
			s = t;
		}
		unlock(fg);
		closefgrp(fg);
		cclose(dot);
	}
	if(QTYPE(c->qid) == Qns){
		/* As 9front: each read returns one line. */
		t = s;
		while(*t != 0 && t - s < off)
			if((t = strchr(t, '\n')) == nil)
				break;
			else
				t++;
		r = 0;
		if(t != nil && t - s == off && *t != 0){
			r = strchr(t, '\n') - t + 1;
			if(r > n)
				r = n;
			memmove(va, t, r);
		}
	}else
		r = readstr(off, va, n, s);
	free(s);
	return r;
}

/* Scheduling and memory requests in 9front's ctl: Linux decides these. */
static int
ignoredctl(char *s)
{
	static char *ok[] = {"pri ", "wired ", "fixedpri ", "private", "noswap",
		"hang", "nohang", "start", "stop", "waitstop", "startstop",
		"closefiles", "close "};
	int i;

	for(i = 0; i < nelem(ok); i++)
		if(strncmp(s, ok[i], strlen(ok[i])) == 0)
			return 1;
	return 0;
}

static long
procwrite(Chan *c, void *va, long n, vlong off)
{
	Conn *pc;
	char buf[ERRMAX];
	ulong id;

	USED(off);
	if(n >= ERRMAX)
		error(Etoobig);
	memmove(buf, va, n);
	buf[n] = 0;
	lock(&tablk);
	pc = findpid(QPID(c->qid));
	if(pc == nil){
		unlock(&tablk);
		error(Eprocdied);
	}
	switch(QTYPE(c->qid)){
	case Qnote:
		postnote(pc->proc, 0, buf, NUser);
		break;
	case Qnotepg:
		id = pc->proc->noteid;
		for(pc = tab; pc != nil; pc = pc->tabnext)
			if(pc->proc->noteid == id)
				postnote(pc->proc, 0, buf, NUser);
		break;
	case Qctl:
		if(strncmp(buf, "kill", 4) == 0)
			postnote(pc->proc, 0, "sys: killed", NExit);
		else if(strcmp(buf, "interrupt") == 0)
			ctlinterrupt(pc, 1);
		else if(strcmp(buf, "nointerrupt") == 0)
			ctlinterrupt(pc, 0);
		else if(strcmp(buf, "bootns") == 0 || strcmp(buf, "bootns\n") == 0){
			/*
			 * p9emu: later Linux clients copy this namespace, as
			 * after a diskless boot. The writer must share it.
			 */
			if(pc->proc->pgrp != up->pgrp || !iseve()){
				unlock(&tablk);
				error(Eperm);
			}
			unlock(&tablk);
			setbootns(up);
			return n;
		}else if(!ignoredctl(buf)){
			unlock(&tablk);
			error(Ebadctl);
		}
		break;
	case Qnoteid:
		id = strtoul(buf, nil, 0);
		pc->proc->noteid = id;
		break;
	case Qargs:
		free(pc->proc->args);
		pc->proc->args = smprint("%s [%s]", pc->proc->text, buf);
		pc->proc->argsnew = 1;
		break;
	default:
		unlock(&tablk);
		error(Egreg);
	}
	unlock(&tablk);
	return n;
}

/* The name that ps shows, for the host process title. */
char*
procargs(Proc *p)
{
	char *s;

	lock(&tablk);
	p->argsnew = 0;
	s = smprint("%s", p->args != nil ? p->args : p->text);
	unlock(&tablk);
	return s;
}

Dev procdevtab = {
	'p',
	"proc",

	devreset,
	devinit,
	devshutdown,
	procattach,
	procwalk,
	procstat,
	procopen,
	devcreate,
	procclose,
	procread,
	devbread,
	procwrite,
	devbwrite,
	devremove,
	devwstat,
};
