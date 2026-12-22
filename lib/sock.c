// SPDX-License-Identifier: ISC
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <stdio.h>
#include <stdlib.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "include/useful.h"
#include "lib/sock.h"
#include "banned.h"

#define MAXFDS 4u

int
p9emu_sock_peer_pid(int fd)
{
	struct ucred cr;
	socklen_t n = sizeof(cr);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &n) < 0)
		return -errno;
	return cr.pid;
}

static int
sock_addr(const char *path, struct sockaddr_un *sa)
{
	memset(sa, 0, sizeof(*sa));
	sa->sun_family = AF_UNIX;
	if (strlcpy(sa->sun_path, path, sizeof(sa->sun_path)) >=
	    sizeof(sa->sun_path))
		return -ENAMETOOLONG;
	return 0;
}

/*
 * The server socket: $P9EMU_SOCK, $XDG_RUNTIME_DIR/p9emu.sock, or
 * /tmp/p9emu-UID/p9emu.sock in a directory only the user can use.
 */
int
p9emu_sock_default(char *buf, size_t n)
{
	const char *env = getenv("P9EMU_SOCK");
	const char *run = getenv("XDG_RUNTIME_DIR");
	struct stat st;
	int r;

	if (env != NULL && env[0] != '\0')
		r = snprintf(buf, n, "%s", env);
	else if (run != NULL && run[0] == '/')
		r = snprintf(buf, n, "%s/p9emu.sock", run);
	else {
		r = snprintf(buf, n, "/tmp/p9emu-%u", getuid());
		if (r < 0 || (size_t)r >= n)
			return -ENAMETOOLONG;
		if (mkdir(buf, 0700) < 0 && errno != EEXIST)
			return -errno;
		if (lstat(buf, &st) < 0)
			return -errno;
		if (!S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
		    (st.st_mode & 077) != 0)
			return -EPERM;
		r = snprintf(buf, n, "/tmp/p9emu-%u/p9emu.sock", getuid());
	}
	if (r < 0 || (size_t)r >= n)
		return -ENAMETOOLONG;
	return 0;
}

static int
lock_open(const char *path)
{
	char p[128];

	if ((size_t)snprintf(p, sizeof(p), "%s.lock", path) >= sizeof(p))
		return -ENAMETOOLONG;
	const int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	return fd < 0 ? -errno : fd;
}

/*
 * One server for each socket: it holds a lock on path.lock while it runs.
 * Returns 1 when the caller holds the lock, 0 when another process does.
 */
int
p9emu_sock_lock(const char *path)
{
	struct flock fl = {.l_type = F_WRLCK, .l_whence = SEEK_SET};

	const int fd = lock_open(path);
	if (fd < 0)
		return fd;
	if (fcntl(fd, F_SETLK, &fl) == 0)
		return 1;
	const int e = errno;
	(void)close(fd);
	return e == EAGAIN || e == EACCES ? 0 : -e;
}

/* The pid of the server on path, or -ESRCH if none runs. */
int
p9emu_sock_owner(const char *path)
{
	struct flock fl = {.l_type = F_WRLCK, .l_whence = SEEK_SET};

	const int fd = lock_open(path);
	if (fd < 0)
		return fd;
	const int r = fcntl(fd, F_GETLK, &fl);
	const int e = errno;
	(void)close(fd);
	if (r < 0)
		return -e;
	return fl.l_type == F_UNLCK ? -ESRCH : fl.l_pid;
}

static int
listen_type(const char *path, int type)
{
	struct sockaddr_un sa;

	ASSERT_RETURN(path != NULL, -EINVAL);
	const int r = sock_addr(path, &sa);
	if (r < 0)
		return r;
	const int fd = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;
	(void)unlink(path);
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
	    listen(fd, 64) < 0) {
		const int e = errno;
		(void)close(fd);
		return -e;
	}
	return fd;
}

int
p9emu_sock_listen(const char *path)
{
	return listen_type(path, SOCK_SEQPACKET);
}

/* A stream socket, for 9P clients such as plan9port's 9p and Linux v9fs. */
int
p9emu_sock_listen_stream(const char *path)
{
	return listen_type(path, SOCK_STREAM);
}

/* Wake a thread that waits in accept on lfd. */
int
p9emu_sock_shutdown(int lfd)
{
	return shutdown(lfd, SHUT_RDWR) < 0 ? -errno : 0;
}

int
p9emu_sock_accept(int lfd)
{
	for (;;) {
		const int fd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
		if (fd >= 0)
			return fd;
		if (errno != EINTR && errno != ECONNABORTED)
			return -errno;
	}
}

int
p9emu_sock_connect(const char *path)
{
	struct sockaddr_un sa;

	ASSERT_RETURN(path != NULL, -EINVAL);
	const int r = sock_addr(path, &sa);
	if (r < 0)
		return r;
	const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		const int e = errno;
		(void)close(fd);
		return -e;
	}
	return fd;
}

int
p9emu_sock_pair(int *ret_fds)
{
	ASSERT_RETURN(ret_fds != NULL, -EINVAL);
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ret_fds) < 0)
		return -errno;
	return 0;
}

ssize_t
p9emu_sock_recv(int fd, void *buf, size_t n)
{
	for (;;) {
		const ssize_t r = recv(fd, buf, n, MSG_TRUNC);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -errno;
		/* MSG_TRUNC gives the full length on Linux: a longer message is
		 * an error. */
		if ((size_t)r > n)
			return -EMSGSIZE;
		return r;
	}
}

int
p9emu_sock_send(int fd, const void *buf, size_t n)
{
	for (;;) {
		const ssize_t r = send(fd, buf, n, MSG_NOSIGNAL);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -errno;
		return (size_t)r == n ? 0 : -EMSGSIZE;
	}
}

int
p9emu_sock_send_fds(int fd, const void *buf, size_t n, const int *fds,
                    unsigned nfds)
{
	union {
		char buf[CMSG_SPACE(MAXFDS * sizeof(int))];
		struct cmsghdr align;
	} u;
	struct iovec iov = {.iov_base = (void *)(uintptr_t)buf, .iov_len = n};
	struct msghdr mh;

	ASSERT_RETURN(nfds > 0 && nfds <= MAXFDS, -EINVAL);
	memset(&mh, 0, sizeof(mh));
	memset(&u, 0, sizeof(u));
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	mh.msg_control = u.buf;
	mh.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
	struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
	cm->cmsg_level = SOL_SOCKET;
	cm->cmsg_type = SCM_RIGHTS;
	cm->cmsg_len = CMSG_LEN(nfds * sizeof(int));
	memcpy(CMSG_DATA(cm), fds, nfds * sizeof(int));
	for (;;) {
		const ssize_t r = sendmsg(fd, &mh, MSG_NOSIGNAL);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -errno;
		return (size_t)r == n ? 0 : -EMSGSIZE;
	}
}

static void
close_fds(struct cmsghdr *cm)
{
	const size_t n = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);

	for (size_t i = 0; i < n; i++) {
		int f;
		memcpy(&f, CMSG_DATA(cm) + i * sizeof(int), sizeof(f));
		(void)close(f);
	}
}

ssize_t
p9emu_sock_recv_fds(int fd, void *buf, size_t n, int *fds, unsigned nfds)
{
	union {
		char buf[CMSG_SPACE(MAXFDS * sizeof(int))];
		struct cmsghdr align;
	} u;
	struct iovec iov = {.iov_base = buf, .iov_len = n};
	struct msghdr mh;

	ASSERT_RETURN(nfds > 0 && nfds <= MAXFDS, -EINVAL);
	memset(&mh, 0, sizeof(mh));
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	mh.msg_control = u.buf;
	mh.msg_controllen = sizeof(u.buf);
	ssize_t r;
	do {
		r = recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
	} while (r < 0 && errno == EINTR);
	if (r < 0)
		return -errno;
	struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
	if (cm == NULL)
		return -EBADMSG;
	if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS ||
	    cm->cmsg_len != CMSG_LEN(nfds * sizeof(int)) ||
	    (mh.msg_flags & MSG_CTRUNC)) {
		if (cm->cmsg_type == SCM_RIGHTS)
			close_fds(cm);
		return -EBADMSG;
	}
	memcpy(fds, CMSG_DATA(cm), nfds * sizeof(int));
	return r;
}

ssize_t
p9emu_sock_recv_fdv(int fd, void *buf, size_t n, int *fds, unsigned maxfds)
{
	union {
		char buf[CMSG_SPACE(MAXFDS * sizeof(int))];
		struct cmsghdr align;
	} u;
	struct iovec iov = {.iov_base = buf, .iov_len = n};
	struct msghdr mh;

	ASSERT_RETURN(fds != NULL && maxfds > 0 && maxfds <= MAXFDS, -EINVAL);
	for (unsigned i = 0; i < maxfds; i++)
		fds[i] = -1;
	memset(&mh, 0, sizeof(mh));
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	mh.msg_control = u.buf;
	mh.msg_controllen = sizeof(u.buf);
	ssize_t r;
	do {
		r = recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
	} while (r < 0 && errno == EINTR);
	if (r < 0)
		return -errno;
	struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
	if (cm == NULL)
		return (mh.msg_flags & MSG_TRUNC) ? -EMSGSIZE : r;
	if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
		return -EBADMSG;
	const size_t k = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
	if (k > maxfds || (mh.msg_flags & (MSG_CTRUNC | MSG_TRUNC))) {
		close_fds(cm);
		return -EBADMSG;
	}
	memcpy(fds, CMSG_DATA(cm), k * sizeof(int));
	return r;
}

ssize_t
p9emu_sock_recv_fd(int fd, void *buf, size_t n, int *ret_fd)
{
	return p9emu_sock_recv_fdv(fd, buf, n, ret_fd, 1);
}

int
p9emu_memfd(const char *name)
{
	const int fd = memfd_create(name, MFD_CLOEXEC);

	return fd < 0 ? -errno : fd;
}

int
p9emu_fd_write_all(int fd, const void *buf, size_t n)
{
	const uint8_t *p = buf;

	while (n > 0) {
		const ssize_t r = write(fd, p, n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -errno;
		p += r;
		n -= (size_t)r;
	}
	return 0;
}

int
p9emu_fd_pwrite_all(int fd, const void *buf, size_t n, off_t off)
{
	const uint8_t *p = buf;

	while (n > 0) {
		const ssize_t r = pwrite(fd, p, n, off);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -errno;
		p += r;
		n -= (size_t)r;
		off += r;
	}
	return 0;
}
