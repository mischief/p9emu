// SPDX-License-Identifier: ISC
/*
 * The screens, mice, keyboards and snarf buffer for devdraw, one SDL2
 * window for each Term. One kernel process owns SDL: other threads
 * send it events and wait for it.
 */
#include "u.h"
#include <fcntl.h>
#include <poll.h>
#include <SDL2/SDL.h>
#include "lib.h"
#include "dat.h"
#include "fns.h"
#include "error.h"
#include <draw.h>
#include <memdraw.h>
#include <keyboard.h>
#include <cursor.h>
#include "screen.h"
#include "gui-x11.h"
#include "server.h"

#undef close
#undef read
#undef write
#undef pipe

enum {
	Wdefault = 1024,
	Hdefault = 768,
	Nrepaint = 3,	/* frames to present again after a show or expose */
	/* Requests in a user event. */
	Reqnew = 0,
	Reqfree,
	Reqcursor,
	Reqwarp,
	Reqclipread,
	Reqclipwrite,
	Reqshow,
};

static struct {
	QLock	startlk;	/* one start at a time */
	Rendez	startr;
	int	started;	/* 1: SDL up, -1: SDL failed */
	Uint32	evtype;		/* first user event type */
	int	video;		/* 1: up, -1: the display is gone */
	int	wake[2];	/* a request writes a byte to wake the loop */
	int	xfd;		/* fd of the X connection, or -1 */
	volatile int	lost;	/* the X connection broke */
	int	x11;		/* the video driver is X11 */

	QLock	cliplk;		/* one clipboard request at a time */
	Rendez	clipr;
	int	clipdone;
	char	*clip;		/* text to write, or text read */
	int	debug;		/* P9EMU_SDLDEBUG: log window events */
} sdl;

static pthread_mutex_t initlk = PTHREAD_MUTEX_INITIALIZER;

/* SDL_InitSubSystem is not thread-safe: video and audio start on other threads. */
int
sdlinit(Uint32 flags)
{
	int r;

	pthread_mutex_lock(&initlk);
	/* The server keeps its own SIGINT and SIGTERM. */
	SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
	SDL_SetHint(SDL_HINT_APP_NAME, "p9emu");
	r = SDL_InitSubSystem(flags);
	pthread_mutex_unlock(&initlk);
	return r;
}

static void
request(int code, Term *t)
{
	SDL_Event e;

	memset(&e, 0, sizeof e);
	e.type = sdl.evtype;
	e.user.code = code;
	e.user.data1 = t;
	SDL_PushEvent(&e);
	/* A full pipe wakes the loop too. */
	while(write(sdl.wake[1], "", 1) < 0 && errno == EINTR)
		;
}

/* Make gscreen and the texture for a window of w by h. Hold drawlock. */
static int
newscreen(Term *t, int w, int h)
{
	Memimage *m;
	SDL_Texture *tex;

	m = allocmemimage(Rect(0, 0, w, h), XRGB32);
	if(m == nil)
		return -1;
	memfillcolor(m, DBlack);
	tex = SDL_CreateTexture(t->ren, SDL_PIXELFORMAT_XRGB8888,
		SDL_TEXTUREACCESS_STREAMING, w, h);
	if(tex == nil){
		freememimage(m);
		return -1;
	}
	if(t->tex != nil)
		SDL_DestroyTexture(t->tex);
	t->tex = tex;
	if(t->gscreen != nil)
		freememimage(t->gscreen);
	t->gscreen = m;
	return 0;
}

/* Copy the changed part of gscreen to the window. */
static void
present(Term *t)
{
	Rectangle r;
	SDL_Rect sr;
	int dirty;

	qlock(&drawlock);
	lock(&t->lk);
	r = t->dirty;
	dirty = t->isdirty;
	t->isdirty = 0;
	t->flushed = 0;
	t->nshown++;
	unlock(&t->lk);
	if(dirty && t->gscreen != nil && rectclip(&r, t->gscreen->r)){
		sr.x = r.min.x;
		sr.y = r.min.y;
		sr.w = Dx(r);
		sr.h = Dy(r);
		SDL_UpdateTexture(t->tex, &sr, byteaddr(t->gscreen, r.min),
			t->gscreen->width*sizeof(u32int));
	}
	qunlock(&drawlock);
	wakeup(&t->shownr);
	SDL_RenderClear(t->ren);
	SDL_RenderCopy(t->ren, t->tex, nil, nil);
	SDL_RenderPresent(t->ren);
}

static void
resize(Term *t, int w, int h)
{
	curterm = t;
	qlock(&drawlock);
	if(t->gscreen != nil && Dx(t->gscreen->r) == w && Dy(t->gscreen->r) == h){
		qunlock(&drawlock);
		return;
	}
	if(newscreen(t, w, h) < 0){
		qunlock(&drawlock);
		return;
	}
	/* A window opened by #m or #b alone has no draw state yet. */
	if(t->draw != nil){
		deletescreenimage();
		resetscreenimage();
	}
	qunlock(&drawlock);
	lock(&t->lk);
	t->dirty = t->gscreen->r;
	t->isdirty = 1;
	unlock(&t->lk);
}

static void
winnew(Term *t)
{
	SDL_Window *w;
	SDL_DisplayMode mode;

	if(sdl.video < 0){
		SDL_SetError("the display is gone");
		goto fail;
	}
	w = SDL_CreateWindow("p9emu", SDL_WINDOWPOS_UNDEFINED,
		SDL_WINDOWPOS_UNDEFINED, Wdefault, Hdefault, SDL_WINDOW_RESIZABLE);
	if(w == nil)
		goto fail;
	t->win = w;
	t->ren = SDL_CreateRenderer(w, -1, 0);
	if(t->ren == nil)
		t->ren = SDL_CreateRenderer(w, -1, SDL_RENDERER_SOFTWARE);
	if(t->ren == nil)
		goto fail;
	qlock(&drawlock);
	if(newscreen(t, Wdefault, Hdefault) < 0){
		qunlock(&drawlock);
		goto fail;
	}
	qunlock(&drawlock);
	t->winid = SDL_GetWindowID(w);
	t->frame = 1000000000/60;
	if(SDL_GetWindowDisplayMode(w, &mode) == 0 && mode.refresh_rate > 0)
		t->frame = 1000000000/mode.refresh_rate;
	if(sdl.xfd < 0)
		sdl.xfd = x11watch(w, &sdl.lost);
	t->ready = 1;
	wakeup(&t->readyr);
	return;
fail:
	print("p9emu-server: no window: %s\n", SDL_GetError());
	if(t->ren != nil)
		SDL_DestroyRenderer(t->ren);
	if(t->win != nil)
		SDL_DestroyWindow(t->win);
	t->ren = t->win = nil;
	t->ready = -1;
	wakeup(&t->readyr);
}

/* Release the SDL parts of a window. Without the display, only forget them. */
static void
dropwin(Term *t, int destroy)
{
	if(destroy && t->win != nil){
		if(t->tex != nil)
			SDL_DestroyTexture(t->tex);
		SDL_DestroyRenderer(t->ren);
		SDL_DestroyWindow(t->win);
		if(t->cur != nil)
			SDL_FreeCursor(t->cur);
	}
	t->tex = t->ren = t->win = t->cur = nil;
	t->winid = 0;
	lock(&t->lk);
	t->flushed = 0;
	t->nshown++;
	unlock(&t->lk);
	wakeup(&t->shownr);
}

static void
winfree(Term *t)
{
	curterm = t;
	qlock(&drawlock);
	drawfree();
	if(t->gscreen != nil)
		freememimage(t->gscreen);
	t->gscreen = nil;
	qunlock(&drawlock);
	dropwin(t, 1);
	qfree(t->keyq);
	t->keyq = nil;
}

/*
 * The X server closed the connection: close each window, and end its
 * session. SDL cannot stop video on a dead display (it waits for an
 * unmap), so the server has no windows until it restarts.
 */
static void
lostdisplay(void)
{
	Term *t;

	sdl.lost = 0;
	sdl.xfd = -1;
	sdl.video = -1;
	for(t = termlist(); t != nil; t = t->next)
		if(t->win != nil){
			dropwin(t, 0);
			killterm(t);
		}
	print("p9emu-server: lost the display: windows closed; "
		"restart the server for new windows\n");
}

/* Plan 9 cursor: set bits are black, clr bits white. */
static void
newcursor(Term *t)
{
	SDL_Cursor *c;
	uchar data[32], mask[32];
	int i, hx, hy;

	lock(&t->cursor.lk);
	for(i = 0; i < 32; i++){
		data[i] = t->cursor.set[i];
		mask[i] = t->cursor.set[i] | t->cursor.clr[i];
	}
	hx = -t->cursor.offset.x;
	hy = -t->cursor.offset.y;
	unlock(&t->cursor.lk);
	hx = hx < 0 ? 0 : hx > 15 ? 15 : hx;
	hy = hy < 0 ? 0 : hy > 15 ? 15 : hy;
	c = SDL_CreateCursor(data, mask, 16, 16, hx, hy);
	if(c == nil)
		return;
	if(SDL_GetMouseFocus() == t->win)
		SDL_SetCursor(c);
	if(t->cur != nil)
		SDL_FreeCursor(t->cur);
	t->cur = c;
}

static void
clipop(int code)
{
	char *s;

	if(sdl.video < 0){
		if(code == Reqclipread)
			sdl.clip = strdup("");
	}else if(code == Reqclipread){
		s = SDL_GetClipboardText();
		sdl.clip = strdup(s != nil ? s : "");
		SDL_free(s);
	}else
		SDL_SetClipboardText(sdl.clip);
	sdl.clipdone = 1;
	wakeup(&sdl.clipr);
}

/* The live term of an SDL window. */
static Term*
winterm(Uint32 id)
{
	Term *t;

	for(t = termlist(); t != nil; t = t->next)
		if(t->winid == id && t->win != nil)
			return t;
	return nil;
}

static int
buttonbit(int sdlbutton)
{
	switch(sdlbutton){
	case SDL_BUTTON_LEFT:	return 1;
	case SDL_BUTTON_MIDDLE:	return 2;
	case SDL_BUTTON_RIGHT:	return 4;
	}
	return 0;
}

/* A key that does not come as text, or 0. */
static Rune
special(SDL_Keycode k)
{
	switch(k){
	case SDLK_RETURN:
	case SDLK_KP_ENTER:	return '\n';
	case SDLK_BACKSPACE:	return Kbs;
	case SDLK_TAB:		return '\t';
	case SDLK_ESCAPE:	return Kesc;
	case SDLK_DELETE:	return Kdel;
	case SDLK_UP:		return Kup;
	case SDLK_DOWN:		return Kdown;
	case SDLK_LEFT:		return Kleft;
	case SDLK_RIGHT:	return Kright;
	case SDLK_HOME:		return Khome;
	case SDLK_END:		return Kend;
	case SDLK_PAGEUP:	return Kpgup;
	case SDLK_PAGEDOWN:	return Kpgdown;
	case SDLK_INSERT:	return Kins;
	case SDLK_PRINTSCREEN:	return Kprint;
	case SDLK_SCROLLLOCK:	return Kscroll;
	case SDLK_PAUSE:	return Kbreak;
	case SDLK_CAPSLOCK:	return Kcaps;
	case SDLK_NUMLOCKCLEAR:	return Knum;
	case SDLK_LSHIFT:
	case SDLK_RSHIFT:	return Kshift;
	case SDLK_LCTRL:
	case SDLK_RCTRL:	return Kctl;
	case SDLK_LALT:		return Kalt;
	case SDLK_RALT:		return Kaltgr;
	case SDLK_LGUI:
	case SDLK_RGUI:		return Kmod4;
	}
	if(k >= SDLK_F1 && k <= SDLK_F12)
		return KF|(k - SDLK_F1 + 1);
	return 0;
}

/*
 * The rune that each held key sent, so that its release sends the same
 * rune. Text events have no release: the text of a key goes to the key
 * that went down last. Only the SDL thread uses these.
 */
static Rune held[SDL_NUM_SCANCODES];
static int textkey = -1;	/* key down that waits for its text, or -1 */

static void
press(int sc, Rune r)
{
	if(held[sc] != 0 && held[sc] != r)
		kbdkey(held[sc], 0);
	held[sc] = r;
	kbdkey(r, 1);
}

static void
key(SDL_KeyboardEvent *e, int down)
{
	SDL_Keycode k;
	Rune r;
	int sc;

	sc = e->keysym.scancode;
	if(sc < 0 || sc >= SDL_NUM_SCANCODES)
		return;
	if(!down){
		if(textkey == sc)
			textkey = -1;
		if(held[sc] != 0)
			kbdkey(held[sc], 0);
		held[sc] = 0;
		return;
	}
	k = e->keysym.sym;
	r = special(k);
	/* With Ctrl, SDL sends no text: make the control character. */
	if(r == 0 && (e->keysym.mod & KMOD_CTRL) && k >= '@' && k < 0x80)
		r = k & 0x1f;
	textkey = r == 0 ? sc : -1;
	if(r != 0)
		press(sc, r);
}

static void
text(char *s)
{
	Rune r;

	while(*s != 0){
		s += chartorune(&r, s);
		if(textkey >= 0){
			press(textkey, r);
			textkey = -1;
			continue;
		}
		/* Text with no key, as from an input method. */
		kbdkey(r, 1);
		kbdkey(r, 0);
	}
}

static void
userevent(SDL_Event *e)
{
	Term *t;

	t = e->user.data1;
	switch(e->user.code){
	case Reqnew:
		winnew(t);
		break;
	case Reqfree:
		winfree(t);
		break;
	case Reqcursor:
		if(t->win != nil)
			newcursor(t);
		break;
	case Reqwarp:
		if(t->win == nil)
			break;
		lock(&t->lk);
		SDL_WarpMouseInWindow(t->win, t->warp.x, t->warp.y);
		unlock(&t->lk);
		break;
	case Reqclipread:
	case Reqclipwrite:
		clipop(e->user.code);
		break;
	case Reqshow:
		/* Only to wake the loop. */
		break;
	}
}

static Uint32
eventwin(SDL_Event *e)
{
	switch(e->type){
	case SDL_WINDOWEVENT:		return e->window.windowID;
	case SDL_MOUSEMOTION:		return e->motion.windowID;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:		return e->button.windowID;
	case SDL_MOUSEWHEEL:		return e->wheel.windowID;
	case SDL_KEYDOWN:
	case SDL_KEYUP:			return e->key.windowID;
	case SDL_TEXTINPUT:		return e->text.windowID;
	}
	return 0;
}

static void
event(SDL_Event *e)
{
	Term *t;
	int b;

	if(e->type == sdl.evtype){
		userevent(e);
		return;
	}
	if((t = winterm(eventwin(e))) == nil)
		return;
	curterm = t;
	switch(e->type){
	case SDL_WINDOWEVENT:
		if(sdl.debug)
			print("p9emu-server: window %d event %d %d %d\n", t->id,
				e->window.event, e->window.data1, e->window.data2);
		switch(e->window.event){
		case SDL_WINDOWEVENT_CLOSE:
			SDL_HideWindow(t->win);
			killterm(t);
			break;
		case SDL_WINDOWEVENT_SIZE_CHANGED:
			resize(t, e->window.data1, e->window.data2);
			break;
		case SDL_WINDOWEVENT_EXPOSED:
		case SDL_WINDOWEVENT_SHOWN:
		case SDL_WINDOWEVENT_RESTORED:
		case SDL_WINDOWEVENT_MAXIMIZED:
		case SDL_WINDOWEVENT_FOCUS_GAINED:
			/*
			 * A window manager can map and raise the window in several
			 * steps. Present again in the next frames, in case the
			 * first present comes before the window can show it.
			 */
			present(t);
			t->repaint = Nrepaint;
			break;
		case SDL_WINDOWEVENT_ENTER:
			if(t->cur != nil)
				SDL_SetCursor(t->cur);
			break;
		}
		break;
	case SDL_MOUSEMOTION:
		absmousetrack(e->motion.x, e->motion.y, t->buttons, e->motion.timestamp);
		break;
	case SDL_MOUSEBUTTONDOWN:
		t->buttons |= buttonbit(e->button.button);
		absmousetrack(e->button.x, e->button.y, t->buttons, e->button.timestamp);
		break;
	case SDL_MOUSEBUTTONUP:
		t->buttons &= ~buttonbit(e->button.button);
		absmousetrack(e->button.x, e->button.y, t->buttons, e->button.timestamp);
		break;
	case SDL_MOUSEWHEEL:
		b = e->wheel.y > 0 ? 8 : e->wheel.y < 0 ? 16 : 0;
		if(b != 0){
			absmousetrack(t->mouse.state.xy.x, t->mouse.state.xy.y, t->buttons|b, e->wheel.timestamp);
			absmousetrack(t->mouse.state.xy.x, t->mouse.state.xy.y, t->buttons, e->wheel.timestamp);
		}
		break;
	case SDL_KEYDOWN:
	case SDL_KEYUP:
		key(&e->key, e->type == SDL_KEYDOWN);
		break;
	case SDL_TEXTINPUT:
		text(e->text.text);
		break;
	}
}

/*
 * Wait at most a frame for input or a request, then handle the events.
 * With X, do not wait in SDL: there a request from another thread wakes
 * SDL with a message on a second X connection, and if that connection
 * is dead, Xlib exits.
 */
static void
waitevents(int ms)
{
	struct pollfd pfd[2];
	SDL_Event e;
	char buf[64];
	int n;

	if(sdl.video > 0 && !sdl.x11){
		if(SDL_WaitEventTimeout(&e, ms))
			do
				event(&e);
			while(SDL_PollEvent(&e));
		return;
	}
	n = 0;
	pfd[n].fd = sdl.wake[0];
	pfd[n++].events = POLLIN;
	if(sdl.video > 0 && sdl.xfd >= 0){
		pfd[n].fd = sdl.xfd;
		pfd[n++].events = POLLIN;
	}
	poll(pfd, n, ms);
	while(read(sdl.wake[0], buf, sizeof buf) > 0)
		;
	if(sdl.video > 0){
		while(!sdl.lost && SDL_PollEvent(&e))
			event(&e);
	}else{
		while(SDL_PeepEvents(&e, 1, SDL_GETEVENT, sdl.evtype, sdl.evtype) > 0)
			event(&e);
	}
}

static void
sdlproc(void *a)
{
	Term *t;
	const char *drv;
	int ready, ms, wait;
	uvlong now;

	USED(a);
	kprocdetach();
	sdl.debug = getenv("P9EMU_SDLDEBUG") != nil;
	sdl.xfd = -1;
	if(pipe2(sdl.wake, O_CLOEXEC|O_NONBLOCK) < 0 || sdlinit(SDL_INIT_VIDEO) < 0 ||
	   (sdl.evtype = SDL_RegisterEvents(1)) == (Uint32)-1){
		print("p9emu-server: no screen: %s\n", SDL_GetError());
		sdl.started = -1;
		wakeup(&sdl.startr);
		return;
	}
	sdl.video = 1;
	drv = SDL_GetCurrentVideoDriver();
	sdl.x11 = drv != nil && strcmp(drv, "x11") == 0;
	memimageinit();
	sdl.started = 1;
	wakeup(&sdl.startr);
	ms = 16;
	for(;;){
		waitevents(ms);
		if(sdl.lost)
			lostdisplay();
		ms = 16;
		now = hostticks();
		for(t = termlist(); t != nil && !sdl.lost; t = t->next){
			if(t->win == nil)
				continue;
			/*
			 * Show a frame when its program flushes it, at most once a
			 * display frame. A change with no flush shows after two frames.
			 */
			lock(&t->lk);
			ready = t->flushed || (t->isdirty && now - t->dirtyt >= 2*t->frame);
			unlock(&t->lk);
			if(t->repaint == 0 && !ready)
				continue;
			if(now - t->shownt < t->frame){
				wait = (t->frame - (now - t->shownt))/1000000 + 1;
				if(wait < ms)
					ms = wait;
				continue;
			}
			if(t->repaint > 0)
				t->repaint--;
			present(t);
			t->shownt = now;
		}
	}
}

static int
started(void *a)
{
	USED(a);
	return sdl.started != 0;
}

static int
ready(void *a)
{
	return ((Term*)a)->ready != 0;
}

/* Open a window for t. */
int
guinew(Term *t)
{
	qlock(&sdl.startlk);
	if(sdl.started == 0){
		kproc("sdl", sdlproc, nil);
		sleep(&sdl.startr, started, nil);
	}
	qunlock(&sdl.startlk);
	if(sdl.started < 0)
		return -1;
	request(Reqnew, t);
	sleep(&t->readyr, ready, t);
	return t->ready > 0 ? 0 : -1;
}

void
guifree(Term *t)
{
	request(Reqfree, t);
}

Memdata*
attachscreen(Rectangle *r, ulong *chan, int *depth, int *width, int *softscreen)
{
	Memimage *g;

	g = curterm->gscreen;
	if(g == nil)
		return nil;
	*r = g->clipr;
	*chan = g->chan;
	*depth = g->depth;
	*width = g->width;
	*softscreen = 1;
	g->data->ref++;
	return g->data;
}

void
flushmemscreen(Rectangle r)
{
	Term *t;

	t = curterm;
	lock(&t->lk);
	if(t->isdirty)
		combinerect(&t->dirty, r);
	else{
		t->dirty = r;
		t->dirtyt = hostticks();
	}
	t->isdirty = 1;
	unlock(&t->lk);
}

/*
 * A visible flush: present the frame soon. Returns the present count
 * that shows it, or 0 if no window shows it.
 */
uvlong
screenflushed(void)
{
	Term *t;
	uvlong seq;
	int f;

	t = curterm;
	lock(&t->lk);
	f = t->isdirty && t->ready > 0 && sdl.video > 0;
	t->flushed |= f;
	seq = f ? t->nshown + 1 : 0;
	unlock(&t->lk);
	if(f)
		request(Reqshow, t);
	return seq;
}

typedef struct Showwait Showwait;
struct Showwait
{
	Term	*t;
	uvlong	seq;
};

static int
shown(void *a)
{
	Showwait *w;

	w = a;
	return w->t->nshown >= w->seq;
}

/* Wait until present count seq, so a large frame shows whole. */
void
screenwait(uvlong seq)
{
	Showwait w;

	w.t = curterm;
	w.seq = seq;
	if(w.t == nil || seq == 0 || shown(&w))
		return;
	qlock(&w.t->showlk);
	tsleep(&w.t->shownr, shown, &w, 100);
	qunlock(&w.t->showlk);
}

void
screensize(Rectangle r, ulong chan)
{
	USED(r);
	USED(chan);
}

void
setcursor(void)
{
	request(Reqcursor, curterm);
}

void
mouseset(Point p)
{
	Term *t;

	t = curterm;
	lock(&t->lk);
	t->warp = p;
	unlock(&t->lk);
	request(Reqwarp, t);
}

static int
clipdone(void *a)
{
	USED(a);
	return sdl.clipdone;
}

static char*
clipcall(int code, char *s)
{
	char *r;

	if(sdl.started <= 0)
		return nil;
	qlock(&sdl.cliplk);
	sdl.clip = s;
	sdl.clipdone = 0;
	request(code, nil);
	sleep(&sdl.clipr, clipdone, nil);
	r = sdl.clip;
	sdl.clip = nil;
	qunlock(&sdl.cliplk);
	return r;
}

char*
clipread(void)
{
	return clipcall(Reqclipread, nil);
}

int
clipwrite(char *buf)
{
	clipcall(Reqclipwrite, buf);
	return strlen(buf);
}

void
getcolor(ulong i, ulong *r, ulong *g, ulong *b)
{
	USED(i);
	*r = *g = *b = 0;
}

void
setcolor(ulong i, ulong r, ulong g, ulong b)
{
	USED(i);
	USED(r);
	USED(g);
	USED(b);
}
