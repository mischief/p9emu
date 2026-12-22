// SPDX-License-Identifier: ISC
/*
 * #A: 9front's audio device, on SDL2 audio. Each session has one, as
 * each machine has one card: one reader and one writer at a time. The
 * host mixes the sessions. Without a host audio device, attach fails.
 */
#include "u.h"
#include <SDL2/SDL.h>
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"

#undef close

enum {
	Qdir,
	Qaudio,
	Qaudioctl,
	Qaudiostat,
	Qvolume,

	Bps = 4,		/* bytes per sample: 16-bit stereo */
	Nsamples = 1024,	/* SDL buffer, in samples */
	Mindelay = 256,		/* as 9front's hda: one block */
	Maxdelay = 65535,	/* and its ring */
	Nbuf = 8192,
};

static Dirtab audiodir[] = {
	".",		{Qdir, 0, QTDIR},	0,	DMDIR|0555,
	"audio",	{Qaudio},		0,	0666,
	"audioctl",	{Qaudioctl},		0,	0222,
	"audiostat",	{Qaudiostat},		0,	0444,
	"volume",	{Qvolume},		0,	0666,
};

static char Evolume[] = "illegal volume specifier";
static char Ebusy[] = "device is busy";

struct Audio
{
	Ref;
	Lock	lk;	/* the settings and open counts */
	int	speed;
	int	delay;	/* samples that a write leaves queued */
	int	vol[2];	/* master, in percent */
	int	rec[2];	/* recgain: the host sets the capture level */
	int	nr;
	int	nw;

	QLock	wlk;	/* the playback device */
	SDL_AudioDeviceID	out;
	int	outspeed;
	uchar	part[Bps];	/* a partial sample from the last write */
	int	npart;
	uchar	buf[Nbuf];
	Rendez	wr;

	QLock	rlk;	/* the capture device */
	SDL_AudioDeviceID	in;
	Rendez	rr;
};

/* The aux of a chan. A walk makes a new one, as in 9front's devaudio. */
typedef struct Achan Achan;
struct Achan
{
	Chan	*owner;
	Audio	*a;
};

/* 9front's format: 16-bit little-endian stereo. */
static void
setspec(SDL_AudioSpec *s, int speed)
{
	memset(s, 0, sizeof *s);
	s->freq = speed;
	s->format = AUDIO_S16LSB;
	s->channels = 2;
	s->samples = Nsamples;
}

static pthread_mutex_t audiolk = PTHREAD_MUTEX_INITIALIZER;
static int audiook;

/*
 * SDL audio, once. A server with no host output device has no #A. The
 * device list can name ALSA devices that do not open, so open one.
 */
static int
audioinit(void)
{
	SDL_AudioSpec want;
	SDL_AudioDeviceID d;
	int ok;

	pthread_mutex_lock(&audiolk);
	if(!audiook && sdlinit(SDL_INIT_AUDIO) == 0){
		setspec(&want, 44100);
		if((d = SDL_OpenAudioDevice(nil, 0, &want, nil, 0)) != 0){
			SDL_CloseAudioDevice(d);
			audiook = 1;
		}else
			SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}
	ok = audiook;
	pthread_mutex_unlock(&audiolk);
	return ok;
}

static Achan*
achan(Chan *c, Audio *a)
{
	Achan *ac;

	ac = mallocz(sizeof *ac, 1);
	if(ac == nil)
		error(Enomem);
	ac->owner = c;
	ac->a = a;
	incref(a);
	c->aux = ac;
	return ac;
}

/* The last chan of the session is gone. */
void
audiofree(Audio *a)
{
	if(a == nil || decref(a) != 0)
		return;
	free(a);
}

static Chan*
audioattach(char *spec)
{
	Session *s;
	Audio *a;
	Chan *c;

	if(strtoul(spec, nil, 10) != 0 || (s = up->sess) == nil || !audioinit())
		error(Enodev);
	qlock(s);
	if((a = s->audio) == nil){
		a = mallocz(sizeof *a, 1);
		if(a == nil){
			qunlock(s);
			error(Enomem);
		}
		/* 9front's attach settings. */
		a->ref = 1;
		a->speed = 44100;
		a->delay = 1764;	/* 40 ms */
		a->vol[0] = a->vol[1] = 100;
		s->audio = a;
	}
	qunlock(s);
	c = devattach('A', spec);
	if(waserror()){
		cclose(c);
		nexterror();
	}
	achan(c, a);
	poperror();
	return c;
}

static Walkqid*
audiowalk(Chan *c, Chan *nc, char **name, int nname)
{
	Walkqid *wq;
	Achan *ac;

	ac = c->aux;
	wq = devwalk(c, nc, name, nname, audiodir, nelem(audiodir), devgen);
	if(wq != nil && wq->clone != nil && !waserror()){
		achan(wq->clone, ac->a);
		poperror();
	}
	return wq;
}

static long
queued(Audio *a)
{
	return a->out != 0 ? SDL_GetQueuedAudioSize(a->out) : 0;
}

static int
audiostat(Chan *c, uchar *dp, int n)
{
	Achan *ac;

	ac = c->aux;
	audiodir[Qaudio].length = queued(ac->a);
	return devstat(c, dp, n, audiodir, nelem(audiodir), devgen);
}

static SDL_AudioDeviceID
opendev(int capture, int speed)
{
	SDL_AudioSpec want, have;
	SDL_AudioDeviceID d;

	setspec(&want, speed);
	/* SDL converts to the format of the host device. */
	d = SDL_OpenAudioDevice(nil, capture, &want, &have, 0);
	if(d == 0){
		snprint(up->genbuf, sizeof up->genbuf, "audio: %s", SDL_GetError());
		error(up->genbuf);
	}
	SDL_PauseAudioDevice(d, 0);
	return d;
}

/* Let the queued samples play, for at most 2 s. Under wlk. */
static void
drain(Audio *a)
{
	int i;

	for(i = 0; i < 200 && queued(a) > 0; i++)
		osmsleep(10);
	SDL_CloseAudioDevice(a->out);
	a->out = 0;
	a->npart = 0;
}

static Chan*
audioopen(Chan *c, int omode)
{
	Audio *a;
	int mode, r, w;

	a = ((Achan*)c->aux)->a;
	if(c->qid.path == Qaudio){
		mode = openmode(omode);
		r = mode == OREAD || mode == ORDWR;
		w = mode == OWRITE || mode == ORDWR;
		lock(&a->lk);
		if((r && a->nr > 0) || (w && a->nw > 0)){
			unlock(&a->lk);
			error(Ebusy);
		}
		a->nr += r;
		a->nw += w;
		unlock(&a->lk);
	}
	return devopen(c, omode, audiodir, nelem(audiodir), devgen);
}

static void
audioclose(Chan *c)
{
	Achan *ac;
	Audio *a;
	int mode;

	ac = c->aux;
	a = ac->a;
	if(c->qid.path == Qaudio && (c->flag & COPEN)){
		mode = c->mode & 3;
		if(mode == OWRITE || mode == ORDWR){
			qlock(&a->wlk);
			if(a->out != 0)
				drain(a);
			qunlock(&a->wlk);
			lock(&a->lk);
			a->nw--;
			unlock(&a->lk);
		}
		if(mode == OREAD || mode == ORDWR){
			qlock(&a->rlk);
			if(a->in != 0)
				SDL_CloseAudioDevice(a->in);
			a->in = 0;
			qunlock(&a->rlk);
			lock(&a->lk);
			a->nr--;
			unlock(&a->lk);
		}
	}
	if(ac->owner == c){
		c->aux = nil;
		audiofree(a);
		free(ac);
	}
}

static int
volread(Audio *a, char *s, int n)
{
	int l;

	lock(&a->lk);
	l = snprint(s, n, "master %d %d\nrecgain %d %d\nspeed %d\ndelay %d\n",
		a->vol[0], a->vol[1], a->rec[0], a->rec[1], a->speed, a->delay);
	unlock(&a->lk);
	return l;
}

/* Compare ignoring ASCII case, as 9front's cistrcmp. */
static int
cistrcmp(char *a, char *b)
{
	int x, y;

	for(;; a++, b++){
		x = *a >= 'A' && *a <= 'Z' ? *a + 'a' - 'A' : *a;
		y = *b >= 'A' && *b <= 'Z' ? *b + 'a' - 'A' : *b;
		if(x != y || x == 0)
			return x - y;
	}
}

static int
clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* The lines of 9front's genaudiovolwrite: "name [out|in] left [right]". */
static void
volwrite(Audio *a, char *p, char *e)
{
	char *x, *tok[4];
	int ntok, v[2];

	for(; p < e; p = x){
		if((x = strchr(p, '\n')) != nil)
			*x++ = 0;
		else
			x = e;
		ntok = tokenize(p, tok, nelem(tok));
		if(ntok <= 0)
			continue;
		if(ntok == 1){
			tok[1] = tok[0];
			tok[0] = "master";
			ntok = 2;
		}
		if(ntok > 2 && (cistrcmp(tok[1], "out") == 0 || cistrcmp(tok[1], "in") == 0))
			memmove(tok+1, tok+2, --ntok * sizeof(char*));
		v[0] = v[1] = atoi(tok[1]);
		if(ntok > 2)
			v[1] = atoi(tok[2]);
		lock(&a->lk);
		if(cistrcmp(tok[0], "master") == 0){
			a->vol[0] = clamp(v[0], 0, 100);
			a->vol[1] = clamp(v[1], 0, 100);
		}else if(cistrcmp(tok[0], "recgain") == 0){
			a->rec[0] = clamp(v[0], 0, 100);
			a->rec[1] = clamp(v[1], 0, 100);
		}else if(cistrcmp(tok[0], "speed") == 0 && v[0] > 0)
			a->speed = clamp(v[0], 1000, 384000);
		else if(cistrcmp(tok[0], "delay") == 0)
			a->delay = clamp(v[0], Mindelay, Maxdelay);
		else{
			unlock(&a->lk);
			error(Evolume);
		}
		unlock(&a->lk);
	}
}

static long
audioread(Chan *c, void *va, long n, vlong off)
{
	char buf[256];
	Audio *a;
	uchar *p, *e;
	int got, speed;

	a = ((Achan*)c->aux)->a;
	switch((ulong)c->qid.path){
	case Qdir:
		audiodir[Qaudio].length = queued(a);
		return devdirread(c, va, n, audiodir, nelem(audiodir), devgen);
	case Qaudiostat:
		snprint(buf, sizeof buf, "bufsize %6d buffered %6ld\n", Nsamples*Bps, queued(a));
		return readstr(off, va, n, buf);
	case Qvolume:
		volread(a, buf, sizeof buf);
		return readstr(off, va, n, buf);
	case Qaudio:
		break;
	default:
		error(Egreg);
	}

	/* As 9front's hda: the capture starts at the first read, which fills n. */
	eqlock(&a->rlk);
	if(waserror()){
		qunlock(&a->rlk);
		nexterror();
	}
	if(a->in == 0){
		lock(&a->lk);
		speed = a->speed;
		unlock(&a->lk);
		a->in = opendev(1, speed);
	}
	n &= ~(Bps-1);
	p = va;
	e = p + n;
	while(p < e){
		got = SDL_DequeueAudio(a->in, p, e - p);
		if(got <= 0){
			tsleep(&a->rr, return0, nil, 10);
			continue;
		}
		p += got;
	}
	poperror();
	qunlock(&a->rlk);
	return n;
}

/* Scale whole samples by the master volume. */
static void
scale(Audio *a, uchar *p, long n)
{
	int i, v[2], s;

	lock(&a->lk);
	v[0] = a->vol[0];
	v[1] = a->vol[1];
	unlock(&a->lk);
	if(v[0] == 100 && v[1] == 100)
		return;
	for(i = 0; i + 1 < n; i += 2){
		s = (short)(p[i] | p[i+1]<<8);
		s = s * v[(i/2) & 1] / 100;
		p[i] = s;
		p[i+1] = s>>8;
	}
}

/* Wait until at most delay samples are queued, as 9front's outrate. */
static void
waitqueue(Audio *a)
{
	long q, max;
	int speed;

	for(;;){
		lock(&a->lk);
		max = a->delay * Bps;
		speed = a->outspeed;
		unlock(&a->lk);
		if((q = queued(a)) <= max)
			return;
		tsleep(&a->wr, return0, nil, 1 + (q - max) * 1000 / (speed * Bps));
	}
}

static long
audiowrite(Chan *c, void *va, long n, vlong off)
{
	char buf[256];
	Audio *a;
	uchar *p, *e;
	long m;
	int speed;

	USED(off);
	a = ((Achan*)c->aux)->a;
	switch((ulong)c->qid.path){
	case Qaudioctl:
		/* hda takes pin and inpin; the host picks the device here. */
		if(n > 0)
			error(Ebadctl);
		return n;
	case Qvolume:
		if(n >= sizeof buf)
			error(Etoobig);
		memmove(buf, va, n);
		buf[n] = 0;
		volwrite(a, buf, buf + n);
		return n;
	case Qaudio:
		break;
	default:
		error(Egreg);
	}

	eqlock(&a->wlk);
	if(waserror()){
		qunlock(&a->wlk);
		nexterror();
	}
	lock(&a->lk);
	speed = a->speed;
	unlock(&a->lk);
	if(a->out != 0 && a->outspeed != speed)
		drain(a);
	if(a->out == 0){
		a->out = opendev(0, speed);
		a->outspeed = speed;
	}
	p = va;
	e = p + n;
	while(p < e){
		/* SDL takes whole samples: keep a partial one for the next write. */
		memmove(a->buf, a->part, a->npart);
		m = e - p;
		if(m > Nbuf - a->npart)
			m = Nbuf - a->npart;
		memmove(a->buf + a->npart, p, m);
		p += m;
		m += a->npart;
		a->npart = m % Bps;
		m -= a->npart;
		memmove(a->part, a->buf + m, a->npart);
		scale(a, a->buf, m);
		if(m > 0 && SDL_QueueAudio(a->out, a->buf, m) < 0){
			snprint(up->genbuf, sizeof up->genbuf, "audio: %s", SDL_GetError());
			error(up->genbuf);
		}
		waitqueue(a);
	}
	poperror();
	qunlock(&a->wlk);
	return n;
}

Dev audiodevtab = {
	'A',
	"audio",

	devreset,
	devinit,
	devshutdown,
	audioattach,
	audiowalk,
	audiostat,
	audioopen,
	devcreate,
	audioclose,
	audioread,
	devbread,
	audiowrite,
	devbwrite,
	devremove,
	devwstat,
};
