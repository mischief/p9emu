/*
 * 9front sys/src/9/port/qlock.c. QLock keeps drawterm's layout, which
 * the libraries share: lk is use, hold is locked, first and last are
 * head and tail. A Proc sleeps on its host thread in place of sched.
 */
#include	"u.h"
#include	"lib.h"
#include	"dat.h"
#include	"fns.h"
#include	"error.h"

/* A non-nil hold marks the lock as held; the holder is not tracked. */
#define LOCKED	((Proc*)1)

static void
ready(Proc *p)
{
	p->state = Running;
	procwakeup(p);
}

void
eqlock(QLock *q)
{
	Proc *p;

	lock(&q->lk);
	if(q->hold == nil) {
		q->hold = LOCKED;
		unlock(&q->lk);
		return;
	}
	if(up == nil)
		panic("eqlock");
	if(up->notepending){
		up->notepending = 0;
		unlock(&q->lk);
		error(Eintr);
	}
	p = q->last;
	if(p == nil)
		q->first = up;
	else
		p->qnext = up;
	q->last = up;
	up->eql = q;
	up->qnext = nil;
	up->state = Queueing;
	unlock(&q->lk);
	procsleep();
	if(up->eql == nil){
		up->notepending = 0;
		error(Eintr);
	}
	up->eql = nil;
}

void
qlock(QLock *q)
{
	Proc *p;

	lock(&q->lk);
	if(q->hold == nil) {
		q->hold = LOCKED;
		unlock(&q->lk);
		return;
	}
	if(up == nil)
		panic("qlock");
	p = q->last;
	if(p == nil)
		q->first = up;
	else
		p->qnext = up;
	q->last = up;
	up->eql = nil;
	up->qnext = nil;
	up->state = Queueing;
	unlock(&q->lk);
	procsleep();
}

int
canqlock(QLock *q)
{
	if(!canlock(&q->lk))
		return 0;
	if(q->hold != nil){
		unlock(&q->lk);
		return 0;
	}
	q->hold = LOCKED;
	unlock(&q->lk);
	return 1;
}

void
qunlock(QLock *q)
{
	Proc *p;

	lock(&q->lk);
	if(q->hold == nil){
		unlock(&q->lk);
		print("qunlock called with qlock not held, from %#p\n",
			getcallerpc(&q));
		return;
	}
	p = q->first;
	if(p != nil){
		if(p->state != Queueing)
			panic("qunlock");
		q->first = p->qnext;
		if(q->first == nil)
			q->last = nil;
		unlock(&q->lk);
		ready(p);
		return;
	}
	q->hold = nil;
	unlock(&q->lk);
}

/* Take p off the queue of its eqlock, so it returns Eintr. */
int
eqlockinterrupt(Proc *p)
{
	QLock *q;
	Proc *d, *l;

	if((q = p->eql) == nil)
		return 0;
	lock(&q->lk);
	if(p->state == Queueing && p->eql == q){
		for(l = nil, d = q->first; d != nil; l = d, d = d->qnext){
			if(d == p){
				if(l != nil)
					l->qnext = p->qnext;
				else
					q->first = p->qnext;
				if(p->qnext == nil)
					q->last = l;
				p->qnext = nil;
				p->eql = nil;
				unlock(&q->lk);
				ready(p);
				return 1;
			}
		}
	}
	unlock(&q->lk);
	return 0;
}

void
rlock(RWlock *q)
{
	Proc *p;

	lock(&q->use);
	if(q->writer == 0 && q->head == nil){
		/* no writer, go for it */
		q->readers++;
		unlock(&q->use);
		return;
	}
	p = q->tail;
	if(up == nil)
		panic("rlock");
	if(p == nil)
		q->head = up;
	else
		p->qnext = up;
	q->tail = up;
	up->qnext = nil;
	up->state = QueueingR;
	unlock(&q->use);
	procsleep();
}

void
runlock(RWlock *q)
{
	Proc *p;

	lock(&q->use);
	p = q->head;
	if(--(q->readers) > 0 || p == nil){
		unlock(&q->use);
		return;
	}

	/* start waiting writer */
	if(p->state != QueueingW)
		panic("runlock");
	q->head = p->qnext;
	if(q->head == nil)
		q->tail = nil;
	q->writer = 1;
	unlock(&q->use);
	ready(p);
}

void
wlock(RWlock *q)
{
	Proc *p;

	lock(&q->use);
	if(q->readers == 0 && q->writer == 0){
		/* noone waiting, go for it */
		q->writer = 1;
		unlock(&q->use);
		return;
	}

	/* wait */
	p = q->tail;
	if(up == nil)
		panic("wlock");
	if(p == nil)
		q->head = up;
	else
		p->qnext = up;
	q->tail = up;
	up->qnext = nil;
	up->state = QueueingW;
	unlock(&q->use);
	procsleep();
}

void
wunlock(RWlock *q)
{
	Proc *p;

	lock(&q->use);
	p = q->head;
	if(p == nil){
		q->writer = 0;
		unlock(&q->use);
		return;
	}
	if(p->state == QueueingW){
		/* start waiting writer */
		q->head = p->qnext;
		if(q->head == nil)
			q->tail = nil;
		unlock(&q->use);
		ready(p);
		return;
	}

	if(p->state != QueueingR)
		panic("wunlock");

	/* waken waiting readers */
	while(q->head != nil && q->head->state == QueueingR){
		p = q->head;
		q->head = p->qnext;
		q->readers++;
		ready(p);
	}
	if(q->head == nil)
		q->tail = nil;
	q->writer = 0;
	unlock(&q->use);
}

/* same as rlock but punts if there are any writers waiting */
int
canrlock(RWlock *q)
{
	lock(&q->use);
	if(q->writer == 0 && q->head == nil){
		/* no writer, go for it */
		q->readers++;
		unlock(&q->use);
		return 1;
	}
	unlock(&q->use);
	return 0;
}
