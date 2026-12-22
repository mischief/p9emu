// SPDX-License-Identifier: ISC
/*
 * Mirror the root /srv and the shares of #σ to host unix sockets that
 * speak 9P2000, for plan9port's 9p and 9pfuse and Linux v9fs. One loop
 * does the socket I/O. Kernel processes from a pool run the requests,
 * because chan operations can block.
 */
#include "u.h"
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#include "lib/sock.h"
#include "server.h"

enum {
	Msize = 65536+IOHDRSZ,	/* the largest message */
	Maxwork = 256,		/* kernel processes for requests */
	Nevent = 32,

	Ewake = 1,		/* epoll data types */
	Elisten,
	Econn,
};

typedef struct Mirror Mirror;
typedef struct Mconn Mconn;
typedef struct Fid Fid;
typedef struct Req Req;
typedef struct Work Work;

/* The host socket of a service or a share. */
struct Mirror
{
	int	etype;
	int	kind;		/* Mirsrv or Mirshr */
	char	*name;
	char	*path;
	int	fd;
	int	dead;		/* removed: the loop frees it */
	Mirror	*next;
};

struct Fid
{
	u32int	fid;
	Chan	*c;
	Fid	*next;
};

/* A host client. Only the loop touches the buffers and reqs. */
struct Mconn
{
	int	etype;
	int	fd;
	int	kind;
	char	*name;
	u32int	msize;
	uchar	*in;
	int	nin;
	uchar	*out;
	int	nout;
	int	aout;
	int	hungup;
	int	torn;		/* a worker clunks the fids */
	int	nreq;		/* requests the loop has not finished */
	Req	*reqs;
	pthread_mutex_t	fidlk;
	Fid	*fids;
};

struct Req
{
	Mconn	*conn;
	Fcall	t;
	uchar	*buf;		/* the T-message: t points into it */
	uchar	*rbuf;		/* the reply */
	int	nr;
	int	teardown;	/* clunk the fids of a closed connection */
	Chan	*hold;		/* a chan to close on error */
	void	*data;
	Work	*work;		/* nil while queued */
	ushort	*flush;		/* tags of Tflush to answer after the reply */
	int	nflush;
	Req	*next;		/* in the queue or the done list */
	Req	*cnext;		/* in conn->reqs */
};

struct Work
{
	Proc	*proc;
	Req	*req;
};

static char *mirrordir[2];
static int epfd = -1;
static int wakefd = -1;
static int wakeetype = Ewake;

/* mirlk: the mirrors, and the removed ones that the loop frees. */
static pthread_mutex_t mirlk = PTHREAD_MUTEX_INITIALIZER;
static Mirror *mirrors;
static Mirror *grave;

/* worklk: the queue, the done list and the workers. */
static pthread_mutex_t worklk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t workcond = PTHREAD_COND_INITIALIZER;
static Req *queue, **queuetail = &queue;
static Req *done;
static int nqueued, nidle, nwork;

static Fid*
findfid(Mconn *c, u32int fid)
{
	Fid *f;

	for(f = c->fids; f != nil; f = f->next)
		if(f->fid == fid)
			return f;
	return nil;
}

/* The chan of fid, with a reference for the caller in r->hold. */
static Chan*
getfid(Req *r, u32int fid)
{
	Mconn *c;
	Fid *f;
	Chan *ch;

	c = r->conn;
	pthread_mutex_lock(&c->fidlk);
	f = findfid(c, fid);
	ch = f != nil ? f->c : nil;
	if(ch != nil)
		incref(ch);
	pthread_mutex_unlock(&c->fidlk);
	if(ch == nil)
		error("unknown fid");
	r->hold = ch;
	return ch;
}

/* Take fid off the table: its reference goes to r->hold. */
static Chan*
takefid(Req *r, u32int fid)
{
	Mconn *c;
	Fid **l, *f;
	Chan *ch;

	c = r->conn;
	ch = nil;
	pthread_mutex_lock(&c->fidlk);
	for(l = &c->fids; (f = *l) != nil; l = &f->next)
		if(f->fid == fid){
			*l = f->next;
			ch = f->c;
			free(f);
			break;
		}
	pthread_mutex_unlock(&c->fidlk);
	if(ch == nil)
		error("unknown fid");
	r->hold = ch;
	return ch;
}

/* Give r->hold to fid. A new fid must not be in use. */
static void
setfid(Req *r, u32int fid, int isnew)
{
	Mconn *c;
	Fid *f;
	Chan *old;

	c = r->conn;
	pthread_mutex_lock(&c->fidlk);
	f = findfid(c, fid);
	if(isnew && f != nil){
		pthread_mutex_unlock(&c->fidlk);
		error("fid in use");
	}
	if(f == nil){
		f = mallocz(sizeof *f, 1);
		if(f == nil){
			pthread_mutex_unlock(&c->fidlk);
			error(Enomem);
		}
		f->fid = fid;
		f->next = c->fids;
		c->fids = f;
	}
	old = f->c;
	f->c = r->hold;
	r->hold = nil;
	pthread_mutex_unlock(&c->fidlk);
	if(old != nil)
		cclose(old);
}

static void
clunkall(Mconn *c)
{
	Fid *f, *next;

	pthread_mutex_lock(&c->fidlk);
	f = c->fids;
	c->fids = nil;
	pthread_mutex_unlock(&c->fidlk);
	for(; f != nil; f = next){
		next = f->next;
		cclose(f->c);
		free(f);
	}
}

/* The root of a service, as mount makes it, or of a share. */
static Chan*
attachroot(Req *r, char *aname)
{
	Mconn *c;
	Chan *sc, *root;
	char *path;

	c = r->conn;
	path = smprint(c->kind == Mirshr ? "#σ/%s" : "#s/%s", c->name);
	if(path == nil)
		error(Enomem);
	if(waserror()){
		free(path);
		nexterror();
	}
	if(c->kind == Mirshr)
		root = namec(path, Aaccess, 0, 0);
	else{
		sc = namec(path, Aopen, ORDWR, 0);
		r->hold = sc;
		root = mntattach(sc, nil, aname, 0);
		r->hold = nil;
		cclose(sc);
	}
	poperror();
	free(path);
	return root;
}

static void
canio(Chan *c, int write)
{
	int m;

	m = c->mode & 3;
	if((c->flag & COPEN) == 0 || m == OEXEC || (write ? m == OREAD : m == OWRITE))
		error(Ebadusefd);
}

/* Run a request in a worker. The reply goes in r->rbuf. */
static void
runreq(Req *r)
{
	Fcall *t, rf;
	Chan *c;
	vlong off;
	long n;
	int i;

	t = &r->t;
	memset(&rf, 0, sizeof rf);
	rf.type = t->type + 1;
	rf.tag = t->tag;
	if(waserror()){
		if(r->hold != nil){
			cclose(r->hold);
			r->hold = nil;
		}
		rf.type = Rerror;
		rf.ename = up->errstr;
	}else{
		switch(t->type){
		default:
			error("bad 9P message");
			break;
		case Tversion:
			clunkall(r->conn);
			rf.msize = r->conn->msize;
			rf.version = strncmp(t->version, "9P2000", 6) == 0 ? "9P2000" : "unknown";
			break;
		case Tauth:
			error("authentication not required");
			break;
		case Tattach:
			if(t->afid != ~0U)	/* NOFID, without its cast */
				error("authentication not required");
			r->hold = attachroot(r, t->aname);
			rf.qid = r->hold->qid;
			setfid(r, t->fid, 1);
			break;
		case Twalk:
			c = getfid(r, t->fid);
			if(t->nwname == 0){
				r->hold = cclone(c);
				cclose(c);
			}
			for(i = 0; i < t->nwname; i++){
				if(walk(&r->hold, &t->wname[i], 1, 1, nil) < 0){
					if(i == 0)
						nexterror();
					break;
				}
				rf.wqid[i] = r->hold->qid;
			}
			rf.nwqid = i;
			if(i == t->nwname)
				setfid(r, t->newfid, t->newfid != t->fid);
			break;
		case Topen:
			c = getfid(r, t->fid);
			if(c->flag & COPEN)
				error(Ebadusefd);
			r->hold = devtab[c->type]->open(c, t->mode & ~OCEXEC);
			if(t->mode & ORCLOSE)
				r->hold->flag |= CRCLOSE;
			rf.qid = r->hold->qid;
			setfid(r, t->fid, 0);
			break;
		case Tcreate:
			c = getfid(r, t->fid);
			if(strcmp(t->name, ".") == 0 || strcmp(t->name, "..") == 0)
				error(Eexist);
			r->hold = devtab[c->type]->create(c, t->name, t->mode & ~OCEXEC, t->perm);
			if(t->mode & ORCLOSE)
				r->hold->flag |= CRCLOSE;
			rf.qid = r->hold->qid;
			setfid(r, t->fid, 0);
			break;
		case Tread:
			c = getfid(r, t->fid);
			canio(c, 0);
			n = t->count;
			if(n > r->conn->msize - IOHDRSZ)
				n = r->conn->msize - IOHDRSZ;
			r->data = smalloc(n);
			off = t->offset;
			rf.count = chanread(c, r->data, n, &off);
			rf.data = r->data;
			break;
		case Twrite:
			c = getfid(r, t->fid);
			canio(c, 1);
			if(c->qid.type & QTDIR)
				error(Eisdir);
			rf.count = devtab[c->type]->write(c, t->data, t->count, t->offset);
			break;
		case Tclunk:
			takefid(r, t->fid);
			break;
		case Tremove:
			c = takefid(r, t->fid);
			r->hold = nil;
			/* remove clunks the chan; type 0 makes cclose a nop. */
			if(waserror()){
				c->type = 0;
				cclose(c);
				nexterror();
			}
			devtab[c->type]->remove(c);
			c->type = 0;
			poperror();
			cclose(c);
			break;
		case Tstat:
			c = getfid(r, t->fid);
			r->data = smalloc(r->conn->msize);
			rf.nstat = devtab[c->type]->stat(c, r->data, r->conn->msize - IOHDRSZ);
			rf.stat = r->data;
			break;
		case Twstat:
			c = getfid(r, t->fid);
			devtab[c->type]->wstat(c, t->stat, t->nstat);
			break;
		}
		poperror();
		if(r->hold != nil){
			cclose(r->hold);
			r->hold = nil;
		}
	}
	n = sizeS2M(&rf);
	r->rbuf = malloc(n);
	r->nr = r->rbuf != nil ? convS2M(&rf, r->rbuf, n) : 0;
	free(r->data);
	r->data = nil;
}

static void
workproc(void *a)
{
	Work w;
	Req *r;

	USED(a);
	kprocdetach();
	w.proc = up;
	w.req = nil;
	for(;;){
		pthread_mutex_lock(&worklk);
		nidle++;
		while(queue == nil)
			pthread_cond_wait(&workcond, &worklk);
		nidle--;
		r = queue;
		if((queue = r->next) == nil)
			queuetail = &queue;
		nqueued--;
		r->work = &w;
		w.req = r;
		up->notepending = 0;
		pthread_mutex_unlock(&worklk);

		if(r->teardown)
			clunkall(r->conn);
		else
			runreq(r);

		/* Under worklk, so that a flush cannot interrupt the next request. */
		pthread_mutex_lock(&worklk);
		w.req = nil;
		up->notepending = 0;
		r->next = done;
		done = r;
		pthread_mutex_unlock(&worklk);
		eventfd_write(wakefd, 1);
	}
}

/* Give r to a worker. Start a worker if each one is busy. */
static void
enqueue(Req *r)
{
	int start;

	start = 0;
	pthread_mutex_lock(&worklk);
	r->next = nil;
	*queuetail = r;
	queuetail = &r->next;
	nqueued++;
	if(nqueued > nidle && nwork < Maxwork){
		nwork++;
		start = 1;
	}
	pthread_cond_signal(&workcond);
	pthread_mutex_unlock(&worklk);
	if(start)
		kproc("srvmirror", workproc, nil);
}

/* Under worklk: take r off the queue if no worker has it. */
static int
unqueue(Req *r)
{
	Req **l;

	if(r->work != nil)
		return 0;
	for(l = &queue; *l != nil; l = &(*l)->next)
		if(*l == r){
			if((*l = r->next) == nil)
				queuetail = l;
			nqueued--;
			return 1;
		}
	return 0;
}

static void
freereq(Req *r)
{
	free(r->buf);
	free(r->rbuf);
	free(r->flush);
	free(r);
}

static void
unlinkreq(Mconn *c, Req *r)
{
	Req **l;

	for(l = &c->reqs; *l != nil; l = &(*l)->cnext)
		if(*l == r){
			*l = r->cnext;
			c->nreq--;
			return;
		}
}

/* The fids go in a worker. The loop frees c when it is done. */
static void
teardown(Mconn *c)
{
	Req *r;

	if(c->torn || c->nreq > 0)
		return;
	r = mallocz(sizeof *r, 1);
	if(r == nil)
		return;
	c->torn = 1;
	r->conn = c;
	r->teardown = 1;
	enqueue(r);
}

static void
freeconn(Mconn *c)
{
	pthread_mutex_destroy(&c->fidlk);
	free(c->name);
	free(c->in);
	free(c->out);
	free(c);
}

/* The host client went away: stop its requests. */
static void
hangup(Mconn *c)
{
	Req *r, *next;

	if(c->hungup)
		return;
	c->hungup = 1;
	epoll_ctl(epfd, EPOLL_CTL_DEL, c->fd, nil);
	close(c->fd);
	pthread_mutex_lock(&worklk);
	for(r = c->reqs; r != nil; r = next){
		next = r->cnext;
		if(unqueue(r)){
			unlinkreq(c, r);
			freereq(r);
		}else if(r->work->req == r)
			kprocinterrupt(r->work->proc);
	}
	pthread_mutex_unlock(&worklk);
	teardown(c);
}

static void
flushout(Mconn *c)
{
	struct epoll_event ev;
	ssize_t n;

	while(!c->hungup && c->nout > 0){
		n = write(c->fd, c->out, c->nout);
		if(n < 0){
			if(errno == EINTR)
				continue;
			if(errno != EAGAIN)
				hangup(c);
			break;
		}
		memmove(c->out, c->out + n, c->nout - n);
		c->nout -= n;
	}
	if(c->hungup)
		return;
	ev.events = EPOLLIN | (c->nout > 0 ? EPOLLOUT : 0);
	ev.data.ptr = c;
	epoll_ctl(epfd, EPOLL_CTL_MOD, c->fd, &ev);
}

static void
send9p(Mconn *c, uchar *p, int n)
{
	uchar *o;
	int a;

	if(c->hungup || n <= 0)
		return;
	if(c->nout + n > c->aout){
		a = c->nout + n + 4096;
		if((o = realloc(c->out, a)) == nil){
			hangup(c);
			return;
		}
		c->out = o;
		c->aout = a;
	}
	memmove(c->out + c->nout, p, n);
	c->nout += n;
	flushout(c);
}

static void
rflush(Mconn *c, ushort tag)
{
	Fcall f;
	uchar buf[16];

	memset(&f, 0, sizeof f);
	f.type = Rflush;
	f.tag = tag;
	send9p(c, buf, convS2M(&f, buf, sizeof buf));
}

/* Answer at once if no request has the tag; else after its reply. */
static void
flush(Mconn *c, Fcall *t)
{
	Req *r;
	ushort *f;

	for(r = c->reqs; r != nil; r = r->cnext)
		if(r->t.tag == t->oldtag)
			break;
	if(r == nil){
		rflush(c, t->tag);
		return;
	}
	pthread_mutex_lock(&worklk);
	if(unqueue(r)){
		pthread_mutex_unlock(&worklk);
		unlinkreq(c, r);
		freereq(r);
		rflush(c, t->tag);
		return;
	}
	if(r->work->req == r)
		kprocinterrupt(r->work->proc);
	pthread_mutex_unlock(&worklk);
	f = realloc(r->flush, (r->nflush + 1) * sizeof *f);
	if(f == nil)
		return;
	r->flush = f;
	r->flush[r->nflush++] = t->tag;
}

/* A whole T-message: answer a flush, or queue it. */
static void
dispatch(Mconn *c, uchar *buf, int n)
{
	Req *r;

	r = mallocz(sizeof *r, 1);
	if(r == nil){
		free(buf);
		hangup(c);
		return;
	}
	r->conn = c;
	r->buf = buf;
	if(convM2S(buf, n, &r->t) != n){
		freereq(r);
		hangup(c);
		return;
	}
	if(r->t.type == Tflush){
		flush(c, &r->t);
		freereq(r);
		return;
	}
	if(r->t.type == Tversion)
		c->msize = r->t.msize < Msize ? r->t.msize : Msize;
	r->cnext = c->reqs;
	c->reqs = r;
	c->nreq++;
	enqueue(r);
}

static void
readconn(Mconn *c)
{
	ssize_t n;
	u32int sz;
	uchar *m;

	n = read(c->fd, c->in + c->nin, Msize - c->nin);
	if(n < 0 && (errno == EINTR || errno == EAGAIN))
		return;
	if(n <= 0){
		hangup(c);
		return;
	}
	c->nin += n;
	while(!c->hungup && c->nin >= BIT32SZ){
		sz = c->in[0] | c->in[1]<<8 | c->in[2]<<16 | (u32int)c->in[3]<<24;
		if(sz < BIT32SZ+BIT8SZ+BIT16SZ || sz > c->msize){
			hangup(c);
			return;
		}
		if(c->nin < sz)
			break;
		if((m = malloc(sz)) == nil){
			hangup(c);
			return;
		}
		memmove(m, c->in, sz);
		memmove(c->in, c->in + sz, c->nin - sz);
		c->nin -= sz;
		dispatch(c, m, sz);
	}
}

static void
acceptconn(Mirror *m)
{
	struct epoll_event ev;
	Mconn *c;
	int fd;

	while((fd = p9emu_sock_accept(m->fd)) >= 0){
		c = mallocz(sizeof *c, 1);
		if(c == nil || (c->in = malloc(Msize)) == nil || (c->name = strdup(m->name)) == nil){
			if(c != nil)
				free(c->in);
			free(c);
			close(fd);
			continue;
		}
		c->etype = Econn;
		c->fd = fd;
		c->kind = m->kind;
		c->msize = Msize;
		pthread_mutex_init(&c->fidlk, nil);
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
		ev.events = EPOLLIN;
		ev.data.ptr = c;
		if(epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) < 0){
			close(fd);
			freeconn(c);
		}
	}
}

/* Send the replies of the finished requests. */
static void
finish(void)
{
	Req *r, *next;
	Mconn *c;
	eventfd_t v;
	int i;

	eventfd_read(wakefd, &v);
	pthread_mutex_lock(&worklk);
	r = done;
	done = nil;
	pthread_mutex_unlock(&worklk);
	for(; r != nil; r = next){
		next = r->next;
		c = r->conn;
		if(r->teardown){
			freeconn(c);
			free(r);
			continue;
		}
		unlinkreq(c, r);
		send9p(c, r->rbuf, r->nr);
		for(i = 0; i < r->nflush; i++)
			rflush(c, r->flush[i]);
		freereq(r);
		if(c->hungup)
			teardown(c);
	}
}

static void
loopproc(void *a)
{
	struct epoll_event ev[Nevent];
	Mirror *m, *dead;
	Mconn *c;
	int i, n, gone;

	USED(a);
	kprocdetach();
	for(;;){
		n = epoll_wait(epfd, ev, Nevent, -1);
		if(n < 0){
			if(errno == EINTR)
				continue;
			panic("srvmirror: epoll_wait: %r");
		}
		/* A mirror removed from now on is freed after the next wait. */
		pthread_mutex_lock(&mirlk);
		dead = grave;
		grave = nil;
		pthread_mutex_unlock(&mirlk);
		for(i = 0; i < n; i++){
			switch(*(int*)ev[i].data.ptr){
			case Ewake:
				finish();
				break;
			case Elisten:
				m = ev[i].data.ptr;
				pthread_mutex_lock(&mirlk);
				gone = m->dead;
				pthread_mutex_unlock(&mirlk);
				if(!gone)
					acceptconn(m);
				break;
			case Econn:
				c = ev[i].data.ptr;
				if(ev[i].events & EPOLLOUT)
					flushout(c);
				if(!c->hungup && (ev[i].events & (EPOLLIN|EPOLLHUP|EPOLLERR)))
					readconn(c);
				break;
			}
		}
		for(; dead != nil; dead = m){
			m = dead->next;
			close(dead->fd);
			free(dead->name);
			free(dead->path);
			free(dead);
		}
	}
}

/* The server exits: remove the sockets, and the directories if empty. */
void
srvmirrorexit(void)
{
	Mirror *m;

	if(mirrordir[Mirsrv] == nil)
		return;
	pthread_mutex_lock(&mirlk);
	for(m = mirrors; m != nil; m = m->next)
		unlink(m->path);
	pthread_mutex_unlock(&mirlk);
	rmdir(mirrordir[Mirsrv]);
	rmdir(mirrordir[Mirshr]);
}

/* Mirror the root /srv into dir, and the shares into dir with .shr for .srv. */
void
srvmirrorinit(char *dir)
{
	struct epoll_event ev;
	int n;

	n = strlen(dir);
	if(n > 4 && strcmp(dir + n - 4, ".srv") == 0)
		mirrordir[Mirshr] = smprint("%.*s.shr", n - 4, dir);
	else
		mirrordir[Mirshr] = smprint("%s.shr", dir);
	if(mkdir(dir, 0700) < 0 && errno != EEXIST)
		sysfatal("mkdir %s: %r", dir);
	if(mkdir(mirrordir[Mirshr], 0700) < 0 && errno != EEXIST)
		sysfatal("mkdir %s: %r", mirrordir[Mirshr]);
	epfd = epoll_create1(EPOLL_CLOEXEC);
	wakefd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if(epfd < 0 || wakefd < 0)
		sysfatal("srvmirror: %r");
	ev.events = EPOLLIN;
	ev.data.ptr = &wakeetype;
	if(epoll_ctl(epfd, EPOLL_CTL_ADD, wakefd, &ev) < 0)
		sysfatal("srvmirror: %r");
	mirrordir[Mirsrv] = dir;
	kproc("srvmirror", loopproc, nil);
}

/* A service was posted in the root /srv, or a share was made. */
void
srvmirroradd(int kind, char *name)
{
	struct epoll_event ev;
	Mirror *m;

	if(mirrordir[Mirsrv] == nil)
		return;
	m = mallocz(sizeof *m, 1);
	if(m == nil)
		return;
	m->etype = Elisten;
	m->kind = kind;
	m->name = strdup(name);
	m->path = smprint("%s/%s", mirrordir[kind], name);
	if(m->name == nil || m->path == nil || (m->fd = p9emu_sock_listen_stream(m->path)) < 0){
		free(m->name);
		free(m->path);
		free(m);
		return;
	}
	chmod(m->path, 0600);
	fcntl(m->fd, F_SETFL, fcntl(m->fd, F_GETFL) | O_NONBLOCK);
	ev.events = EPOLLIN;
	ev.data.ptr = m;
	pthread_mutex_lock(&mirlk);
	m->next = mirrors;
	mirrors = m;
	epoll_ctl(epfd, EPOLL_CTL_ADD, m->fd, &ev);
	pthread_mutex_unlock(&mirlk);
}

/* A service left the root /srv, or a share went. Its connections stay. */
void
srvmirrordel(int kind, char *name)
{
	Mirror **l, *m;

	if(mirrordir[Mirsrv] == nil)
		return;
	pthread_mutex_lock(&mirlk);
	for(l = &mirrors; (m = *l) != nil; l = &m->next)
		if(m->kind == kind && strcmp(m->name, name) == 0){
			*l = m->next;
			m->dead = 1;
			unlink(m->path);
			epoll_ctl(epfd, EPOLL_CTL_DEL, m->fd, nil);
			m->next = grave;
			grave = m;
			break;
		}
	pthread_mutex_unlock(&mirlk);
}
