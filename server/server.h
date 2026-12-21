// SPDX-License-Identifier: ISC
/* Server functions that drawterm's headers do not declare. */
#ifndef P9EMU_SERVER_H
#define P9EMU_SERVER_H

/* host.c */
char *getuser(void);
vlong hostnsec(void);
char *estrdup(char *s);
char *hostabs(char *path);

typedef struct Conn Conn;
typedef struct Wq Wq;

/* A wait message for a parent. */
struct Wq {
	Wq *next;
	char *msg;
};

/* A client connection: one Plan 9 process. Its Proc.arg points here. */
struct Conn {
	int fd;
	Egrp *egrp;

	/* The note socket, and its thread that reads interrupt requests. */
	int notefd;
	pthread_t notethr;
	int hasnotethr;
	pthread_t thr;	/* runs the requests */
	Lock notelk;
	int insyscall;	/* under notelk, with curseq and intrseq */
	ulong curseq;
	ulong intrseq;
	char *psstate;	/* syscall name while insyscall, for /proc status */
	char *early[5];	/* notes posted before the note socket, under notelk */
	int nearly;
	int notesent;	/* a note went out since the last reply */

	/* For devproc, under its lock. */
	Conn *tabnext;
	char *args;	/* quoted argv from exec */
	ulong noteid;
	uchar *in;
	uchar *out;
	Proc *proc;
	vlong start;	/* nsec at fork, for the wait message */
	char *exitmsg;	/* from exits; nil if the client did not call it */
	ulong utime;	/* ms of CPU time from exits */
	ulong stime;

	/* Under waitlk. */
	Conn *parent;	/* nil: nobody waits for this process */
	Conn *child;	/* children that will send a wait message */
	Conn *sib;	/* next child of the same parent */
	int nchild;
	Wq *wq;
	ulong cutime;	/* ms of CPU and real time of the children that exited */
	ulong cstime;
	ulong creal;
	Rendez waitr;
};

/* bootmnt.c */
void bootmntinit(int fd, char *root);
int sysmount9(int fd, int afd, char *new, int flag, char *spec);
char *bootspec(Mount *m);

/* RFNOMNT leaves these devices, as in 9front's sysrfork. */
#define nomntdevs "|decp"

/* conn.c */
extern Proc *bootproc;
void serve(int lfd);
void startconn(Conn *c);
Conn *newconn(int fd);
int syserr(void);

/* devenv.c */
extern Egrp *bootegrp;
Egrp *curegrp(void);
Egrp *newegrp(void);
void envset(Egrp *eg, char *name, char *val);

/* note.c */
int notestart(Conn *c, int fd);
void notestop(Conn *c);
void notebegin(Conn *c, ulong nr, ulong flags, ulong seq);
void noteend(Conn *c);
vlong rendezvous(uintptr tag, uintptr val, uchar *out, uint *outlen);
void *_sysrendezvous(void *tag, void *val);

/* devip-posix.c: 1 to listen on all addresses, else on loopback. */
extern int netany;

/* devproc.c */
void procadd(Conn *c);
void procdel(Conn *c);

/* proc.c */
vlong forkproc(Conn *c, ulong flag, int *ret_fd);
vlong execopen(char *name, uchar *buf, int *ret_fd);
int execcommit(Conn *c, char *name, char *args, char *e);
void setexits(Conn *c, char *msg, ulong utime, ulong stime);
vlong await(Conn *c, char *buf, long n);
void connexit(Conn *c);
int fdprint(Chan *c, int fd, char *s, int ns);

/*
 * Syscalls in sysfile.c. Each returns -1 on error, with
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
long syswrite(int fd, void *buf, long n);

/* Without a wrapper in sysfile.c: call inside waserror. */
long _sysfd2path(int fd, char *buf, uint nbuf);

#endif /* P9EMU_SERVER_H */
