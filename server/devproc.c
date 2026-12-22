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

/* Wake the process that waits for c to stop. Under tablk. */
static void
freedbg(Conn *c)
{
	if(c->pdbg != nil){
		c->pdbg->dbgdone = 1;
		wakeup(&c->pdbg->dbgr);
		c->pdbg = nil;
	}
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
	freedbg(c);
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
			p->text, p->user, pc->stopped ? "Stopped" : pc->insyscall ? pc->psstate : "Running",
			p->time[TUser], p->time[TSys], ms, p->time[TCUser], p->time[TCSys],
			p->time[TCReal], 0UL, (ulong)pc->basepri, (ulong)pc->basepri);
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
enum {
	CMbootns,
	CMclose,
	CMclosefiles,
	CMfixedpri,
	CMhang,
	CMkill,
	CMnohang,
	CMnoswap,
	CMpri,
	CMprivate,
	CMprofile,
	CMstart,
	CMstartstop,
	CMstartsyscall,
	CMstop,
	CMwaitstop,
	CMwired,
	CMtrace,
	CMinterrupt,
	CMnointerrupt,
	CMperiod,
	CMdeadline,
	CMcost,
	CMsporadic,
	CMdeadlinenotes,
	CMadmit,
	CMextra,
	CMexpel,
	CMevent,
};

/* As 9front's proccmd, and bootns. */
static Cmdtab proccmd[] = {
	CMbootns,		"bootns",		1,
	CMclose,		"close",		2,
	CMclosefiles,		"closefiles",		1,
	CMfixedpri,		"fixedpri",		2,
	CMhang,			"hang",			1,
	CMnohang,		"nohang",		1,
	CMnoswap,		"noswap",		1,
	CMkill,			"kill",			1,
	CMpri,			"pri",			2,
	CMprivate,		"private",		1,
	CMprofile,		"profile",		1,
	CMstart,		"start",		1,
	CMstartstop,		"startstop",		1,
	CMstartsyscall,		"startsyscall",		1,
	CMstop,			"stop",			1,
	CMwaitstop,		"waitstop",		1,
	CMwired,		"wired",		2,
	CMtrace,		"trace",		0,
	CMinterrupt,		"interrupt",		1,
	CMnointerrupt,		"nointerrupt",		1,
	CMperiod,		"period",		2,
	CMdeadline,		"deadline",		2,
	CMcost,			"cost",			2,
	CMsporadic,		"sporadic",		1,
	CMdeadlinenotes,	"deadlinenotes",	1,
	CMadmit,		"admit",		1,
	CMextra,		"extra",		1,
	CMexpel,		"expel",		1,
	CMevent,		"event",		1,
};

static int
isdbgdone(void *a)
{
	return ((Conn*)a)->dbgdone;
}

static int
isstarted(void *a)
{
	Conn *c;

	c = a;
	return !c->stopped || c->stopkill || c->clientgone;
}

/*
 * The process c stops here if a ctl message asked for it, as 9front's
 * procctl. It waits for start, kill or the end of its client.
 */
void
stoppoint(Conn *c, int where, int fnote)
{
	/* Most requests: nothing asked, so skip the lock. */
	if(__atomic_load_n(&c->procctl, __ATOMIC_RELAXED) == 0)
		return;
	lock(&tablk);
	switch(c->procctl){
	case PCstop:
		if(where == SPentry)
			goto out;
		break;
	case PCtrace:
		if(where == SPentry || (!c->notesent && !fnote))
			goto out;
		break;
	case PCtracesys:
		break;
	default:
		goto out;
	}
	c->procctl = 0;
	c->stopped = 1;
	freedbg(c);
	unlock(&tablk);
	for(;;){
		if(!waserror()){
			sleep(&c->stopr, isstarted, c);
			poperror();
		}else
			up->notepending = 0;
		lock(&tablk);
		if(isstarted(c)){
			c->stopped = 0;
			break;
		}
		unlock(&tablk);
	}
out:
	unlock(&tablk);
}

/*
 * Wait for pc to stop, as 9front's procstopwait. ctl, if not 0, asks it
 * to stop. Called under tablk; returns without it.
 */
static void
stopwait(Conn *pc, int ctl)
{
	Conn *me;
	char *state;
	ulong pid;

	if(pc->pdbg != nil){
		unlock(&tablk);
		error(Einuse);
	}
	if(pc->stopped){
		unlock(&tablk);
		return;
	}
	if(ctl != 0)
		pc->procctl = ctl;
	me = up->kp ? nil : up->arg;
	if(pc->proc == up || me == nil){
		unlock(&tablk);
		return;
	}
	pc->pdbg = me;
	me->dbgdone = 0;
	/* A process in Plan 9 code enters the server to stop. */
	if(ctl == PCstop)
		ctlsend(pc, "stop");
	pid = pc->proc->pid;
	unlock(&tablk);
	lock(&me->notelk);
	state = me->psstate;
	me->psstate = "Stopwait";
	unlock(&me->notelk);
	if(waserror()){
		lock(&me->notelk);
		me->psstate = state;
		unlock(&me->notelk);
		lock(&tablk);
		if((pc = findpid(pid)) != nil && pc->pdbg == me)
			pc->pdbg = nil;
		unlock(&tablk);
		nexterror();
	}
	sleep(&me->dbgr, isdbgdone, me);
	poperror();
	lock(&me->notelk);
	me->psstate = state;
	unlock(&me->notelk);
	lock(&tablk);
	pc = findpid(pid);
	unlock(&tablk);
	if(pc == nil)
		error(Eprocdied);
}

/* Restart a stopped process. Under tablk. */
static void
startproc(Conn *pc, int ctl)
{
	if(!pc->stopped){
		unlock(&tablk);
		error(Ebadctl);
	}
	pc->procctl = ctl;
	pc->stopped = 0;
	/* Syscalls that the client runs itself stop there too. */
	if(ctl == PCtracesys)
		ctlsend(pc, "stopsys");
	wakeup(&pc->stopr);
}

/* As 9front's procctlclosefiles. Called under tablk; returns without it. */
static void
closefiles(Conn *pc, int all, int fd)
{
	Fgrp *f;
	Chan *c;

	f = pc->proc->fgrp;
	if(fd < 0 || f == nil){
		unlock(&tablk);
		error(fd < 0 ? Ebadfd : Eprocdied);
	}
	incref(f);
	unlock(&tablk);
	lock(f);
	while(fd <= f->maxfd){
		c = f->fd[fd];
		if(c != nil){
			f->fd[fd] = nil;
			unlock(f);
			cclose(c);
			lock(f);
		}
		if(!all)
			break;
		fd++;
	}
	unlock(f);
	closefgrp(f);
}

/*
 * 9front's priorities, 0 to 19 with 10 normal, as a nice value for the
 * client's host process. A higher one needs privilege, so it can fail.
 */
static void
setpri(Conn *pc, int pri, int fixed)
{
	char buf[32];

	if(pri < 0)
		pri = 0;
	if(pri > 19)
		pri = 19;
	pc->basepri = pri;
	pc->fixedpri = fixed;
	snprint(buf, sizeof buf, "nice %d", 10 - pri);
	ctlsend(pc, buf);
}

/* A ctl message for pc. Called under tablk; returns without it. */
static void
procctlreq(Conn *pc, Cmdbuf *cb, Cmdtab *ct)
{
	char buf[32];
	int pri;

	switch(ct->index){
	case CMbootns:
		/*
		 * p9emu: later Linux clients copy this namespace, as after a
		 * diskless boot. The writer must share it.
		 */
		if(pc->proc->pgrp != up->pgrp || !iseve()){
			unlock(&tablk);
			error(Eperm);
		}
		unlock(&tablk);
		setbootns(up);
		return;
	case CMclose:
		closefiles(pc, 0, atoi(cb->f[1]));
		return;
	case CMclosefiles:
		closefiles(pc, 1, 0);
		return;
	case CMhang:
		pc->hang = 1;
		break;
	case CMnohang:
		pc->hang = 0;
		break;
	case CMkill:
		postnote(pc->proc, 0, "sys: killed", NExit);
		break;
	case CMnoswap:
		pc->noswap = 1;
		break;
	case CMpri:
	case CMfixedpri:
		pri = atoi(cb->f[1]);
		if(pri > 10 && !iseve()){
			unlock(&tablk);
			error(Eperm);
		}
		setpri(pc, pri, ct->index == CMfixedpri);
		break;
	case CMprivate:
		pc->privatemem = 1;
		break;
	case CMprofile:
		/* There is no /proc/n/profile to read. */
		break;
	case CMstart:
		startproc(pc, 0);
		break;
	case CMstartstop:
		startproc(pc, PCtrace);
		stopwait(pc, PCtrace);
		return;
	case CMstartsyscall:
		startproc(pc, PCtracesys);
		stopwait(pc, PCtracesys);
		return;
	case CMstop:
		stopwait(pc, PCstop);
		return;
	case CMwaitstop:
		stopwait(pc, 0);
		return;
	case CMwired:
		pc->wired = atoi(cb->f[1]);
		snprint(buf, sizeof buf, "cpu %d", pc->wired);
		ctlsend(pc, buf);
		break;
	case CMtrace:
		/* There is no /proc/trace: keep the flag only. */
		if(cb->nf == 1)
			pc->trace ^= 1;
		else if(cb->nf == 2)
			pc->trace = atoi(cb->f[1]) != 0;
		else{
			unlock(&tablk);
			error("args");
		}
		break;
	case CMinterrupt:
		ctlinterrupt(pc, 1);
		break;
	case CMnointerrupt:
		ctlinterrupt(pc, 0);
		break;
	case CMadmit:
		/* No real-time scheduler: no process is admitted. */
		unlock(&tablk);
		error("p9emu: no real-time scheduler");
	case CMperiod:
	case CMdeadline:
	case CMcost:
	case CMsporadic:
	case CMdeadlinenotes:
	case CMextra:
	case CMexpel:
	case CMevent:
		break;
	}
	unlock(&tablk);
}

static void
procctlwrite(Chan *c, char *va, long n)
{
	Cmdbuf *cb;
	Cmdtab *ct;
	Conn *pc;

	cb = parsecmd(va, n);
	if(waserror()){
		free(cb);
		nexterror();
	}
	ct = lookupcmd(cb, proccmd, nelem(proccmd));
	lock(&tablk);
	pc = findpid(QPID(c->qid));
	if(pc == nil){
		unlock(&tablk);
		error(Eprocdied);
	}
	procctlreq(pc, cb, ct);
	poperror();
	free(cb);
}

static long
procwrite(Chan *c, void *va, long n, vlong off)
{
	Conn *pc;
	char buf[ERRMAX];
	ulong id;

	USED(off);
	if(QTYPE(c->qid) == Qctl){
		procctlwrite(c, va, n);
		return n;
	}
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
