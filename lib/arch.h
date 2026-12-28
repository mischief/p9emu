// SPDX-License-Identifier: ISC
/*
 * The parts of the client that depend on the CPU: registers of a trapped
 * Plan 9 context, the Ureg of a note, and how syscalls are caught.
 * arch-amd64.c and arch-arm64.c implement them.
 */
#ifndef P9EMU_ARCH_H
#define P9EMU_ARCH_H

#include <signal.h>
#include <stdint.h>

#include <ucontext.h>

struct p9emu_proc;

/* Large enough for the Ureg of each architecture. */
#define P9_UREG_MAX 320u

/* The size of the Ureg that notify puts on the stack. */
extern const size_t p9_ureg_size;

uint64_t arch_pc(const ucontext_t *uc);
uint64_t arch_sp(const ucontext_t *uc);

/* The syscall number and its first arguments, as the stub left them. */
uint64_t arch_sysnum(const ucontext_t *uc);
void arch_sysargs(const ucontext_t *uc, uint64_t *arg, size_t n);
void arch_set_ret(ucontext_t *uc, uint64_t r);

/* Copy the registers to and from a Ureg of p9_ureg_size bytes. */
void arch_to_ureg(const ucontext_t *uc, void *u);
void arch_from_ureg(ucontext_t *uc, const void *u);

/* Run the notify handler at pc on stack sp, with arg in the first
 * argument register. */
void arch_call(ucontext_t *uc, uint64_t pc, uint64_t sp, uint64_t arg);

/* Set the first argument register and sp, as noted's NSAVE does. */
void arch_set_arg_sp(ucontext_t *uc, uint64_t arg, uint64_t sp);

/*
 * The FP state in the layout of 9front's FPsave, which acid reads from
 * /proc/n/fpregs. get returns its size.
 */
#define P9_FPREGS_MAX 528u
size_t arch_fpregs_get(const ucontext_t *uc, void *buf);
void arch_fpregs_set(ucontext_t *uc, const void *buf);

/* Keep the FPU state of a note, and put it back at noted. */
void arch_fp_save(const ucontext_t *uc);
void arch_fp_restore(ucontext_t *uc);

/*
 * Run the load or store at the pc that faulted because sp is not aligned,
 * and step past it. Return 0 if it is not such an instruction.
 */
int arch_emulate_sp(ucontext_t *uc);

/* Whether a SIGSEGV or SIGBUS came from a write. */
int arch_fault_write(const ucontext_t *uc);

/* Put the pc back on the breakpoint instruction, as 9front's debugbpt. */
void arch_breakpoint(ucontext_t *uc, const siginfo_t *si);

/* Give the ureg the trap type of a syscall. */
void arch_mark_syscall(ucontext_t *uc);

/* Registers as execregs leaves them: Tos in the result register. */
void arch_exec_regs(ucontext_t *uc, uint64_t entry, uint64_t sp, uint64_t tos);

/*
 * The syscall trap, in trap-sud.c or trap-seccomp.c: make syscalls from
 * Plan 9 code raise SIGSYS. A forked child and a new image call this
 * again. On failure, return a message.
 */
const char *trap_install(struct p9emu_proc *p);

/* Whether the SIGSYS came from the syscall trap. */
int trap_is_sigsys(const siginfo_t *si);

/* Jump to the entry of a new image. */
_Noreturn void arch_jump(uint64_t entry, uint64_t sp, uint64_t tos);

#endif
