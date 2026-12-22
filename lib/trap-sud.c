// SPDX-License-Identifier: ISC
/*
 * Linux syscall user dispatch: syscalls from the Plan 9 text raise SIGSYS.
 * Linux has it on x86_64 only, and clears it on fork and exec.
 */
#include <signal.h>
#include <stdint.h>

#include <sys/prctl.h>

#include "lib/arch.h"
#include "lib/p9emu.h"
#include "banned.h"

#ifndef SYS_USER_DISPATCH
#define SYS_USER_DISPATCH 2
#endif

const char *
trap_install(struct p9emu_proc *p)
{
	if (prctl(PR_SET_SYSCALL_USER_DISPATCH, PR_SYS_DISPATCH_INCLUSIVE_ON,
	          P9_UTZERO, p->text_end - P9_UTZERO, 0) < 0)
		return "PR_SET_SYSCALL_USER_DISPATCH failed: needs Linux 6.17 "
		       "or later";
	return NULL;
}

int
trap_is_sigsys(const siginfo_t *si)
{
	return si->si_code == SYS_USER_DISPATCH;
}
