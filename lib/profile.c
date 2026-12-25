// SPDX-License-Identifier: ISC
/*
 * ctl profile, as 9front's text segment profile: a 32-bit count for each
 * 8 bytes of text, and the count of all ticks in the first one. A tick is
 * 1 ms of CPU time. The server reads the counts from this process.
 */
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/time.h>
#include <ucontext.h>

#include "lib/arch.h"
#include "lib/p9emu.h"
#include "banned.h"

enum { LRESPROF = 3 };

static struct p9emu_proc *prof_proc;

static void
on_prof(int sig, siginfo_t *si, void *ctx)
{
	struct p9emu_proc *p = prof_proc;

	(void)sig;
	(void)si;
	if (p == NULL || p->prof[0] == 0)
		return;
	uint32_t *c = (uint32_t *)p->prof[0];
	const size_t nc = p->prof[1] / sizeof(*c);
	const uint64_t pc = arch_pc(ctx);
	c[0]++;
	if (pc >= p->prof_base) {
		const uint64_t i = (pc - p->prof_base) >> LRESPROF;
		if (i < nc)
			c[i]++;
	}
}

static void
prof_timer(int on)
{
	struct itimerval t;

	memset(&t, 0, sizeof(t));
	if (on) {
		t.it_value.tv_usec = 1000;
		t.it_interval.tv_usec = 1000;
	}
	(void)setitimer(ITIMER_PROF, &t, NULL);
}

/*
 * Async-signal-safe: the ctl message comes in the SIGIO handler. Another
 * ctl profile starts the counts again, as on 9front.
 */
void
p9emu_prof_start(struct p9emu_proc *p)
{
	struct sigaction sa;

	if (p->prof[0] != 0) {
		memset((void *)p->prof[0], 0, p->prof[1]);
		return;
	}
	const uint64_t base = P9_UTZERO;
	const uint64_t top = p9emu_pg_round(p->text_end);
	if (top <= base)
		return;
	const size_t len = ((top - base) >> LRESPROF) * sizeof(uint32_t);
	void *c = mmap(NULL, len, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (c == MAP_FAILED)
		return;
	prof_proc = p;
	p->prof_base = base;
	p->prof[1] = len;
	p->prof[0] = (uintptr_t)c;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_prof;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
	(void)sigemptyset(&sa.sa_mask);
	(void)sigaction(SIGPROF, &sa, NULL);
	prof_timer(1);
}

/* A fork child keeps the counts, but Linux does not copy the timer. */
void
p9emu_prof_fork(struct p9emu_proc *p)
{
	if (p->prof[0] != 0)
		prof_timer(1);
}

/* exec: the new text has no profile, as on 9front. */
void
p9emu_prof_stop(struct p9emu_proc *p)
{
	if (p->prof[0] == 0)
		return;
	prof_timer(0);
	void *c = (void *)p->prof[0];
	const size_t len = p->prof[1];
	p->prof[0] = 0;
	p->prof[1] = 0;
	(void)munmap(c, len);
}
