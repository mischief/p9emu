// SPDX-License-Identifier: ISC
/*
 * Notes on the server. The client delivers notes itself. The server sends
 * it notes on the note socket, and interrupts a request when asked.
 */
#include "u.h"
#include <signal.h>
#include <sys/socket.h>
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
static void
procinterrupt(Proc *p)
{
	Rendez *r;
	Proc **l;

	if(p->state == Queueing && eqlockinterrupt(p))
		return;

	/* A rendezvous: take p off the tag list, as 9front's postnote does. */
	lock(p->rgrp);
	if(p->state == Rendezvous){
		for(l = &REND(p->rgrp, (uintptr)p->rendtag); *l != nil; l = &(*l)->rendhash)
			if(*l == p){
				*l = p->rendhash;
				p->rendval = (void*)~(uintptr)0;
				p->state = Running;
				procwakeup(p);
				break;
			}
	}
	unlock(p->rgrp);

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

/* Under c->notelk. A signal stops a blocked host read or write. */
static void
interrupt(Conn *c)
{
	c->proc->notepending = 1;
	procinterrupt(c->proc);
	pthread_kill(c->thr, SIGUSR2);
}

static void*
noteproc(void *v)
{
	Conn *c;
	struct p9emu_wire_intr in;
	ssize_t n;

	c = v;
	for(;;){
		n = recv(c->notefd, &in, sizeof in, 0);
		if(n < 0 && errno == EINTR)
			continue;
		if(n != sizeof in)
			break;
		if(in.flags & P9EMU_WIRE_IKILLSESS){
			killsession(c->proc->sess);
			continue;
		}
		lock(&c->notelk);
		c->intrseq = in.seq;
		if(c->insyscall && c->curseq == in.seq)
			interrupt(c);
		unlock(&c->notelk);
	}
	/* The client is gone: stop the request that waits for it. */
	if(n != 0 && errno != ECONNRESET)
		return nil;
	lock(&c->notelk);
	c->clientgone = 1;
	if(c->insyscall && !c->notestopping)
		interrupt(c);
	unlock(&c->notelk);
	wakeup(&c->stopr);
	return nil;
}

/* The client sent its note socket. */
int
notestart(Conn *c, int fd)
{
	int i;

	if(c->notefd >= 0 || fd < 0){
		if(fd >= 0)
			close(fd);
		kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
		return -1;
	}
	/* Set notefd first: the note thread reads it as soon as it starts. */
	lock(&c->notelk);
	c->notefd = fd;
	unlock(&c->notelk);
	if(pthread_create(&c->notethr, nil, noteproc, c) != 0){
		c->notefd = -1;
		close(fd);
		kstrcpy(up->syserrstr, Enovmem, ERRMAX);
		return -1;
	}
	c->hasnotethr = 1;
	lock(&c->notelk);
	for(i = 0; i < c->nearly; i++){
		send(fd, c->early[i], strlen(c->early[i]), MSG_DONTWAIT|MSG_NOSIGNAL);
		free(c->early[i]);
	}
	if(c->nearly > 0)
		c->notesent = 1;
	c->nearly = 0;
	unlock(&c->notelk);
	return 0;
}

void
notestop(Conn *c)
{
	while(c->nearly > 0)
		free(c->early[--c->nearly]);
	if(c->notefd < 0)
		return;
	lock(&c->notelk);
	c->notestopping = 1;
	unlock(&c->notelk);
	shutdown(c->notefd, SHUT_RDWR);
	if(c->hasnotethr)
		pthread_join(c->notethr, nil);
	close(c->notefd);
	c->notefd = -1;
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
 * A ctl message for the client, after P9EMU_WIRE_NOTECTL on the note
 * socket: stop, or a priority or CPU for its host process.
 */
static void
ctlsendlocked(Conn *c, char *msg)
{
	char buf[ERRMAX];

	if(c->notefd < 0)
		return;
	snprint(buf, sizeof buf, "%c%s", P9EMU_WIRE_NOTECTL, msg);
	if(send(c->notefd, buf, strlen(buf), MSG_DONTWAIT|MSG_NOSIGNAL) >= 0)
		c->stopsent = 1;
}

void
ctlsend(Conn *c, char *msg)
{
	lock(&c->notelk);
	ctlsendlocked(c, msg);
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
		interrupt(c);
	else if(!on && c->proc == _tryproc())
		up->notepending = 0;
	unlock(&c->notelk);
}

/*
 * Send the note to the client, and interrupt its request. When p is up,
 * the client reads the note after the reply.
 */
int
postnote(Proc *p, int dolock, char *msg, int flag)
{
	Conn *c;
	char buf[ERRMAX];
	int r;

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
	/* NExit: the client ends at once, without the notify handler. */
	if(flag == NExit)
		snprint(buf, sizeof buf, "%c%s", P9EMU_WIRE_NOTEKILL, msg);
	else
		snprint(buf, sizeof buf, "%s", msg);
	if(flag == NExit){
		c->stopkill = 1;
		wakeup(&c->stopr);
	}
	lock(&c->notelk);
	r = 0;
	if(c->notefd >= 0){
		r = send(c->notefd, buf, strlen(buf), MSG_DONTWAIT|MSG_NOSIGNAL) >= 0;
		if(r)
			c->notesent = 1;
		if(r && p != _tryproc() && c->insyscall)
			interrupt(c);
	}else if(c->nearly < nelem(c->early)){
		/* A new child: notestart sends these. */
		c->early[c->nearly++] = strdup(buf);
		r = 1;
	}
	unlock(&c->notelk);
	return r;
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
