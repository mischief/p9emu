// SPDX-License-Identifier: ISC
/*
 * Plan 9 notes. The client keeps the queue and calls the notify handler
 * with the frame of 9front's amd64 notify. On the note socket, the server
 * sends notes and the client asks it to interrupt a request.
 */
#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/p9emu.h"
#include "lib/sock.h"
#include "lib/wire.h"
#include "banned.h"

enum { NCONT = 0, NDFLT = 1, NSAVE = 2, NRSTR = 3 };

/* amd64 Ureg, from /amd64/include/ureg.h. */
struct p9_ureg {
	uint64_t ax, bx, cx, dx, si, di, bp;
	uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
	uint16_t ds, es, fs, gs;
	uint64_t type, error, pc, cs, flags, sp, ss;
};
_Static_assert(sizeof(struct p9_ureg) == 184, "Ureg size");

/* Bits of RFLAGS that the user can change: CF PF AF ZF SF TF DF OF. */
#define USERFLAGS UINT64_C(0xdd5)

/* The signal handlers have no other way to reach the process. */
static struct p9emu_proc *np;

/* FPU state at the note, restored by noted. Notes do not nest. */
static struct _libc_fpstate note_fp;

static int
in_plan9(const struct p9emu_proc *p, const ucontext_t *uc)
{
	const uint64_t pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];

	return pc >= P9_UTZERO && pc < p->text_end;
}

/* Async-signal-safe: a full queue drops the note, as pushnote does. */
static int
queue(struct p9emu_proc *p, const char *msg, int front)
{
	if (p->nnote >= (int)P9_NNOTE)
		return 0;
	if (front) {
		memmove(p->note[1], p->note[0], (size_t)p->nnote * P9_ERRMAX);
	}
	char *d = front ? p->note[0] : p->note[p->nnote];
	size_t i = 0;
	for (; i < P9_ERRMAX - 1 && msg[i] != '\0'; i++)
		d[i] = msg[i];
	d[i] = '\0';
	p->nnote++;
	return 1;
}

int
p9emu_note_post(struct p9emu_proc *p, const char *msg)
{
	return queue(p, msg, 0);
}

/* Write a hex number, for messages built in a signal handler. */
static size_t
hex(char *buf, uint64_t v)
{
	char t[16];
	size_t n = 0;
	size_t i = 0;

	do {
		t[n++] = "0123456789abcdef"[v & 0xf];
		v >>= 4;
	} while (v != 0);
	buf[i++] = '0';
	buf[i++] = 'x';
	while (n > 0)
		buf[i++] = t[--n];
	return i;
}

/* As 9front's popnote: a "sys:" note gets the pc. */
static void
add_pc(char *msg, uint64_t pc)
{
	size_t n = strnlen(msg, P9_ERRMAX);

	if (strncmp(msg, "sys:", 4) != 0 || n + 4 + 18 >= P9_ERRMAX)
		return;
	memcpy(msg + n, " pc=", 4);
	n += 4;
	n += hex(msg + n, pc);
	msg[n] = '\0';
}

static uint64_t
tv_ms(const struct timeval *tv)
{
	return (uint64_t)tv->tv_sec * 1000 + (uint64_t)tv->tv_usec / 1000;
}

_Noreturn void
p9emu_exits(struct p9emu_proc *p, const char *msg)
{
	const char *m = msg != NULL ? msg : "";
	const size_t n = strnlen(m, P9_ERRMAX - 1);
	char buf[P9_ERRMAX];

	uint64_t a[P9EMU_WIRE_NARG] = {0};
	struct rusage ru;

	memcpy(buf, m, n);
	buf[n] = '\0';
	/* The CPU times of this process, in ms, for the wait message. */
	if (getrusage(RUSAGE_SELF, &ru) == 0) {
		a[0] = tv_ms(&ru.ru_utime);
		a[1] = tv_ms(&ru.ru_stime);
	}
	(void)p9emu_remote_call(p, P9_SYS_EXITS, a, buf, n + 1, NULL, 0, NULL,
	                        0, NULL);
	if (n > 0 && p->trace_fd >= 0)
		p9emu_dprintf(p->trace_fd, "p9emu: exits: %s\n", buf);
	_exit(n == 0 ? 0 : 1);
}

void
p9emu_note_drain(struct p9emu_proc *p)
{
	char buf[P9_ERRMAX];

	for (;;) {
		const ssize_t n =
		    recv(p->note_fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
		if (n < 0 && errno == EINTR)
			continue;
		if (n == 0)
			p9emu_lost(p);
		if (n < 0)
			return;
		buf[n] = '\0';
		if (buf[0] == P9EMU_WIRE_NOTEKILL)
			p9emu_exits(p, buf + 1);
		(void)queue(p, buf, 0);
	}
}

static void
to_ureg(const ucontext_t *uc, struct p9_ureg *u)
{
	const greg_t *g = uc->uc_mcontext.gregs;

	memset(u, 0, sizeof(*u));
	u->ax = (uint64_t)g[REG_RAX];
	u->bx = (uint64_t)g[REG_RBX];
	u->cx = (uint64_t)g[REG_RCX];
	u->dx = (uint64_t)g[REG_RDX];
	u->si = (uint64_t)g[REG_RSI];
	u->di = (uint64_t)g[REG_RDI];
	u->bp = (uint64_t)g[REG_RBP];
	u->r8 = (uint64_t)g[REG_R8];
	u->r9 = (uint64_t)g[REG_R9];
	u->r10 = (uint64_t)g[REG_R10];
	u->r11 = (uint64_t)g[REG_R11];
	u->r12 = (uint64_t)g[REG_R12];
	u->r13 = (uint64_t)g[REG_R13];
	u->r14 = (uint64_t)g[REG_R14];
	u->r15 = (uint64_t)g[REG_R15];
	u->pc = (uint64_t)g[REG_RIP];
	u->flags = (uint64_t)g[REG_EFL];
	u->sp = (uint64_t)g[REG_RSP];
}

static void
from_ureg(ucontext_t *uc, const struct p9_ureg *u)
{
	greg_t *g = uc->uc_mcontext.gregs;

	g[REG_RAX] = (greg_t)u->ax;
	g[REG_RBX] = (greg_t)u->bx;
	g[REG_RCX] = (greg_t)u->cx;
	g[REG_RDX] = (greg_t)u->dx;
	g[REG_RSI] = (greg_t)u->si;
	g[REG_RDI] = (greg_t)u->di;
	g[REG_RBP] = (greg_t)u->bp;
	g[REG_R8] = (greg_t)u->r8;
	g[REG_R9] = (greg_t)u->r9;
	g[REG_R10] = (greg_t)u->r10;
	g[REG_R11] = (greg_t)u->r11;
	g[REG_R12] = (greg_t)u->r12;
	g[REG_R13] = (greg_t)u->r13;
	g[REG_R14] = (greg_t)u->r14;
	g[REG_R15] = (greg_t)u->r15;
	g[REG_RIP] = (greg_t)u->pc;
	g[REG_RSP] = (greg_t)u->sp;
	g[REG_EFL] = (greg_t)(((uint64_t)g[REG_EFL] & ~USERFLAGS) |
	                      (u->flags & USERFLAGS));
}

/*
 * Call the notify handler for the first note, as 9front's donotify does.
 * The caller blocks the async note signals.
 */
void
p9emu_note_deliver(struct p9emu_proc *p, void *ctx)
{
	ucontext_t *uc = ctx;
	char msg[P9_ERRMAX];

	if (p->nnote == 0 || p->notified)
		return;
	memcpy(msg, p->note[0], sizeof(msg));
	add_pc(msg, (uint64_t)uc->uc_mcontext.gregs[REG_RIP]);
	p->nnote--;
	memmove(p->note[0], p->note[1], (size_t)p->nnote * P9_ERRMAX);
	(void)strlcpy(p->lastnote, msg, sizeof(p->lastnote));
	if (p->notify == 0)
		p9emu_exits(p, msg);

	struct p9_ureg u;
	to_ureg(uc, &u);
	uint64_t sp = u.sp - 256 - sizeof(u);
	if (sp < P9_STKTOP - P9_STKSIZE + 4096 && u.sp > P9_STKTOP - P9_STKSIZE)
		p9emu_exits(p, msg);
	const uint64_t nureg = sp;
	memcpy((void *)nureg, &u, sizeof(u));
	memcpy((void *)(nureg - 8), &p->noteureg, 8);
	p->noteureg = nureg;
	sp -= 8 + P9_ERRMAX;
	memcpy((void *)sp, msg, P9_ERRMAX);
	sp -= 3 * 8;
	const uint64_t args[3] = {0, nureg, sp + 3 * 8};
	memcpy((void *)sp, args, sizeof(args));
	if (uc->uc_mcontext.fpregs != NULL)
		note_fp = *uc->uc_mcontext.fpregs;

	greg_t *g = uc->uc_mcontext.gregs;
	g[REG_RSP] = (greg_t)sp;
	g[REG_RIP] = (greg_t)p->notify;
	g[REG_RBP] = (greg_t)nureg;
	p->notified = 1;
}

/* noted(2): return from the handler. Sets all registers in uc. */
int64_t
p9emu_noted(struct p9emu_proc *p, void *ctx, int32_t arg)
{
	ucontext_t *uc = ctx;
	struct p9_ureg u;

	if (!p->notified && arg != NRSTR) {
		(void)strlcpy(p->err, "bad arg in system call", sizeof(p->err));
		return -1;
	}
	const uint64_t nureg = p->noteureg;
	if (nureg == 0)
		p9emu_exits(p, "Suicide");
	memcpy(&u, (const void *)nureg, sizeof(u));
	switch (arg) {
	case NCONT:
	case NRSTR:
		memcpy(&p->noteureg, (const void *)(nureg - 8), 8);
		from_ureg(uc, &u);
		break;
	case NSAVE: {
		from_ureg(uc, &u);
		const uint64_t sp = nureg - 4 * 8 - P9_ERRMAX;
		const uint64_t args[2] = {0, nureg};
		memcpy((void *)sp, args, sizeof(args));
		greg_t *g = uc->uc_mcontext.gregs;
		g[REG_RSP] = (greg_t)sp;
		g[REG_RBP] = (greg_t)nureg;
		break;
	}
	default:
		p9emu_exits(p, p->lastnote);
	}
	if (uc->uc_mcontext.fpregs != NULL)
		*uc->uc_mcontext.fpregs = note_fp;
	p->notified = 0;
	p->regs_set = 1;
	p9emu_note_deliver(p, uc);
	return 0;
}

int64_t
p9emu_alarm(struct p9emu_proc *p, uint32_t ms)
{
	struct itimerval nv = {0};
	struct itimerval ov;

	(void)p;
	nv.it_value.tv_sec = ms / 1000;
	nv.it_value.tv_usec = (ms % 1000) * 1000;
	if (setitimer(ITIMER_REAL, &nv, &ov) < 0)
		return 0;
	return ov.it_value.tv_sec * 1000 + ov.it_value.tv_usec / 1000;
}

static void
block_async(sigset_t *old)
{
	sigset_t set;

	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGINT);
	(void)sigaddset(&set, SIGALRM);
	(void)sigaddset(&set, SIGIO);
	(void)sigprocmask(SIG_BLOCK, &set, old);
}

/* SIGINT and SIGALRM: the notes "interrupt" and "alarm". */
static void
on_async(int sig, siginfo_t *si, void *ctx)
{
	struct p9emu_proc *p = np;
	const int saved = errno;

	(void)si;
	if (sig == SIGINT && p->sessint) {
		const struct p9emu_wire_intr in = {.flags =
		                                       P9EMU_WIRE_IKILLSESS};
		(void)send(p->note_fd, &in, sizeof(in),
		           MSG_DONTWAIT | MSG_NOSIGNAL);
		goto out;
	}
	if (!queue(p, sig == SIGINT ? "interrupt" : "alarm", 0))
		goto out;
	if (p->in_call) {
		const struct p9emu_wire_intr in = {.seq = p->seq};
		(void)send(p->note_fd, &in, sizeof(in),
		           MSG_DONTWAIT | MSG_NOSIGNAL);
	} else if (in_plan9(p, ctx)) {
		p9emu_note_deliver(p, ctx);
	}
out:
	errno = saved;
}

/* The server sent a note. In a syscall, the reply drains the socket. */
static void
on_sigio(int sig, siginfo_t *si, void *ctx)
{
	struct p9emu_proc *p = np;
	const int saved = errno;

	(void)sig;
	(void)si;
	if (!p->in_call && in_plan9(p, ctx)) {
		p9emu_note_drain(p);
		p9emu_note_deliver(p, ctx);
	}
	errno = saved;
}

/* A fault in Plan 9 code is a "sys: trap" note, as in 9front's trap.c. */
static void
on_fault(int sig, siginfo_t *si, void *ctx)
{
	struct p9emu_proc *p = np;
	ucontext_t *uc = ctx;
	char msg[P9_ERRMAX];
	size_t n = 0;

	if (!in_plan9(p, uc)) {
		(void)signal(sig, SIG_DFL);
		return;
	}
	const char *what = sig == SIGFPE   ? "sys: trap: divide error"
	                   : sig == SIGILL ? "sys: trap: invalid opcode"
	                                   : NULL;
	if (what != NULL) {
		n = strlcpy(msg, what, sizeof(msg));
	} else {
		const int wr = (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;
		n = strlcpy(msg,
		            wr ? "sys: trap: fault write addr="
		               : "sys: trap: fault read addr=",
		            sizeof(msg));
		n += hex(msg + n, (uintptr_t)si->si_addr);
	}
	msg[n] = '\0';
	if (p->notify == 0 || p->notified) {
		add_pc(msg, (uint64_t)uc->uc_mcontext.gregs[REG_RIP]);
		char buf[P9_ERRMAX + 32];
		(void)snprintf(buf, sizeof(buf), "%u: suicide: %s\n", p->pid,
		               msg);
		p9emu_pprint(p, buf);
		p9emu_exits(p, msg);
	}
	p->nnote = 0;
	(void)queue(p, msg, 1);
	p9emu_note_deliver(p, uc);
}

static void
handle(int sig, void (*fn)(int, siginfo_t *, void *))
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = fn;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	(void)sigemptyset(&sa.sa_mask);
	(void)sigaddset(&sa.sa_mask, SIGINT);
	(void)sigaddset(&sa.sa_mask, SIGALRM);
	(void)sigaddset(&sa.sa_mask, SIGIO);
	(void)sigaction(sig, &sa, NULL);
}

/*
 * Make SIGIO come to this process when the server sends a note. The fd is
 * a socket, so O_NONBLOCK and O_ASYNC are its only status flags. It is
 * already close-on-exec.
 */
static int
own_note_fd(int fd)
{
	if (fcntl(fd, F_SETFL, O_NONBLOCK | O_ASYNC) < 0 ||
	    fcntl(fd, F_SETOWN, getpid()) < 0)
		return -errno;
	return 0;
}

/*
 * In a fork child: use the note socket from the rfork reply. Without one,
 * ask the server for a new one.
 */
int
p9emu_note_use(struct p9emu_proc *p, int fd)
{
	if (fd < 0)
		return p9emu_note_register(p);
	const int r = own_note_fd(fd);
	if (r < 0) {
		(void)close(fd);
		return r;
	}
	if (p->note_fd >= 0)
		(void)close(p->note_fd);
	p->note_fd = fd;
	return 0;
}

/* Give the server a new note socket: after HELLO and in a fork child. */
int
p9emu_note_register(struct p9emu_proc *p)
{
	int sv[2];
	struct p9emu_wire_rep rp;

	int r = p9emu_sock_pair(sv);
	if (r < 0)
		return r;
	const struct p9emu_wire_req q = {.nr = P9EMU_WIRE_NOTEFD,
	                                 .seq = ++p->seq};
	r = p9emu_sock_send_fds(p->srv_fd, &q, sizeof(q), &sv[1], 1);
	(void)close(sv[1]);
	if (r == 0) {
		const ssize_t n = p9emu_sock_recv(p->srv_fd, &rp, sizeof(rp));
		r = n < 0                           ? (int)n
		    : n != sizeof(rp) || rp.ret < 0 ? -EPROTO
		                                    : 0;
	}
	if (r == 0)
		r = own_note_fd(sv[0]);
	if (r < 0) {
		(void)close(sv[0]);
		return r;
	}
	if (p->note_fd >= 0)
		(void)close(p->note_fd);
	p->note_fd = sv[0];
	return 0;
}

/* Install the note signal handlers. p->note_fd is set. */
void
p9emu_note_init(struct p9emu_proc *p)
{
	np = p;
	if (p->note_fd >= 0)
		(void)own_note_fd(p->note_fd);
	/* Keep an ignored SIGINT, as in a background job of sh. */
	struct sigaction old;
	if (sigaction(SIGINT, NULL, &old) == 0 && old.sa_handler != SIG_IGN)
		handle(SIGINT, on_async);
	handle(SIGALRM, on_async);
	handle(SIGIO, on_sigio);
	handle(SIGSEGV, on_fault);
	handle(SIGBUS, on_fault);
	handle(SIGFPE, on_fault);
	handle(SIGILL, on_fault);

	sigset_t set;
	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGINT);
	(void)sigaddset(&set, SIGALRM);
	(void)sigaddset(&set, SIGIO);
	(void)sigprocmask(SIG_UNBLOCK, &set, NULL);
}

/* For the SIGSYS handler: block note signals while it changes the queue. */
void
p9emu_note_block(void)
{
	block_async(NULL);
}
