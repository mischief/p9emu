/* SPDX-License-Identifier: ISC */
#ifndef P9EMU_USEFUL_H
#define P9EMU_USEFUL_H

/*
 * ASSERT_RETURN: check a caller's argument at a public function.
 * It is always active, and returns r instead of aborting.
 * Use assert(3) for internal invariants.
 */
#define ASSERT_RETURN(expr, r)                                                 \
	do {                                                                   \
		if (!(expr))                                                   \
			return (r);                                            \
	} while (0)

#endif /* P9EMU_USEFUL_H */
