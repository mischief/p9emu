// SPDX-License-Identifier: ISC
/*
 * The server's view of a client's Linux process, for /proc/n/mem and
 * /proc/n/segment. Return -errno on error.
 */
#ifndef P9EMU_HOSTPROC_H
#define P9EMU_HOSTPROC_H

#include <stddef.h>
#include <stdint.h>

/* Read or write n bytes of Plan 9 memory at addr. Returns the count. */
int64_t p9emu_host_mem(int pid, uint64_t addr, void *buf, size_t n, int write);

/* Read n bytes of Plan 9 memory at addr with one process_vm_readv. */
int64_t p9emu_host_vmread(int pid, uint64_t addr, void *buf, size_t n);

/* Read n bytes at any address of the process: the client's own state. */
int64_t p9emu_host_read(int pid, uint64_t addr, void *buf, size_t n);

/* The segments of /proc/n/segment, in the order that 9front lists them. */
enum {
	P9EMU_SEG_STACK,
	P9EMU_SEG_TEXT,
	P9EMU_SEG_DATA,
	P9EMU_SEG_BSS,
	P9EMU_NSEG
};

struct p9emu_hostseg {
	uint64_t base;
	uint64_t top;
};

/* Fill seg from the a.out header of the image and the process maps. */
int p9emu_host_segs(int pid, const uint8_t *hdr, size_t hdrlen,
                    struct p9emu_hostseg *seg);

/*
 * The resident size in bytes of the guest memory of host process pid, as
 * the Rss of its mappings in the guest range.
 */
int64_t p9emu_host_rss(int pid);

/* The user and system time in ms of host process pid. */
int p9emu_host_times(int pid, uint64_t *user, uint64_t *sys);

#endif /* P9EMU_HOSTPROC_H */
