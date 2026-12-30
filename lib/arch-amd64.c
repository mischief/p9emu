// SPDX-License-Identifier: ISC
/*
 * amd64 registers. The syscall stubs put the number in BP (RARG), the first
 * argument at 8(SP), and take the result from AX.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <ucontext.h>

#include "lib/arch.h"
#include "lib/p9emu.h"
#include "banned.h"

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

/* Offset of struct _fpx_sw_bytes, with FP_XSTATE_MAGIC1, in the fxsave area. */
#define FP_SW_BYTES 464
#define XSAVE_MAX 16384

/*
 * FPU and vector state at the note, restored by noted. Notes do not nest.
 * It is the whole xsave area, so the ymm, zmm and opmask registers stay.
 */
static _Alignas(64) unsigned char note_fp[XSAVE_MAX];
static size_t note_fpn;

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
	u.type = (uint64_t)g[REG_TRAPNO];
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

/* Size of the xsave area in a signal frame, or of the fxsave area alone. */
static size_t
xsave_size(const struct _libc_fpstate *f)
{
	const unsigned char *b = (const unsigned char *)f;
	uint32_t magic, size;

	memcpy(&magic, b + FP_SW_BYTES, sizeof(magic));
	memcpy(&size, b + FP_SW_BYTES + 16, sizeof(size));
	if (magic != FP_XSTATE_MAGIC1 || size <= sizeof(*f) || size > XSAVE_MAX)
		return sizeof(*f);
	return size;
}

/* 9front's FPsave: the fxsave area, the xsave header, the ymm upper halves. */
#define FPSAVE_SIZE 832
#define XSAVE_HDR 512
#define YMM_OFF 576
/* xstate_bv bits: x87, SSE and AVX. */
#define XFEATURE_FPSSE UINT64_C(3)
#define XFEATURE_YMM UINT64_C(4)

/* Features in the xsave area of a frame, or 0 without the AVX state. */
static uint64_t
xsave_avx(const struct _libc_fpstate *f)
{
	uint64_t xf;

	if (xsave_size(f) < FPSAVE_SIZE)
		return 0;
	memcpy(&xf, (const unsigned char *)f + FP_SW_BYTES + 8, sizeof(xf));
	return (xf & XFEATURE_YMM) != 0 ? xf : 0;
}

size_t
arch_fpregs_get(const ucontext_t *uc, void *buf)
{
	const struct _libc_fpstate *f = uc->uc_mcontext.fpregs;
	unsigned char *b = buf;
	uint64_t bv;

	memset(b, 0, FPSAVE_SIZE);
	if (f == NULL)
		return FPSAVE_SIZE;
	memcpy(b, f, sizeof(*f));
	if (xsave_avx(f) == 0)
		return FPSAVE_SIZE;
	memcpy(b + XSAVE_HDR, (const unsigned char *)f + XSAVE_HDR,
	       FPSAVE_SIZE - XSAVE_HDR);
	/* A component in its init state has zero registers. */
	memcpy(&bv, b + XSAVE_HDR, sizeof(bv));
	if ((bv & XFEATURE_YMM) == 0)
		memset(b + YMM_OFF, 0, FPSAVE_SIZE - YMM_OFF);
	return FPSAVE_SIZE;
}

/*
 * The xsave header of the frame stays: a bad header kills the process at
 * sigreturn. Mark the written components in use, so sigreturn loads them.
 */
void
arch_fpregs_set(ucontext_t *uc, const void *buf)
{
	struct _libc_fpstate *f = uc->uc_mcontext.fpregs;
	const unsigned char *b = buf;

	if (f == NULL)
		return;
	/* The reserved tail holds the kernel's xsave marker: keep it. */
	struct _libc_fpstate keep = *f;
	memcpy(f, buf, sizeof(*f));
	f->mxcr_mask = keep.mxcr_mask;
	memcpy(f->__glibc_reserved1, keep.__glibc_reserved1,
	       sizeof(f->__glibc_reserved1));
	const uint32_t mask = f->mxcr_mask;
	f->mxcsr &= mask != 0 ? mask : 0xffbfu;

	const uint64_t xf = xsave_avx(f);
	if (xf == 0)
		return;
	unsigned char *x = (unsigned char *)f;
	uint64_t bv;
	memcpy(x + YMM_OFF, b + YMM_OFF, FPSAVE_SIZE - YMM_OFF);
	memcpy(&bv, x + XSAVE_HDR, sizeof(bv));
	bv |= xf & (XFEATURE_FPSSE | XFEATURE_YMM);
	memcpy(x + XSAVE_HDR, &bv, sizeof(bv));
}

void
arch_fp_save(const ucontext_t *uc)
{
	const struct _libc_fpstate *f = uc->uc_mcontext.fpregs;

	note_fpn = 0;
	if (f == NULL)
		return;
	note_fpn = xsave_size(f);
	memcpy(note_fp, f, note_fpn);
}

/*
 * Copy the saved state over the frame, xsave header included: a component
 * not in use at the note is then reset. Keep the frame's own sw bytes.
 */
void
arch_fp_restore(ucontext_t *uc)
{
	unsigned char *b = (unsigned char *)uc->uc_mcontext.fpregs;

	if (b == NULL || note_fpn == 0)
		return;
	size_t n = xsave_size(uc->uc_mcontext.fpregs);
	if (n != note_fpn)
		n = sizeof(struct _libc_fpstate);
	memcpy(b, note_fp, FP_SW_BYTES);
	memcpy(b + sizeof(struct _libc_fpstate),
	       note_fp + sizeof(struct _libc_fpstate),
	       n - sizeof(struct _libc_fpstate));
}

/* amd64 does not check the alignment of sp. */
int
arch_emulate_sp(ucontext_t *uc)
{
	(void)uc;
	return 0;
}

int
arch_fault_write(const ucontext_t *uc)
{
	return (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;
}

/* int3 (SI_KERNEL) leaves the pc after it. A single step does not. */
void
arch_breakpoint(ucontext_t *uc, const siginfo_t *si)
{
	if (si->si_code == SI_KERNEL)
		uc->uc_mcontext.gregs[REG_RIP]--;
}

/* Linux ignores REG_TRAPNO at sigreturn. 64 is 9front's VectorSYSCALL. */
void
arch_mark_syscall(ucontext_t *uc)
{
	uc->uc_mcontext.gregs[REG_TRAPNO] = 64;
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
