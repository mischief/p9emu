// SPDX-License-Identifier: ISC
/*
 * Plan 9 syscall numbers and flags, from 9front /sys/src/libc/9syscall/sys.h
 * and /sys/include/libc.h. The server includes this file before drawterm's
 * headers, so it uses no Plan 9 types.
 */
#ifndef P9EMU_P9SYS_H
#define P9EMU_P9SYS_H

enum {
	P9_SYS_ERRSTR_OLD = 1,
	P9_SYS_BIND = 2,
	P9_SYS_CHDIR = 3,
	P9_SYS_CLOSE = 4,
	P9_SYS_DUP = 5,
	P9_SYS_ALARM = 6,
	P9_SYS_EXEC = 7,
	P9_SYS_EXITS = 8,
	P9_SYS_FAUTH = 10,
	P9_SYS_OPEN = 14,
	P9_SYS_SLEEP = 17,
	P9_SYS_RFORK = 19,
	P9_SYS_PIPE = 21,
	P9_SYS_CREATE = 22,
	P9_SYS_FD2PATH = 23,
	P9_SYS_BRK = 24,
	P9_SYS_REMOVE = 25,
	P9_SYS_NOTIFY = 28,
	P9_SYS_NOTED = 29,
	P9_SYS_RENDEZVOUS = 34,
	P9_SYS_UNMOUNT = 35,
	P9_SYS_SEMACQUIRE = 37,
	P9_SYS_SEMRELEASE = 38,
	P9_SYS_SEEK = 39,
	P9_SYS_FVERSION = 40,
	P9_SYS_ERRSTR = 41,
	P9_SYS_STAT = 42,
	P9_SYS_FSTAT = 43,
	P9_SYS_WSTAT = 44,
	P9_SYS_FWSTAT = 45,
	P9_SYS_MOUNT = 46,
	P9_SYS_AWAIT = 47,
	P9_SYS_PREAD = 50,
	P9_SYS_PWRITE = 51,
	P9_SYS_TSEMACQUIRE = 52,
	P9_SYS_NSEC = 53,
	P9_NSYS,
};

/* open(2) modes. */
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

/* rfork(2) flags. */
enum {
	P9_RFNAMEG = 1 << 0,
	P9_RFENVG = 1 << 1,
	P9_RFFDG = 1 << 2,
	P9_RFNOTEG = 1 << 3,
	P9_RFPROC = 1 << 4,
	P9_RFMEM = 1 << 5,
	P9_RFNOWAIT = 1 << 6,
	P9_RFCNAMEG = 1 << 10,
	P9_RFCENVG = 1 << 11,
	P9_RFCFDG = 1 << 12,
	P9_RFREND = 1 << 13,
	P9_RFNOMNT = 1 << 14,
};

#endif /* P9EMU_P9SYS_H */
