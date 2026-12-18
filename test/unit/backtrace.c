/*
 * Tests of backtrace_snprint(): the function prints only the frames that
 * fit into the buffer, reports the number of the omitted frames, and does
 * not write outside of the buffer.
 *
 * Tests of backtrace_collect() on a deep stack: the frames past the array
 * are only counted, up to the depth limit.
 *
 * Tests of backtrace_print(): the last line reports the omitted frames.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "core/backtrace.h"
#include "trivia/util.h"

#define UNIT_TAP_COMPATIBLE 1
#include "unit.h"

/* A part of the line of the frame of the function that starts the test. */
static const char start_frame[] = " in main+";

/* Length of the largest buffer that is tested. */
#define BUF_LEN_MAX 1024
/* Number of the guarded bytes on each side of the buffer. */
#define GUARD_LEN 32
/* Value of the guarded bytes. */
#define GUARD_BYTE 0x5A
/* Number of frames in a backtrace that is large enough to be cut. */
#define FRAME_COUNT_LARGE 64
/* Depth of the deep stack: more frames than the default array holds. */
#define DEEP_STACK_DEPTH (BACKTRACE_FRAME_COUNT_DEFAULT + 100)
/* Depth limit of `bt_limited`: less than the depth of the deep stack. */
#define STACK_LIMIT (BACKTRACE_FRAME_COUNT_DEFAULT + 50)
/*
 * Stored frames of `bt_full` and `bt_limited`: the full array minus the
 * skipped frame.
 */
#define FRAME_COUNT_STORED (BACKTRACE_FRAME_COUNT_DEFAULT - 1)
/*
 * Stored frames of `bt_default`: `unw_backtrace()` gets one entry less than
 * the capacity, where it is available.
 */
#ifdef __APPLE__
#define FRAME_COUNT_FAST FRAME_COUNT_STORED
#else
#define FRAME_COUNT_FAST (FRAME_COUNT_STORED - 1)
#endif
/* Number of the top frames that `bt_skipped` skips. */
#define SKIP_FRAMES 3
/* Number of checks in check_deep_backtrace(). */
#define DEEP_CHECKS 17
/* Number of checks in check_default_limit(). */
#define DEFAULT_LIMIT_CHECKS 5
/*
 * Largest depth of the stack that check_default_limit() examines. The depth
 * limit of `bt_default` is close to the capacity of its array, thus the
 * depth of the first stack that is deeper than the limit is less than twice
 * the capacity.
 */
#define DEPTH_MAX (BACKTRACE_FRAME_COUNT_DEFAULT * 2)
/* Number of checks for each variant in check_print(). */
#define PRINT_CHECKS_PER_VARIANT 2

static void
frame_func(void)
{
}

/* Length of one line of a frame in the output. */
static size_t line_len;

/* Target of the write that keeps the frame of `collect_deep()`. */
static volatile int deep_sink;

/*
 * Backtraces collected at the bottom of the deep stack. All have arrays of
 * the default size. `bt_full` and `bt_skipped` count the frames past the
 * array (`hard_limit` 0). `bt_limited` has the limit from `collect_deep_to()`.
 * `bt_default` has the default of BACKTRACE_INITIALIZER().
 */
static struct backtrace bt_full;
static struct backtrace bt_limited;
static struct backtrace bt_skipped;
static struct backtrace bt_default;

/* Fills the backtrace with `frame_count` identical frames. */
static void
fill_backtrace(struct backtrace *bt, struct backtrace_frame *frames, int limit,
	       int omitted, int frame_count)
{
	*bt = (struct backtrace){
		.hard_limit = limit,
		.omitted_frame_count = omitted,
		.frame_count = frame_count,
		.frame_capacity = frame_count,
		.frames = frames,
	};
	for (int i = 0; i < frame_count; ++i)
		frames[i].ip = (void *)&frame_func;
}

/*
 * Returns the depth limit of the backtrace: the maximum of `hard_limit` and
 * `frame_capacity`. 0 means the default limit.
 */
static int
limit_of(const struct backtrace *bt)
{
	return MAX(bt->hard_limit ?: BACKTRACE_FRAME_COUNT_MAX,
		   bt->frame_capacity);
}

/* Returns the number of the frames that the backtrace counts. */
static int
total_frames(const struct backtrace *bt)
{
	return bt->frame_count + bt->omitted_frame_count;
}

/* Returns true if `len` bytes at `data` have the value of the guard. */
static bool
is_guard(const char *data, size_t len)
{
	for (size_t i = 0; i < len; ++i) {
		if ((uint8_t)data[i] != GUARD_BYTE)
			return false;
	}
	return true;
}

/* Returns the number of lines of `str` that start with `first_byte`. */
static int
count_lines(const char *str, char first_byte)
{
	int count = 0;
	for (const char *line = str; line[0] != '\0'; ) {
		const char *end = strchr(line, '\n');
		if (end == NULL)
			break;
		if (line[0] == first_byte)
			++count;
		line = end + 1;
	}
	return count;
}

/*
 * Checks the output of backtrace_snprint() for a backtrace of `frame_count`
 * stored frames and `omitted` counted frames, and a buffer of `buf_len`
 * bytes. The buffer is put between two guards, and the guards must stay
 * unchanged.
 */
static void
check_snprint(int limit, int omitted, int frame_count, int buf_len)
{
	struct backtrace_frame frames[FRAME_COUNT_LARGE];
	struct backtrace bt;
	fill_backtrace(&bt, frames, limit, omitted, frame_count);
	/* All the frames of the stack: stored and counted. */
	int total = frame_count + omitted;

	/* A negative length is the same as an empty buffer. */
	int len = MAX(buf_len, 0);
	char storage[GUARD_LEN + BUF_LEN_MAX + GUARD_LEN];
	memset(storage, GUARD_BYTE, sizeof(storage));
	char *buf = storage + GUARD_LEN;

	int rc = backtrace_snprint(buf, buf_len, &bt);

	const char *ctx = "frames %d, buffer %d, omitted %d, limit %d";
	int has_output = len > 0;

	/* The guards are not changed. */
	bool guards_ok = is_guard(storage, GUARD_LEN) &&
			 is_guard(buf + len, GUARD_LEN + BUF_LEN_MAX - len);
	ok(guards_ok, ctx, frame_count, buf_len, omitted, limit);
	/* The output is terminated inside the buffer. */
	bool terminated = !has_output ||
			  memchr(buf, '\0', len) != NULL;
	ok(terminated, ctx, frame_count, buf_len, omitted, limit);

	size_t out_len = has_output ? strlen(buf) : 0;
	/* The return value is not less than the output. */
	bool not_less = rc >= 0 && (size_t)rc >= out_len;
	ok(not_less, ctx, frame_count, buf_len, omitted, limit);
	/*
	 * The return value is equal to the output when the buffer is large
	 * enough for the reserve: then no line is cut.
	 */
	bool equal = buf_len <= OMITTED_FRAMES_STR_SIZE ||
		     (rc >= 0 && (size_t)rc == out_len);
	ok(equal, ctx, frame_count, buf_len, omitted, limit);

	/*
	 * A frame is printed only if its full line fits into the part of the
	 * buffer without the reserve.
	 */
	size_t budget = buf_len > OMITTED_FRAMES_STR_SIZE ?
			(size_t)buf_len - OMITTED_FRAMES_STR_SIZE :
			(size_t)len;
	size_t printed = budget > 0 ? (budget - 1) / line_len : 0;
	if (printed > (size_t)frame_count)
		printed = frame_count;
	is(count_lines(buf, '#'), (int)printed, ctx, frame_count, buf_len,
	   omitted, limit);

	/*
	 * The message about the omitted frames is the last line, with a `+`
	 * if the backtrace counts more frames than its depth limit.
	 */
	char expected[OMITTED_FRAMES_STR_SIZE];
	size_t expected_len = 0;
	if (printed < (size_t)total) {
		const char *fmt = total > limit_of(&bt) ?
				  OMITTED_FRAMES_CUT_STR_FMT "\n" :
				  OMITTED_FRAMES_STR_FMT "\n";
		expected_len = (size_t)snprintf(expected, sizeof(expected), fmt,
						total - (int)printed);
	}
	/* The message is cut if the capacity that is left is small. */
	size_t tail_len = out_len - printed * line_len;
	size_t capacity = buf_len > OMITTED_FRAMES_STR_SIZE ?
			  OMITTED_FRAMES_STR_SIZE : len - printed * line_len;
	bool tail_ok = tail_len <= expected_len && tail_len <= capacity &&
		       strncmp(buf + printed * line_len, expected,
			       tail_len) == 0;
	ok(tail_ok, ctx, frame_count, buf_len, omitted, limit);
}

static void
check_real_backtrace(void)
{
	struct backtrace_frame frames[BACKTRACE_FRAME_COUNT_DEFAULT];
	struct backtrace bt = BACKTRACE_INITIALIZER(frames);
	backtrace_collect(&bt, NULL, 0);
	ok(bt.frame_count > 0, "a backtrace is collected");
	ok(bt.omitted_frame_count == 0,
	   "a shallow stack fits into the array");

	char buf[BUF_LEN_MAX];
	int rc = backtrace_snprint(buf, sizeof(buf), &bt);
	bool ok_rc = rc >= 0 && (size_t)rc == strlen(buf) &&
		     count_lines(buf, '#') == (int)bt.frame_count;
	ok(ok_rc, "all frames of a real backtrace are printed");
	/* The first frames are in this file: `main()` is among them. */
	ok(strstr(buf, start_frame) != NULL,
	   "the names of the functions are resolved");
}

/* Omitted frames and depth limit of a backtrace for check_print(). */
static const struct {
	int limit;
	int omitted;
} print_variants[] = {
	{0, 0},
	{0, 5},
	{4, 7},
};

/*
 * Checks backtrace_print() for a backtrace of one stored frame and
 * `omitted` counted frames past the array: the stored frames are printed,
 * and the last line reports the omitted frames, if there are any.
 */
static void
check_print(int limit, int omitted)
{
	struct backtrace_frame frames[1];
	struct backtrace bt;
	fill_backtrace(&bt, frames, limit, omitted, 1);

	FILE *file = tmpfile();
	if (file == NULL) {
		fail("cannot create a temporary file: %s", strerror(errno));
		return;
	}
	backtrace_print(&bt, fileno(file));
	rewind(file);
	char buf[BUF_LEN_MAX];
	size_t len = fread(buf, 1, sizeof(buf) - 1, file);
	bool read_ok = !ferror(file);
	fclose(file);
	if (!read_ok)
		len = 0;
	buf[len] = '\0';

	ok(count_lines(buf, '#') == 1 && strstr(buf, "frame_func") != NULL,
	   "the stored frames are printed: omitted %d, limit %d", omitted,
	   limit);
	bool tail_ok;
	if (omitted == 0) {
		/* All the frames are printed: no message. */
		tail_ok = count_lines(buf, '(') == 0;
	} else {
		const char *fmt = omitted + 1 > limit_of(&bt) ?
				  OMITTED_FRAMES_CUT_STR_FMT "\n" :
				  OMITTED_FRAMES_STR_FMT "\n";
		char expected[OMITTED_FRAMES_STR_SIZE];
		snprintf(expected, sizeof(expected), fmt, omitted);
		tail_ok = len >= strlen(expected) &&
			  strcmp(buf + len - strlen(expected), expected) == 0;
	}
	ok(tail_ok,
	   "the last line reports the omitted frames: omitted %d, limit %d",
	   omitted, limit);
}

/*
 * Grows the call stack with `depth` recursive calls and collects the four
 * backtraces at the bottom. All the four backtraces are collected from the
 * same stack.
 */
static NOINLINE void
collect_deep(int depth)
{
	if (depth > 0) {
		collect_deep(depth - 1);
	} else {
		backtrace_collect(&bt_full, NULL, 0);
		backtrace_collect(&bt_limited, NULL, 0);
		backtrace_collect(&bt_skipped, NULL, SKIP_FRAMES);
		backtrace_collect(&bt_default, NULL, 0);
	}
	/*
	 * This write must follow the last collection. If the last collection
	 * is a tail call, this function has no frame then, and the stack of
	 * the last collection has one frame less than the stack of the first
	 * collection. The compiler makes it a tail call in the release build.
	 * The write also keeps the recursion from becoming a loop.
	 */
	deep_sink += depth;
}

/*
 * Collects the backtraces of a stack of `depth` recursive calls of
 * `collect_deep()`, with the limit `limit` for `bt_limited`. Returns the
 * number of frames of the stack.
 */
static int
collect_deep_to(int limit, int depth)
{
	static struct backtrace_frame
		full_frames[BACKTRACE_FRAME_COUNT_DEFAULT];
	static struct backtrace_frame
		limited_frames[BACKTRACE_FRAME_COUNT_DEFAULT];
	static struct backtrace_frame
		skipped_frames[BACKTRACE_FRAME_COUNT_DEFAULT];
	static struct backtrace_frame
		default_frames[BACKTRACE_FRAME_COUNT_DEFAULT];
	bt_full = (struct backtrace)BACKTRACE_INITIALIZER(full_frames);
	bt_full.hard_limit = 0;
	bt_limited = (struct backtrace)BACKTRACE_INITIALIZER(limited_frames);
	bt_limited.hard_limit = limit;
	bt_skipped = (struct backtrace)BACKTRACE_INITIALIZER(skipped_frames);
	bt_skipped.hard_limit = 0;
	bt_default = (struct backtrace)BACKTRACE_INITIALIZER(default_frames);
	collect_deep(depth);
	return total_frames(&bt_full);
}

/*
 * Returns true if `count` frames of `from` starting from `from_i` are equal
 * to the frames of `to` starting from `to_i`.
 */
static bool
same_frames(const struct backtrace *from, int from_i,
	    const struct backtrace *to, int to_i, int count)
{
	if (from_i + count > (int)from->frame_count ||
	    to_i + count > (int)to->frame_count)
		return false;
	for (int i = 0; i < count; ++i) {
		if (from->frames[from_i + i].ip != to->frames[to_i + i].ip)
			return false;
	}
	return true;
}

/*
 * Returns true if the report shows that the stack is deeper than the limit.
 * A full array always gives the message about the omitted frames.
 */
static bool
report_is_cut(const struct backtrace *bt)
{
	char buf[BUF_LEN_MAX];
	int rc = backtrace_snprint(buf, sizeof(buf), bt);
	return rc > 0 && strstr(buf, "+ more frames omitted") != NULL;
}

/*
 * Checks the report of `bt_default` for the smallest stack that is deeper
 * than its depth limit, and for the stack of one frame less.
 *
 * The number of the frames of the stack below `collect_deep()` depends on
 * the compiler: it is different for two call sites in one build. Thus the
 * depth is found here and not calculated. All the collections are made from
 * this function: then they have the same frames below.
 */
static NOINLINE void
check_default_limit(void)
{
	int depth;
	for (depth = 0; depth < DEPTH_MAX; ++depth) {
		collect_deep_to(0, depth);
		if (report_is_cut(&bt_default))
			break;
	}

	/*
	 * One frame less: the backtrace is complete, and the report does not
	 * show the limit. On Linux, `unw_backtrace()` gets one entry less
	 * than the capacity and does not show if the stack continues past a
	 * full array. There the stack of `depth` ends in the last entry of
	 * that array, and the report shows the limit.
	 */
	collect_deep_to(0, depth - 1);
	is((int)bt_default.omitted_frame_count, 0,
	   "a stack that is not deeper than the limit has no omitted frames");
	ok(!report_is_cut(&bt_default),
	   "the report does not show that such a stack is deeper than the "
	   "limit");

	collect_deep_to(0, depth);
	is((int)bt_default.frame_count, FRAME_COUNT_FAST,
	   "the frames are stored up to the capacity");
	is(total_frames(&bt_default), BACKTRACE_FRAME_COUNT_DEFAULT + 1,
	   "the sum of the counts is one more than the limit");
	ok(report_is_cut(&bt_default),
	   "such a stack is reported as deeper than the limit");
}

static void
check_deep_backtrace(void)
{
	int count = collect_deep_to(STACK_LIMIT, DEEP_STACK_DEPTH);
	ok(count > STACK_LIMIT && count > BACKTRACE_FRAME_COUNT_DEFAULT,
	   "a deep stack is unwound to the end: %d frames", count);
	is(bt_full.frame_count, FRAME_COUNT_STORED,
	   "the array is filled to its capacity, and the skipped frames are "
	   "removed");
	ok(!report_is_cut(&bt_full),
	   "the default depth limit is not reached");

	is(total_frames(&bt_limited), STACK_LIMIT + 1,
	   "the counting stops at one frame past the depth limit");
	ok(report_is_cut(&bt_limited),
	   "the report shows that the stack is deeper than the limit");

	/*
	 * The default of BACKTRACE_INITIALIZER(): the frames past the array
	 * are not counted, and the stack is reported as deeper than the limit.
	 */
	is((int)bt_default.frame_count, FRAME_COUNT_FAST,
	   "the frames are stored up to the capacity");
	is(total_frames(&bt_default), BACKTRACE_FRAME_COUNT_DEFAULT + 1,
	   "the default limit is the capacity: no counting past the array");
	is((int)bt_default.omitted_frame_count,
	   BACKTRACE_FRAME_COUNT_DEFAULT + 1 - FRAME_COUNT_FAST,
	   "the frames past the stored ones and the skipped frame are omitted");
	/*
	 * The first two frames are not compared: the first one is
	 * `collect_current_stack`, with a different IP in the two collections,
	 * and the second one is the call site in `collect_deep()`.
	 */
	ok(same_frames(&bt_default, 2, &bt_full, 2, FRAME_COUNT_FAST - 2),
	   "the fast and the slow collection give the same frames");

	/*
	 * The skipped frames are removed from the array after the collection,
	 * and they are not counted.
	 */
	is((int)bt_skipped.frame_count, FRAME_COUNT_STORED - SKIP_FRAMES,
	   "the skipped frames are removed from the array");
	is(total_frames(&bt_skipped), count - SKIP_FRAMES,
	   "the skipped frames are not counted");
	is((int)bt_skipped.omitted_frame_count,
	   count - FRAME_COUNT_STORED,
	   "the skipped frames are not counted as omitted");
	ok(same_frames(&bt_skipped, 0, &bt_full, SKIP_FRAMES,
		       FRAME_COUNT_STORED - SKIP_FRAMES),
	   "a backtrace with skipped frames starts deeper in the stack");

	/*
	 * The stack has `count` + 1 frames with the skipped frame, and the
	 * skipped frames count towards the limit.
	 */
	collect_deep_to(count + 1, DEEP_STACK_DEPTH);
	is(total_frames(&bt_limited), count,
	   "a stack of the depth exactly equal to the limit is counted fully");
	ok(!report_is_cut(&bt_limited),
	   "the report does not show a limit that is reached exactly");

	collect_deep_to(count - 1, DEEP_STACK_DEPTH);
	is(total_frames(&bt_limited), count,
	   "one frame past the depth limit is counted");
	ok(report_is_cut(&bt_limited),
	   "the report shows that the stack is one frame deeper than the "
	   "limit");
}

/* Depth limit and omitted frames of a backtrace. */
static const struct {
	int limit;
	/* Number of the frames past the array. */
	int omitted;
} variants[] = {
	{0, 0},
	{0, 5},
	{20, 7},
	/*
	 * The limit is less than the capacity of the array, and the stack ends
	 * at the array: the report must not show a `+`.
	 */
	{BACKTRACE_FRAME_COUNT_DEFAULT / 2, 0},
};

int
main(void)
{
	static const int frame_counts[] = {0, 1, 3, FRAME_COUNT_LARGE};
	static const int buf_lens[] = {
		-1, 0, 1, OMITTED_FRAMES_STR_SIZE - 1,
		OMITTED_FRAMES_STR_SIZE, OMITTED_FRAMES_STR_SIZE + 1, 64, 100,
		BUF_LEN_MAX / 2, BUF_LEN_MAX,
	};
	/* 6 checks for each combination of parameters. */
	int snprint_checks = lengthof(frame_counts) * lengthof(buf_lens) *
			     lengthof(variants) * 6;
	int print_checks = lengthof(print_variants) * PRINT_CHECKS_PER_VARIANT;
	plan(snprint_checks + 4 + DEEP_CHECKS + DEFAULT_LIMIT_CHECKS +
	     print_checks);

	check_real_backtrace();
	check_deep_backtrace();
	check_default_limit();

	for (size_t i = 0; i < lengthof(print_variants); ++i)
		check_print(print_variants[i].limit,
			    print_variants[i].omitted);

	/* Measure the length of one line of a frame. */
	char buf[BUF_LEN_MAX];
	struct backtrace_frame frames[1];
	struct backtrace bt;
	fill_backtrace(&bt, frames, 0, 0, 1);
	int rc = backtrace_snprint(buf, sizeof(buf), &bt);
	if (rc <= 0 || (size_t)rc != strlen(buf) || buf[rc - 1] != '\n')
		diag("cannot print one frame: rc %d", rc);
	line_len = rc > 0 ? (size_t)rc : 1;

	for (size_t i = 0; i < lengthof(frame_counts); ++i) {
		for (size_t j = 0; j < lengthof(buf_lens); ++j) {
			for (size_t k = 0; k < lengthof(variants); ++k) {
				check_snprint(variants[k].limit,
					      variants[k].omitted,
					      frame_counts[i], buf_lens[j]);
			}
		}
	}

	return check_plan();
}
