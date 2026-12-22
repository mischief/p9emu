// SPDX-License-Identifier: ISC
/* strlcpy for glibc before 2.38. */
#include <stddef.h>
#include <string.h>

#include "banned.h"

size_t
strlcpy(char *dst, const char *src, size_t size)
{
	const size_t n = strlen(src);

	if (size > 0) {
		const size_t k = n < size ? n : size - 1;
		memcpy(dst, src, k);
		dst[k] = '\0';
	}
	return n;
}
