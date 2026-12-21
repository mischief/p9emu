// SPDX-License-Identifier: ISC
/*
 * Run Plan 9 code natively and catch its syscalls with Linux syscall user
 * dispatch. Only syscalls from the Plan 9 text raise SIGSYS. Syscalls from
 * the emulator, the handler and the signal return go to Linux as usual.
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
#include "lib/p9emu.h"
#include "banned.h"

#ifndef SYS_USER_DISPATCH
#define SYS_USER_DISPATCH 2
#endif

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
 * The Plan 9 stubs put the syscall number in BP (RARG), store the first
 * argument at 8(SP), and leave the rest above it. The result goes in AX.
 * SIGSYS only interrupts Plan 9 code, never libc, so the handler can call
 * malloc and stdio-free libc functions.
 */
static void
on_sigsys(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;
	greg_t *g = uc->uc_mcontext.gregs;
	uint64_t arg[NARG];

	(void)sig;
	if (si->si_code != SYS_USER_DISPATCH)
		die("SIGSYS not from syscall user dispatch");
	memcpy(arg, (const void *)(uintptr_t)(g[REG_RSP] + 8), sizeof(arg));
	cur->uc = uc;
	const int64_t r = p9emu_syscall(cur, (uint64_t)g[REG_RBP], arg);
	cur->uc = NULL;
	if (cur->regs_set)
		cur->regs_set = 0;
	else
		g[REG_RAX] = (greg_t)r;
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

	/* exec runs in the SIGSYS handler, and the blocked mask survives
	 * execve. */
	sigset_t set;
	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGSYS);
	if (sigprocmask(SIG_UNBLOCK, &set, NULL) < 0)
		die("sigprocmask failed");
}

/* Linux clears syscall user dispatch on fork and exec: a child calls this
 * again. */
void
p9emu_trap_enable(struct p9emu_proc *p)
{
	if (prctl(PR_SET_SYSCALL_USER_DISPATCH, PR_SYS_DISPATCH_INCLUSIVE_ON,
	          P9_UTZERO, p->text_end - P9_UTZERO, 0) < 0)
		die("PR_SET_SYSCALL_USER_DISPATCH failed: needs Linux 6.17 or "
		    "later");
}

_Noreturn void
p9emu_run(struct p9emu_proc *p, uint64_t entry, uint64_t sp, uint64_t tos)
{
	cur = p;
	setup_signal();
	p9emu_note_init(p);
	p9emu_trap_enable(p);

	/* execregs: Tos in AX, argc at sp, and R14 and R15 zero. */
	__asm__ volatile("mov %%rsi, %%rsp\n\t"
	                 "xor %%ebp, %%ebp\n\t"
	                 "xor %%r14d, %%r14d\n\t"
	                 "xor %%r15d, %%r15d\n\t"
	                 "jmp *%%rdi"
	                 :
	                 : "D"(entry), "S"(sp), "a"(tos)
	                 : "memory");
	__builtin_unreachable();
}
