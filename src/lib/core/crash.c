/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2010-2020, Tarantool AUTHORS, please see AUTHORS file.
 */

#include <string.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include <sys/types.h>

#include "trivia/util.h"

#ifdef ENABLE_BACKTRACE
#include <libunwind.h>
#endif /* ENABLE_BACKTRACE */

#include "core/backtrace.h"
#include "crash.h"
#include "say.h"
#include "fiber.h"

#ifdef ENABLE_BACKTRACE
/*
 * Stack pointer of the code that received the signal: the handler runs on
 * the alternative signal stack. 0 if libunwind does not find the signal
 * frame.
 */
static char *
crash_signal_sp(void)
{
	unw_context_t context;
	unw_cursor_t cursor;
	if (unw_getcontext(&context) != 0)
		return 0;
	if (unw_init_local(&cursor, &context) != 0)
		return 0;
	while (unw_step(&cursor) > 0) {
		if (!unw_is_signal_frame(&cursor))
			continue;
		unw_word_t sp = 0;
		if (unw_get_reg(&cursor, UNW_REG_SP, &sp) != 0)
			return 0;
		return (char *)sp;
	}
	return 0;
}
#endif /* ENABLE_BACKTRACE */

#ifndef PICODATA_BUG_REPORT_INFO
#define PICODATA_BUG_REPORT_INFO "support@picodata.io"
#endif

/** Storage for crash_collect function return value. */
static struct crash_info crash_info;

/**
 * The routine is called inside crash signal handler so
 * be careful to not cause additional signals inside.
 */
static struct crash_info *
crash_collect(int signo, siginfo_t *siginfo, void *ucontext)
{
	struct crash_info *cinfo = &crash_info;
	struct timespec ts;

	if (clock_gettime(CLOCK_REALTIME, &ts) == 0)
		cinfo->timestamp_rt = ts.tv_sec;
	else
		cinfo->timestamp_rt = 0;

	cinfo->signo = signo;
	cinfo->sicode = siginfo->si_code;
	cinfo->siaddr = siginfo->si_addr;
	cinfo->context_addr = ucontext;
	cinfo->siginfo_addr = siginfo;

#ifdef ENABLE_BACKTRACE
	cinfo->sp = crash_signal_sp();
	struct backtrace_frame frames[BACKTRACE_FRAME_COUNT_DEFAULT];
	struct backtrace bt = BACKTRACE_INITIALIZER(frames);
	/* 0 is the default limit: count the frames past the array. */
	bt.hard_limit = 0;
	backtrace_collect(&bt, NULL, 1);
	backtrace_snprint(cinfo->backtrace_buf,
			  sizeof(cinfo->backtrace_buf), &bt);
#endif

#ifdef HAS_GREG
	/*
	 * uc_mcontext on libc level looks somehow strange,
	 * they define an array of uint64_t where each register
	 * defined by REG_x macro.
	 *
	 * In turn the kernel is quite explicit about the context.
	 * Moreover it is a part of user ABI, thus won't be changed.
	 *
	 * Lets use memcpy here to make a copy in a fast way.
	 */
	ucontext_t *uc = ucontext;
	memcpy(&cinfo->greg, &uc->uc_mcontext, sizeof(cinfo->greg));
#endif

	return cinfo;
}

void
crash_report_stderr(struct crash_info *cinfo)
{
	const char *signal_code_repr = NULL;

	/*
	 * Read the cord of the thread directly: `fiber_self()` allocates,
	 * and this is a signal handler.
	 */
	const struct cord *thread_cord = cord_ptr;
	const struct fiber *fiber =
		thread_cord != NULL ? thread_cord->fiber : NULL;
	/*
	 * The sched fiber has no own stack: it runs on the stack of the
	 * thread, and its `stack` is NULL.
	 */
	char *fiber_stack_base = NULL;
	size_t fiber_stack_size = 0;
	if (fiber != NULL && fiber->stack != NULL) {
		fiber_stack_size = fiber->stack_size;
		fiber_stack_base = (char *)fiber->stack +
				   fiber_stack_size;
	}

	switch (cinfo->signo) {
	case SIGILL:
		fprintf(stderr, "Illegal instruction\n");
		break;
	case SIGBUS:
		fprintf(stderr, "Bus error\n");
		break;
	case SIGFPE:
		fprintf(stderr, "Floating-point error\n");
		break;
	case SIGSEGV:
		fprintf(stderr, "Segmentation fault\n");

		switch (cinfo->sicode) {
		case SEGV_MAPERR:
			signal_code_repr = "SEGV_MAPERR";
			break;
		case SEGV_ACCERR:
			signal_code_repr = "SEGV_ACCERR";
			break;
		}
		break;
	default:
		fprintf(stderr, "Got an unexpected fatal signal %d\n",
			cinfo->signo);
		break;
	}

	if (signal_code_repr != NULL)
		fprintf(stderr, "  code: %s\n", signal_code_repr);
	else
		fprintf(stderr, "  code: %d\n", cinfo->sicode);
	/*
	 * fprintf is used instead of fdprintf, because
	 * fdprintf does not understand %p
	 */
	fprintf(stderr, "  addr: %p\n", cinfo->siaddr);
	fprintf(stderr, "  context: %p\n", cinfo->context_addr);
	fprintf(stderr, "  siginfo: %p\n", cinfo->siginfo_addr);

#ifdef HAS_GREG
# define fprintf_reg(__n, __v)				\
	fprintf(stderr, "  %-9s0x%-17llx%lld\n",	\
		__n, (long long)__v, (long long)__v)
	fprintf_reg("rax", cinfo->greg.ax);
	fprintf_reg("rbx", cinfo->greg.bx);
	fprintf_reg("rcx", cinfo->greg.cx);
	fprintf_reg("rdx", cinfo->greg.dx);
	fprintf_reg("rsi", cinfo->greg.si);
	fprintf_reg("rdi", cinfo->greg.di);
	fprintf_reg("rsp", cinfo->greg.sp);
	fprintf_reg("rbp", cinfo->greg.bp);
	fprintf_reg("r8", cinfo->greg.r8);
	fprintf_reg("r9", cinfo->greg.r9);
	fprintf_reg("r10", cinfo->greg.r10);
	fprintf_reg("r11", cinfo->greg.r11);
	fprintf_reg("r12", cinfo->greg.r12);
	fprintf_reg("r13", cinfo->greg.r13);
	fprintf_reg("r14", cinfo->greg.r14);
	fprintf_reg("r15", cinfo->greg.r15);
	fprintf_reg("rip", cinfo->greg.ip);
	fprintf_reg("eflags", cinfo->greg.flags);
	fprintf_reg("cs", cinfo->greg.cs);
	fprintf_reg("gs", cinfo->greg.gs);
	fprintf_reg("fs", cinfo->greg.fs);
	fprintf_reg("cr2", cinfo->greg.cr2);
	fprintf_reg("err", cinfo->greg.err);
	fprintf_reg("oldmask", cinfo->greg.oldmask);
	fprintf_reg("trapno", cinfo->greg.trapno);
# undef fprintf_reg
#endif /* HAS_GREG */

	fprintf(stderr, "Current time: %u\n", (unsigned)time(0));
	/* Print the fiber stack only if the fiber has a stack. */
	if (fiber_stack_size != 0) {
		fprintf(stderr, "Stack base: %p\n", fiber_stack_base);
		fprintf(stderr, "Stack size: %zu\n", fiber_stack_size);

#ifdef ENABLE_BACKTRACE
		if (cinfo->sp != NULL) {
			char *stack_end = fiber_stack_base - fiber_stack_size;
			/*
			 * The stack pointer is above the base of the stack of
			 * the current fiber when the signal comes in a fiber
			 * switch: the new fiber is set as current before its
			 * stack is in use. Then no part of the stack is used.
			 *
			 * The stack pointer is below the end of the stack when
			 * the fiber uses more stack than it has.
			 */
			size_t used = cinfo->sp < fiber_stack_base ?
				fiber_stack_base - cinfo->sp : 0;
			bool overflow = cinfo->sp < stack_end;
			fprintf(stderr, "Stack used: %zu%s\n", used,
				overflow ? " (overflow)" : "");
		}
#endif /* ENABLE_BACKTRACE */
	}

	fprintf(stderr, "Please file a bug at " PICODATA_BUG_REPORT_INFO "\n");

#ifdef ENABLE_BACKTRACE
	fprintf(stderr, "Attempting backtrace... Note: since the server has "
		"already crashed, \nthis may fail as well\n");
	fprintf(stderr, "%s", cinfo->backtrace_buf);
#endif
}

crash_callback_f crash_callback = crash_report_stderr;

/**
 * Handle fatal (crashing) signal.
 *
 * Try to log as much as possible before dumping a core.
 *
 * Core files are not always allowed and it takes an effort to
 * extract useful information from them.
 *
 * *Recursive invocation*
 *
 * Unless SIGSEGV is sent by kill(), Linux resets the signal
 * a default value before invoking the handler.
 *
 * Despite that, as an extra precaution to avoid infinite
 * recursion, we count invocations of the handler, and
 * quietly _exit() when called for a second time.
 */
static void
crash_signal_cb(int signo, siginfo_t *siginfo, void *context)
{
	static volatile sig_atomic_t in_cb = 0;
	struct crash_info *cinfo;

	if (in_cb == 0) {
		in_cb = 1;
		cinfo = crash_collect(signo, siginfo, context);
		crash_callback(cinfo);
	} else {
		/* Got a signal while running the handler. */
		fprintf(stderr, "Fatal %d while backtracing\n", signo);
	}

	/* Try to dump a core */
	struct sigaction sa = {
		.sa_handler = SIG_DFL,
	};
	sigemptyset(&sa.sa_mask);
	sigaction(SIGABRT, &sa, NULL);
	abort();
}

/**
 * Fatal signals we generate crash on.
 */
static const int crash_signals[] = { SIGILL, SIGBUS, SIGFPE, SIGSEGV };

void
crash_signal_reset(void)
{
	struct sigaction sa = {
		.sa_handler = SIG_DFL,
	};
	sigemptyset(&sa.sa_mask);

	for (size_t i = 0; i < lengthof(crash_signals); i++) {
		if (sigaction(crash_signals[i], &sa, NULL) == 0)
			continue;
		say_syserror("reset sigaction %d", crash_signals[i]);
	}
}

void
crash_signal_init(void)
{
	/*
	 * SA_RESETHAND resets handler action to the default
	 * one when entering handler.
	 *
	 * SA_NODEFER allows receiving the same signal
	 * during handler.
	 *
	 * SA_ONSTACK is required to handle stack overflow, which
	 * makes the current stack unusable.
	 */
	struct sigaction sa = {
		.sa_flags = SA_RESETHAND | SA_NODEFER | SA_SIGINFO | SA_ONSTACK,
		.sa_sigaction = crash_signal_cb,
	};
	sigemptyset(&sa.sa_mask);

	for (size_t i = 0; i < lengthof(crash_signals); i++) {
		if (sigaction(crash_signals[i], &sa, NULL) == 0)
			continue;
		panic("sigaction %d (%s)", crash_signals[i],
		      tt_strerror(errno));
	}
}
