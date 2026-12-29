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

/*
 * The client's end of its note socket, sent with SCM_RIGHTS. On it the
 * server sends notes as strings, and the client sends a p9emu_wire_intr.
 */
#define P9EMU_WIRE_NOTEFD 1002u

/* Get the name that ps shows, after a reply with RARGS. */
#define P9EMU_WIRE_ARGS 1003u

/* The client stopped in Plan 9 code: the server holds the reply until start. */
#define P9EMU_WIRE_STOP 1004u

/*
 * For acid: a[0] is the Linux pid, a[1] the address of the Ureg that the
 * client saves at each syscall, and a[2] its size. NOTEFD has the same
 * arguments. A fork child that got its note socket sends this.
 */
#define P9EMU_WIRE_HOSTPID 1005u

/*
 * A fault with no handler: the process is Broken. The data is as for STOP.
 * The server sends the wait message, then holds the reply until kill.
 */
#define P9EMU_WIRE_BROKEN 1006u
/*
 * pwrite with the data left in the client: a[0] fd, a[1] offset, a[2] the
 * address and a[3] the count. The server reads the data from the client.
 */
#define P9EMU_WIRE_PWRITEMEM 1007u
/* Largest count of PWRITEMEM, and the smallest that the client sends. */
#define P9EMU_WIRE_MAXMEM (16u * 1024u * 1024u)
#define P9EMU_WIRE_MINMEM (16u * 1024u)
/* The error of PWRITEMEM when the server cannot read: use the socket. */
#define P9EMU_WIRE_ENOMEM "p9emu: cannot read client memory"

/*
 * First byte of a ctl message for the client on the note socket: "stop",
 * "nice n" or "cpu n". It is not a note.
 */
#define P9EMU_WIRE_NOTECTL '\002'

/* First byte of a note that ends the process without its handler. */
#define P9EMU_WIRE_NOTEKILL '\001'

/*
 * The server sends this on the note socket to pop the oldest queued note
 * for a read of /proc/n/note. The client replies with a noterep.
 */
#define P9EMU_WIRE_NOTEPOP '\003'

struct p9emu_wire_notepop {
	char op;
	char pad[3];
	uint32_t id;
};

#define P9EMU_WIRE_NOTEREP 0x504f504eu /* "NPOP" */

struct p9emu_wire_noterep {
	uint32_t magic;
	uint32_t id;
	uint32_t len; /* bytes of msg, including NUL, or 0 */
	uint32_t pad;
	char msg[P9EMU_WIRE_ERRMAX];
};

/* The client has a note to deliver: interrupt this request. */
#define P9EMU_WIRE_FNOTE 1u

/* A request: then len bytes of data. Strings in the data end with NUL. */
struct p9emu_wire_req {
	uint32_t nr;
	uint32_t len;
	uint32_t flags;
	uint32_t seq; /* request count, for p9emu_wire_intr */
	uint64_t a[P9EMU_WIRE_NARG];
};

/* Interrupt request seq, if the server still runs it. */
struct p9emu_wire_intr {
	uint32_t seq;
	uint32_t flags;
};

/* In p9emu_wire_intr: end every process of the session, for p9emu -b. */
#define P9EMU_WIRE_IKILLSESS 1u

/* In a reply: the server sent notes since the last reply. */
#define P9EMU_WIRE_RNOTE 1u

/* In a reply: a write to /proc/n/args changed the name of the process. */
#define P9EMU_WIRE_RARGS 2u

/* A reply: then len bytes of data. err is set when ret is -1. */
struct p9emu_wire_rep {
	int64_t ret;
	uint32_t len;
	uint32_t flags;
	char err[P9EMU_WIRE_ERRMAX];
};

/* The reply header is the larger one. */
#define P9EMU_WIRE_MSGMAX (sizeof(struct p9emu_wire_rep) + P9EMU_WIRE_MAXDATA)

/* docs/wire.md lists the arguments and data of each syscall. */

#endif /* P9EMU_WIRE_H */
