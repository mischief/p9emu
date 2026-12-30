// SPDX-License-Identifier: ISC
/*
 * Small flushes do not wait for the display. Flushes of the whole screen
 * wait one frame each, so they take at least a few frames in all.
 */
#include <u.h>
#include <libc.h>
#include <draw.h>

void
main(int argc, char **argv)
{
	Image *red;
	vlong t0, small, big;
	int i;

	USED(argc);
	USED(argv);
	if(initdraw(nil, nil, "flushwait") < 0)
		sysfatal("initdraw: %r");
	red = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, DRed);
	if(red == nil)
		sysfatal("allocimage: %r");
	t0 = nsec();
	for(i = 0; i < 100; i++){
		draw(screen, Rect(10, 10+i, 200, 11+i), red, nil, ZP);
		flushimage(display, 1);
	}
	small = (nsec() - t0)/1000000;
	t0 = nsec();
	for(i = 0; i < 20; i++){
		draw(screen, screen->r, i&1 ? red : display->black, nil, ZP);
		flushimage(display, 1);
	}
	big = (nsec() - t0)/1000000;
	print("small %s big %s\n", small < 400 ? "fast" : "slow",
		big >= 150 ? "waits" : "fast");
	if(small >= 400 || big < 150)
		print("small %lld ms big %lld ms\n", small, big);
	exits(nil);
}
