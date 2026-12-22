// SPDX-License-Identifier: ISC
/* Plan 9 C: run tests build it with 6c under p9emu. */
#include <u.h>
#include <libc.h>
#include <thread.h>

enum { Nproc = 4, Nloop = 1000 };

int counter;
int shared;	/* in data: shared by RFMEM only */
QLock qlk;
Channel *done;

void
worker(void *arg)
{
	int i;

	USED(arg);
	for(i = 0; i < Nloop; i++){
		qlock(&qlk);
		counter++;
		qunlock(&qlk);
	}
	sendul(done, getpid());
}

void
threadmain(int argc, char **argv)
{
	int i, pid;
	Waitmsg *w;
	ulong p[Nproc];

	USED(argc);
	USED(argv);
	done = chancreate(sizeof(ulong), 0);
	for(i = 0; i < Nproc; i++)
		proccreate(worker, nil, 8192);
	for(i = 0; i < Nproc; i++)
		p[i] = recvul(done);
	print("counter %d\n", counter);
	print("pids differ %d\n", p[0] != p[1] && p[0] != getpid());

	/* A fork without RFMEM has its own copy. */
	shared = 1;
	switch(pid = rfork(RFPROC|RFFDG)){
	case -1:
		sysfatal("rfork: %r");
	case 0:
		shared = 2;
		exits(nil);
	}
	w = wait();
	if(w == nil)
		sysfatal("wait: %r");
	print("child %d [%s]\n", w->pid == pid, w->msg);
	free(w);
	print("private %d\n", shared);
	threadexitsall(nil);
}
