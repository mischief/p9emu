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
	fprint(2, "usage: p9emu-server [-Ae] [-c bootfile] [-l lib] [-r root] [-S srvdir] [-s socket]\n");
	exit(2);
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

	setupsig();
	boot(root, lib);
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
