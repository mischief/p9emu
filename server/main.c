// SPDX-License-Identifier: ISC
/* p9emu server: holds the namespaces of the emulated processes. */
#include "u.h"
#include <signal.h>
#include "lib.h"
#include "dat.h"
#include "fns.h"

#include "lib/sock.h"
#include "server.h"

/* A server for an interpreter runs the interpreter's binaries. */
#ifdef P9EMU_GUEST_ARM64
#undef P9EMU_CPUTYPE
#define P9EMU_CPUTYPE "arm64"
#endif

char *argv0;

static void
usage(void)
{
	fprint(2, "usage: p9emu-server [-Ae] [-c bootfile] [-l lib] [-r root] [-S srvdir] [-s socket]\n");
	exit(2);
}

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

static char *bootfile;	/* host path of the plan9.ini-style boot file */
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

static void
onusr2(int sig)
{
	USED(sig);
}

static int termfd[2];
static char *termsock;	/* the server socket, once this server holds it */

static void
onterm(int sig)
{
	char c;

	c = sig;
	write(termfd[1], &c, 1);
}

/* SIGTERM, as from p9emu -k, or SIGINT: remove the sockets, then die of it. */
static void*
termproc(void *v)
{
	char c;

	USED(v);
	while(read(termfd[0], &c, 1) != 1)
		;
	if(termsock != nil)
		unlink(termsock);
	srvmirrorexit();
	signal(c, SIG_DFL);
	raise(c);
	_exit(1);
	return nil;
}

/* SIGUSR2 interrupts a blocked host call in a connection thread. */
static void
setupsig(void)
{
	struct sigaction sa;
	pthread_t t;

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = onusr2;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR2, &sa, nil);
	signal(SIGPIPE, SIG_IGN);
	if(pipe2(termfd, O_CLOEXEC) < 0 || pthread_create(&t, nil, termproc, nil) != 0)
		return;
	pthread_detach(t);
	sa.sa_handler = onterm;
	sigaction(SIGTERM, &sa, nil);
	sigaction(SIGINT, &sa, nil);
}

/* The installed share/p9emu, or the source tree's rc for a build-tree server. */
static char*
deflib(void)
{
	char *p;

	p = smprint("%s/bin/p9emuboot", P9EMU_LIB);
	if(access(p, F_OK) < 0 && access(P9EMU_SRCLIB "/bin/p9emuboot", F_OK) == 0){
		free(p);
		return P9EMU_SRCLIB;
	}
	free(p);
	return P9EMU_LIB;
}

static char *idlesock;

/* With -e: exit when no client has been connected for two seconds. */
static void*
idleproc(void *v)
{
	int quiet;

	USED(v);
	quiet = 0;
	for(;;){
		usleep(500*1000);
		quiet = connections() == 0 ? quiet+1 : 0;
		if(quiet >= 4){
			unlink(idlesock);
			srvmirrorexit();
			_exit(0);
		}
	}
	return nil;
}

static void
idlestart(char *sock)
{
	pthread_t t;

	idlesock = strdup(sock);
	if(pthread_create(&t, nil, idleproc, nil) != 0)
		sysfatal("idle thread");
	pthread_detach(t);
}

int
main(int argc, char **argv)
{
	char *lib, *root, *sock, *srvdir, *xdg, buf[108];
	int ch, lfd, idle;

	lib = nil;
	root = nil;
	sock = nil;
	idle = 0;
	srvdir = nil;
	while((ch = getopt(argc, argv, "Aec:l:r:S:s:")) != -1){
		switch(ch){
		case 'A':
			netany = 1;
			break;
		case 'c':
			bootfile = optarg;
			break;
		case 'e':
			idle = 1;
			break;
		case 'l':
			lib = optarg;
			break;
		case 'r':
			root = optarg;
			break;
		case 'S':
			srvdir = optarg;
			break;
		case 's':
			sock = optarg;
			break;
		default:
			usage();
		}
	}
	if(optind != argc)
		usage();
	if(sock == nil){
		if((ch = p9emu_sock_default(buf, sizeof buf)) < 0)
			sysfatal("server socket: %s", strerror(-ch));
		sock = buf;
	}
	if(lib == nil)
		lib = deflib();
	if(root == nil && (xdg = getenv("P9EMU_ROOT")) != nil && xdg[0] != 0)
		root = xdg;
	if(root == nil && (xdg = getenv("XDG_DATA_HOME")) != nil && xdg[0] == '/')
		root = smprint("%s/p9emu/root", xdg);
	if(root == nil)
		root = smprint("%s/.local/share/p9emu/root", getenv("HOME"));
	root = hostabs(root);
	lib = hostabs(lib);
	if(bootfile != nil)
		bootfile = hostabs(bootfile);

	eve = getuser();
	osinit();
	procinit0();
	printinit();
	/* Pipes as large as 9front's, which does not count CPUs for this. */
	chandevreset();
	chandevinit();
	quotefmtinstall();
	bootproc = up;
	setupsig();
	bootns(root, lib);
	/* A diskless server gets /srv/boot from the file server at boot. */
	if(!diskless)
		postboot(root);
	if(p9emu_sock_lock(sock) <= 0)
		sysfatal("a server runs on %s", sock);
	lfd = p9emu_sock_listen(sock);
	if(lfd < 0)
		sysfatal("listen %s: %s", sock, strerror(-lfd));
	termsock = strdup(sock);
	/* /srv on the host: -S, then P9EMU_SRVDIR, then next to the socket. */
	if(srvdir == nil)
		srvdir = getenv("P9EMU_SRVDIR");
	if(srvdir == nil)
		srvdir = smprint("%s.srv", sock);
	if(srvdir[0] != 0){
		srvmirrorinit(hostabs(srvdir));
		srvmirrorposted();
	}
	if(idle)
		idlestart(sock);
	serve(lfd);
	return 0;
}
