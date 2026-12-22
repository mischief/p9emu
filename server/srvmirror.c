// SPDX-License-Identifier: ISC
/*
 * Mirror /srv to host unix sockets, for plan9port's 9p and 9pfuse and
 * Linux v9fs. Each connection gets a p9emu client that mounts the
 * service and runs exportfs, so the mount driver keeps clients apart.
 */
#include "u.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include "lib.h"
#include "dat.h"
#include "fns.h"

#include "lib/sock.h"
#include "server.h"

typedef struct Mirror Mirror;
struct Mirror
{
	char	*name;
	char	*path;
	int	fd;
	Mirror	*next;
};

static pthread_mutex_t mirrorlk = PTHREAD_MUTEX_INITIALIZER;
static Mirror *mirrors;
static char *mirrordir;
static char *mirrorsock;
static char *client;

/* p9emu: next to this binary, or in the build tree, or on $PATH. */
static char*
clientpath(void)
{
	static char *rel[] = {"p9emu", "../src/p9emu"};
	static char buf[4096];
	char *slash;
	int i, n;

	n = readlink("/proc/self/exe", buf, sizeof buf - 64);
	if(n <= 0)
		return "p9emu";
	buf[n] = 0;
	if((slash = strrchr(buf, '/')) == nil)
		return "p9emu";
	for(i = 0; i < nelem(rel); i++){
		snprint(slash+1, sizeof buf - 64 - (slash - buf), "%s", rel[i]);
		if(access(buf, X_OK) == 0)
			return buf;
	}
	return "p9emu";
}

/* The server exits: remove the sockets, and the directory if it is empty. */
void
srvmirrorexit(void)
{
	Mirror *m;

	if(mirrordir == nil)
		return;
	pthread_mutex_lock(&mirrorlk);
	for(m = mirrors; m != nil; m = m->next)
		unlink(m->path);
	pthread_mutex_unlock(&mirrorlk);
	rmdir(mirrordir);
}

/* Mirror the services of the root /srv into dir. */
void
srvmirrorinit(char *dir, char *sock)
{
	if(mkdir(dir, 0700) < 0 && errno != EEXIST)
		sysfatal("mkdir %s: %r", dir);
	mirrordir = dir;
	mirrorsock = sock;
	client = clientpath();
}

/* rc's quoting: 'it''s'. */
static char*
rcquote(char *s)
{
	char *q, *p;

	q = malloc(2*strlen(s) + 3);
	if(q == nil)
		return nil;
	p = q;
	*p++ = '\'';
	for(; *s != 0; s++){
		if(*s == '\'')
			*p++ = '\'';
		*p++ = *s;
	}
	*p++ = '\'';
	*p = 0;
	return q;
}

/* Start the exportfs client on fd, in a grandchild that init reaps. */
static void
serveconn(int fd, char *cmd)
{
	char *argv[7];
	pid_t pid;
	int st;

	argv[0] = client;
	argv[1] = "-s";
	argv[2] = mirrorsock;
	argv[3] = "rc";
	argv[4] = "-c";
	argv[5] = cmd;
	argv[6] = nil;
	pid = fork();
	if(pid == 0){
		if(fork() != 0)
			_exit(0);
		setsid();
		dup2(fd, 0);
		dup2(fd, 1);
		close_range(3, ~0U, 0);
		execvp(argv[0], argv);
		_exit(127);
	}
	if(pid > 0)
		while(waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
}

static void*
mirrorproc(void *a)
{
	Mirror *m;
	char *q, *cmd;
	int fd;

	m = a;
	q = rcquote(m->name);
	cmd = q != nil ? smprint("rfork n; mount /srv/%s /mnt && exec exportfs -r /mnt", q) : nil;
	free(q);
	while(cmd != nil && (fd = p9emu_sock_accept(m->fd)) >= 0){
		serveconn(fd, cmd);
		close(fd);
	}
	free(cmd);
	close(m->fd);
	free(m->name);
	free(m->path);
	free(m);
	return nil;
}

/* Take m off the list. Returns 0 if another call took it. */
static int
unlist(Mirror *m)
{
	Mirror **l;
	int r;

	r = 0;
	pthread_mutex_lock(&mirrorlk);
	for(l = &mirrors; *l != nil; l = &(*l)->next)
		if(*l == m){
			*l = m->next;
			r = 1;
			break;
		}
	pthread_mutex_unlock(&mirrorlk);
	return r;
}

/* A service was posted in the root /srv. */
void
srvmirroradd(char *name)
{
	pthread_attr_t attr;
	pthread_t t;
	Mirror *m;

	if(mirrordir == nil)
		return;
	m = mallocz(sizeof *m, 1);
	if(m == nil)
		return;
	m->name = strdup(name);
	m->path = smprint("%s/%s", mirrordir, name);
	if(m->name == nil || m->path == nil || (m->fd = p9emu_sock_listen_stream(m->path)) < 0){
		free(m->name);
		free(m->path);
		free(m);
		return;
	}
	chmod(m->path, 0600);
	pthread_mutex_lock(&mirrorlk);
	m->next = mirrors;
	mirrors = m;
	pthread_mutex_unlock(&mirrorlk);
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	if(pthread_create(&t, &attr, mirrorproc, m) != 0){
		unlist(m);
		close(m->fd);
		free(m->name);
		free(m->path);
		free(m);
	}
	pthread_attr_destroy(&attr);
}

/* A service left the root /srv. Its thread ends and frees it. */
void
srvmirrordel(char *name)
{
	Mirror *m;

	if(mirrordir == nil)
		return;
	pthread_mutex_lock(&mirrorlk);
	for(m = mirrors; m != nil; m = m->next)
		if(strcmp(m->name, name) == 0)
			break;
	pthread_mutex_unlock(&mirrorlk);
	if(m != nil && unlist(m)){
		unlink(m->path);
		p9emu_sock_shutdown(m->fd);
	}
}
