// SPDX-License-Identifier: ISC
/*
 * Run Plan 9 code natively and catch its syscalls. Only syscalls from the
 * Plan 9 text raise SIGSYS (see trap_install). Syscalls from the
 * emulator, the handler and the signal return go to Linux as usual.
 */
#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/prctl.h>
#include <ucontext.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/arch.h"
#include "lib/p9emu.h"
#include "banned.h"

#define SIGSTK_SIZE (256u * 1024u)
#define NARG 6u

/* The signal handler has no other way to reach the process. */
static struct p9emu_proc *cur;

static _Noreturn void
die(const char *msg)
{
	char buf[256];

	(void)snprintf(buf, sizeof(buf), "p9emu: %s\n", msg);
	if (cur != NULL)
		p9emu_pprint(cur, buf);
	else
		p9emu_dprintf(STDERR_FILENO, "%s", buf);
	_exit(127);
}

/*
 * SIGSYS only interrupts Plan 9 code, never libc, so the handler can call
 * malloc and stdio-free libc functions.
 */
static void
on_sigsys(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;
	uint64_t arg[NARG];

	(void)sig;
	if (!trap_is_sigsys(si))
		die("SIGSYS not from the syscall trap");
	arch_sysargs(uc, arg, NARG);
	if (cur->stop_sys) {
		cur->stop_sys = 0;
		cur->stop_req = 1;
		p9emu_stop_check(cur);
	}
	cur->uc = uc;
	const int64_t r = p9emu_syscall(cur, arch_sysnum(uc), arg);
	cur->uc = NULL;
	if (cur->regs_set)
		cur->regs_set = 0;
	else
		arch_set_ret(uc, (uint64_t)r);
	/* A stop from /proc/n/ctl takes effect between syscalls. */
	p9emu_stop_check(cur);
	p9emu_note_block();
	p9emu_note_deliver(cur, uc);
}

static void
setup_signal(void)
{
	void *stk = mmap(NULL, SIGSTK_SIZE, PROT_READ | PROT_WRITE,
	                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (stk == MAP_FAILED)
		die("cannot map the signal stack");
	const stack_t ss = {.ss_sp = stk, .ss_size = SIGSTK_SIZE};
	if (sigaltstack(&ss, NULL) < 0)
		die("sigaltstack failed");

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_sigsys;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	(void)sigemptyset(&sa.sa_mask);
	(void)sigaddset(&sa.sa_mask, SIGIO);
	if (sigaction(SIGSYS, &sa, NULL) < 0)
		die("sigaction SIGSYS failed");
}

/* A forked child and a new image call this again. */
void
p9emu_trap_enable(struct p9emu_proc *p)
{
	const char *err = trap_install(p);

	if (err != NULL)
		die(err);
}

_Noreturn void
p9emu_run(struct p9emu_proc *p, uint64_t entry, uint64_t sp, uint64_t tos)
{
	cur = p;
	setup_signal();
	p9emu_note_init(p);
	p9emu_trap_enable(p);
	arch_jump(entry, sp, tos);
}
