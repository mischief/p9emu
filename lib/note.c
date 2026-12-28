// SPDX-License-Identifier: ISC
/*
 * Plan 9 notes. The client keeps the queue and calls the notify handler
 * with the frame of 9front's notify. On the note socket, the server
 * sends notes and the client asks it to interrupt a request.
 */
#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#include "include/fileio.h"
#include "lib/arch.h"
#include "lib/p9emu.h"
#include "lib/sock.h"
#include "lib/wire.h"
#include "banned.h"

enum { NCONT = 0, NDFLT = 1, NSAVE = 2, NRSTR = 3 };

/* The signal handlers have no other way to reach the process. */
static struct p9emu_proc *np;

static int
in_plan9(const struct p9emu_proc *p, const ucontext_t *uc)
{
	const uint64_t pc = arch_pc(uc);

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

/* Give the server the exit status and CPU times. Returns the status length. */
static size_t
exits_send(struct p9emu_proc *p, const char *msg)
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
	return n;
}

_Noreturn void
p9emu_exits(struct p9emu_proc *p, const char *msg)
{
	_exit(exits_send(p, msg) == 0 ? 0 : 1);
}

/*
 * End as a Broken process after a fault, as 9front's pexit does. The
 * server keeps the memory and registers for a debugger until kill.
 */
static _Noreturn void
broken(struct p9emu_proc *p, ucontext_t *uc, const char *msg)
{
	uint8_t regs[P9_UREG_MAX + P9_FPREGS_MAX];

	(void)exits_send(p, msg);
	arch_to_ureg(uc, regs);
	const size_t fp = arch_fpregs_get(uc, regs + p9_ureg_size);
	const uint64_t a[P9EMU_WIRE_NARG] = {p9_ureg_size, fp};
	(void)p9emu_remote_call(p, P9EMU_WIRE_BROKEN, a, regs,
	                        p9_ureg_size + fp, NULL, 0, NULL, 0, NULL);
	_exit(1);
}

/*
 * A ctl message that the server sent for this host process: stop, or a
 * priority or CPU from /proc/n/ctl. The server checks permission; Linux
 * can still refuse a higher priority.
 */
static void
ctlmsg(struct p9emu_proc *p, const char *m)
{
	if (strcmp(m, "stop") == 0) {
		p->stop_req = 1;
	} else if (strcmp(m, "stopsys") == 0) {
		p->stop_sys = 1;
	} else if (strcmp(m, "stopnote") == 0) {
		p->stop_note = 1;
	} else if (strcmp(m, "profile") == 0) {
		p9emu_prof_start(p);
	} else if (strncmp(m, "nice ", 5) == 0) {
		(void)setpriority(PRIO_PROCESS, 0,
		                  (int)strtol(m + 5, NULL, 10));
	} else if (strncmp(m, "cpu ", 4) == 0) {
		long n = strtol(m + 4, NULL, 10);
		const long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
		cpu_set_t set;

		if (ncpu <= 0)
			return;
		if (n < 0)
			n = (long)getpid() % ncpu;
		CPU_ZERO(&set);
		CPU_SET((size_t)(n % ncpu), &set);
		(void)sched_setaffinity(0, sizeof(set), &set);
	}
}

/* Reply to a NOTEPOP: the oldest queued note, or none. */
static void
note_pop_reply(struct p9emu_proc *p, uint32_t id)
{
	struct p9emu_wire_noterep r;

	memset(&r, 0, sizeof(r));
	r.magic = P9EMU_WIRE_NOTEREP;
	r.id = id;
	if (p->nnote > 0) {
		const size_t n = strnlen(p->note[0], P9_ERRMAX - 1);

		memcpy(r.msg, p->note[0], n);
		r.msg[n] = '\0';
		r.len = (uint32_t)n + 1;
		p->nnote--;
		memmove(p->note[0], p->note[1], (size_t)p->nnote * P9_ERRMAX);
		if (p->trappending)
			p->trappending = 0;
	}
	(void)send(p->note_fd, &r, sizeof(r), MSG_DONTWAIT | MSG_NOSIGNAL);
}

void
p9emu_note_drain(struct p9emu_proc *p)
{
	char buf[P9_ERRMAX];

	if (p->killpending && !p->in_call) {
		p->killpending = 0;
		p9emu_exits(p, p->killmsg);
	}
	for (;;) {
		const ssize_t n =
		    recv(p->note_fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
		if (n < 0 && errno == EINTR)
			continue;
		if (n == 0)
			p9emu_lost(p);
		if (n < 0)
			return;
		if (buf[0] == P9EMU_WIRE_NOTEPOP) {
			struct p9emu_wire_notepop q;

			if (n == (ssize_t)sizeof(q)) {
				memcpy(&q, buf, sizeof(q));
				note_pop_reply(p, q.id);
			}
			continue;
		}
		buf[n] = '\0';
		if (buf[0] == P9EMU_WIRE_NOTEKILL) {
			if (p->in_call) {
				(void)strlcpy(p->killmsg, buf + 1,
				              sizeof(p->killmsg));
				p->killpending = 1;
			} else
				p9emu_exits(p, buf + 1);
			continue;
		}
		if (buf[0] == P9EMU_WIRE_NOTECTL) {
			ctlmsg(p, buf + 1);
			continue;
		}
		(void)queue(p, buf, 0);
	}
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
	/* startstop: the debugger sees the note before the handler runs. */
	if (p->stop_note) {
		p->stop_note = 0;
		p9emu_stop(p, uc, NULL, 0);
		/* The debugger can pop the note with /proc/n/note. */
		if (p->nnote == 0)
			return;
	}
	memcpy(msg, p->note[0], sizeof(msg));
	add_pc(msg, arch_pc(uc));
	p->nnote--;
	memmove(p->note[0], p->note[1], (size_t)p->nnote * P9_ERRMAX);
	(void)strlcpy(p->lastnote, msg, sizeof(p->lastnote));
	p->lasttrap = p->trappending;
	p->trappending = 0;
	if (p->notify == 0)
		p9emu_exits(p, msg);

	uint8_t u[P9_UREG_MAX];
	const uint64_t usp = arch_sp(uc);
	arch_to_ureg(uc, u);
	/* 16-byte aligned: Linux checks the sp alignment of arm64 code. */
	uint64_t sp = (usp - 256 - p9_ureg_size) & ~UINT64_C(15);
	if (sp < P9_STKTOP - P9_STKSIZE + 4096 && usp > P9_STKTOP - P9_STKSIZE)
		p9emu_exits(p, msg);
	const uint64_t nureg = sp;
	memcpy((void *)nureg, u, p9_ureg_size);
	memcpy((void *)(nureg - 8), &p->noteureg, 8);
	p->noteureg = nureg;
	sp -= 8 + P9_ERRMAX;
	memcpy((void *)sp, msg, P9_ERRMAX);
	sp -= 3 * 8;
	const uint64_t args[3] = {0, nureg, sp + 3 * 8};
	memcpy((void *)sp, args, sizeof(args));
	arch_fp_save(uc);
	arch_call(uc, p->notify, sp, nureg);
	p->notified = 1;
}

/* noted(2): return from the handler. Sets all registers in uc. */
int64_t
p9emu_noted(struct p9emu_proc *p, void *ctx, int32_t arg)
{
	ucontext_t *uc = ctx;
	uint8_t u[P9_UREG_MAX];

	if (!p->notified && arg != NRSTR) {
		(void)strlcpy(p->err, "bad arg in system call", sizeof(p->err));
		return -1;
	}
	const uint64_t nureg = p->noteureg;
	if (nureg == 0)
		p9emu_exits(p, "Suicide");
	memcpy(u, (const void *)nureg, p9_ureg_size);
	switch (arg) {
	case NCONT:
	case NRSTR:
		memcpy(&p->noteureg, (const void *)(nureg - 8), 8);
		arch_from_ureg(uc, u);
		break;
	case NSAVE: {
		arch_from_ureg(uc, u);
		const uint64_t sp = nureg - 4 * 8 - P9_ERRMAX;
		const uint64_t args[2] = {0, nureg};
		memcpy((void *)sp, args, sizeof(args));
		arch_set_arg_sp(uc, nureg, sp);
		break;
	}
	case NDFLT:
		if (!p->lasttrap)
			p9emu_exits(p, p->lastnote);
		/* fall through */
	default: {
		/* A bad argument is a bug, so treat it as an NDebug note. */
		char buf[P9_ERRMAX + 32];

		arch_from_ureg(uc, u);
		arch_fp_restore(uc);
		(void)snprintf(buf, sizeof(buf), "%u: suicide: %s\n", p->pid,
		               p->lastnote);
		p9emu_pprint(p, buf);
		broken(p, uc, p->lastnote);
	}
	}
	arch_fp_restore(uc);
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
	if (p->in_call) {
		/* A server request waits: answer a /proc/n/note pop. */
		p9emu_note_drain(p);
	} else if (in_plan9(p, ctx)) {
		p9emu_note_drain(p);
		p9emu_stop_check(p, ctx);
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
	if (sig == SIGBUS && si->si_code == BUS_ADRALN && arch_emulate_sp(uc))
		return;
	if (sig == SIGTRAP)
		arch_breakpoint(uc, si);
	const char *what = sig == SIGFPE    ? "sys: trap: divide error"
	                   : sig == SIGILL  ? "sys: trap: invalid opcode"
	                   : sig == SIGTRAP ? "sys: breakpoint"
	                                    : NULL;
	if (what != NULL) {
		n = strlcpy(msg, what, sizeof(msg));
	} else {
		const int wr = arch_fault_write(uc);
		n = strlcpy(msg,
		            wr ? "sys: trap: fault write addr="
		               : "sys: trap: fault read addr=",
		            sizeof(msg));
		n += hex(msg + n, (uintptr_t)si->si_addr);
	}
	msg[n] = '\0';
	p->nnote = 0;
	p->trappending = queue(p, msg, 1);
	/* startstop: the debugger sees the trap first, and can pop its note. */
	if (p->stop_note) {
		p->stop_note = 0;
		p9emu_stop(p, uc, NULL, 0);
		if (p->nnote == 0)
			return;
	}
	if (p->notify == 0 || p->notified) {
		add_pc(msg, arch_pc(uc));
		char buf[P9_ERRMAX + 32];
		(void)snprintf(buf, sizeof(buf), "%u: suicide: %s\n", p->pid,
		               msg);
		p9emu_pprint(p, buf);
		broken(p, uc, msg);
	}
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

/* For /proc/n/mem: Yama lets only a tracer open it. */
static void
allow_server(const struct p9emu_proc *p)
{
	if (p->srv_pid > 0)
		(void)prctl(PR_SET_PTRACER, (unsigned long)p->srv_pid, 0, 0, 0);
}

/* The arguments of HOSTPID and NOTEFD. */
static void
host_args(struct p9emu_proc *p, uint64_t *a)
{
	memset(a, 0, P9EMU_WIRE_NARG * sizeof(*a));
	a[0] = (uint64_t)getpid();
	a[1] = (uintptr_t)p->sysureg;
	a[2] = p9_ureg_size;
	a[3] = (uintptr_t)p->prof;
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
	allow_server(p);
	uint64_t a[P9EMU_WIRE_NARG];
	host_args(p, a);
	return p9emu_remote_call(p, P9EMU_WIRE_HOSTPID, a, NULL, 0, NULL, 0,
	                         NULL, 0, NULL) < 0
	           ? -EPROTO
		   : 0;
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
	allow_server(p);
	struct p9emu_wire_req q = {.nr = P9EMU_WIRE_NOTEFD, .seq = ++p->seq};
	host_args(p, q.a);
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
	handle(SIGTRAP, on_fault);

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
