// SPDX-License-Identifier: ISC
/*
 * arm64 registers. The syscall stubs put the number in R0, the first
 * argument at 8(SP), and take the result from R0.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <ucontext.h>

#include "lib/arch.h"
#include "lib/p9emu.h"
#include "banned.h"

/* arm64 Ureg, from /arm64/include/ureg.h. */
struct p9_ureg {
	uint64_t r[31]; /* r28 is SB, r30 is the link register */
	uint64_t sp, pc, psr, type;
};
_Static_assert(sizeof(struct p9_ureg) == 280, "Ureg size");
_Static_assert(sizeof(struct p9_ureg) <= P9_UREG_MAX, "Ureg too large");

const size_t p9_ureg_size = sizeof(struct p9_ureg);

/* The condition flags NZCV: the bits of PSTATE that the user can change. */
#define USERFLAGS UINT64_C(0xf0000000)

/* Records in mcontext __reserved, from the kernel's asm/sigcontext.h. */
struct ctx_head {
	uint32_t magic;
	uint32_t size;
};

#ifndef FPSIMD_MAGIC
#define FPSIMD_MAGIC 0x46508001u
#endif
#ifndef ESR_MAGIC
#define ESR_MAGIC 0x45535201u
#endif

struct fpsimd_rec {
	struct ctx_head head;
	uint32_t fpsr;
	uint32_t fpcr;
	uint64_t vregs[64]; /* 32 128-bit registers */
};

struct esr_rec {
	struct ctx_head head;
	uint64_t esr;
};

/* FPU state at the note, restored by noted. Notes do not nest. */
static struct fpsimd_rec note_fp;

/* The record with this magic in the signal frame, or NULL. */
static void *
find_rec(const ucontext_t *uc, uint32_t magic)
{
	const uint8_t *p = (const uint8_t *)uc->uc_mcontext.__reserved;
	const uint8_t *e = p + sizeof(uc->uc_mcontext.__reserved);

	while (p + sizeof(struct ctx_head) <= e) {
		struct ctx_head h;
		memcpy(&h, p, sizeof(h));
		if (h.magic == 0 || h.size < sizeof(h) ||
		    h.size > (size_t)(e - p))
			return NULL;
		if (h.magic == magic)
			return (void *)(uintptr_t)p;
		p += h.size;
	}
	return NULL;
}

uint64_t
arch_pc(const ucontext_t *uc)
{
	return uc->uc_mcontext.pc;
}

uint64_t
arch_sp(const ucontext_t *uc)
{
	return uc->uc_mcontext.sp;
}

uint64_t
arch_sysnum(const ucontext_t *uc)
{
	return uc->uc_mcontext.regs[0];
}

void
arch_sysargs(const ucontext_t *uc, uint64_t *arg, size_t n)
{
	memcpy(arg, (const void *)(arch_sp(uc) + 8), n * sizeof(*arg));
}

void
arch_set_ret(ucontext_t *uc, uint64_t r)
{
	uc->uc_mcontext.regs[0] = r;
}

void
arch_to_ureg(const ucontext_t *uc, void *v)
{
	struct p9_ureg u;

	memset(&u, 0, sizeof(u));
	memcpy(u.r, uc->uc_mcontext.regs, sizeof(u.r));
	u.sp = uc->uc_mcontext.sp;
	u.pc = uc->uc_mcontext.pc;
	u.psr = uc->uc_mcontext.pstate;
	memcpy(v, &u, sizeof(u));
}

void
arch_from_ureg(ucontext_t *uc, const void *v)
{
	struct p9_ureg u;

	memcpy(&u, v, sizeof(u));
	memcpy(uc->uc_mcontext.regs, u.r, sizeof(u.r));
	uc->uc_mcontext.sp = u.sp;
	uc->uc_mcontext.pc = u.pc;
	uc->uc_mcontext.pstate =
	    (uc->uc_mcontext.pstate & ~USERFLAGS) | (u.psr & USERFLAGS);
}

/* As 9front's notify: the argument in R0, and the link register zero. */
void
arch_call(ucontext_t *uc, uint64_t pc, uint64_t sp, uint64_t arg)
{
	uc->uc_mcontext.sp = sp;
	uc->uc_mcontext.pc = pc;
	uc->uc_mcontext.regs[0] = arg;
	uc->uc_mcontext.regs[30] = 0;
}

void
arch_set_arg_sp(ucontext_t *uc, uint64_t arg, uint64_t sp)
{
	uc->uc_mcontext.sp = sp;
	uc->uc_mcontext.regs[0] = arg;
}

void
arch_fp_save(const ucontext_t *uc)
{
	const struct fpsimd_rec *f = find_rec(uc, FPSIMD_MAGIC);

	if (f != NULL)
		memcpy(&note_fp, f, sizeof(note_fp));
}

void
arch_fp_restore(ucontext_t *uc)
{
	struct fpsimd_rec *f = find_rec(uc, FPSIMD_MAGIC);

	if (f != NULL && note_fp.head.magic == FPSIMD_MAGIC)
		memcpy(f, &note_fp, sizeof(note_fp));
}

/* The WnR bit of the syndrome of a data abort. */
int
arch_fault_write(const ucontext_t *uc)
{
	const struct esr_rec *r = find_rec(uc, ESR_MAGIC);

	if (r == NULL)
		return 0;
	return (r->esr >> 6 & 1) != 0;
}

/* Registers as execregs leaves them: Tos in R0, a clean FPU. */
void
arch_exec_regs(ucontext_t *uc, uint64_t entry, uint64_t sp, uint64_t tos)
{
	memset(uc->uc_mcontext.regs, 0, sizeof(uc->uc_mcontext.regs));
	uc->uc_mcontext.regs[0] = tos;
	uc->uc_mcontext.sp = sp;
	uc->uc_mcontext.pc = entry;
	uc->uc_mcontext.pstate &= ~USERFLAGS;
	struct fpsimd_rec *f = find_rec(uc, FPSIMD_MAGIC);
	if (f != NULL) {
		f->fpsr = 0;
		f->fpcr = 0;
		memset(f->vregs, 0, sizeof(f->vregs));
	}
}

/* execregs: Tos in R0, argc at sp, and the link register zero. */
_Noreturn void
arch_jump(uint64_t entry, uint64_t sp, uint64_t tos)
{
	register uint64_t x16 __asm__("x16") = entry;
	register uint64_t x1 __asm__("x1") = sp;
	register uint64_t x0 __asm__("x0") = tos;

	__asm__ volatile("mov sp, x1\n\t"
	                 "mov x30, xzr\n\t"
	                 "br x16"
	                 :
	                 : "r"(x16), "r"(x1), "r"(x0)
	                 : "memory");
	__builtin_unreachable();
}
