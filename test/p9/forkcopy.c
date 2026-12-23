// SPDX-License-Identifier: ISC
/*
 * A fork without RFMEM copies memory that an RFMEM proc writes. One proc
 * counts lo, then hi, at the two ends of 8 MB. A copy of one moment has
 * hi <= lo <= hi+1.
 */
#include <u.h>
#include <libc.h>
#include <thread.h>

enum { Nfork = 50, Big = 8*1024*1024 };

uchar big[Big];
vlong *lo = (vlong*)big;
vlong *hi = (vlong*)(big + Big - 8);

void
bump(void *v)
{
	USED(v);
	for(;;){
		(*lo)++;
		(*hi)++;
	}
}

void
threadmain(int argc, char **argv)
{
	int i, torn;
	Waitmsg *w;

	USED(argc);
	USED(argv);
	proccreate(bump, nil, 16*1024);
	while(*hi == 0)
		sleep(1);
	torn = 0;
	for(i = 0; i < Nfork; i++){
		switch(rfork(RFPROC|RFFDG|RFNOTEG)){
		case -1:
			sysfatal("rfork: %r");
		case 0:
			if(*hi > *lo || *lo > *hi + 1)
				_exits("torn");
			_exits(nil);
		}
		w = wait();
		if(w == nil || w->msg[0] != 0)
			torn++;
		free(w);
	}
	print("torn %d\n", torn);
	threadexitsall(nil);
}
