/*
 * A backtrace that is collected with `unw_backtrace()` must have resolved
 * names of the functions: the collection itself initializes the part of
 * libunwind that resolves them.
 */
#include <string.h>

#include "core/backtrace.h"
#include "core/tt_static.h"

#define UNIT_TAP_COMPATIBLE 1
#include "unit.h"

/* A part of the line of the frame of the function that starts the test. */
static const char start_frame[] = " in main+";

int
main(void)
{
	plan(1);

	struct backtrace bt;
	backtrace_collect(&bt, NULL, 0);

	/* The first frames are in this file: `main()` is among them. */
	char buf[TT_STATIC_BUF_LEN];
	int rc = backtrace_snprint(buf, sizeof(buf), &bt);
	ok(rc > 0 && strstr(buf, start_frame) != NULL,
	   "the names of the functions are resolved");

	return check_plan();
}
