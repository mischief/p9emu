// SPDX-License-Identifier: ISC
/* Internal definitions for the Plan 9 binary emulator. */
#ifndef P9EMU_P9EMU_H
#define P9EMU_P9EMU_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "lib/p9sys.h"

/*
 * Plan 9 a.out with a 64-bit entry: a 32-byte big-endian header, then the
 * entry. The magic, text address and data alignment are as in sysexec.
 * The guest is the host CPU, unless an interpreter sets P9EMU_GUEST_*.
 */
#if !defined(P9EMU_GUEST_AMD64) && !defined(P9EMU_GUEST_ARM64)
#if defined(__x86_64__)
#define P9EMU_GUEST_AMD64 1
#elif defined(__aarch64__)
#define P9EMU_GUEST_ARM64 1
#endif
#endif
#if defined(P9EMU_GUEST_AMD64)
#define P9_MAGIC 0x8a97u /* S_MAGIC */
#define P9_UTZERO UINT64_C(0x200000)
#define P9_DATA_ALIGN UINT64_C(0x1fffff)
#elif defined(P9EMU_GUEST_ARM64)
#define P9_MAGIC 0x8c47u /* R_MAGIC */
#define P9_UTZERO UINT64_C(0x10000)
#define P9_DATA_ALIGN UINT64_C(0xffff)
#else
#error "p9emu runs on amd64 and arm64 only"
#endif
#define P9_HDRSZ 40u
#define P9_PGSIZE UINT64_C(0x1000)

/*
 * Plan 9 puts the stack at 0x7ffffffff000, where Linux has its own stack.
 * The binary finds its stack only through sp and _tos, so any address works.
 * This one is below the ASan shadow, which starts at 0x7fff8000.
 */
#define P9_STKTOP UINT64_C(0x70000000)
#define P9_STKSIZE UINT64_C(0x1000000)

#define P9_ERRMAX 128
#define P9_NNOTE 5u

/* Size of struct Tos on amd64 and arm64, and the offset of its pid field. */
#define P9_TOS_SIZE 72u
#define P9_TOS_PID 64u

struct p9emu_aout {
	uint32_t text;
	uint32_t data;
	uint32_t bss;
	uint32_t syms;
	uint32_t spsz;
	uint32_t pcsz;
	uint64_t entry;
};

/* Virtual addresses of the segments, as sysexec computes them. */
struct p9emu_layout {
	uint64_t text_end; /* UTZERO + header + text */
	uint64_t adata;
	uint64_t ebss; /* page-rounded end of bss: the first brk */
	uint64_t entry;
};

/* State of the one emulated process. */
struct p9emu_proc {
	char err[P9_ERRMAX];
	uint64_t brk; /* page-rounded end of the bss and heap */
	uint64_t bss; /* lowest address brk can go to */
	uint64_t text_end;
	uint32_t pid; /* Plan 9 pid, from the server */
	int sessint;  /* SIGINT ends the session: the first process of -b */
	int srv_fd;   /* connection to the server */
	int srv_pid;  /* the server may read this process's memory */
	/* The Ureg at the last syscall, which the server reads for acid. */
	uint8_t sysureg[320];
	uint8_t *msg; /* P9EMU_WIRE_MSGMAX bytes for requests and replies */
	int trace_fd; /* -1: no syscall trace */
	int diag_fd;  /* host stderr of the first process, or -1 */

	/* Notes. The signal handlers change these. */
	int note_fd;          /* note socket to the server */
	uint32_t seq;         /* count of server requests */
	volatile int in_call; /* a server request is out */
	int args_new;         /* the server has a new name for the title */
	int nomem;            /* the server cannot read this process */
	int stop_req;         /* the ctl message stop: enter the server */
	int stop_sys;         /* startsyscall: stop at the next syscall */
	int stop_note;        /* startstop: stop at the next note */
	int prof_req;         /* ctl profile: start the samples */
	/* The server reads these: the address and size of the samples. */
	volatile uint64_t prof[2];
	uint64_t prof_base; /* text base: sample 0 counts all ticks */
	uint64_t notify;    /* handler from notify(2), or 0 */
	int notified;       /* the handler runs */
	uint64_t noteureg;  /* Ureg of the running handler */
	int trappending;    /* the queued note is a trap note */
	int lasttrap;       /* the note just delivered is a trap note */
	int nnote;
	char note[P9_NNOTE][P9_ERRMAX];
	char lastnote[P9_ERRMAX];
	int killpending; /* a kill note came during a request */
	char killmsg[P9_ERRMAX];
	void *uc;     /* ucontext of the current syscall */
	int regs_set; /* the syscall set all registers in uc */

	/* RFMEM: data, bss and heap on a shared memfd, from data to heap_top.
	 */
	uint64_t data;            /* start of data */
	int mem_fd;               /* -1: private memory */
	volatile uint64_t *shbrk; /* the brk that RFMEM processes share */
};

/* aout.c */
int p9emu_aout_parse(const uint8_t *buf, size_t len, struct p9emu_aout *ret);
int p9emu_aout_layout(const struct p9emu_aout *a, struct p9emu_layout *ret);

static inline uint64_t
p9emu_pg_round(uint64_t v)
{
	return (v + P9_PGSIZE - 1) & ~(P9_PGSIZE - 1);
}

/* load.c */
void *p9emu_map_fixed(uint64_t addr, size_t len, int prot, int flags, int fd);
int p9emu_load(int fd, const struct p9emu_aout *a,
               const struct p9emu_layout *l);
int p9emu_stack_map(uint8_t **ret_base);
int p9emu_stack_build(uint8_t *base, size_t size, char *const *argv,
                      uint32_t pid, uint64_t *ret_sp, uint64_t *ret_tos);

/* sys.c */
int64_t p9emu_syscall(struct p9emu_proc *p, uint64_t nr, const uint64_t *arg);
const char *p9emu_sysname(uint64_t nr);

/* sysfmt.c: the text of /proc/n/syscall at a syscall and at its return. */
size_t p9emu_sysfmt_entry(char *s, size_t n, uint64_t nr, uint64_t pc,
                          const uint64_t *a);
size_t p9emu_sysfmt_ret(char *s, size_t n, uint64_t nr, const uint64_t *a,
                        int64_t ret, const char *err, uint64_t start,
                        uint64_t stop);

/* profile.c: the clock samples of ctl profile. */
void p9emu_prof_start(struct p9emu_proc *p);
void p9emu_prof_fork(struct p9emu_proc *p);
void p9emu_prof_stop(struct p9emu_proc *p);

/* remote.c */
int p9emu_remote_connect(struct p9emu_proc *p, const char *path);
void p9emu_pprint(struct p9emu_proc *p, const char *s);
_Noreturn void p9emu_lost(struct p9emu_proc *p);
int64_t p9emu_remote_call_fd(struct p9emu_proc *p, uint32_t nr,
                             const uint64_t *a, const void *d1, size_t n1,
                             const void *d2, size_t n2, void *out,
                             size_t outmax, size_t *ret_outlen, int *ret_fds,
                             unsigned nfds);
int64_t p9emu_remote_call(struct p9emu_proc *p, uint32_t nr, const uint64_t *a,
                          const void *d1, size_t n1, const void *d2, size_t n2,
                          void *out, size_t outmax, size_t *ret_outlen);

/* trap.c */
void p9emu_trap_enable(struct p9emu_proc *p);
_Noreturn void p9emu_run(struct p9emu_proc *p, uint64_t entry, uint64_t sp,
                         uint64_t tos);

/* note.c */
void p9emu_note_init(struct p9emu_proc *p);
int p9emu_note_post(struct p9emu_proc *p, const char *msg);
void p9emu_note_drain(struct p9emu_proc *p);
void p9emu_note_deliver(struct p9emu_proc *p, void *uc);
int64_t p9emu_noted(struct p9emu_proc *p, void *uc, int32_t arg);
int64_t p9emu_alarm(struct p9emu_proc *p, uint32_t ms);
int p9emu_note_register(struct p9emu_proc *p);
int p9emu_note_use(struct p9emu_proc *p, int fd);
_Noreturn void p9emu_exits(struct p9emu_proc *p, const char *msg);
void p9emu_note_block(void);

/* mem.c */
int p9emu_mem_share(struct p9emu_proc *p);
int p9emu_mem_snapshot(const struct p9emu_proc *p);
int p9emu_mem_use(struct p9emu_proc *p, int fd);
void p9emu_mem_fork_begin(const struct p9emu_proc *p);
void p9emu_mem_fork_end(const struct p9emu_proc *p, pid_t child);
uint64_t p9emu_mem_brk(const struct p9emu_proc *p);
int p9emu_mem_setbrk(struct p9emu_proc *p, uint64_t want);
int64_t p9emu_semacquire(struct p9emu_proc *p, int32_t *addr, int block,
                         int64_t ms);
int64_t p9emu_semrelease(struct p9emu_proc *p, int32_t *addr, int32_t count);

/* title.c */
void p9emu_title_init(void);
void p9emu_title_set(char *const *argv);
void p9emu_title_set_str(const char *s);
void p9emu_stop(struct p9emu_proc *p, void *ctx, const char *trace, int entry);
void p9emu_stop_check(struct p9emu_proc *p, void *ctx);
void p9emu_stop_sys(struct p9emu_proc *p, void *ctx, const char *trace,
                    int entry);

/* exec.c */
int64_t p9emu_exec_commit(struct p9emu_proc *p, const char *name,
                          char *const *argv);
int64_t p9emu_exec(struct p9emu_proc *p, const char *name, char *const *argv);
int p9emu_exec_open(struct p9emu_proc *p, const char *name);

#endif /* P9EMU_P9EMU_H */
