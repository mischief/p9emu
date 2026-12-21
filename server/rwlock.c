// SPDX-License-Identifier: MIT
/*
 * Reader-writer locks. As in 9front, a reader waits only when a writer
 * holds the lock or waits for it. x is held by the writer; k by the
 * readers as a group, or by the writer.
 */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"

void
rlock(RWlock *l)
{
	lock(&l->lk);
	lock(&l->x.lk);
	if(l->x.hold == nil){
		if(l->readers++ == 0 && !canqlock(&l->k))
			panic("rlock: k held with no writer");
		unlock(&l->x.lk);
		unlock(&l->lk);
		return;
	}
	unlock(&l->x.lk);
	unlock(&l->lk);

	qlock(&l->x);
	lock(&l->lk);
	if(l->readers++ == 0)
		canqlock(&l->k);
	unlock(&l->lk);
	qunlock(&l->x);
}

void
runlock(RWlock *l)
{
	lock(&l->lk);
	if(--l->readers == 0)
		qunlock(&l->k);
	unlock(&l->lk);
}

void
wlock(RWlock *l)
{
	qlock(&l->x);
	qlock(&l->k);
}

void
wunlock(RWlock *l)
{
	qunlock(&l->k);
	qunlock(&l->x);
}
