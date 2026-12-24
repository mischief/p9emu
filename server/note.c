// SPDX-License-Identifier: ISC
/*
 * Notes in the kernel: post them, and interrupt a sleep. The transport,
 * such as notesock.c, takes them to the process.
 */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include "lib/p9sys.h"
#include "lib/wire.h"
#include "server.h"

/*
 * Wake p from sleep with notepending set, as 9front's postnote does.
 * The lock order in sleep is r->lk then p->rlock, so try r->lk only.
 */
void
procinterrupt(Proc *p)
{
	Rendez *r;
	Rgrp *rg;
	Proc **l;

	if(p->state == Queueing && eqlockinterrupt(p))
		return;

	/* A rendezvous: take p off the tag list, as 9front's postnote does. */
	if((rg = p->rgrp) != nil){
		lock(rg);
		if(p->state == Rendezvous){
			for(l = &REND(rg, (uintptr)p->rendtag); *l != nil; l = &(*l)->rendhash)
				if(*l == p){
					*l = p->rendhash;
					p->rendval = (void*)~(uintptr)0;
					p->state = Running;
					procwakeup(p);
					break;
				}
		}
		unlock(rg);
	}

	for(;;){
		lock(&p->rlock);
		r = p->r;
		if(r == nil)
			break;
		if(canlock(r)){
			if(p->state == Wakeme && r->p == p){
				p->r = nil;
				r->p = nil;
				p->state = Running;
				procwakeup(p);
			}
			unlock(r);
			break;
		}
		unlock(&p->rlock);
		osyield();
	}
	unlock(&p->rlock);
}

/* Interrupt the kernel sleep of kernel process p, as a note does. */
void
kprocinterrupt(Proc *p)
{
	p->notepending = 1;
	procinterrupt(p);
}

/* 9front's names in /proc status, for the syscalls that block. */
static char*
psname(ulong nr)
{
	switch(nr){
	case P9_SYS_AWAIT:	return "Await";
	case P9_SYS_PREAD:	return "Pread";
	case P9_SYS_PWRITE:	return "Pwrite";
	case P9_SYS_OPEN:	return "Open";
	case P9_SYS_MOUNT:	return "Mount";
	case P9_SYS_CREATE:	return "Create";
	}
	return "Syscall";
}

/* A request starts. FNOTE, or an earlier interrupt for it, interrupts it. */
void
notebegin(Conn *c, ulong nr, ulong flags, ulong seq)
{
	lock(&c->notelk);
	c->insyscall = 1;
	c->psstate = psname(nr);
	c->curseq = seq;
	if((flags & P9EMU_WIRE_FNOTE) || c->intrseq == seq || c->clientgone ||
	    c->intrpend)
		up->notepending = 1;
	unlock(&c->notelk);
}

void
noteend(Conn *c)
{
	lock(&c->notelk);
	c->insyscall = 0;
	/* A sleep that returns Eintr clears notepending: then it is taken. */
	if(!up->notepending)
		c->intrpend = 0;
	up->notepending = 0;
	unlock(&c->notelk);
}

/*
 * The ctl message interrupt, as 9front's procinterrupt: a sleep in the
 * current or next request returns Eintr. nointerrupt cancels it.
 */
void
ctlinterrupt(Conn *c, int on)
{
	lock(&c->notelk);
	c->intrpend = on;
	if(on && c->insyscall)
		conninterrupt(c);
	else if(!on && c->proc == _tryproc())
		up->notepending = 0;
	unlock(&c->notelk);
}

/*
 * Post a note to p, and interrupt its request, as 9front's postnote.
 * The transport delivers it with connnote.
 */
int
postnote(Proc *p, int dolock, char *msg, int flag)
{
	Conn *c;

	USED(dolock);
	c = p->arg;
	/* The client reads an empty message as hangup, so drop it. */
	if(c == nil || p->kp || msg == nil || msg[0] == 0)
		return 0;
	/* A Broken process takes no notes. NExit callers hold tablk. */
	if(c->broken){
		if(flag == NExit)
			unbreak(c);
		return 0;
	}
	if(flag == NExit){
		c->stopkill = 1;
		wakeup(&c->stopr);
	}
	return connnote(c, p, msg, flag);
}

/* rendezvous(2). The value goes back as 8 bytes of reply data. */
vlong
rendezvous(uintptr tag, uintptr val, uchar *out, uint *outlen)
{
	void *r;
	uvlong v;

	if(waserror())
		return syserr();
	if(up->notepending){
		up->notepending = 0;
		error(Eintr);
	}
	r = _sysrendezvous((void*)tag, (void*)val);
	if(r == (void*)~(uintptr)0 && up->notepending){
		up->notepending = 0;
		error(Eintr);
	}
	poperror();
	v = (uintptr)r;
	memmove(out, &v, sizeof v);
	*outlen = sizeof v;
	return 0;
}
