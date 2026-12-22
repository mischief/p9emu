// SPDX-License-Identifier: ISC
/* Unix socket helpers for the client and the server. Return -errno on error. */
#ifndef P9EMU_SOCK_H
#define P9EMU_SOCK_H

#include <stddef.h>
#include <sys/types.h>

int p9emu_sock_default(char *buf, size_t n);
int p9emu_sock_lock(const char *path);
int p9emu_sock_owner(const char *path);
int p9emu_sock_listen(const char *path);
int p9emu_sock_listen_stream(const char *path);
int p9emu_sock_shutdown(int lfd);
int p9emu_sock_accept(int lfd);
int p9emu_sock_connect(const char *path);
int p9emu_sock_pair(int *ret_fds);

/* The pid of the process at the other end of a connection. */
int p9emu_sock_peer_pid(int fd);

/* One message each. recv returns 0 when the peer has closed. */
ssize_t p9emu_sock_recv(int fd, void *buf, size_t n);
int p9emu_sock_send(int fd, const void *buf, size_t n);

/* A message with exactly nfds fds. The received fds are close-on-exec. */
int p9emu_sock_send_fds(int fd, const void *buf, size_t n, const int *fds,
                        unsigned nfds);
ssize_t p9emu_sock_recv_fds(int fd, void *buf, size_t n, int *fds,
                            unsigned nfds);

/* A message with at most maxfds fds. Entries with no fd are -1. */
ssize_t p9emu_sock_recv_fdv(int fd, void *buf, size_t n, int *fds,
                            unsigned maxfds);
/* A message with at most one fd. *ret_fd is -1 if there was none. */
ssize_t p9emu_sock_recv_fd(int fd, void *buf, size_t n, int *ret_fd);

/* A close-on-exec memfd, and a write of all n bytes to an fd. */
int p9emu_memfd(const char *name);
int p9emu_fd_write_all(int fd, const void *buf, size_t n);
int p9emu_fd_pwrite_all(int fd, const void *buf, size_t n, off_t off);

#endif /* P9EMU_SOCK_H */
