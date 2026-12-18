/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2010-2022, Tarantool AUTHORS, please see AUTHORS file.
 */

#pragma once

#include "trivia/config.h"

#ifdef ENABLE_BACKTRACE

#include <inttypes.h>

#include "trivia/util.h"

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */
/*
 * Format for printing C/C++ frames.
 */
#define C_FRAME_STR_FMT "#%-2d %p in %s+%" PRIuPTR
/*
 * Format for printing message about omitted frames.
 */
#define OMITTED_FRAMES_STR_FMT "(%d more frames omitted)"
/*
 * The same message for a stack that is deeper than the depth limit: the
 * number is a lower bound then.
 */
#define OMITTED_FRAMES_CUT_STR_FMT "(%d+ more frames omitted)"
#define OMITTED_FRAMES_STR_SIZE 40

enum {
	/* Default depth limit of a backtrace, see `hard_limit`. */
	BACKTRACE_FRAME_COUNT_MAX = 4096,
	/* Default number of stored frames of a backtrace. */
	BACKTRACE_FRAME_COUNT_DEFAULT = 64,
};

/*
 * C/C++ frame information sufficient for further resolving of function name
 * and offset.
 */
struct backtrace_frame {
	/* Value of IP register. */
	void *ip;
};

/*
 * Collection of C/C++ frames. The caller supplies the array of frames: the
 * top `frame_capacity` frames of the stack are stored there, and the frames
 * past the array are counted up to the depth limit `hard_limit`.
 */
struct backtrace {
	/*
	 * Maximal number of frames of the stack that the backtrace counts,
	 * stored and omitted together. Not less than `frame_capacity`.
	 * 0 means BACKTRACE_FRAME_COUNT_MAX. If the stack is deeper than the
	 * limit, the sum of the counts is the limit + 1.
	 */
	uint32_t hard_limit;
	/* Number of the frames past the `frames` array: counted, not stored. */
	uint32_t omitted_frame_count;
	/* Number of the used entries of the `frames` array. */
	uint32_t frame_count;
	/* Capacity of the `frames` array. */
	uint32_t frame_capacity;
	/* Array of frames to be further resolved. */
	struct backtrace_frame *frames;
};

/*
 * Initializer of a backtrace with the array of frames `array`. The depth
 * limit is the size of the array: the frames past it are not counted. Set
 * `hard_limit` to 0 to count them, up to the default depth limit.
 *
 *    struct backtrace_frame frames[BACKTRACE_FRAME_COUNT_DEFAULT];
 *    struct backtrace bt = BACKTRACE_INITIALIZER(frames);
 */
#define BACKTRACE_INITIALIZER(array)                        \
	{                                                   \
		.hard_limit =     lengthof((array)),        \
		.frame_capacity = lengthof((array)),        \
		.frames = (array),                          \
	}

struct fiber;

/*
 * Set the counts of a backtrace to 0: it has no frames. Does not change
 * the limit and the array.
 */
void
backtrace_reset(struct backtrace *bt);

/*
 * Collect call stack of `fiber` (only C/C++ frames) to `bt`.
 *
 * It is guaranteed that if NULL passed as fiber argument, fiber
 * module will not be used.
 * `skip_frames` determines the number of frames skipped, starting from the
 * frame of `backtrace_collect`. It is expected to have a non-negative value.
 * The skipped frames are stored too: they occupy a part of the array of `bt`,
 * and they count towards the depth limit.
 *
 * The frames that do not fit into the array of `bt` are only counted, up to
 * the depth limit of `bt`, see `omitted_frame_count` and `hard_limit`.
 *
 * Nota bene: requires its own stack frame — hence, NOINLINE.
 */
NOINLINE void
backtrace_collect(struct backtrace *bt, const struct fiber *fiber,
		  int skip_frames);

/*
 * Resolve C/C++ function name and `offset` from `frame`.
 *
 * Returns pointer to a temporary buffer storing the demangled function name:
 * the caller is responsible for making a copy of it.
 *
 * May return NULL on resolving failure.
 */
const char *
backtrace_frame_resolve(const struct backtrace_frame *frame,
			uintptr_t *offset);

/*
 * Dump collected C/C++ frames to `buf`, is `SNPRINT`-compatible
 * (see src/trivia/util.h for details). The frames are printed from the first
 * one up to the first line that does not fit into the buffer. The last line
 * reports how many frames are omitted, with a `+` if the stack is deeper
 * than the depth limit of `bt`.
 *
 * Returns the number of characters the backtrace string takes, or a negative
 * value in case of failure.
 */
int
backtrace_snprint(char *buf, int buf_len, const struct backtrace *bt);

/*
 * Print collected C/C++ frames to `fd`. If some frames of the stack are not
 * stored in `bt`, the last line reports their number, with a `+` if the
 * stack is deeper than the depth limit of `bt` (see `backtrace_snprint()`).
 */
void
backtrace_print(const struct backtrace *bt, int fd);
#ifdef __cplusplus
} /* extern "C" */
#endif /* __cplusplus */
#endif /* ENABLE_BACKTRACE */
