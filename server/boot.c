// SPDX-License-Identifier: ISC
/*
 * Boot: start the kernel, then build the namespace and environment that
 * new processes copy, as 9front's bootrc and termrc do.
 */
#include "u.h"
#include "lib.h"
#include "dat.h"
#include "fns.h"

#include "server.h"

/* A server for an interpreter runs the interpreter's binaries. */
#ifdef P9EMU_GUEST_ARM64
#undef P9EMU_CPUTYPE
#define P9EMU_CPUTYPE "arm64"
#endif

static void
mustbind(char *new, char *old, int flag)
{
	if(sysbind(new, old, flag) < 0)
		panic("bind %s %s: %s", new, old, up->syserrstr);
}

/*
 * The boot namespace. Every new client process starts with a copy.
 * TODO: build it with newns and /lib/namespace instead.
 */
/* Set a variable in the boot process's environment. */
static void
bootset(char *name, char *val)
{
	if(waserror())
		panic("bootenv %s: %s", name, up->errstr);
	ksetenv(name, val, 0);
	poperror();
}

char *bootfile;	/* host path of the plan9.ini-style boot file */
static int diskless;	/* bootargs names tcp or tls: the root comes from fs */

/* Set the name=value lines of the boot file, as 9front reads plan9.ini. */
static void
bootfileenv(void)
{
	char *buf, *p, *e, *nl, *eq;
	long n;
	int fd;

	if(bootfile == nil)
		return;
	p = smprint("#U%s", bootfile);
	fd = sysopen(p, OREAD);
	if(fd < 0)
		panic("boot file %s: %s", bootfile, up->syserrstr);
	free(p);
	buf = smalloc(65536);
	n = syspread(fd, buf, 65535, 0);
	sysclose(fd);
	if(n < 0)
		panic("boot file %s: %s", bootfile, up->syserrstr);
	buf[n] = 0;
	for(p = buf; *p != 0; p = nl){
		if((nl = strchr(p, '\n')) != nil)
			*nl++ = 0;
		else
			nl = p + strlen(p);
		if((e = strchr(p, '\r')) != nil)
			*e = 0;
		while(*p == ' ' || *p == '\t')
			p++;
		if(*p == 0 || *p == '#' || *p == '[' || (eq = strchr(p, '=')) == nil)
			continue;
		*eq++ = 0;
		bootset(p, eq);
		if(strcmp(p, "bootargs") == 0)
			diskless = strncmp(eq, "tcp", 3) == 0 || strncmp(eq, "tls", 3) == 0;
	}
	free(buf);
}

/* Copy a file into the boot environment, if it exists. */
static void
envfile(char *name, char *path)
{
	static char buf[8192];
	long n;
	int fd;

	fd = sysopen(path, OREAD);
	if(fd < 0)
		return;
	n = syspread(fd, buf, sizeof buf - 1, 0);
	sysclose(fd);
	if(n < 0)
		return;
	buf[n] = 0;
	bootset(name, buf);
}

/* The variables that 9front's boot and termrc set. */
static void
bootenv(void)
{
	char host[64], *home;

	up->egrp = newegrp();
	bootset("user", getuser());
	/* As 9front's newns. The server makes the directory, for /tmp. */
	home = smprint("/usr/%s", getuser());
	bootset("home", home);
	free(home);
	if(gethostname(host, sizeof host) < 0)
		strcpy(host, "p9emu");
	host[sizeof host - 1] = 0;
	bootset("sysname", host);
	bootset("cputype", P9EMU_CPUTYPE);
	bootset("objtype", P9EMU_CPUTYPE);
	bootset("service", "terminal");
	bootset("rootdir", "/root");
	envfile("timezone", "/adm/timezone/local");
	bootfileenv();
}

int exportfs(int fd);

/* Serve the host root over 9P, in an empty namespace with the root at /. */
static void
bootsrvproc(void *a)
{
	Chan *c;
	char *r;

	r = a;
	closepgrp(up->pgrp);
	up->pgrp = newpgrp();
	c = namec(r + strlen(r) + 1, Atodir, 0, 0);
	cclose(up->slash);
	up->slash = c;
	cclose(up->dot);
	up->dot = cclone(c);
	exportfs(atoi(r));
}

/* /srv/boot: the root file system, as 9front's bootrc posts it. */
static void
postboot(char *root)
{
	static char arg[512];
	int p[2], fd;
	char *s;

	if(syspipe(p) < 0)
		panic("pipe: %s", up->syserrstr);
	fd = syscreate("#s/boot", OWRITE, 0666);
	if(fd < 0)
		panic("create #s/boot: %s", up->syserrstr);
	s = smprint("%d", p[0]);
	if(syspwrite(fd, s, strlen(s), -1) < 0)
		panic("post #s/boot: %s", up->syserrstr);
	free(s);
	sysclose(fd);
	bootmntinit(p[0], root);
	sysclose(p[0]);
	/* fd number, then the root path. The fd group is shared with kproc. */
	snprint(arg, sizeof arg, "%d", p[1]);
	snprint(arg + strlen(arg) + 1, sizeof arg - strlen(arg) - 1, "#U%s", root);
	kproc("bootsrv", bootsrvproc, arg);
}

/* Make a directory if it is not there. */
static void
mkdirq(char *path)
{
	int fd;

	fd = syscreate(path, OREAD|OEXCL, DMDIR|0775);
	if(fd >= 0)
		sysclose(fd);
}

static void
bootns(char *root, char *lib)
{
	char *r;

	/* As 9front: #/ has the mount points, and the root tree goes after it. */
	r = smprint("#U%s", root);
	mustbind(r, "/", MAFTER);
	free(r);
	r = smprint("#U%s/rc", root);
	mustbind(r, "/rc", MREPL);
	free(r);
	mustbind("#c", "/dev", MBEFORE);
	/* As bootrc: factotum finds #¤/caphash in /dev. */
	mustbind("#¤", "/dev", MAFTER);
	/*
	 * As 9front's screenrc: draw and mouse, if the server can open a
	 * window. Without one, a cpu session finds drawterm's in /mnt/term.
	 */
	if(getenv("DISPLAY") != nil || getenv("WAYLAND_DISPLAY") != nil || getenv("SDL_VIDEODRIVER") != nil){
		mustbind("#i", "/dev", MAFTER);
		mustbind("#m", "/dev", MAFTER);
	}
	mustbind("#e", "/env", MREPL|MCREATE);
	mustbind("#s", "/srv", MREPL|MCREATE);
	mustbind("#d", "/fd", MREPL);
	mustbind("#p", "/proc", MREPL);
	mustbind("#σ", "/shr", MREPL);
	mustbind("/" P9EMU_CPUTYPE "/bin", "/bin", MREPL);
	mustbind("/rc/bin", "/bin", MAFTER);
	/* p9emu's own commands, such as p9emuboot. */
	r = smprint("#U%s/bin", lib);
	if(sysbind(r, "/bin", MAFTER) < 0)
		print("p9emu-server: no %s/bin: %s\n", lib, up->syserrstr);
	free(r);
	/* As 9front: /root is the root tree. The host's files are in /mnt/term. */
	r = smprint("#U%s", root);
	mustbind(r, "/root", MREPL);
	free(r);
	mustbind("#U", "/mnt/term", MREPL);
	/* As 9front's /lib/namespace: /tmp is the user's own. */
	r = smprint("#U%s/usr/%s", root, eve);
	mkdirq(r);
	free(r);
	r = smprint("#U%s/usr/%s/tmp", root, eve);
	mkdirq(r);
	if(sysbind(r, "/tmp", MREPL|MCREATE) < 0)
		print("p9emu-server: no %s: %s\n", r, up->syserrstr);
	free(r);
	mustbind("#Ics", "/net", MAFTER);
	mustbind("#a", "/net", MAFTER);
	if(syschdir("/") < 0)
		panic("chdir /: %s", up->syserrstr);
	cclose(up->slash);
	up->slash = cclone(up->dot);
	bootenv();
}

/*
 * Start the kernel in this thread, which becomes bootproc. root is the
 * host path of the 9front root, and lib the host path of p9emu's rc.
 */
void
boot(char *root, char *lib)
{
	eve = getuser();
	osinit();
	procinit0();
	printinit();
	chandevreset();
	chandevinit();
	quotefmtinstall();
	bootproc = up;
	bootns(root, lib);
	/* A diskless server gets /srv/boot from the file server at boot. */
	if(!diskless)
		postboot(root);
}
