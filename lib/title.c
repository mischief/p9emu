// SPDX-License-Identifier: ISC
/*
 * The host process title, "p9emu: prog args". Linux shows the bytes at the
 * original argv, so the title overwrites them. The environment strings
 * move to the heap, and the title can use their space too.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <unistd.h>

#include "lib/p9emu.h"
#include "banned.h"

extern char **environ;

static char *area;
static size_t area_len;

/*
 * Fields 48 to 51 of /proc/self/stat, counted from 1: arg_start, arg_end,
 * env_start, env_end. The comm field can hold spaces, so the count starts
 * after its closing parenthesis.
 */
static int
read_areas(uint64_t v[4])
{
	static char buf[1024];
	const int fd = open("/proc/self/stat", O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -1;
	const ssize_t n = read(fd, buf, sizeof(buf) - 1);
	(void)close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	char *p = strrchr(buf, ')');
	if (p == NULL)
		return -1;
	int field = 2;
	char *save = NULL;
	for (char *t = strtok_r(p + 1, " \n", &save); t != NULL;
	     t = strtok_r(NULL, " \n", &save)) {
		if (++field >= 48 && field <= 51)
			v[field - 48] = strtoull(t, NULL, 10);
		if (field == 51)
			return 0;
	}
	return -1;
}

/* Copy the environment to the heap, so its old space can hold the title. */
static int
move_environ(void)
{
	size_t n = 0;

	while (environ[n] != NULL)
		n++;
	char **ne = calloc(n + 1, sizeof(*ne));
	if (ne == NULL)
		return -1;
	for (size_t i = 0; i < n; i++)
		if ((ne[i] = strdup(environ[i])) == NULL)
			return -1;
	environ = ne;
	return 0;
}

void
p9emu_title_init(void)
{
	uint64_t v[4];

	if (read_areas(v) < 0 || v[1] <= v[0])
		return;
	area = (char *)v[0];
	area_len = v[1] - v[0];
	/* Take the environment space only when it follows argv. */
	if (v[2] == v[1] && v[3] > v[2] && move_environ() == 0)
		area_len = v[3] - v[0];
}

/* Append s to the title at k. */
static size_t
put(size_t k, const char *s)
{
	for (; *s != '\0' && k + 1 < area_len; s++)
		area[k++] = *s;
	return k;
}

void
p9emu_title_set(char *const *argv)
{
	size_t k = 0;

	if (area == NULL || area_len < 2)
		return;
	k = put(k, "p9emu: ");
	for (size_t i = 0; argv[i] != NULL && k + 1 < area_len; i++) {
		if (i > 0)
			area[k++] = ' ';
		k = put(k, argv[i]);
	}
	memset(area + k, 0, area_len - k);
}

/* A title from one string, as /proc/n/args gives it. */
void
p9emu_title_set_str(const char *s)
{
	if (area == NULL || area_len < 2)
		return;
	const size_t k = put(put(0, "p9emu: "), s);
	memset(area + k, 0, area_len - k);
}
