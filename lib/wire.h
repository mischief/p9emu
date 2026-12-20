// SPDX-License-Identifier: ISC
/*
 * Messages between a client and the server, on a SOCK_SEQPACKET socket.
 * One connection is one Plan 9 process. Each request gets one reply.
 * The server includes this file too, before drawterm's headers.
 */
#ifndef P9EMU_WIRE_H
#define P9EMU_WIRE_H

#include <stdint.h>

/* Largest data in one message. A larger read returns short. */
#define P9EMU_WIRE_MAXDATA (64u * 1024u)
#define P9EMU_WIRE_ERRMAX 128u
#define P9EMU_WIRE_NARG 6u

/*
 * Requests that are not Plan 9 syscalls. HELLO is the first message on a
 * connection. It carries the client's fds 0, 1 and 2 with SCM_RIGHTS, and
 * a[0] is the Linux pid.
 */
#define P9EMU_WIRE_HELLO 1000u

/* After exec has the binary: close the OCEXEC fds. data is the name. */
#define P9EMU_WIRE_EXECCOMMIT 1001u

/* A request: then len bytes of data. Strings in the data end with NUL. */
struct p9emu_wire_req {
	uint32_t nr;
	uint32_t len;
	uint64_t a[P9EMU_WIRE_NARG];
};

/* A reply: then len bytes of data. err is set when ret is -1. */
struct p9emu_wire_rep {
	int64_t ret;
	uint32_t len;
	char err[P9EMU_WIRE_ERRMAX];
};

/* The reply header is the larger one. */
#define P9EMU_WIRE_MSGMAX (sizeof(struct p9emu_wire_rep) + P9EMU_WIRE_MAXDATA)

/* docs/wire.md lists the arguments and data of each syscall. */

#endif /* P9EMU_WIRE_H */
