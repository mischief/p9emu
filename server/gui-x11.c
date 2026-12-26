// SPDX-License-Identifier: ISC
/*
 * Keep the server up when the X server closes the window connection:
 * these Xlib IO error and exit handlers return, where the default ones
 * exit. No Plan 9 headers: Xlib and draw.h both define Display.
 */
#include <stddef.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#ifdef HAVE_X11
#include <X11/Xlib.h>
#endif

#include "gui-x11.h"

#ifdef HAVE_X11
static Display *xdpy;
static volatile int *xlost;

static int
xioerror(Display *d)
{
	if(d == xdpy && xlost != NULL)
		*xlost = 1;
	return 0;
}

static void
xexit(Display *d, void *a)
{
	(void)d;
	(void)a;
}

/*
 * Watch the X connection of window w. On an IO error, set *lost. Returns
 * the fd of the connection, or -1 if w is not an X window.
 */
int
x11watch(SDL_Window *w, volatile int *lost)
{
	SDL_SysWMinfo info;
	Display *d;

	SDL_VERSION(&info.version);
	if(!SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_X11)
		return -1;
	d = info.info.x11.display;
	XSetIOErrorHandler(xioerror);
	XSetIOErrorExitHandler(d, xexit, NULL);
	xdpy = d;
	xlost = lost;
	return ConnectionNumber(d);
}
#else
int
x11watch(SDL_Window *w, volatile int *lost)
{
	(void)w;
	(void)lost;
	return -1;
}
#endif
