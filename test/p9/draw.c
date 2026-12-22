// SPDX-License-Identifier: ISC
/* Draw a red square on the screen, then read one of its pixels back. */
#include <u.h>
#include <libc.h>
#include <draw.h>

void
main(int argc, char **argv)
{
	Image *red;
	uchar px[4];
	char chan[16];

	USED(argc);
	USED(argv);
	if(initdraw(nil, nil, "draw") < 0)
		sysfatal("initdraw: %r");
	red = allocimage(display, Rect(0, 0, 1, 1), screen->chan, 1, DRed);
	if(red == nil)
		sysfatal("allocimage: %r");
	draw(screen, Rect(10, 10, 20, 20), red, nil, ZP);
	flushimage(display, 1);
	if(unloadimage(screen, Rect(15, 15, 16, 16), px, sizeof px) != 4)
		sysfatal("unloadimage: %r");
	print("%s %d %d %02x%02x%02x\n", chantostr(chan, screen->chan),
		Dx(screen->r), Dy(screen->r), px[2], px[1], px[0]);
	exits(nil);
}
