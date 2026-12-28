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

/* FPsave: the 32 V registers, then control (FPCR) and status (FPSR). */
size_t
arch_fpregs_get(const ucontext_t *uc, void *buf)
{
	const struct fpsimd_rec *f = find_rec(uc, FPSIMD_MAGIC);
	uint8_t *b = buf;

	memset(b, 0, 520);
	if (f != NULL) {
		memcpy(b, f->vregs, sizeof(f->vregs));
		memcpy(b + 512, &f->fpcr, 4);
		memcpy(b + 516, &f->fpsr, 4);
	}
	return 520;
}

void
arch_fpregs_set(ucontext_t *uc, const void *buf)
{
	struct fpsimd_rec *f = find_rec(uc, FPSIMD_MAGIC);
	const uint8_t *b = buf;

	if (f == NULL)
		return;
	memcpy(f->vregs, b, sizeof(f->vregs));
	memcpy(&f->fpcr, b + 512, 4);
	memcpy(&f->fpsr, b + 516, 4);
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

/*
 * 9front clears SCTLR_EL1.SA0, so its code can run with sp 8 mod 16, as
 * libthread stacks do. Linux checks the alignment: emulate each load and
 * store with sp as the base register.
 */
struct ldst {
	int load, sign, vec, pair, wback, post;
	unsigned size; /* bytes for each register */
	unsigned ext;  /* a signed load extends to this many bytes */
	unsigned rt, rt2;
	int64_t off;
};

static int64_t
sext(uint64_t v, unsigned bits)
{
	const uint64_t m = UINT64_C(1) << (bits - 1);

	v &= (m << 1) - 1;
	return (int64_t)((v ^ m) - m);
}

/* An index register, extended and shifted as option and S say. */
static int64_t
regoff(const ucontext_t *uc, uint32_t in, unsigned scale)
{
	const unsigned rm = in >> 16 & 31;
	const unsigned opt = in >> 13 & 7;
	const uint64_t v = rm == 31 ? 0 : uc->uc_mcontext.regs[rm];
	int64_t x;

	switch (opt) {
	case 2:
		x = (int64_t)(uint32_t)v;
		break;
	case 6:
		x = sext(v, 32);
		break;
	case 3:
	case 7:
		x = (int64_t)v;
		break;
	default:
		return INT64_MIN;
	}
	return (in >> 12 & 1) ? x * (INT64_C(1) << scale) : x;
}

/* Single register: unsigned offset, unscaled, pre, post and register. */
static int
decode_one(const ucontext_t *uc, uint32_t in, struct ldst *d)
{
	const unsigned sz = in >> 30, opc = in >> 22 & 3;

	d->vec = in >> 26 & 1;
	d->rt = in & 31;
	if (d->vec) {
		d->size = (opc & 2) ? 16 : 1u << sz;
		if ((opc & 2) && sz != 0)
			return 0;
		d->load = opc & 1;
	} else {
		d->size = 1u << sz;
		d->load = opc != 0;
		d->sign = opc >= 2;
		if (d->sign && sz == 3)
			return 0; /* prefetch */
		d->ext = opc == 3 ? 4 : 8;
	}
	const unsigned scale = (unsigned)__builtin_ctz(d->size);
	if ((in & 0x3b000000) == 0x39000000) {
		d->off = (int64_t)((in >> 10 & 0xfff) << scale);
		return 1;
	}
	if ((in & 0x3b200000) == 0x38000000) {
		d->off = sext(in >> 12, 9);
		switch (in >> 10 & 3) {
		case 1:
			d->wback = d->post = 1;
			break;
		case 3:
			d->wback = 1;
			break;
		}
		return 1;
	}
	if ((in & 0x3b200c00) == 0x38200800) {
		d->off = regoff(uc, in, scale);
		return d->off != INT64_MIN;
	}
	return 0;
}

/* Register pairs: offset, pre and post. */
static int
decode_pair(uint32_t in, struct ldst *d)
{
	const unsigned opc = in >> 30;

	d->pair = 1;
	d->vec = in >> 26 & 1;
	d->load = in >> 22 & 1;
	d->rt = in & 31;
	d->rt2 = in >> 10 & 31;
	if (d->vec) {
		if (opc == 3)
			return 0;
		d->size = 4u << opc;
	} else if (opc == 0) {
		d->size = 4;
	} else if (opc == 2) {
		d->size = 8;
	} else if (opc == 1 && d->load) {
		d->size = 4; /* LDPSW */
		d->sign = 1;
		d->ext = 8;
	} else {
		return 0;
	}
	d->off = sext(in >> 15, 7) * (int64_t)d->size;
	switch (in >> 23 & 7) {
	case 0:
	case 2:
		break;
	case 1:
		d->wback = d->post = 1;
		break;
	case 3:
		d->wback = 1;
		break;
	default:
		return 0;
	}
	return 1;
}

static void
xfer(ucontext_t *uc, struct fpsimd_rec *fp, const struct ldst *d, unsigned rt,
     uint64_t addr)
{
	uint64_t *v = d->vec ? &fp->vregs[2 * rt] : NULL;
	uint64_t buf[2] = {0, 0};

	if (d->load) {
		memcpy(buf, (const void *)addr, d->size);
		if (v != NULL) {
			v[0] = buf[0];
			v[1] = buf[1];
			return;
		}
		if (rt == 31)
			return;
		uint64_t x = buf[0];
		if (d->sign) {
			x = (uint64_t)sext(x, 8 * d->size);
			if (d->ext == 4)
				x &= UINT32_MAX;
		}
		uc->uc_mcontext.regs[rt] = x;
		return;
	}
	if (v != NULL) {
		buf[0] = v[0];
		buf[1] = v[1];
	} else if (rt != 31) {
		buf[0] = uc->uc_mcontext.regs[rt];
	}
	memcpy((void *)addr, buf, d->size);
}

int
arch_emulate_sp(ucontext_t *uc)
{
	struct ldst d;
	uint32_t in;

	memset(&d, 0, sizeof(d));
	memcpy(&in, (const void *)uc->uc_mcontext.pc, sizeof(in));
	if ((in >> 5 & 31) != 31 || (uc->uc_mcontext.sp & 15) == 0)
		return 0;
	if ((in & 0x3a000000) == 0x28000000) {
		if (!decode_pair(in, &d))
			return 0;
	} else if ((in & 0x3a000000) == 0x38000000) {
		if (!decode_one(uc, in, &d))
			return 0;
	} else {
		return 0;
	}
	struct fpsimd_rec *fp = NULL;
	if (d.vec && (fp = find_rec(uc, FPSIMD_MAGIC)) == NULL)
		return 0;
	const uint64_t sp = uc->uc_mcontext.sp;
	const uint64_t addr = d.post ? sp : sp + (uint64_t)d.off;
	xfer(uc, fp, &d, d.rt, addr);
	if (d.pair)
		xfer(uc, fp, &d, d.rt2, addr + d.size);
	if (d.wback)
		uc->uc_mcontext.sp = sp + (uint64_t)d.off;
	uc->uc_mcontext.pc += 4;
	return 1;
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

/* BRK leaves the pc on it. */
void
arch_breakpoint(ucontext_t *uc, const siginfo_t *si)
{
	(void)uc;
	(void)si;
}

void
arch_mark_syscall(ucontext_t *uc)
{
	(void)uc;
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
