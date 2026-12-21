/* drawterm kern/devkbd.c. */
#include	"u.h"
#include	"lib.h"
#include	"dat.h"
#include	"fns.h"
#include	"error.h"

#include	<draw.h>
#include	<memdraw.h>
#include	"screen.h"

/* Each Term has its own key queue. */
#define	keyq	(curterm->keyq)
#define	kbdinuse	(curterm->kbdinuse)

void
kbdkey(Rune r, int down)
{
	char buf[2+UTFmax];

	if(r == 0)
		return;

	if(!kbdinuse || keyq == nil){
		if(down)
			kbdputc(&curterm->cons, r);	/* /dev/cons */
		return;
	}

	memset(buf, 0, sizeof buf);
	buf[0] = down ? 'r' : 'R';
	qproduce(keyq, buf, 2+runetochar(buf+1, &r));
}

enum{
	Qdir,
	Qkbd,
};

static Dirtab kbddir[]={
	".",	{Qdir, 0, QTDIR},	0,		DMDIR|0555,
	"kbd",		{Qkbd},		0,		0444,
};

static void
kbdinit(void)
{
}

static Chan*
kbdattach(char *spec)
{
	Chan *c;
	Term *t;

	t = termattach();
	c = devattach('b', spec);
	c->dev = t->id;
	return c;
}

static Walkqid*
kbdwalk(Chan *c, Chan *nc, char **name, int nname)
{
	useterm(c);
	return devwalk(c, nc, name,nname, kbddir, nelem(kbddir), devgen);
}

static int
kbdstat(Chan *c, uchar *dp, int n)
{
	useterm(c);
	return devstat(c, dp, n, kbddir, nelem(kbddir), devgen);
}

static Chan*
kbdopen(Chan *c, int omode)
{
	useterm(c);
	c = devopen(c, omode, kbddir, nelem(kbddir), devgen);
	switch((ulong)c->qid.path){
	case Qkbd:
		if(tas(&kbdinuse) != 0){
			c->flag &= ~COPEN;
			error(Einuse);
		}
		termopen(curterm);
		break;
	}
	return c;
}

static void
kbdclose(Chan *c)
{
	if(termget(c) == nil)
		return;
	switch((ulong)c->qid.path){
	case Qkbd:
		if(c->flag&COPEN){
			kbdinuse = 0;
			termclose(curterm);
		}
		break;
	}
}

static long
kbdread(Chan *c, void *buf, long n, vlong off)
{
	USED(off);
	useterm(c);
	if(n <= 0)
		return n;
	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, buf, n, kbddir, nelem(kbddir), devgen);
	case Qkbd:
		return qread(keyq, buf, n);
	default:
		print("kbdread 0x%llux\n", c->qid.path);
		error(Egreg);
	}
	return -1;		/* never reached */
}

static long
kbdwrite(Chan *c, void *va, long n, vlong off)
{
	USED(c);
	USED(va);
	USED(n);
	USED(off);
	error(Eperm);
	return -1;		/* never reached */
}

Dev kbddevtab = {
	'b',
	"kbd",

	devreset,
	kbdinit,
	devshutdown,
	kbdattach,
	kbdwalk,
	kbdstat,
	kbdopen,
	devcreate,
	kbdclose,
	kbdread,
	devbread,
	kbdwrite,
	devbwrite,
	devremove,
	devwstat,
};
