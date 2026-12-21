// SPDX-License-Identifier: ISC
/* The table of windows, and the window of each process. */
#include	"u.h"
#include	"lib.h"
#include	"dat.h"
#include	"fns.h"
#include	"error.h"
#include	<draw.h>
#include	<memdraw.h>
#include	<cursor.h>
#include	"screen.h"

__thread Term *curterm;

static Lock termlk;
static Term *terms;
static int nextid = 1;

/* Closed terms stay in the list, so a late lookup finds them gone. */
static Term*
newterm(void)
{
	Term *t;

	t = mallocz(sizeof *t, 1);
	if(t == nil)
		error(Enomem);
	t->cursor = arrow;
	t->keyq = qopen(4*1024, Qcoalesce, 0, 0);
	if(t->keyq == nil){
		free(t);
		error(Enomem);
	}
	qnoblock(t->keyq, 1);
	if(guinew(t) < 0){
		qfree(t->keyq);
		free(t);
		error("no screen");
	}
	lock(&termlk);
	t->id = nextid++;
	t->next = terms;
	terms = t;
	unlock(&termlk);
	return t;
}

/*
 * The window of up's namespace, made on first use. The Pgrp keeps a
 * reference, so a bind of #i gives the window to the whole namespace.
 */
Term*
termattach(void)
{
	Pgrp *pg;
	Term *t;

	pg = up->pgrp;
	wlock(&pg->ns);
	if((t = pg->term) == nil){
		if(waserror()){
			wunlock(&pg->ns);
			nexterror();
		}
		t = newterm();
		poperror();
		t->ref = 1;
		pg->term = t;
	}
	wunlock(&pg->ns);
	curterm = t;
	return t;
}

/* The window of a chan of #i, #m or #b, or nil if it is closed. */
Term*
termget(Chan *c)
{
	Term *t;

	lock(&termlk);
	for(t = terms; t != nil; t = t->next)
		if(t->id == c->dev)
			break;
	if(t != nil && t->gone)
		t = nil;
	unlock(&termlk);
	if(t != nil)
		curterm = t;
	return t;
}

/* Set curterm, which the device state macros read, from c. */
void
useterm(Chan *c)
{
	if(termget(c) == nil)
		error(Ehungup);
}

/* The list, for the SDL process. Terms are never removed from it. */
Term*
termlist(void)
{
	Term *t;

	lock(&termlk);
	t = terms;
	unlock(&termlk);
	return t;
}

void
termopen(Term *t)
{
	lock(&termlk);
	t->nopen++;
	unlock(&termlk);
}

/* With no process and no open file, the window closes. */
static void
termcheck(Term *t)
{
	int done;

	lock(&termlk);
	done = !t->gone && t->ref == 0 && t->nopen == 0;
	if(done)
		t->gone = 1;
	unlock(&termlk);
	if(done)
		guifree(t);
}

void
termclose(Term *t)
{
	lock(&termlk);
	t->nopen--;
	unlock(&termlk);
	termcheck(t);
}

void
termhold(Term *t)
{
	incref(t);
}

/* A namespace that used t is gone. */
void
termrelease(Term *t)
{
	if(t == nil)
		return;
	if(decref(t) == 0)
		termcheck(t);
}
