// SPDX-License-Identifier: ISC
/* Internal definitions for the Plan 9 amd64 binary emulator. */
#ifndef P9EMU_P9EMU_H
#define P9EMU_P9EMU_H

#include <stddef.h>
#include <stdint.h>

/* Plan 9 amd64 a.out: 32-byte big-endian header, then a 64-bit entry. */
#define P9_S_MAGIC 0x8a97u
#define P9_HDRSZ 40u
#define P9_UTZERO UINT64_C(0x200000)
#define P9_DATA_ALIGN UINT64_C(0x1fffff)
#define P9_PGSIZE UINT64_C(0x1000)

/*
 * Plan 9 puts the stack at 0x7ffffffff000, where Linux has its own stack.
 * The binary finds its stack only through sp and _tos, so any address works.
 * This one is below the ASan shadow, which starts at 0x7fff8000.
 */
#define P9_STKTOP UINT64_C(0x70000000)
#define P9_STKSIZE UINT64_C(0x1000000)

#define P9_ERRMAX 128u

/* Size of struct Tos on amd64, and the offset of its pid field. */
#define P9_TOS_SIZE 72u
#define P9_TOS_PID 64u

/* Plan 9 open modes and Dir mode bits. */
enum {
	P9_OREAD = 0,
	P9_OWRITE = 1,
	P9_ORDWR = 2,
	P9_OEXEC = 3,
	P9_OTRUNC = 16,
	P9_OCEXEC = 32,
	P9_ORCLOSE = 64,
	P9_OEXCL = 0x1000,
};

#define P9_DMDIR UINT32_C(0x80000000)
#define P9_QTDIR 0x80u
#define P9_BIT16SZ 2u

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

/* A Plan 9 Dir, before conversion to its machine-independent form. */
struct p9emu_dir {
	uint16_t type;
	uint32_t dev;
	uint8_t qtype;
	uint32_t qvers;
	uint64_t qpath;
	uint32_t mode;
	uint32_t atime;
	uint32_t mtime;
	uint64_t length;
	const char *name;
	const char *uid;
	const char *gid;
	const char *muid;
};

/* State of the one emulated process. */
struct p9emu_proc {
	char err[P9_ERRMAX];
	uint64_t brk; /* page-rounded end of the bss and heap */
	uint64_t bss; /* lowest address brk can go to */
	uint64_t text_end;
	const char *user;
	const char *group;
	int trace_fd; /* -1: no syscall trace */
};

/* aout.c */
int p9emu_aout_parse(const uint8_t *buf, size_t len, struct p9emu_aout *ret);
int p9emu_aout_layout(const struct p9emu_aout *a, struct p9emu_layout *ret);

/* dir.c */
size_t p9emu_dir_size(const struct p9emu_dir *d);
size_t p9emu_dir_pack(const struct p9emu_dir *d, uint8_t *buf, size_t n);

static inline uint64_t
p9emu_pg_round(uint64_t v)
{
	return (v + P9_PGSIZE - 1) & ~(P9_PGSIZE - 1);
}

/* load.c */
void *p9emu_map_fixed(uint64_t addr, size_t len, int prot, int flags, int fd);
int p9emu_load(int fd, const struct p9emu_aout *a, const struct p9emu_layout *l);
int p9emu_stack_map(uint8_t **ret_base);
int p9emu_stack_build(uint8_t *base, size_t size, char *const *argv, uint32_t pid,
                      uint64_t *ret_sp, uint64_t *ret_tos);

/* sys.c */
int64_t p9emu_syscall(struct p9emu_proc *p, uint64_t nr, const uint64_t *arg);
const char *p9emu_errno_str(int e);

/* trap.c */
_Noreturn void p9emu_run(struct p9emu_proc *p, uint64_t entry, uint64_t sp, uint64_t tos);

#endif /* P9EMU_P9EMU_H */
