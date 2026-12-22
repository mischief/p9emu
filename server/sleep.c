/* drawterm kern/sleep.c. */
#include	"u.h"
#include	"lib.h"
#include	"dat.h"
#include	"fns.h"
#include	"error.h"

void
sleep(Rendez *r, int (*f)(void*), void *arg)
{
	int s;

	s = splhi();

	lock(r);
	lock(&up->rlock);
	if(r->p){
		print("double sleep %lud %lud\n", r->p->pid, up->pid);
	}

	/*
	 *  Wakeup only knows there may be something to do by testing
	 *  r->p in order to get something to lock on.
	 *  Flush that information out to memory in case the sleep is
	 *  committed.
	 */
	r->p = up;

	if((*f)(arg) || up->notepending){
		/*
		 *  if condition happened or a note is pending
		 *  never mind
		 */
		r->p = nil;
		unlock(&up->rlock);
		unlock(r);
	} else {
		/*
		 *  now we are committed to
		 *  change state and call scheduler
		 */
		up->state = Wakeme;
		up->r = r;

		/* statistics */
		/* m->cs++; */

		unlock(&up->rlock);
		unlock(r);

		procsleep();
	}

	if(up->notepending) {
		up->notepending = 0;
		splx(s);
		error(Eintr);
	}

	splx(s);
}

Proc*
wakeup(Rendez *r)
{
	Proc *p;
	int s;

	s = splhi();

	lock(r);
	p = r->p;

	if(p != nil){
		lock(&p->rlock);
		if(p->state != Wakeme || p->r != r)
			panic("wakeup: state");
		r->p = nil;
		p->r = nil;
		p->state = Running;
		/* Unlike 9front, p can exit and be freed once it runs. */
		unlock(&p->rlock);
		procwakeup(p);
	}
	unlock(r);

	splx(s);

	return p;
}


/* sleep, but no longer than ms milliseconds. */
void
tsleep(Rendez *r, int (*f)(void*), void *arg, ulong ms)
{
	int s, gone;

	s = splhi();
	lock(r);
	lock(&up->rlock);
	if(r->p)
		print("double sleep %lud %lud\n", r->p->pid, up->pid);
	r->p = up;
	if((*f)(arg) || up->notepending){
		r->p = nil;
		unlock(&up->rlock);
		unlock(r);
	} else {
		up->state = Wakeme;
		up->r = r;
		unlock(&up->rlock);
		unlock(r);
		if(!procsleepms(ms)){
			lock(r);
			lock(&up->rlock);
			gone = r->p == up;
			if(gone){
				r->p = nil;
				up->r = nil;
				up->state = Running;
			}
			unlock(&up->rlock);
			unlock(r);
			procsleepend(gone);
		}
	}
	if(up->notepending) {
		up->notepending = 0;
		splx(s);
		error(Eintr);
	}
	splx(s);
}

/* For backoff delays only. */
int
nrand(int n)
{
	static ulong x = 2463534242UL;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return x % n;
}
