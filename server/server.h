// SPDX-License-Identifier: ISC
/* Server functions that drawterm's headers do not declare. */
#ifndef P9EMU_SERVER_H
#define P9EMU_SERVER_H

/* host.c */
char *getuser(void);
vlong hostnsec(void);
uvlong hostticks(void);
char *estrdup(char *s);
char *hostabs(char *path);

typedef struct Conn Conn;

/* A client connection: one Plan 9 process. Its Proc.arg points here. */
struct Conn {
	int fd;

	/* The note socket. The note loop reads its interrupt requests. */
	int notefd;
	int notewatched;	/* in the note loop's epoll set */
	int noteunwatched;	/* the note loop let go of it, under noteloop.lk */
	pthread_t thr;	/* runs the requests */
	Lock notelk;
	int insyscall;	/* under notelk, with curseq and intrseq */
	int nointr;	/* under notelk: Broken, its groups closed */
	ulong curseq;
	ulong intrseq;
	char *psstate;	/* syscall name while insyscall, for /proc status */
	char *early[5];	/* notes posted before the note socket, under notelk */
	int nearly;
	int notesent;	/* a note went out since the last reply */
	int notestopping;	/* notestop runs: the note thread must not interrupt */
	int clientgone;	/* the note socket closed: requests are interrupted */
	int intrpend;	/* a ctl interrupt that no sleep has taken yet */
	int stopsent;	/* a ctl message went to the client since the last reply */

	/* The ctl messages stop and start, under the devproc lock. */
	int procctl;	/* PCstop, PCtrace or PCtracesys */
	int stopped;	/* at a stop point, until start */
	int stopkill;	/* a kill note ends the stop */
	Conn *pdbg;	/* the process that waits for this one to stop */
	int dbgdone;	/* for the waiter: the process stopped or ended */
	Rendez stopr;	/* the stopped process sleeps here */
	Rendez dbgr;	/* the waiter sleeps here */

	/* Other ctl state, copied by fork as 9front does. */
	int hang;	/* stop after exec */
	int basepri;
	int fixedpri;
	int wired;	/* the CPU, or -1 */
	int noswap;
	int privatemem;
	int trace;

	/* For acid: the image, memory and registers of the client. */
	int hostpid;	/* Linux pid of the client */
	Chan *text;	/* the image, for /proc/n/text */
	Chan *ntext;	/* the image of an exec that has not committed */
	uchar hdr[40];	/* a.out header of text, for /proc/n/segment */
	uchar nhdr[40];
	uvlong sysureg;	/* client address of its Ureg at the last syscall */
	uchar *membuf;	/* the data of PWRITEMEM */
	ulong nmembuf;
	int sysureglen;
	uvlong profaddr;	/* client address of its profile counts and size */
	char *syscalltrace;	/* /proc/n/syscall, under tablk */
	uchar *dbgregs;	/* while stopped: the Ureg, then the FP state */
	int ureglen;
	int fplen;
	int regsdirty;	/* the stop reply gives the client new registers */
	int broken;	/* 1 while Broken, 2 after kill */
	int waitsent;	/* the parent has the wait message */

	/* /proc/n/note pops the client's queue, under poplk. */
	pthread_mutex_t poplk;
	pthread_cond_t popcond;
	int ref;	/* readers that hold c after tablk */
	int popgone;	/* client gone: a pop returns no note */
	uint32_t popnext;
	int popbusy;	/* a pop query is out */
	uint32_t popid;
	int popready;
	int poplen;
	char popmsg[ERRMAX];

	/* For devproc, under its lock. */
	Conn *tabnext;
	uchar *in;
	uchar *out;
	Proc *proc;
	char *exitmsg;	/* from exits; nil if the client did not call it */
};

/* boot.c */
extern char *bootfile;
void boot(char *root, char *lib);

/* bootmnt.c */
void bootmntinit(int fd, char *root);
int sysmount9(int fd, int afd, char *new, int flag, char *spec);
char *bootspec(Mount *m);

/* RFNOMNT leaves these devices, as in 9front's sysrfork. */
#define nomntdevs "|decp"

/* proc.c */
extern Proc *bootproc;
ulong msnow(void);
int syserr(void);

/* conn.c */
void serve(int lfd);
void startconn(Conn *c);
Conn *newconn(int fd);
int connections(void);

/* note.c */
void procinterrupt(Proc *p);
void notebegin(Conn *c, ulong nr, ulong flags, ulong seq);
void ctlinterrupt(Conn *c, int on);
void settext(Conn *c);

/*
 * The transport, such as notesock.c: deliver a note or a ctl message to
 * the process, and interrupt its request. Call conninterrupt with notelk.
 */
int connnote(Conn *c, Proc *p, char *msg, int flag);
void ctlsend(Conn *c, char *msg);
void conninterrupt(Conn *c);
int notestart(Conn *c, int fd);
void notestop(Conn *c);
int notepop(Conn *c, char *msg, int n);
void connhold(Conn *c);
void connrelease(Conn *c);
void connwaitrefs(Conn *c);
char *waitpop(Proc *p, int *none);
int waitcount(Proc *p);

/* The stop points of a request, for the ctl messages stop and start. */
enum {
	PCstop = 1,
	PCtrace,
	PCtracesys,
};
vlong brokenreq(Conn*, uvlong ureglen, uvlong fplen, char *d, char *e);
void unbreak(Conn*);
void exitwait(Conn*);
vlong stopreq(Conn *c, uvlong ureglen, uvlong fplen, uvlong tracelen, int entry, char *d, char *e, uchar *out, uint *outlen);
void noteend(Conn *c);
vlong rendezvous(uintptr tag, uintptr val, uchar *out, uint *outlen);
void *_sysrendezvous(void *tag, void *val);

/* devip-posix.c: 1 to listen on all addresses, else on loopback. */
extern int netany;

/* devproc.c */
void procadd(Conn *c);
void procdel(Conn *c);

/* proc.c */
vlong forkchild(Conn *c, Conn *nc, ulong flag);
int rforkgroups(ulong flag);
Proc *newbootchild(Conn *c);
vlong execread(char *name, uchar *buf, int (*put)(void*, uchar*, long), void *arg);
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
int sysfauth(int fd, char *aname);
vlong sysseek(int fd, vlong off, int whence);
int sysstat(char *name, uchar *buf, int n);
int syswstat(char *name, uchar *buf, int n);
long syswrite(int fd, void *buf, long n);

/* Without a wrapper in sysfile.c: call inside waserror. */
long _sysfd2path(int fd, char *buf, uint nbuf);

#endif /* P9EMU_SERVER_H */
