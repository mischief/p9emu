// SPDX-License-Identifier: ISC
/* p9emu server: holds the namespaces of the emulated processes. */
#include "u.h"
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
static void
bootns(char *root)
{
	char *r;

	r = smprint("#U%s", root);
	mustbind(r, "/", MREPL);
	free(r);
	mustbind("#c", "/dev", MBEFORE);
	mustbind("#e", "/env", MREPL|MCREATE);
	mustbind("/amd64/bin", "/bin", MREPL);
	mustbind("/rc/bin", "/bin", MAFTER);
	mustbind("#U", "/root", MREPL);
	if(syschdir("/") < 0)
		panic("chdir /: %s", up->syserrstr);
	cclose(up->slash);
	up->slash = cclone(up->dot);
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
	bootns(root);
	lfd = p9emu_sock_listen(sock);
	if(lfd < 0)
		sysfatal("listen %s: %s", sock, strerror(-lfd));
	serve(lfd);
	return 0;
}
