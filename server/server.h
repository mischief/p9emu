// SPDX-License-Identifier: ISC
/* Server functions that drawterm's headers do not declare. */
#ifndef P9EMU_SERVER_H
#define P9EMU_SERVER_H

/* host.c */
char *getuser(void);

/* conn.c */
extern Proc *bootproc;
void serve(int lfd);

/*
 * Syscalls in drawterm's kern/sysfile.c. Each returns -1 on error, with
 * the message in up->syserrstr.
 */
int sysbind(char *old, char *new, int flag);
int syschdir(char *path);
int sysclose(int fd);
int syscreate(char *name, int mode, ulong perm);
int sysdup(int fd0, int fd1);
int sysfstat(int fd, uchar *buf, int n);
int sysfwstat(int fd, uchar *buf, int n);
int sysmount(int fd, int afd, char *new, int flag, char *spec);
int sysunmount(char *old, char *new);
int sysopen(char *name, int mode);
int syspipe(int *fd);
long syspread(int fd, void *buf, long n, vlong off);
long syspwrite(int fd, void *buf, long n, vlong off);
int sysremove(char *path);
vlong sysseek(int fd, vlong off, int whence);
int sysstat(char *name, uchar *buf, int n);
int syswstat(char *name, uchar *buf, int n);

/* Without a wrapper in sysfile.c: call inside waserror. */
long _sysfd2path(int fd, char *buf, uint nbuf);

#endif /* P9EMU_SERVER_H */
