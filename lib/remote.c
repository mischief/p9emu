// SPDX-License-Identifier: ISC
/* The client end of the connection to the server. */
#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#include "include/useful.h"
#include "lib/arch.h"
#include "lib/p9emu.h"
#include "lib/p9sys.h"
#include "lib/sock.h"
#include "lib/wire.h"
#include "banned.h"

int
p9emu_remote_connect(struct p9emu_proc *p, const char *path)
{
	ASSERT_RETURN(p != NULL && path != NULL, -EINVAL);

	p->msg = malloc(P9EMU_WIRE_MSGMAX);
	if (p->msg == NULL)
		return -ENOMEM;
	const int fd = p9emu_sock_connect(path);
	if (fd < 0)
		return fd;

	const struct p9emu_wire_req q = {.nr = P9EMU_WIRE_HELLO,
	                                 .a = {(uint64_t)getpid()}};
	const int fds[3] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
	struct p9emu_wire_rep rp;
	int r = p9emu_sock_send_fds(fd, &q, sizeof(q), fds, 3);
	if (r == 0) {
		const ssize_t n = p9emu_sock_recv(fd, &rp, sizeof(rp));
		r = n < 0                            ? (int)n
		    : n != sizeof(rp) || rp.ret <= 0 ? -EPROTO
		                                     : 0;
	}
	if (r < 0) {
		(void)close(fd);
		return r;
	}
	p->srv_fd = fd;
	p->srv_pid = p9emu_sock_peer_pid(fd);
	p->pid = (uint32_t)rp.ret;
	return 0;
}

/* Without the server, the process cannot continue: its kernel is gone. */
_Noreturn void
p9emu_lost(struct p9emu_proc *p)
{
	static const char msg[] = "p9emu: lost the server\n";

	if (p->diag_fd >= 0)
		(void)p9emu_fd_write_all(p->diag_fd, msg, sizeof(msg) - 1);
	_exit(1);
}

/*
 * A message from p9emu goes to the process's fd 2, as 9front's pprint.
 * If the server cannot take it, it goes to the host stderr of the first
 * process.
 */
void
p9emu_pprint(struct p9emu_proc *p, const char *s)
{
	const size_t n = strlen(s);
	const uint64_t w[P9EMU_WIRE_NARG] = {2, UINT64_MAX};

	if (p->srv_fd >= 0 && !p->in_call &&
	    p9emu_remote_call(p, P9_SYS_PWRITE, w, s, n, NULL, 0, NULL, 0,
	                      NULL) >= 0)
		return;
	if (p->diag_fd >= 0)
		(void)p9emu_fd_write_all(p->diag_fd, s, n);
}

int64_t
p9emu_remote_call(struct p9emu_proc *p, uint32_t nr, const uint64_t *a,
                  const void *d1, size_t n1, const void *d2, size_t n2,
                  void *out, size_t outmax, size_t *ret_outlen)
{
	int fd = -1;
	const int64_t r = p9emu_remote_call_fd(p, nr, a, d1, n1, d2, n2, out,
	                                       outmax, ret_outlen, &fd, 1);

	if (fd >= 0)
		(void)close(fd);
	return r;
}

/*
 * Wait in the server until start. The server keeps the registers for
 * /proc/n/regs and fpregs, and returns them if a debugger changed them.
 */
void
p9emu_stop(struct p9emu_proc *p, void *ctx, const char *trace, int entry)
{
	ucontext_t *uc = ctx;
	uint8_t regs[P9_UREG_MAX + P9_FPREGS_MAX];
	size_t n = 0;

	arch_to_ureg(uc, regs);
	const size_t fp = arch_fpregs_get(uc, regs + p9_ureg_size);
	const size_t nt = trace != NULL ? strlen(trace) : 0;
	const uint64_t a[P9EMU_WIRE_NARG] = {p9_ureg_size, fp, nt,
	                                     (uint64_t)entry};
	const int64_t r =
	    p9emu_remote_call(p, P9EMU_WIRE_STOP, a, regs, p9_ureg_size + fp,
	                      trace, nt, regs, sizeof(regs), &n);
	if (r < 0)
		return;
	/* Bit 1: a debugger wrote the registers. Bit 2: startsyscall. */
	if ((r & 1) && n == p9_ureg_size + fp) {
		arch_from_ureg(uc, regs);
		arch_fpregs_set(uc, regs + p9_ureg_size);
	}
	if (r & 2)
		p->stop_sys = 1;
}

/* Stop if a ctl message asked for it. */
void
p9emu_stop_check(struct p9emu_proc *p, void *ctx)
{
	if (!p->stop_req)
		return;
	p->stop_req = 0;
	p9emu_stop(p, ctx, NULL, 0);
}

/*
 * startsyscall: stop at a syscall or its return, with the text of
 * /proc/n/syscall. Otherwise stop if a ctl message asked for it.
 */
void
p9emu_stop_sys(struct p9emu_proc *p, void *ctx, const char *trace, int entry)
{
	if (!p->stop_sys) {
		p9emu_stop_check(p, ctx);
		return;
	}
	p->stop_sys = 0;
	p->stop_req = 0;
	p9emu_stop(p, ctx, trace, entry);
}

/* Show the name that a write to /proc/n/args gave, as ps does. */
static void
update_title(struct p9emu_proc *p)
{
	char buf[512];
	size_t n = 0;

	p->args_new = 0;
	if (p9emu_remote_call(p, P9EMU_WIRE_ARGS, NULL, NULL, 0, NULL, 0, buf,
	                      sizeof(buf) - 1, &n) < 0)
		return;
	buf[n] = '\0';
	p9emu_title_set_str(buf);
}

/*
 * Send syscall nr with arguments a and the data d1 then d2. Copy at most
 * outmax bytes of the reply data to out, and its length to *ret_outlen.
 * The fds in the reply go to ret_fds, at most nfds; the rest are -1. Returns
 * the syscall result. On -1, p->err holds the error.
 */
int64_t
p9emu_remote_call_fd(struct p9emu_proc *p, uint32_t nr, const uint64_t *a,
                     const void *d1, size_t n1, const void *d2, size_t n2,
                     void *out, size_t outmax, size_t *ret_outlen, int *ret_fds,
                     unsigned nfds)
{
	struct p9emu_wire_req *q = (struct p9emu_wire_req *)p->msg;
	uint8_t *data = p->msg + sizeof(*q);

	if (n1 + n2 > P9EMU_WIRE_MAXDATA) {
		(void)strlcpy(p->err, "p9emu: request too large",
		              sizeof(p->err));
		return -1;
	}
	memset(q, 0, sizeof(*q));
	q->nr = nr;
	q->seq = ++p->seq;
	/* After in_call, a note signal asks the server to interrupt seq. */
	p->in_call = 1;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	if (p->nnote > 0 && !p->notified)
		q->flags |= P9EMU_WIRE_FNOTE;
	q->len = (uint32_t)(n1 + n2);
	if (a != NULL)
		memcpy(q->a, a, sizeof(q->a));
	if (n1 > 0)
		memcpy(data, d1, n1);
	if (n2 > 0)
		memcpy(data + n1, d2, n2);

	int r = p9emu_sock_send(p->srv_fd, p->msg, sizeof(*q) + n1 + n2);
	ssize_t n = 0;
	if (r == 0) {
		/* Let a /proc/n/note pop query through while we wait. */
		sigset_t set, old;
		(void)sigemptyset(&set);
		(void)sigaddset(&set, SIGIO);
		(void)sigprocmask(SIG_UNBLOCK, &set, &old);
		n = p9emu_sock_recv_fdv(p->srv_fd, p->msg, P9EMU_WIRE_MSGMAX,
		                        ret_fds, nfds);
		(void)sigprocmask(SIG_SETMASK, &old, NULL);
	}
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	p->in_call = 0;
	const struct p9emu_wire_rep *rp = (const struct p9emu_wire_rep *)p->msg;
	if (r < 0 || n < (ssize_t)sizeof(*rp) ||
	    rp->len != (size_t)n - sizeof(*rp))
		p9emu_lost(p);
	/* A note that comes after the reply raises SIGIO. */
	if (p->note_fd >= 0 &&
	    ((rp->flags & P9EMU_WIRE_RNOTE) || p->killpending))
		p9emu_note_drain(p);
	if (rp->flags & P9EMU_WIRE_RARGS)
		p->args_new = 1;
	if (rp->ret < 0) {
		memcpy(p->err, rp->err, sizeof(p->err));
		p->err[sizeof(p->err) - 1] = '\0';
		return -1;
	}
	const size_t len = rp->len < outmax ? rp->len : outmax;
	if (len > 0)
		memcpy(out, p->msg + sizeof(*rp), len);
	if (ret_outlen != NULL)
		*ret_outlen = len;
	const int64_t ret = rp->ret;
	if (p->args_new && nr != P9EMU_WIRE_ARGS)
		update_title(p);
	return ret;
}
