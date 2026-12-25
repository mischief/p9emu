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

#include "lib/p9sys.h"
#include "lib/wire.h"
#include "server.h"
#include "lib/hostproc.h"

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
	Qfpregs,
	Qmem,
	Qregs,
	Qsegment,
	Qtext,
	Qproc,
	Qwait,
	Qprofile,
	Qsyscall,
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
	"fpregs",	{Qfpregs},	0,	0000,
	"mem",	{Qmem},	0,	0000,
	"regs",	{Qregs},	0,	0000,
	"segment",	{Qsegment},	0,	0444,
	"text",	{Qtext},	0,	0000,
	"proc",	{Qproc},	0,	0400,
	"wait",	{Qwait},	0,	0400,
	"profile",	{Qprofile},	0,	0400,
	"syscall",	{Qsyscall},	0,	0400,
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
	Chan *t, *nt;

	lock(&tablk);
	for(l = &tab; *l != nil; l = &(*l)->tabnext)
		if(*l == c){
			*l = c->tabnext;
			break;
		}
	freedbg(c);
	t = c->text;
	nt = c->ntext;
	c->text = c->ntext = nil;
	unlock(&tablk);
	if(t != nil)
		cclose(t);
	if(nt != nil)
		cclose(nt);
	free(c->dbgregs);
	c->dbgregs = nil;
	free(c->syscalltrace);
	c->syscalltrace = nil;
}

/* Exec committed: its image becomes the one of /proc/n/text. */
void
settext(Conn *c)
{
	Chan *t;

	lock(&tablk);
	t = c->text;
	c->text = c->ntext;
	c->ntext = nil;
	memmove(c->hdr, c->nhdr, sizeof c->hdr);
	unlock(&tablk);
	if(t != nil)
		cclose(t);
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
	int i, hostpid;
	char *e;
	vlong len;
	uvlong prof, d[2];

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
	lock(&tablk);
	if((pc = findpid(pid)) == nil){
		unlock(&tablk);
		return -1;
	}
	/* As 9front: the process owns its files. */
	kstrcpy(up->genbuf, pc->proc->user, sizeof up->genbuf);
	len = 0;
	hostpid = pc->hostpid;
	prof = pc->profaddr;
	if(procdir[s].qid.path == Qwait)
		len = waitcount(pc->proc);	/* as 9front: more than 0 to read */
	unlock(&tablk);
	if(procdir[s].qid.path == Qprofile && prof != 0
	&& p9emu_host_read(hostpid, prof, d, sizeof d) == sizeof d && d[0] != 0)
		len = d[1];
	q = (Qid){PATH(pid, procdir[s].qid.path), 0, QTFILE};
	/* As 9front: perm 0 means the process mode, 0640; else add its read bits. */
	devdir(c, q, procdir[s].name, len, up->genbuf, procdir[s].perm ? procdir[s].perm | 0440 : 0640, dp);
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
	Conn *pc;
	Chan *tc;

	if(QTYPE(c->qid) >= Qpdir && QTYPE(c->qid) != Qpdir){
		lock(&tablk);
		if((pc = findpid(QPID(c->qid))) == nil){
			unlock(&tablk);
			error(Eprocdied);
		}
		switch(QTYPE(c->qid)){
		case Qtext:
			/* As 9front: the open gives the image file itself. */
			if(openmode(omode) != OREAD || (tc = pc->text) == nil){
				unlock(&tablk);
				error(pc->text == nil ? Eprocdied : Eperm);
			}
			incref(tc);
			unlock(&tablk);
			tc->offset = 0;
			cclose(c);
			return tc;
		case Qmem:
		case Qregs:
		case Qfpregs:
			if(pc->privatemem){
				unlock(&tablk);
				error(Eperm);
			}
			break;
		case Qsegment:
			if(openmode(omode) != OREAD){
				unlock(&tablk);
				error(Eperm);
			}
			break;
		}
		unlock(&tablk);
	}
	return devopen(c, omode, nil, 0, procgen);
}

static int isstarted(void*);

/* /proc/n/segment, in 9front's format. */
static long
segread(Conn *pc, void *va, long n, vlong off)
{
	static char *name[P9EMU_NSEG] = {"Stack", "Text", "Data", "Bss"};
	struct p9emu_hostseg seg[P9EMU_NSEG];
	uchar hdr[sizeof pc->hdr];
	char buf[256];
	int i, pid, m;

	memmove(hdr, pc->hdr, sizeof hdr);
	pid = pc->hostpid;
	unlock(&tablk);
	if(p9emu_host_segs(pid, hdr, sizeof hdr, seg) < 0)
		return 0;
	m = 0;
	for(i = 0; i < P9EMU_NSEG; i++)
		m += snprint(buf+m, sizeof buf-m, "%-6s %c%c %8llux %8llux %4d\n",
			name[i], i == P9EMU_SEG_TEXT ? 'R' : ' ', ' ',
			(uvlong)seg[i].base, (uvlong)seg[i].top, 1);
	return readstr(off, va, n, buf);
}

/* Copy part of the stopped registers: the Ureg, or the FP state after it. */
static long
regio(Conn *pc, int fp, void *va, long n, vlong off, int write)
{
	uchar *p;
	long len;
	uvlong a;
	int pid;

	if(pc->dbgregs == nil && !fp && !write && pc->sysureg != 0){
		/* Not stopped: the Ureg of the last syscall, as 9front's dbgreg. */
		a = pc->sysureg;
		len = pc->sysureglen;
		pid = pc->hostpid;
		unlock(&tablk);
		if(off < 0 || off >= len)
			return 0;
		if(off + n > len)
			n = len - off;
		if(p9emu_host_read(pid, a + off, va, n) != n)
			error(Enoreg);
		return n;
	}
	if(pc->dbgregs == nil){
		unlock(&tablk);
		error(Enoreg);
	}
	p = pc->dbgregs + (fp ? pc->ureglen : 0);
	len = fp ? pc->fplen : pc->ureglen;
	if(off < 0 || off >= len)
		n = 0;
	else if(off + n > len)
		n = len - off;
	if(write){
		memmove(p + off, va, n);
		pc->regsdirty = 1;
	}else
		memmove(va, p + off, n);
	unlock(&tablk);
	return n;
}

/* /proc/n/mem: the memory of the client process. */
static long
memio(Conn *pc, void *va, long n, vlong off, int write)
{
	vlong r;
	int pid;

	if(write && !pc->stopped){
		unlock(&tablk);
		error(Ebadctl);
	}
	pid = pc->hostpid;
	unlock(&tablk);
	r = p9emu_host_mem(pid, off, va, n, write);
	if(r < 0)
		error(Ebadarg);
	return r;
}

/* The client stopped: d holds its Ureg and FP state. Hold it until start. */
vlong
stopreq(Conn *c, uvlong ureglen, uvlong fplen, uvlong tracelen, int entry, char *d, char *e, uchar *out, uint *outlen)
{
	uchar *r;
	char *tr;
	int n, dirty;

	n = e - d;
	if(tracelen > 4096 || tracelen > n)
		n = -1;
	else
		n -= tracelen;
	if(n < 0 || n > 2048 || ureglen > n || fplen != n - ureglen || (r = malloc(n)) == nil){
		kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
		return -1;
	}
	memmove(r, d, n);
	/* startsyscall: the entry names the process, as 9front's syscallfmt. */
	tr = nil;
	if(tracelen > 0 && entry)
		tr = smprint("%lud %s %.*s", c->proc->pid, c->proc->text, (int)tracelen, d + n);
	else if(tracelen > 0)
		tr = smprint("%.*s", (int)tracelen, d + n);
	lock(&tablk);
	if(tr != nil){
		free(c->syscalltrace);
		c->syscalltrace = tr;
	}
	free(c->dbgregs);
	c->dbgregs = r;
	c->ureglen = ureglen;
	c->fplen = fplen;
	c->regsdirty = 0;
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
		if(isstarted(c))
			break;
		unlock(&tablk);
	}
	c->stopped = 0;
	r = c->dbgregs;
	c->dbgregs = nil;
	dirty = c->regsdirty;
	if(c->procctl == PCtracesys)
		dirty |= 2;
	unlock(&tablk);
	/* A debugger wrote the registers: the client loads them. */
	if(dirty & 1){
		memmove(out, r, n);
		*outlen = n;
	}
	free(r);
	return dirty;
}

enum {
	NBROKEN = 4,	/* as in 9front */
};

/* The Broken processes, oldest first. Under tablk. */
static Conn *brokenq[NBROKEN];
static int nbroken;

/* Let a Broken process end. Under tablk. */
void
unbreak(Conn *c)
{
	int i;

	for(i = 0; i < nbroken; i++)
		if(brokenq[i] == c){
			memmove(&brokenq[i], &brokenq[i+1], (nbroken-i-1) * sizeof brokenq[0]);
			nbroken--;
			break;
		}
	if(c->broken == 1){
		c->broken = 2;
		wakeup(&c->stopr);
	}
}

static int
isunbroken(void *a)
{
	Conn *c;

	c = a;
	return c->broken != 1 || c->clientgone;
}

/*
 * A fault with no note handler, as 9front's pexit with freemem 0. The
 * parent gets the wait message. The memory and registers stay for a
 * debugger until kill.
 */
vlong
brokenreq(Conn *c, uvlong ureglen, uvlong fplen, char *d, char *e)
{
	Proc *p;
	Fgrp *fg;
	Pgrp *pg;
	Rgrp *rg;
	Egrp *eg;
	Chan *slash, *dot;
	uchar *r;
	int n;

	n = e - d;
	if(n > 2048 || ureglen > n || fplen != n - ureglen || (r = malloc(n)) == nil){
		kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
		return -1;
	}
	memmove(r, d, n);
	exitwait(c);

	p = c->proc;
	lock(&c->notelk);
	c->nointr = 1;
	unlock(&c->notelk);
	lock(&tablk);
	fg = p->fgrp, p->fgrp = nil;
	pg = p->pgrp, p->pgrp = nil;
	rg = p->rgrp, p->rgrp = nil;
	eg = p->egrp, p->egrp = nil;
	slash = p->slash, p->slash = nil;
	dot = p->dot, p->dot = nil;
	if(nbroken == NBROKEN)
		unbreak(brokenq[0]);
	brokenq[nbroken++] = c;
	free(c->dbgregs);
	c->dbgregs = r;
	c->ureglen = ureglen;
	c->fplen = fplen;
	c->broken = 1;
	freedbg(c);
	unlock(&tablk);
	closefgrp(fg);
	closepgrp(pg);
	closergrp(rg);
	closeegrp(eg);
	cclose(slash);
	cclose(dot);

	for(;;){
		if(!waserror()){
			sleep(&c->stopr, isunbroken, c);
			poperror();
		}else
			up->notepending = 0;
		lock(&tablk);
		if(isunbroken(c))
			break;
		unlock(&tablk);
	}
	unbreak(c);
	unlock(&tablk);
	return 0;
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

/* /proc/n/profile: the counts are in the client, after ctl profile. */
static long
profread(int pid, uvlong prof, void *va, long n, vlong off)
{
	uvlong d[2];

	if(prof == 0 || p9emu_host_read(pid, prof, d, sizeof d) != sizeof d || d[0] == 0)
		error("profile is off");
	if(off < 0 || off >= d[1])
		return 0;
	if(off + n > d[1])
		n = d[1] - off;
	if(p9emu_host_read(pid, d[0] + off, va, n) != n)
		error("profile is off");
	return n;
}

/*
 * /proc/n/wait: the next wait message of the process. Poll, so that no
 * Proc is held while it can exit.
 */
static long
procwait(ulong pid, void *va, long n)
{
	Conn *pc;
	char *msg;
	int none, self;
	long len;

	for(;;){
		lock(&tablk);
		if((pc = findpid(pid)) == nil){
			unlock(&tablk);
			error(Eprocdied);
		}
		self = pc->proc == up;
		msg = waitpop(pc->proc, &none);
		unlock(&tablk);
		if(msg != nil)
			break;
		if(self && none)
			error(Enochild);
		tsleep(&up->sleep, return0, nil, 20);
	}
	len = strlen(msg);
	if(len > n)
		len = n;
	memmove(va, msg, len);
	free(msg);
	return len;
}

static long
procread(Chan *c, void *va, long n, vlong off)
{
	Conn *pc;
	Proc *p;
	Pgrp *pg;
	Fgrp *fg;
	Chan *dot, *f;
	char *s, *t, buf[512], note[P9EMU_WIRE_ERRMAX];
	ulong ms, pri, tm[6];
	uvlong prof;
	uint64_t hu, hs;
	vlong mem;
	int i, m, hostpid;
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
	hostpid = 0;
	pri = 0;
	memset(tm, 0, sizeof tm);
	dot = nil;
	switch(QTYPE(c->qid)){
	case Qargs:
		s = smprint("%s", pc->proc->args != nil ? pc->proc->args : pc->proc->text);
		break;
	case Qnote:
		if(n < 1){
			unlock(&tablk);
			error(Etoosmall);
		}
		if(pc->broken){
			unlock(&tablk);
			return 0;
		}
		connhold(pc);
		unlock(&tablk);
		m = notepop(pc, note, sizeof note);
		connrelease(pc);
		if(m <= 0)
			return 0;
		if(m < n)
			n = m;
		memmove(va, note, n - 1);
		((char*)va)[n - 1] = 0;
		return n;
	case Qnoteid:
		s = smprint("%lud", pc->proc->noteid);
		break;
	case Qproc:
		/* As 9front: the bytes of the kernel's Proc. */
		r = 0;
		if(off >= 0 && off < sizeof(Proc)){
			r = n;
			if(off + r > sizeof(Proc))
				r = sizeof(Proc) - off;
			memmove(va, (char*)pc->proc + off, r);
		}
		unlock(&tablk);
		return r;
	case Qsyscall:
		s = smprint("%s", pc->syscalltrace != nil ? pc->syscalltrace : "");
		break;
	case Qprofile:
		hostpid = pc->hostpid;
		prof = pc->profaddr;
		unlock(&tablk);
		return profread(hostpid, prof, va, n, off);
	case Qwait:
		unlock(&tablk);
		return procwait(QPID(c->qid), va, n);
	case Qppid:
		s = smprint("%11lud ", pc->proc->parentpid);
		break;
	case Qstatus:
		p = pc->proc;
		ms = msnow() - p->time[TReal];
		s = smprint("%-27s %-27s %-11s ",
			p->text, p->user, pc->broken ? "Broken" : pc->stopped ? "Stopped" : pc->insyscall ? pc->psstate : "Running");
		tm[0] = p->time[TUser];
		tm[1] = p->time[TSys];
		tm[2] = ms;
		tm[3] = p->time[TCUser];
		tm[4] = p->time[TCSys];
		tm[5] = p->time[TCReal];
		hostpid = pc->hostpid;
		pri = pc->basepri;
		break;
	case Qregs:
	case Qfpregs:
		return regio(pc, QTYPE(c->qid) == Qfpregs, va, n, off, 0);
	case Qmem:
		return memio(pc, va, n, off, 0);
	case Qsegment:
		return segread(pc, va, n, off);
	case Qns:
		if((pg = pc->proc->pgrp) == nil){
			unlock(&tablk);
			error(Eprocdied);
		}
		incref(pg);
		dot = pc->proc->dot;
		incref(dot);
		break;
	case Qfd:
		if((fg = pc->proc->fgrp) == nil){
			unlock(&tablk);
			error(Eprocdied);
		}
		incref(fg);
		dot = pc->proc->dot;
		incref(dot);
		break;
	default:
		unlock(&tablk);
		error(Egreg);
	}
	unlock(&tablk);

	if(QTYPE(c->qid) == Qstatus){
		/* A running process has its times only on the host. */
		if(p9emu_host_times(hostpid, &hu, &hs) == 0){
			tm[0] = hu;
			tm[1] = hs;
		}
		mem = p9emu_host_rss(hostpid);
		t = smprint("%s%11lud %11lud %11lud %11lud %11lud %11lud %11lud %11lud %11lud\n",
			s, tm[0], tm[1], tm[2], tm[3], tm[4], tm[5],
			mem > 0 ? (ulong)(mem >> 10) : 0UL, pri, pri);
		free(s);
		s = t;
	}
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
	/* As 9front: a Broken process does not run again. */
	if(pc->stopped || pc->broken){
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
	else if(ctl == PCtrace)
		ctlsend(pc, "stopnote");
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
		if(pc->broken)
			unbreak(pc);
		else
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
		ctlsend(pc, "profile");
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
	switch(QTYPE(c->qid)){
	case Qctl:
		procctlwrite(c, va, n);
		return n;
	case Qregs:
	case Qfpregs:
	case Qmem:
		lock(&tablk);
		if((pc = findpid(QPID(c->qid))) == nil){
			unlock(&tablk);
			error(Eprocdied);
		}
		if(QTYPE(c->qid) == Qmem)
			return memio(pc, va, n, off, 1);
		return regio(pc, QTYPE(c->qid) == Qfpregs, va, n, off, 1);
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
