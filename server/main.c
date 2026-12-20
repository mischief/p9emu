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
	fprint(2, "usage: p9emu-server [-r root] -s socket\n");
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
	envset(bootegrp, name, buf);
}

/* The variables that 9front's boot and termrc set. */
static void
bootenv(void)
{
	char host[64];

	bootegrp = newegrp();
	envset(bootegrp, "user", getuser());
	if(gethostname(host, sizeof host) < 0)
		strcpy(host, "p9emu");
	host[sizeof host - 1] = 0;
	envset(bootegrp, "sysname", host);
	envset(bootegrp, "cputype", "amd64");
	envset(bootegrp, "objtype", "amd64");
	envset(bootegrp, "service", "terminal");
	envset(bootegrp, "rootdir", "/root");
	envfile("timezone", "/adm/timezone/local");
}

static void
bootns(char *root)
{
	char *r;

	r = smprint("#U%s", root);
	mustbind(r, "/", MREPL);
	free(r);
	mustbind("#c", "/dev", MBEFORE);
	mustbind("#e", "/env", MREPL|MCREATE);
	mustbind("#s", "/srv", MREPL|MCREATE);
	mustbind("#d", "/fd", MREPL);
	mustbind("#p", "/proc", MREPL);
	mustbind("/amd64/bin", "/bin", MREPL);
	mustbind("/rc/bin", "/bin", MAFTER);
	mustbind("#U", "/root", MREPL);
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
	char *root, *sock;
	int ch, lfd;

	root = nil;
	sock = nil;
	while((ch = getopt(argc, argv, "r:s:")) != -1){
		switch(ch){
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
	if(sock == nil || optind != argc)
		usage();
	if(root == nil)
		root = smprint("%s/.local/share/p9emu/root", getenv("HOME"));

	eve = getuser();
	osinit();
	procinit0();
	printinit();
	chandevreset();
	chandevinit();
	quotefmtinstall();
	bootproc = up;
	setupsig();
	bootns(root);
	lfd = p9emu_sock_listen(sock);
	if(lfd < 0)
		sysfatal("listen %s: %s", sock, strerror(-lfd));
	serve(lfd);
	return 0;
}
