// SPDX-License-Identifier: ISC
/*
 * The screen, mouse, keyboard and snarf buffer for devdraw, in an SDL2
 * window. The window opens on the first attach of #i. One kernel
 * process owns SDL: other threads send it events and wait for it.
 */
#include "u.h"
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

#undef close

Memimage *gscreen;

enum {
	Wdefault = 1024,
	Hdefault = 768,
	/* Requests in a user event. */
	Reqcursor = 0,
	Reqwarp,
	Reqclipread,
	Reqclipwrite,
};

static struct {
	QLock	startlk;	/* one screeninit at a time */
	Rendez	startr;
	int	started;	/* 1: window up, -1: SDL failed */

	SDL_Window	*win;
	SDL_Renderer	*ren;
	SDL_Texture	*tex;
	Uint32	evtype;		/* first user event type */

	Lock	lk;		/* the fields below */
	Rectangle	dirty;
	int	isdirty;
	Point	warp;

	QLock	cliplk;		/* one clipboard request at a time */
	Rendez	clipr;
	int	clipdone;
	char	*clip;		/* text to write, or text read */
} sdl;

static void
request(int code)
{
	SDL_Event e;

	memset(&e, 0, sizeof e);
	e.type = sdl.evtype;
	e.user.code = code;
	SDL_PushEvent(&e);
}

/* Make gscreen and the texture for a window of w by h. Hold drawlock. */
static int
newscreen(int w, int h)
{
	Memimage *m;

	m = allocmemimage(Rect(0, 0, w, h), XRGB32);
	if(m == nil)
		return -1;
	memfillcolor(m, DBlack);
	if(sdl.tex != nil)
		SDL_DestroyTexture(sdl.tex);
	sdl.tex = SDL_CreateTexture(sdl.ren, SDL_PIXELFORMAT_XRGB8888,
		SDL_TEXTUREACCESS_STREAMING, w, h);
	if(sdl.tex == nil){
		freememimage(m);
		return -1;
	}
	if(gscreen != nil)
		freememimage(gscreen);
	gscreen = m;
	return 0;
}

/* Copy the changed part of gscreen to the window. */
static void
present(void)
{
	Rectangle r;
	SDL_Rect sr;
	int dirty;

	qlock(&drawlock);
	lock(&sdl.lk);
	r = sdl.dirty;
	dirty = sdl.isdirty;
	sdl.isdirty = 0;
	unlock(&sdl.lk);
	if(dirty && gscreen != nil && rectclip(&r, gscreen->r)){
		sr.x = r.min.x;
		sr.y = r.min.y;
		sr.w = Dx(r);
		sr.h = Dy(r);
		SDL_UpdateTexture(sdl.tex, &sr, byteaddr(gscreen, r.min),
			gscreen->width*sizeof(u32int));
	}
	qunlock(&drawlock);
	SDL_RenderClear(sdl.ren);
	SDL_RenderCopy(sdl.ren, sdl.tex, nil, nil);
	SDL_RenderPresent(sdl.ren);
}

static void
resize(int w, int h)
{
	qlock(&drawlock);
	if(gscreen != nil && Dx(gscreen->r) == w && Dy(gscreen->r) == h){
		qunlock(&drawlock);
		return;
	}
	if(newscreen(w, h) < 0){
		qunlock(&drawlock);
		return;
	}
	deletescreenimage();
	resetscreenimage();
	qunlock(&drawlock);
	lock(&sdl.lk);
	sdl.dirty = gscreen->r;
	sdl.isdirty = 1;
	unlock(&sdl.lk);
}

/* Plan 9 cursor: set bits are black, clr bits white. */
static void
newcursor(void)
{
	static SDL_Cursor *cur;
	SDL_Cursor *c;
	uchar data[32], mask[32];
	int i, hx, hy;

	lock(&cursor.lk);
	for(i = 0; i < 32; i++){
		data[i] = cursor.set[i];
		mask[i] = cursor.set[i] | cursor.clr[i];
	}
	hx = -cursor.offset.x;
	hy = -cursor.offset.y;
	unlock(&cursor.lk);
	hx = hx < 0 ? 0 : hx > 15 ? 15 : hx;
	hy = hy < 0 ? 0 : hy > 15 ? 15 : hy;
	c = SDL_CreateCursor(data, mask, 16, 16, hx, hy);
	if(c == nil)
		return;
	SDL_SetCursor(c);
	if(cur != nil)
		SDL_FreeCursor(cur);
	cur = c;
}

static void
clipop(int code)
{
	char *s;

	if(code == Reqclipread){
		s = SDL_GetClipboardText();
		sdl.clip = strdup(s != nil ? s : "");
		SDL_free(s);
	}else
		SDL_SetClipboardText(sdl.clip);
	sdl.clipdone = 1;
	wakeup(&sdl.clipr);
}

/* Buttons from the events, not SDL_GetMouseState: that is the state after the queue. */
static int buttons;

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

static void
key(SDL_KeyboardEvent *e, int down)
{
	SDL_Keycode k;
	Rune r;

	k = e->keysym.sym;
	r = special(k);
	/* With Ctrl, SDL sends no text: make the control character. */
	if(r == 0 && (e->keysym.mod & KMOD_CTRL) && k >= '@' && k < 0x80)
		r = k & 0x1f;
	if(r != 0)
		kbdkey(r, down);
}

static void
text(char *s)
{
	Rune r;

	while(*s != 0){
		s += chartorune(&r, s);
		kbdkey(r, 1);
		kbdkey(r, 0);
	}
}

static void
event(SDL_Event *e)
{
	int b;

	switch(e->type){
	case SDL_QUIT:
		/* The window closes; the processes that use it keep running. */
		SDL_HideWindow(sdl.win);
		break;
	case SDL_WINDOWEVENT:
		if(e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
			resize(e->window.data1, e->window.data2);
		else if(e->window.event == SDL_WINDOWEVENT_EXPOSED)
			present();
		break;
	case SDL_MOUSEMOTION:
		absmousetrack(e->motion.x, e->motion.y, buttons, e->motion.timestamp);
		break;
	case SDL_MOUSEBUTTONDOWN:
		buttons |= buttonbit(e->button.button);
		absmousetrack(e->button.x, e->button.y, buttons, e->button.timestamp);
		break;
	case SDL_MOUSEBUTTONUP:
		buttons &= ~buttonbit(e->button.button);
		absmousetrack(e->button.x, e->button.y, buttons, e->button.timestamp);
		break;
	case SDL_MOUSEWHEEL:
		b = e->wheel.y > 0 ? 8 : e->wheel.y < 0 ? 16 : 0;
		if(b != 0){
			absmousetrack(mouse.state.xy.x, mouse.state.xy.y, buttons|b, e->wheel.timestamp);
			absmousetrack(mouse.state.xy.x, mouse.state.xy.y, buttons, e->wheel.timestamp);
		}
		break;
	case SDL_KEYDOWN:
	case SDL_KEYUP:
		key(&e->key, e->type == SDL_KEYDOWN);
		break;
	case SDL_TEXTINPUT:
		text(e->text.text);
		break;
	default:
		if(e->type != sdl.evtype)
			break;
		switch(e->user.code){
		case Reqcursor:
			newcursor();
			break;
		case Reqwarp:
			lock(&sdl.lk);
			SDL_WarpMouseInWindow(sdl.win, sdl.warp.x, sdl.warp.y);
			unlock(&sdl.lk);
			break;
		case Reqclipread:
		case Reqclipwrite:
			clipop(e->user.code);
			break;
		}
	}
}

static int
start(void)
{
	/* The server keeps its own SIGINT and SIGTERM. */
	SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
	if(SDL_Init(SDL_INIT_VIDEO) < 0)
		return -1;
	sdl.evtype = SDL_RegisterEvents(1);
	sdl.win = SDL_CreateWindow("p9emu", SDL_WINDOWPOS_UNDEFINED,
		SDL_WINDOWPOS_UNDEFINED, Wdefault, Hdefault, SDL_WINDOW_RESIZABLE);
	if(sdl.evtype == (Uint32)-1 || sdl.win == nil)
		return -1;
	sdl.ren = SDL_CreateRenderer(sdl.win, -1, 0);
	if(sdl.ren == nil)
		sdl.ren = SDL_CreateRenderer(sdl.win, -1, SDL_RENDERER_SOFTWARE);
	if(sdl.ren == nil)
		return -1;
	memimageinit();
	qlock(&drawlock);
	if(newscreen(Wdefault, Hdefault) < 0){
		qunlock(&drawlock);
		return -1;
	}
	qunlock(&drawlock);
	return 0;
}

static void
sdlproc(void *a)
{
	SDL_Event e;
	int dirty;

	USED(a);
	/* kproc shares the fds of the first drawing process: do not keep them. */
	closefgrp(up->fgrp);
	up->fgrp = nil;
	sdl.started = start() < 0 ? -1 : 1;
	if(sdl.started < 0)
		print("p9emu-server: no screen: %s\n", SDL_GetError());
	wakeup(&sdl.startr);
	if(sdl.started < 0)
		return;
	for(;;){
		/* Wake at frame rate at most, so a long redraw is one present. */
		if(SDL_WaitEventTimeout(&e, 16))
			do
				event(&e);
			while(SDL_PollEvent(&e));
		lock(&sdl.lk);
		dirty = sdl.isdirty;
		unlock(&sdl.lk);
		if(dirty)
			present();
	}
}

static int
started(void *a)
{
	USED(a);
	return sdl.started != 0;
}

void
screeninit(void)
{
	qlock(&sdl.startlk);
	if(sdl.started == 0){
		kproc("sdl", sdlproc, nil);
		sleep(&sdl.startr, started, nil);
	}
	qunlock(&sdl.startlk);
}

Memdata*
attachscreen(Rectangle *r, ulong *chan, int *depth, int *width, int *softscreen)
{
	if(gscreen == nil)
		return nil;
	*r = gscreen->clipr;
	*chan = gscreen->chan;
	*depth = gscreen->depth;
	*width = gscreen->width;
	*softscreen = 1;
	gscreen->data->ref++;
	return gscreen->data;
}

void
flushmemscreen(Rectangle r)
{
	lock(&sdl.lk);
	if(sdl.isdirty)
		combinerect(&sdl.dirty, r);
	else
		sdl.dirty = r;
	sdl.isdirty = 1;
	unlock(&sdl.lk);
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
	if(sdl.started > 0)
		request(Reqcursor);
}

void
mouseset(Point p)
{
	if(sdl.started <= 0)
		return;
	lock(&sdl.lk);
	sdl.warp = p;
	unlock(&sdl.lk);
	request(Reqwarp);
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
	request(code);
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
