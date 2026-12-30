/* drawterm kern/screen.h. */
typedef struct Mouseinfo Mouseinfo;
typedef struct Mousestate Mousestate;
typedef struct Cursorinfo Cursorinfo;

struct Mousestate {
	Point	xy;
	int	buttons;
	ulong	counter;
	ulong	msec;
};

struct Mouseinfo {
	Lock		lk;
	Mousestate	state;
	ulong		lastcounter;
	int		resize;		/* generate resize event */
	Rendez		r;
	int		open;
	Mousestate	queue[16];	/* circular buffer of click events */
	ulong		ri;		/* read index into queue */
	ulong		wi;		/* write index into queue */
};

struct Cursorinfo {
	Lock	lk;
	Point	offset;
	uchar	clr[2*16];
	uchar	set[2*16];
};

typedef struct Term Term;

/*
 * One window: its screen, mouse, cursor, keyboard and draw state.
 * A process and its children share one; a process without one makes
 * a new one when it attaches #i, #m or #b. Chans keep the id in dev.
 */
struct Term
{
	Ref;
	int	id;
	int	nopen;		/* draw clients, open mouse and kbd files; under termlk */
	int	gone;		/* the window is closed; lookups fail */
	Term	*next;

	Memimage	*gscreen;
	void	*draw;		/* devdraw's state */
	Mouseinfo	mouse;
	Cursorinfo	cursor;
	Queue	*keyq;
	int	kbdinuse;
	Cons	cons;		/* /dev/cons when no kbdfs reads keyq */

	/* For gui-sdl. */
	Lock	lk;		/* dirty, isdirty, warp, newcur */
	Rectangle	dirty;
	int	isdirty;
	Point	warp;
	int	buttons;
	void	*win;
	void	*ren;
	void	*tex;
	void	*cur;
	uint	winid;
	int	ready;		/* 1: window up, -1: failed */
	int	repaint;	/* frames to present again; SDL thread only */
	Rendez	readyr;
	int	flushed;	/* a visible flush waits for present; under lk */
	uvlong	nshown;	/* count of presents; under lk */
	uvlong	dirtyt;	/* when isdirty was set, in ns; under lk */
	QLock	showlk;	/* one waiter sleeps on shownr at a time */
	Rendez	shownr;	/* draw writers wait here for nshown */
	uvlong	shownt;	/* when present ran, in ns; SDL thread only */
	uvlong	frame;	/* ns between presents; SDL thread only */
};

extern	__thread Term *curterm;
extern	Cursorinfo arrow;

Term*	termattach(void);
Term*	termget(Chan*);
void	useterm(Chan*);
Term*	termfor(Chan*, int);
Term*	termlist(void);
void	termopen(Term*);
void	termclose(Term*);

int	guinew(Term*);
void	guifree(Term*);
void	drawfree(void);

void	screenload(Rectangle, int, uchar *, Point, int);

void	getcolor(ulong, ulong*, ulong*, ulong*);
void	setcolor(ulong, ulong, ulong, ulong);

void	setcursor(void);
void	mouseset(Point);
void	flushmemscreen(Rectangle);
uvlong	screenflushed(void);
void	screenwait(uvlong);
Memdata*attachscreen(Rectangle*, ulong*, int*, int*, int*);
void	deletescreenimage(void);
void	resetscreenimage(void);

extern	QLock drawlock;
#define	ishwimage(i)	0

void	terminit(void);
void	screenresize(Rectangle);
void	screensize(Rectangle, ulong);

void	mouseresize(void);
void	mousetrack(int, int, int, ulong);
void	absmousetrack(int, int, int, ulong);
void	cpubody(void);
void	guimain(void);
