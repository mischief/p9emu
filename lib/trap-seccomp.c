// SPDX-License-Identifier: ISC
/*
 * A seccomp filter traps each syscall whose pc is in the Plan 9 range,
 * from P9_UTZERO to P9_STKTOP. The filter tests only the pc, so it works
 * on each architecture. It cannot be removed, and fork and exec keep it.
 */
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "lib/arch.h"
#include "lib/p9emu.h"
#include "banned.h"

#ifndef SYS_SECCOMP
#define SYS_SECCOMP 1
#endif

_Static_assert(P9_STKTOP <= UINT32_MAX, "the filter compares 32 bits");

const char *
trap_install(struct p9emu_proc *p)
{
	static int installed;
	enum {
		IPLO = offsetof(struct seccomp_data, instruction_pointer),
		IPHI = offsetof(struct seccomp_data, instruction_pointer) + 4,
	};
	/* Little-endian: the low half of the pc comes first. */
	struct sock_filter f[] = {
	    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, IPHI),
	    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 4),
	    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, IPLO),
	    BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (uint32_t)P9_UTZERO, 0, 2),
	    BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (uint32_t)P9_STKTOP, 1, 0),
	    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
	    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	const struct sock_fprog prog = {
	    .len = sizeof(f) / sizeof(f[0]),
	    .filter = f,
	};

	(void)p;
	if (installed)
		return NULL;
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
		return "PR_SET_NO_NEW_PRIVS failed";
	if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) < 0)
		return "seccomp filter failed";
	installed = 1;
	return NULL;
}

int
trap_is_sigsys(const siginfo_t *si)
{
	return si->si_code == SYS_SECCOMP;
}
