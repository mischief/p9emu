// SPDX-License-Identifier: ISC
/* p9emu server: holds the namespaces of the emulated processes. */
#include "u.h"
#include <signal.h>
#include "lib.h"
#include "dat.h"
#include "fns.h"

#include "lib/sock.h"
#include "server.h"

char *argv0;

static void
usage(void)
{
	fprint(2, "usage: p9emu-server [-A] [-l lib] [-r root] [-s socket]\n");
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
	char host[64];

	up->egrp = newegrp();
	bootset("user", getuser());
	if(gethostname(host, sizeof host) < 0)
		strcpy(host, "p9emu");
	host[sizeof host - 1] = 0;
	bootset("sysname", host);
	bootset("cputype", "amd64");
	bootset("objtype", "amd64");
	bootset("service", "terminal");
	bootset("rootdir", "/root");
	envfile("timezone", "/adm/timezone/local");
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
	mustbind("#e", "/env", MREPL|MCREATE);
	mustbind("#s", "/srv", MREPL|MCREATE);
	mustbind("#d", "/fd", MREPL);
	mustbind("#p", "/proc", MREPL);
	mustbind("/amd64/bin", "/bin", MREPL);
	mustbind("/rc/bin", "/bin", MAFTER);
	/* p9emu's own commands, such as p9emuboot. */
	r = smprint("#U%s/bin", lib);
	if(sysbind(r, "/bin", MAFTER) < 0)
		print("p9emu-server: no %s/bin: %s\n", lib, up->syserrstr);
	free(r);
	mustbind("#U", "/root", MREPL);
	/* As 9front's /lib/namespace: /tmp is the user's own. */
	r = smprint("#U%s/usr/%s", root, eve);
	mkdirq(r);
	free(r);
	r = smprint("#U%s/usr/%s/tmp", root, eve);
	mkdirq(r);
	if(sysbind(r, "/tmp", MREPL|MCREATE) < 0)
		print("p9emu-server: no %s: %s\n", r, up->syserrstr);
	free(r);
	mustbind("#I", "/net", MAFTER);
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

/* SIGUSR2 interrupts a blocked host call in a connection thread. */
static void
setupsig(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = onusr2;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR2, &sa, nil);
	signal(SIGPIPE, SIG_IGN);
}

int
main(int argc, char **argv)
{
	char *lib, *root, *sock, *xdg;
	int ch, lfd;

	lib = P9EMU_LIB;
	root = nil;
	sock = nil;
	while((ch = getopt(argc, argv, "Al:r:s:")) != -1){
		switch(ch){
		case 'A':
			netany = 1;
			break;
		case 'l':
			lib = optarg;
			break;
		case 'r':
			root = optarg;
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
	/* The client's default: $P9EMU_SOCK, then $XDG_RUNTIME_DIR/p9emu.sock. */
	if(sock == nil && (sock = getenv("P9EMU_SOCK")) != nil && sock[0] == 0)
		sock = nil;
	if(sock == nil){
		if((xdg = getenv("XDG_RUNTIME_DIR")) == nil || xdg[0] == 0){
			fprint(2, "p9emu-server: no socket: use -s, or set P9EMU_SOCK or XDG_RUNTIME_DIR\n");
			exit(1);
		}
		sock = smprint("%s/p9emu.sock", xdg);
	}
	if(root == nil && (xdg = getenv("XDG_DATA_HOME")) != nil && xdg[0] == '/')
		root = smprint("%s/p9emu/root", xdg);
	if(root == nil)
		root = smprint("%s/.local/share/p9emu/root", getenv("HOME"));
	root = hostabs(root);
	lib = hostabs(lib);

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
	postboot(root);
	lfd = p9emu_sock_listen(sock);
	if(lfd < 0)
		sysfatal("listen %s: %s", sock, strerror(-lfd));
	serve(lfd);
	return 0;
}
