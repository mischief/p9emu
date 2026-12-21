/*
 * The server and the drawterm libraries call sysopen(name, mode) and the
 * like. Each wrapper calls the 9front syscall in sysfile.c with its
 * arguments as a va_list, and returns -1 with up->syserrstr on error.
 */
#include	"u.h"
#include	"lib.h"
#include	"dat.h"
#include	"fns.h"
#include	"error.h"

static uintptr
call(uintptr (*f)(va_list), ...)
{
	va_list list;
	uintptr r;

	va_start(list, f);
	r = f(list);
	va_end(list);
	return r;
}

static void
starterror(void)
{
	assert(up->nerrlab == 0);
}

static void
enderror(void)
{
	assert(up->nerrlab == 1);
	poperror();
}

static void
_syserror(void)
{
	char *p;

	p = up->syserrstr;
	up->syserrstr = up->errstr;
	up->errstr = p;
}

/* Run a syscall; on error, return fail with the message in syserrstr. */
#define SYSCALL(fail, ...) do {		\
	uintptr r;			\
	starterror();			\
	if(waserror()){			\
		_syserror();		\
		return fail;		\
	}				\
	r = call(__VA_ARGS__);		\
	enderror();			\
	return r;			\
} while(0)

int
sysbind(char *old, char *new, int flag)
{
	SYSCALL(-1, ksysbind, old, new, flag);
}

int
syschdir(char *path)
{
	SYSCALL(-1, ksyschdir, path);
}

int
sysclose(int fd)
{
	SYSCALL(-1, ksysclose, fd);
}

int
syscreate(char *name, int mode, ulong perm)
{
	SYSCALL(-1, ksyscreate, name, mode, (int)perm);
}

int
sysdup(int fd0, int fd1)
{
	SYSCALL(-1, ksysdup, fd0, fd1);
}

int
sysfstat(int fd, uchar *buf, int n)
{
	SYSCALL(-1, ksysfstat, fd, buf, (uint)n);
}

int
sysfwstat(int fd, uchar *buf, int n)
{
	SYSCALL(-1, ksysfwstat, fd, buf, (uint)n);
}

int
sysmount(int fd, int afd, char *new, int flag, char *spec)
{
	SYSCALL(-1, ksysmount, fd, afd, new, flag, spec);
}

int
sysunmount(char *old, char *new)
{
	SYSCALL(-1, ksysunmount, old, new);
}

int
sysopen(char *name, int mode)
{
	SYSCALL(-1, ksysopen, name, (ulong)mode);
}

int
syspipe(int *fd)
{
	SYSCALL(-1, ksyspipe, fd);
}

long
syspread(int fd, void *buf, long n, vlong off)
{
	SYSCALL(-1, ksyspread, fd, buf, n, off);
}

long
syspwrite(int fd, void *buf, long n, vlong off)
{
	SYSCALL(-1, ksyspwrite, fd, buf, n, off);
}

long
sysread(int fd, void *buf, long n)
{
	SYSCALL(-1, ksys_read, fd, buf, n);
}

long
syswrite(int fd, void *buf, long n)
{
	SYSCALL(-1, ksys_write, fd, buf, n);
}

int
sysfauth(int fd, char *aname)
{
	SYSCALL(-1, ksysfauth, fd, aname);
}

int
sysremove(char *path)
{
	SYSCALL(-1, ksysremove, path);
}

vlong
sysseek(int fd, vlong off, int whence)
{
	vlong ret;

	starterror();
	if(waserror()){
		_syserror();
		return -1;
	}
	call(ksysseek, &ret, fd, off, whence);
	enderror();
	return ret;
}

int
sysstat(char *name, uchar *buf, int n)
{
	SYSCALL(-1, ksysstat, name, buf, (uint)n);
}

int
syswstat(char *name, uchar *buf, int n)
{
	SYSCALL(-1, ksyswstat, name, buf, (uint)n);
}

ulong
sysiounit(int fd)
{
	Chan *c;
	ulong m;

	starterror();
	if(waserror()){
		_syserror();
		return (ulong)-1;
	}
	c = fdtochan(fd, -1, 0, 0);
	m = c->iounit;
	enderror();
	return m;
}

/* No wrapper: call inside waserror. */
long
_sysfd2path(int fd, char *buf, uint nbuf)
{
	return call(ksysfd2path, fd, buf, nbuf);
}

void
werrstr(char *f, ...)
{
	char buf[ERRMAX];
	va_list arg;

	va_start(arg, f);
	vsnprint(buf, sizeof buf, f, arg);
	va_end(arg);

	if(up->nerrlab)
		strecpy(up->errstr, up->errstr+ERRMAX, buf);
	else
		strecpy(up->syserrstr, up->syserrstr+ERRMAX, buf);
}

int
__errfmt(Fmt *fmt)
{
	if(up->nerrlab)
		return fmtstrcpy(fmt, up->errstr);
	else
		return fmtstrcpy(fmt, up->syserrstr);
}

int
errstr(char *buf, uint n)
{
	char tmp[ERRMAX];
	char *p;

	p = up->nerrlab ? up->errstr : up->syserrstr;
	memmove(tmp, p, ERRMAX);
	utfecpy(p, p+ERRMAX, buf);
	utfecpy(buf, buf+n, tmp);
	return strlen(buf);
}

int
rerrstr(char *buf, uint n)
{
	char *p;

	p = up->nerrlab ? up->errstr : up->syserrstr;
	utfecpy(buf, buf+n, p);
	return strlen(buf);
}

void*
_sysrendezvous(void* arg0, void* arg1)
{
	void *tag, *val;
	Proc *p, **l;

	tag = arg0;
	l = &REND(up->rgrp, (uintptr)tag);
	up->rendval = (void*)~0;

	lock(up->rgrp);
	for(p = *l; p; p = p->rendhash) {
		if(p->rendtag == tag) {
			*l = p->rendhash;
			val = p->rendval;
			p->rendval = arg1;

			while(p->mach != 0)
				;
			procwakeup(p);
			unlock(up->rgrp);
			return val;
		}
		l = &p->rendhash;
	}

	/* Going to sleep here */
	up->rendtag = tag;
	up->rendval = arg1;
	up->rendhash = *l;
	*l = up;
	up->state = Rendezvous;
	unlock(up->rgrp);

	procsleep();

	return up->rendval;
}

void*
sysrendezvous(void *tag, void *val)
{
	void *n;

	starterror();
	if(waserror()){
		_syserror();
		return (void*)~0;
	}
	n = _sysrendezvous(tag, val);
	enderror();
	return n;
}

int
sysgetpid(void)
{
	return up->pid;
}
