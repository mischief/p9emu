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

	for(;;){
		lock(&p->rlock);
		r = p->r;
		if(r == nil)
			break;
		if(canlock(&r->lk)){
			if(p->state == Wakeme && r->p == p){
				p->r = nil;
				r->p = nil;
				p->state = Running;
				procwakeup(p);
			}
			unlock(&r->lk);
			break;
		}
		unlock(&p->rlock);
		osyield();
	}
	unlock(&p->rlock);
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
		lock(&c->notelk);
		c->intrseq = in.seq;
		if(c->insyscall && c->curseq == in.seq)
			interrupt(c);
		unlock(&c->notelk);
	}
	return nil;
}

/* The client sent its note socket. */
int
notestart(Conn *c, int fd)
{
	if(c->notefd >= 0 || fd < 0){
		if(fd >= 0)
			close(fd);
		kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
		return -1;
	}
	c->notefd = fd;
	if(pthread_create(&c->notethr, nil, noteproc, c) != 0){
		c->notefd = -1;
		close(fd);
		kstrcpy(up->syserrstr, Enovmem, ERRMAX);
		return -1;
	}
	c->hasnotethr = 1;
	return 0;
}

void
notestop(Conn *c)
{
	if(c->notefd < 0)
		return;
	shutdown(c->notefd, SHUT_RDWR);
	if(c->hasnotethr)
		pthread_join(c->notethr, nil);
	close(c->notefd);
	c->notefd = -1;
}

/* A request starts. FNOTE, or an earlier interrupt for it, interrupts it. */
void
notebegin(Conn *c, ulong flags, ulong seq)
{
	lock(&c->notelk);
	c->insyscall = 1;
	c->curseq = seq;
	if((flags & P9EMU_WIRE_FNOTE) || c->intrseq == seq)
		up->notepending = 1;
	unlock(&c->notelk);
}

void
noteend(Conn *c)
{
	lock(&c->notelk);
	c->insyscall = 0;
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
	int r;

	USED(dolock);
	USED(flag);
	c = p->arg;
	if(c == nil || p->kp)
		return 0;
	lock(&c->notelk);
	r = 0;
	if(c->notefd >= 0){
		r = send(c->notefd, msg, strlen(msg), MSG_DONTWAIT|MSG_NOSIGNAL) >= 0;
		if(r && p != up && c->insyscall)
			interrupt(c);
	}
	unlock(&c->notelk);
	return r;
}
