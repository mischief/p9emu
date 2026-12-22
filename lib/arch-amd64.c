// SPDX-License-Identifier: ISC
/*
 * amd64: Linux syscall user dispatch catches the syscalls of the Plan 9
 * text. The stubs put the number in BP (RARG), the first argument at
 * 8(SP), and take the result from AX.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <sys/prctl.h>
#include <ucontext.h>

#include "lib/arch.h"
#include "lib/p9emu.h"
#include "banned.h"

#ifndef SYS_USER_DISPATCH
#define SYS_USER_DISPATCH 2
#endif

/* amd64 Ureg, from /amd64/include/ureg.h. */
struct p9_ureg {
	uint64_t ax, bx, cx, dx, si, di, bp;
	uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
	uint16_t ds, es, fs, gs;
	uint64_t type, error, pc, cs, flags, sp, ss;
};
_Static_assert(sizeof(struct p9_ureg) == 184, "Ureg size");
_Static_assert(sizeof(struct p9_ureg) <= P9_UREG_MAX, "Ureg too large");

const size_t p9_ureg_size = sizeof(struct p9_ureg);

/* Bits of RFLAGS that the user can change: CF PF AF ZF SF TF DF OF. */
#define USERFLAGS UINT64_C(0xdd5)

/* FPU state at the note, restored by noted. Notes do not nest. */
static struct _libc_fpstate note_fp;

uint64_t
arch_pc(const ucontext_t *uc)
{
	return (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
}

uint64_t
arch_sp(const ucontext_t *uc)
{
	return (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
}

uint64_t
arch_sysnum(const ucontext_t *uc)
{
	return (uint64_t)uc->uc_mcontext.gregs[REG_RBP];
}

void
arch_sysargs(const ucontext_t *uc, uint64_t *arg, size_t n)
{
	memcpy(arg, (const void *)(arch_sp(uc) + 8), n * sizeof(*arg));
}

void
arch_set_ret(ucontext_t *uc, uint64_t r)
{
	uc->uc_mcontext.gregs[REG_RAX] = (greg_t)r;
}

int
arch_is_trap(const siginfo_t *si)
{
	return si->si_code == SYS_USER_DISPATCH;
}

void
arch_to_ureg(const ucontext_t *uc, void *v)
{
	const greg_t *g = uc->uc_mcontext.gregs;
	struct p9_ureg u;

	memset(&u, 0, sizeof(u));
	u.ax = (uint64_t)g[REG_RAX];
	u.bx = (uint64_t)g[REG_RBX];
	u.cx = (uint64_t)g[REG_RCX];
	u.dx = (uint64_t)g[REG_RDX];
	u.si = (uint64_t)g[REG_RSI];
	u.di = (uint64_t)g[REG_RDI];
	u.bp = (uint64_t)g[REG_RBP];
	u.r8 = (uint64_t)g[REG_R8];
	u.r9 = (uint64_t)g[REG_R9];
	u.r10 = (uint64_t)g[REG_R10];
	u.r11 = (uint64_t)g[REG_R11];
	u.r12 = (uint64_t)g[REG_R12];
	u.r13 = (uint64_t)g[REG_R13];
	u.r14 = (uint64_t)g[REG_R14];
	u.r15 = (uint64_t)g[REG_R15];
	u.pc = (uint64_t)g[REG_RIP];
	u.flags = (uint64_t)g[REG_EFL];
	u.sp = (uint64_t)g[REG_RSP];
	memcpy(v, &u, sizeof(u));
}

void
arch_from_ureg(ucontext_t *uc, const void *v)
{
	greg_t *g = uc->uc_mcontext.gregs;
	struct p9_ureg u;

	memcpy(&u, v, sizeof(u));
	g[REG_RAX] = (greg_t)u.ax;
	g[REG_RBX] = (greg_t)u.bx;
	g[REG_RCX] = (greg_t)u.cx;
	g[REG_RDX] = (greg_t)u.dx;
	g[REG_RSI] = (greg_t)u.si;
	g[REG_RDI] = (greg_t)u.di;
	g[REG_RBP] = (greg_t)u.bp;
	g[REG_R8] = (greg_t)u.r8;
	g[REG_R9] = (greg_t)u.r9;
	g[REG_R10] = (greg_t)u.r10;
	g[REG_R11] = (greg_t)u.r11;
	g[REG_R12] = (greg_t)u.r12;
	g[REG_R13] = (greg_t)u.r13;
	g[REG_R14] = (greg_t)u.r14;
	g[REG_R15] = (greg_t)u.r15;
	g[REG_RIP] = (greg_t)u.pc;
	g[REG_RSP] = (greg_t)u.sp;
	g[REG_EFL] = (greg_t)(((uint64_t)g[REG_EFL] & ~USERFLAGS) |
	                      (u.flags & USERFLAGS));
}

void
arch_call(ucontext_t *uc, uint64_t pc, uint64_t sp, uint64_t arg)
{
	greg_t *g = uc->uc_mcontext.gregs;

	g[REG_RSP] = (greg_t)sp;
	g[REG_RIP] = (greg_t)pc;
	g[REG_RBP] = (greg_t)arg;
}

void
arch_set_arg_sp(ucontext_t *uc, uint64_t arg, uint64_t sp)
{
	greg_t *g = uc->uc_mcontext.gregs;

	g[REG_RSP] = (greg_t)sp;
	g[REG_RBP] = (greg_t)arg;
}

void
arch_fp_save(const ucontext_t *uc)
{
	if (uc->uc_mcontext.fpregs != NULL)
		note_fp = *uc->uc_mcontext.fpregs;
}

void
arch_fp_restore(ucontext_t *uc)
{
	if (uc->uc_mcontext.fpregs != NULL)
		*uc->uc_mcontext.fpregs = note_fp;
}

int
arch_fault_write(const ucontext_t *uc)
{
	return (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;
}

/* Registers as execregs and procsetup leave them: Tos in AX, a clean FPU. */
void
arch_exec_regs(ucontext_t *uc, uint64_t entry, uint64_t sp, uint64_t tos)
{
	static const int zero[] = {
	    REG_R8,  REG_R9,  REG_R10, REG_R11, REG_R12, REG_R13, REG_R14,
	    REG_R15, REG_RDI, REG_RSI, REG_RBP, REG_RBX, REG_RDX, REG_RCX,
	};
	greg_t *g = uc->uc_mcontext.gregs;

	for (size_t i = 0; i < sizeof(zero) / sizeof(zero[0]); i++)
		g[zero[i]] = 0;
	g[REG_RAX] = (greg_t)tos;
	g[REG_RSP] = (greg_t)sp;
	g[REG_RIP] = (greg_t)entry;
	g[REG_EFL] = 0x202;
	struct _libc_fpstate *fp = uc->uc_mcontext.fpregs;
	if (fp != NULL) {
		const uint32_t mask = fp->mxcr_mask;
		memset(fp, 0, sizeof(*fp));
		fp->cwd = 0x37f;
		fp->mxcsr = 0x1f80;
		fp->mxcr_mask = mask;
	}
}

/* Linux clears syscall user dispatch on fork and exec. */
const char *
arch_trap_enable(struct p9emu_proc *p)
{
	if (prctl(PR_SET_SYSCALL_USER_DISPATCH, PR_SYS_DISPATCH_INCLUSIVE_ON,
	          P9_UTZERO, p->text_end - P9_UTZERO, 0) < 0)
		return "PR_SET_SYSCALL_USER_DISPATCH failed: needs Linux 6.17 "
		       "or later";
	return NULL;
}

/* execregs: Tos in AX, argc at sp, and R14 and R15 zero. */
_Noreturn void
arch_jump(uint64_t entry, uint64_t sp, uint64_t tos)
{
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
