// SPDX-License-Identifier: ISC
/*
 * The note socket of a client. The server sends notes and ctl messages
 * on it, and the client asks on it to interrupt a request.
 */
#include "u.h"
#include <signal.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include "lib/p9sys.h"
#include "lib/wire.h"
#include "server.h"

/* Under c->notelk. A signal stops a blocked host read or write. */
void
conninterrupt(Conn *c)
{
	/* A Broken process takes no notes, and its rgrp is gone. */
	if(c->nointr)
		return;
	c->proc->notepending = 1;
	procinterrupt(c->proc);
	pthread_kill(c->thr, SIGUSR2);
}

/*
 * One thread reads the note sockets of all connections. It is the
 * only reader, and it alone removes a socket from the epoll set.
 */
static struct {
	pthread_once_t once;
	int ep;
	pthread_mutex_t lk;
	pthread_cond_t cond;
} noteloop = {
	.once = PTHREAD_ONCE_INIT,
	.ep = -1,
	.lk = PTHREAD_MUTEX_INITIALIZER,
	.cond = PTHREAD_COND_INITIALIZER,
};

static void
popgone(Conn *c)
{
	pthread_mutex_lock(&c->poplk);
	c->popgone = 1;
	pthread_cond_broadcast(&c->popcond);
	pthread_mutex_unlock(&c->poplk);
}

/* The client is gone, or notestop shut the socket. */
static void
notehangup(Conn *c)
{
	lock(&c->notelk);
	c->clientgone = 1;
	if(c->insyscall && !c->notestopping)
		conninterrupt(c);
	unlock(&c->notelk);
	popgone(c);
	wakeup(&c->stopr);
}

/* A reply to NOTEPOP, from the note thread. */
static void
notereply(Conn *c, struct p9emu_wire_noterep *r)
{
	int len = r->len;

	if(len > (int)sizeof c->popmsg)
		len = sizeof c->popmsg;
	pthread_mutex_lock(&c->poplk);
	if(c->popbusy && r->id == c->popid){
		if(len > 0)
			memmove(c->popmsg, r->msg, len);
		c->poplen = len;
		c->popready = 1;
		pthread_cond_broadcast(&c->popcond);
	}
	pthread_mutex_unlock(&c->poplk);
}

/* Read the requests that wait. Return 0 when the socket is done. */
static int
notedrain(Conn *c)
{
	union {
		struct p9emu_wire_intr in;
		struct p9emu_wire_noterep rep;
	} m;
	ssize_t n;

	for(;;){
		n = recv(c->notefd, &m, sizeof m, MSG_DONTWAIT);
		if(n < 0 && errno == EINTR)
			continue;
		if(n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return 1;
		if(n == sizeof m.rep && m.rep.magic == P9EMU_WIRE_NOTEREP){
			notereply(c, &m.rep);
			continue;
		}
		if(n != sizeof m.in)
			break;
		if(m.in.flags & P9EMU_WIRE_IKILLSESS){
			killsession(c->proc->sess);
			continue;
		}
		lock(&c->notelk);
		c->intrseq = m.in.seq;
		if(c->insyscall && c->curseq == m.in.seq)
			conninterrupt(c);
		unlock(&c->notelk);
	}
	if(n == 0 || errno == ECONNRESET)
		notehangup(c);
	return 0;
}

static void*
noteloopproc(void *v)
{
	struct epoll_event ev[64];
	Conn *c;
	int i, n;

	USED(v);
	for(;;){
		n = epoll_wait(noteloop.ep, ev, nelem(ev), -1);
		if(n < 0){
			if(errno == EINTR)
				continue;
			panic("note loop: epoll_wait: %s", strerror(errno));
		}
		for(i = 0; i < n; i++){
			c = ev[i].data.ptr;
			if(notedrain(c))
				continue;
			/* After this, the loop does not touch c again. */
			epoll_ctl(noteloop.ep, EPOLL_CTL_DEL, c->notefd, nil);
			pthread_mutex_lock(&noteloop.lk);
			c->noteunwatched = 1;
			pthread_cond_broadcast(&noteloop.cond);
			pthread_mutex_unlock(&noteloop.lk);
		}
	}
	return nil;
}

static void
noteloopinit(void)
{
	pthread_t t;

	noteloop.ep = epoll_create1(EPOLL_CLOEXEC);
	if(noteloop.ep < 0)
		return;
	if(pthread_create(&t, nil, noteloopproc, nil) != 0){
		close(noteloop.ep);
		noteloop.ep = -1;
		return;
	}
	pthread_setname_np(t, "p9emu-note");
	pthread_detach(t);
}

/* The client sent its note socket. */
int
notestart(Conn *c, int fd)
{
	struct epoll_event ev;
	int i;

	if(c->notefd >= 0 || fd < 0){
		if(fd >= 0)
			close(fd);
		kstrcpy(up->syserrstr, Ebadarg, ERRMAX);
		return -1;
	}
	pthread_once(&noteloop.once, noteloopinit);
	/* Set notefd first: the note loop reads it as soon as it is added. */
	lock(&c->notelk);
	c->notefd = fd;
	unlock(&c->notelk);
	ev.events = EPOLLIN | EPOLLRDHUP;
	ev.data.ptr = c;
	if(noteloop.ep < 0 || epoll_ctl(noteloop.ep, EPOLL_CTL_ADD, fd, &ev) < 0){
		lock(&c->notelk);
		c->notefd = -1;
		unlock(&c->notelk);
		close(fd);
		kstrcpy(up->syserrstr, Enovmem, ERRMAX);
		return -1;
	}
	c->notewatched = 1;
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

/*
 * The shutdown makes the note loop read end of file and let go of c.
 * Wait for that, so that the loop does not use c after it is freed.
 */
void
notestop(Conn *c)
{
	popgone(c);
	while(c->nearly > 0)
		free(c->early[--c->nearly]);
	if(c->notefd < 0)
		return;
	lock(&c->notelk);
	c->notestopping = 1;
	unlock(&c->notelk);
	shutdown(c->notefd, SHUT_RDWR);
	if(c->notewatched){
		pthread_mutex_lock(&noteloop.lk);
		while(!c->noteunwatched)
			pthread_cond_wait(&noteloop.cond, &noteloop.lk);
		pthread_mutex_unlock(&noteloop.lk);
	}
	close(c->notefd);
	c->notefd = -1;
}

/*
 * Pop the oldest queued note of c for a read of /proc/n/note. Returns
 * its length including the NUL, or 0. A Broken or gone process has no
 * queue; a child that has no note socket yet keeps notes in early.
 */
int
notepop(Conn *c, char *msg, int n)
{
	struct p9emu_wire_notepop q;
	char *s;
	int len, r;
	uint32_t id;

	lock(&c->notelk);
	if(c->notefd < 0){
		len = 0;
		if(c->nearly > 0){
			s = c->early[0];
			if(*s == P9EMU_WIRE_NOTEKILL || *s == P9EMU_WIRE_NOTECTL)
				s++;
			len = strlen(s) + 1;
			if(len > n)
				len = n;
			memmove(msg, s, len - 1);
			msg[len - 1] = 0;
			free(c->early[0]);
			c->nearly--;
			memmove(&c->early[0], &c->early[1], c->nearly*sizeof c->early[0]);
		}
		unlock(&c->notelk);
		return len;
	}
	unlock(&c->notelk);

	pthread_mutex_lock(&c->poplk);
	while(c->popbusy && !c->popgone)
		pthread_cond_wait(&c->popcond, &c->poplk);
	if(c->popgone){
		pthread_mutex_unlock(&c->poplk);
		return 0;
	}
	id = ++c->popnext;
	c->popid = id;
	c->popbusy = 1;
	c->popready = 0;
	c->poplen = 0;
	pthread_mutex_unlock(&c->poplk);

	memset(&q, 0, sizeof q);
	q.op = P9EMU_WIRE_NOTEPOP;
	q.id = id;
	lock(&c->notelk);
	if(c->notefd < 0 || c->notestopping || c->clientgone)
		r = -1;
	else
		r = send(c->notefd, &q, sizeof q, MSG_DONTWAIT|MSG_NOSIGNAL);
	unlock(&c->notelk);
	if(r != (int)sizeof q){
		pthread_mutex_lock(&c->poplk);
		c->popbusy = 0;
		pthread_cond_broadcast(&c->popcond);
		pthread_mutex_unlock(&c->poplk);
		return 0;
	}

	pthread_mutex_lock(&c->poplk);
	while(!c->popready && !c->popgone)
		pthread_cond_wait(&c->popcond, &c->poplk);
	len = 0;
	if(c->popready && c->poplen > 0){
		len = c->poplen;
		if(len > n)
			len = n;
		memmove(msg, c->popmsg, len - 1);
		msg[len - 1] = 0;
	}
	c->popbusy = 0;
	c->popready = 0;
	pthread_cond_broadcast(&c->popcond);
	pthread_mutex_unlock(&c->poplk);
	return len;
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

/* Send the note to the client. When p is up, the client reads it after the reply. */
int
connnote(Conn *c, Proc *p, char *msg, int flag)
{
	char buf[ERRMAX];
	int r;

	/* NExit: the client ends at once, without the notify handler. */
	if(flag == NExit)
		snprint(buf, sizeof buf, "%c%s", P9EMU_WIRE_NOTEKILL, msg);
	else
		snprint(buf, sizeof buf, "%s", msg);
	lock(&c->notelk);
	r = 0;
	if(c->notefd >= 0){
		r = send(c->notefd, buf, strlen(buf), MSG_DONTWAIT|MSG_NOSIGNAL) >= 0;
		if(r)
			c->notesent = 1;
		if(r && p != _tryproc() && c->insyscall)
			conninterrupt(c);
	}else if(c->nearly < nelem(c->early)){
		/* A new child: notestart sends these. */
		c->early[c->nearly++] = strdup(buf);
		r = 1;
	}
	unlock(&c->notelk);
	return r;
}
