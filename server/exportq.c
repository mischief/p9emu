// SPDX-License-Identifier: ISC
/*
 * The reply queue of exportfs. A kernel process writes the replies, so a
 * full pipe to the client does not stop the loop that reads requests.
 */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"
#include "server.h"

typedef struct Rmsg Rmsg;
struct Rmsg {
	Rmsg	*next;
	uchar	*data;
	int	n;
};

static Lock	rlk;
static Rendez	rready;
static Rmsg	*rhead, **rtail = &rhead;
static int	rfd;

static int
hasreply(void *v)
{
	USED(v);
	return rhead != nil;
}

static void
replyproc(void *v)
{
	Rmsg *m;
	long n;

	USED(v);
	for(;;){
		sleep(&rready, hasreply, nil);
		/* A wakeup can be early: check the queue under the lock. */
		lock(&rlk);
		m = rhead;
		if(m == nil){
			unlock(&rlk);
			continue;
		}
		rhead = m->next;
		if(rhead == nil)
			rtail = &rhead;
		unlock(&rlk);
		n = syswrite(rfd, m->data, m->n);
		free(m->data);
		free(m);
		if(n < 0)
			pexit("write", 1);
	}
}

/* Start the writer. It shares the fd group of the caller. */
void
exportqstart(int fd)
{
	rfd = fd;
	kproc("exportfs reply", replyproc, nil);
}

/* Queue n bytes of data, a malloc buffer that the writer frees. */
void
exportqput(uchar *data, int n)
{
	Rmsg *m;

	m = malloc(sizeof *m);
	if(m == nil)
		panic("exportfs reply: out of memory");
	m->data = data;
	m->n = n;
	m->next = nil;
	lock(&rlk);
	*rtail = m;
	rtail = &m->next;
	unlock(&rlk);
	wakeup(&rready);
}
