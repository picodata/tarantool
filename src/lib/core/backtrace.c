/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2010-2022, Tarantool AUTHORS, please see AUTHORS file.
 */

#include "core/backtrace.h"

#ifdef ENABLE_BACKTRACE
#include "core/fiber.h"
#include "core/tt_static.h"
#include "core/tt_strerror.h"

#ifdef __APPLE__
#include <dlfcn.h>
#endif /* __APPLE__ */

#include "libunwind.h"

#include "cxx_abi.h"
#include "proc_name_cache.h"

/*
 * Returns the depth limit of the backtrace: the maximum of `hard_limit` and
 * `frame_capacity`.
 */
static uint32_t
backtrace_limit(const struct backtrace *bt)
{
	uint32_t limit = bt->hard_limit ?: BACKTRACE_FRAME_COUNT_MAX;
	return MAX(limit, bt->frame_capacity);
}

/*
 * Append frame to backtrace: store it if the array is not full, or only
 * count it. Returns false if the stack continues past the depth limit.
 */
static bool
append_frame(struct backtrace *bt, void *ip)
{
	uint32_t total = bt->frame_count + bt->omitted_frame_count;
	if (bt->frame_count < bt->frame_capacity) {
		struct backtrace_frame *frame = &bt->frames[bt->frame_count++];
		frame->ip = ip;
		return true;
	}
	++bt->omitted_frame_count;
	return total < backtrace_limit(bt);
}

void
backtrace_reset(struct backtrace *bt)
{
	bt->frame_count = 0;
	bt->omitted_frame_count = 0;
}

/*
 * Collect backtrace from current stack.
 *
 * The `stack` argument is used to simplify context restore: by returning it, we
 * reuse the ABI corresponding return value register.
 */
#ifdef __x86_64__
__attribute__ ((__force_align_arg_pointer__))
#endif /* __x86_64__ */
static NOINLINE void *
collect_current_stack(struct backtrace *bt, void *stack)
{
	backtrace_reset(bt);
	/*
	 * `unw_init_local()` also initializes the lookup of the function
	 * names. `unw_backtrace()` does not do it.
	 */
	unw_context_t unw_ctx;
	int rc = unw_getcontext(&unw_ctx);
	if (rc != 0) {
		say_debug("unwinding error: unw_getcontext failed");
		return stack;
	}
	unw_cursor_t unw_cur;
	rc = unw_init_local(&unw_cur, &unw_ctx);
	if (rc != 0) {
		say_debug("unwinding error: unw_init_local failed");
		return stack;
	}
#ifndef __APPLE__
	/*
	 * `unw_backtrace()` is much faster than the loop below, but a full
	 * array does not show if the stack continues. Thus the array is one
	 * entry less than the capacity: if it is full, the stack can continue
	 * past the limit, and the sum of the counts is the limit + 1.
	 */
	if (bt->frame_capacity > 1 &&
	    backtrace_limit(bt) == bt->frame_capacity) {
		int size = (int)bt->frame_capacity - 1;
		int n = unw_backtrace((void **)bt->frames, size);
		bt->frame_count = n;
		bt->omitted_frame_count = n < size ? 0 : 2;
		return stack;
	}
#endif /* __APPLE__ */
	while (true) {
		unw_word_t ip;
		rc = unw_get_reg(&unw_cur, UNW_REG_IP, &ip);
		if (rc != 0) {
			say_debug("unwinding error: unw_get_reg failed with "
				  "status: %d", rc);
			return stack;
		}
#ifdef __aarch64__
		/*
		 * Apple's libunwind for AArch64 returns the IP with the Pointer
		 * Authentication Codes (bits 47-63). Strip them out.
		 */
		ip &= 0x7fffffffffffull;
#endif /* __aarch64__ */
		if (!append_frame(bt, (void *)ip))
			break;
		rc = unw_step(&unw_cur);
		if (rc <= 0) {
			if (rc < 0)
				say_debug("unwinding error: unw_step failed "
					  "with status: %d", rc);
			break;
		}
	}
	return stack;
}

/*
 * Remove the top `skip_frames` frames of the backtrace. If the stack
 * continues past the depth limit, the removed frames are counted as omitted:
 * then the sum of the counts stays more than the limit, and the report shows
 * it.
 */
static void
remove_top_frames(struct backtrace *bt, int skip_frames)
{
	uint32_t removed = MIN((uint32_t)skip_frames, bt->frame_count);
	uint32_t total = bt->frame_count + bt->omitted_frame_count;

	bt->frame_count -= removed;
	memmove(bt->frames, bt->frames + removed,
		sizeof(bt->frames[0]) * bt->frame_count);
	if (total > backtrace_limit(bt))
		bt->omitted_frame_count += removed;
}

/*
 * Restore target fiber context (if needed) and call `collect_current_stack`
 * over it.
 * It is guaranteed that if NULL passed as fiber argument, fiber
 * module will not be used.
 */
NOINLINE void
backtrace_collect(struct backtrace *bt, const struct fiber *fiber,
		  int skip_frames)
{
	assert(skip_frames >= 0);
	/* The user should not see the frame of `collect_current_stack`. */
	++skip_frames;

	if (fiber == NULL || fiber == fiber()) {
		collect_current_stack(bt, NULL);
		goto skip_frames;
	}
	if (fiber->caller == NULL) {
		/*
		 * This condition implies that the fiber was never scheduled:
		 * in turn, this means that its stack was never set up —
		 * hence, we cannot collect its backtrace.
		 */
		backtrace_reset(bt);
		return;
	}
	/*
	 * 1. Save current fiber context on stack.
	 * 2. Setup arguments for `collect_current_stack` call.
	 * 3. Restore target fiber context.
	 * 4. Setup current frame information (CFI) and call
	 *    `collect_current_stack`.
	 * 5. Restore original stack pointer from `collect_current_stack`'s
	 *    return value and restore original fiber context.
	 */
#ifdef __x86_64__
__asm__ volatile(
	/* Save current fiber context. */
	"\tpushq %%rbp\n"
	"\tpushq %%rbx\n"
	"\tpushq %%r12\n"
	"\tpushq %%r13\n"
	"\tpushq %%r14\n"
	"\tpushq %%r15\n"
	/* Setup first function argument. */
	"\tmovq %1, %%rdi\n"
	/* Setup second function argument. */
	"\tmovq %%rsp, %%rsi\n"
	/* Restore target fiber context. */
	"\tmovq (%2), %%rsp\n"
	"\tmovq 0(%%rsp), %%r15\n"
	"\tmovq 8(%%rsp), %%r14\n"
	"\tmovq 16(%%rsp), %%r13\n"
	"\tmovq 24(%%rsp), %%r12\n"
	"\tmovq 32(%%rsp), %%rbx\n"
	"\tmovq 40(%%rsp), %%rbp\n"
	/* Setup CFI. */
	".cfi_remember_state\n"
	".cfi_def_cfa %%rsp, 8 * 7\n"
	"\tleaq %P3(%%rip), %%rax\n"
	"\tcall *%%rax\n"
	".cfi_restore_state\n"
	/* Restore original fiber context. */
	"\tmov %%rax, %%rsp\n"
	"\tpopq %%r15\n"
	"\tpopq %%r14\n"
	"\tpopq %%r13\n"
	"\tpopq %%r12\n"
	"\tpopq %%rbx\n"
	"\tpopq %%rbp\n"
	: "=m" (*bt)
	: "r" (bt), "r" (&fiber->ctx), "i" (collect_current_stack)
	: "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0",
	  "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8",
	  "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
#ifdef __AVX512F__
	  "xmm16", "xmm17", "xmm18", "xmm19", "xmm20", "xmm21", "xmm22",
	  "xmm23", "xmm24", "xmm25", "xmm26", "xmm27", "xmm28", "xmm29",
	  "xmm30", "xmm31", "k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7",
#endif /* __AVX512F__ */
	  "mm0", "mm1", "mm2", "mm3", "mm4", "mm5", "mm6", "mm7", "st",
	  "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
#elif __aarch64__
__asm__ volatile(
	/* Save current fiber context. */
	"\tsub sp, sp, #8 * 20\n"
	"\tstp x19, x20, [sp, #16 * 0]\n"
	"\tstp x21, x22, [sp, #16 * 1]\n"
	"\tstp x23, x24, [sp, #16 * 2]\n"
	"\tstp x25, x26, [sp, #16 * 3]\n"
	"\tstp x27, x28, [sp, #16 * 4]\n"
	"\tstp x29, x30, [sp, #16 * 5]\n"
	"\tstp d8,  d9,  [sp, #16 * 6]\n"
	"\tstp d10, d11, [sp, #16 * 7]\n"
	"\tstp d12, d13, [sp, #16 * 8]\n"
	"\tstp d14, d15, [sp, #16 * 9]\n"
	/* Setup first function argument. */
	"\tmov x0, %1\n"
	/* Setup second function argument. */
	"\tmov x1, sp\n"
	/* Restore target fiber context. */
	"\tldr x2, [%2]\n"
	"\tmov sp, x2\n"
	"\tldp x19, x20, [sp, #16 * 0]\n"
	"\tldp x21, x22, [sp, #16 * 1]\n"
	"\tldp x23, x24, [sp, #16 * 2]\n"
	"\tldp x25, x26, [sp, #16 * 3]\n"
	"\tldp x27, x28, [sp, #16 * 4]\n"
	"\tldp x29, x30, [sp, #16 * 5]\n"
	"\tldp d8,  d9,  [sp, #16 * 6]\n"
	"\tldp d10, d11, [sp, #16 * 7]\n"
	"\tldp d12, d13, [sp, #16 * 8]\n"
	"\tldp d14, d15, [sp, #16 * 9]\n"
	/* Setup CFI. */
	".cfi_remember_state\n"
	".cfi_def_cfa sp, 16 * 10\n"
	".cfi_offset x29, -16 * 5\n"
	".cfi_offset x30, -16 * 5 + 8\n"
	"\tbl %3\n"
	".cfi_restore_state\n"
	/* Restore original fiber context. */
	"\tldp x19, x20, [x0, #16 * 0]\n"
	"\tldp x21, x22, [x0, #16 * 1]\n"
	"\tldp x23, x24, [x0, #16 * 2]\n"
	"\tldp x25, x26, [x0, #16 * 3]\n"
	"\tldp x27, x28, [x0, #16 * 4]\n"
	"\tldp x29, x30, [x0, #16 * 5]\n"
	"\tldp d8,  d9,  [x0, #16 * 6]\n"
	"\tldp d10, d11, [x0, #16 * 7]\n"
	"\tldp d12, d13, [x0, #16 * 8]\n"
	"\tldp d14, d15, [x0, #16 * 9]\n"
	"\tadd sp, x0, #8 * 20\n"
	: "=m" (*bt)
	: "r" (bt), "r" (&fiber->ctx), "S" (collect_current_stack)
	: "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10",
	  "x11", "x12", "x13", "x14", "x15", "x16", "x17",
#ifndef __APPLE__
	  "x18",
#endif /* __APPLE__ */
	  "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10",
	  "s11", "s12", "s13", "s14", "s15", "s16", "s17", "s18", "s19", "s20",
	  "s21", "s22", "s23", "s24", "s25", "s26", "s27", "s28", "s29", "s30",
	  "s31", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7");
#endif /* __x86_64__ */
skip_frames:
	remove_top_frames(bt, skip_frames);
}

const char *
backtrace_frame_resolve(const struct backtrace_frame *frame,
			uintptr_t *offset)
{
	const char *name = proc_name_cache_find(frame->ip, offset);
	if (name != NULL)
		return name;
#ifndef __APPLE__
	unw_accessors_t *acc = unw_get_accessors(unw_local_addr_space);
	assert(acc->get_proc_name != NULL);
	char proc_name_buf[1024];
	unw_word_t unw_offset;
	int rc = acc->get_proc_name(unw_local_addr_space, (unw_word_t)frame->ip,
				    proc_name_buf, sizeof(proc_name_buf),
				    &unw_offset, NULL);
	/*
	 * In case result does not fit into buffer we got UNW_ENOMEM and
	 * result will be truncated.
	 */
	if (rc != 0 && rc != -UNW_ENOMEM) {
		say_debug("unwinding error: `get_proc_name` accessor failed: "
			  "%s", unw_strerror(rc));
		return NULL;
	}
	*offset = (uintptr_t)unw_offset;
#else /* __APPLE__ */
	Dl_info dli;
	if (dladdr(frame->ip, &dli) == 0) {
		say_debug("unwinding error: `dladdr` failed");
		return NULL;
	}

	*offset = (uintptr_t)frame->ip - (uintptr_t)dli.dli_saddr;
	const char *proc_name_buf = dli.dli_sname;
#endif /* __APPLE__ */
	const char *demangled_name = tnt_abi_demangle(proc_name_buf);
	proc_name_cache_insert(frame->ip, demangled_name, *offset);
	return demangled_name;
}

int
backtrace_snprint(char *buf, int buf_len, const struct backtrace *bt)
{
	/*
	 * Keep OMITTED_FRAMES_STR_SIZE bytes in the reserve for the message
	 * about the omitted frames, if the buffer is large enough for it.
	 */
	int reserve = buf_len > OMITTED_FRAMES_STR_SIZE ?
		      OMITTED_FRAMES_STR_SIZE : 0;
	buf_len = MAX(buf_len - reserve, 0);

	int frame_no = 1;
	int total = 0;
	for (const struct backtrace_frame *frame = bt->frames;
	     frame != &bt->frames[bt->frame_count]; ++frame, ++frame_no) {
		uintptr_t offset = 0;
		const char *proc_name = backtrace_frame_resolve(frame, &offset);
		proc_name = proc_name != NULL ? proc_name : "??";

		char tmp_buf[512];
		int n = snprintf(tmp_buf, sizeof(tmp_buf), C_FRAME_STR_FMT
				  "\n", frame_no, frame->ip, proc_name, offset);
		if (n < 0)
			return -1;
		if (n >= (int)sizeof(tmp_buf)) {
			/* The name is too long: the end of the line is lost. */
			tmp_buf[sizeof(tmp_buf) - 1] = '\n';
		}

		int frame_len = MIN(n, (int)sizeof(tmp_buf));
		if (frame_len >= buf_len) {
			break;
		}

		memcpy(buf, tmp_buf, frame_len);
		buf_len -= frame_len;
		buf += frame_len;
		total += frame_len;
	}

	int written_frames = frame_no - 1;
	/* All the counted frames: stored and omitted. */
	uint32_t total_frames = bt->frame_count + bt->omitted_frame_count;
	/* The frames that are not printed. */
	uint32_t trimmed_frames = total_frames - written_frames;
	if (trimmed_frames > 0) {
		int capacity = buf_len + reserve;
		/* The stack is deeper than the limit: a lower bound. */
		const char *fmt =
			total_frames > backtrace_limit(bt) ?
			OMITTED_FRAMES_CUT_STR_FMT "\n" :
			OMITTED_FRAMES_STR_FMT "\n";
		int n = snprintf(buf, MIN(capacity, OMITTED_FRAMES_STR_SIZE),
				 fmt, (int)trimmed_frames);
		if (n < 0) {
			return -1;
		}
		total += n;
	} else if (buf_len > 0) {
		*buf = '\0';
	}

	return total;
}

void
backtrace_print(const struct backtrace *bt, int fd)
{
	int frame_no = 1;
	for (const struct backtrace_frame *frame = bt->frames;
	     frame != &bt->frames[bt->frame_count]; ++frame, ++frame_no) {
		uintptr_t offset = 0;
		const char *proc_name = backtrace_frame_resolve(frame, &offset);
		proc_name = proc_name != NULL ? proc_name : "??";
		int chars_written = dprintf(fd, C_FRAME_STR_FMT "\n", frame_no,
					    frame->ip, proc_name, offset);
		if (chars_written < 0) {
			say_debug("unwinding error: dprintf failed: %s",
				  tt_strerror(errno));
			return;
		}
	}

	if (bt->omitted_frame_count == 0)
		return;
	/* The stack is deeper than the limit: a lower bound. */
	const char *fmt =
		bt->frame_count + bt->omitted_frame_count >
			backtrace_limit(bt) ?
		OMITTED_FRAMES_CUT_STR_FMT "\n" : OMITTED_FRAMES_STR_FMT "\n";
	char line[OMITTED_FRAMES_STR_SIZE];
	int chars_written = snprintf(line, sizeof(line), fmt,
				     bt->omitted_frame_count);
	if (chars_written < 0 || chars_written >= (int)sizeof(line)) {
		say_debug("unwinding error: cannot print the number of the "
			  "omitted frames");
		return;
	}
	chars_written = dprintf(fd, "%s", line);
	if (chars_written < 0)
		say_debug("unwinding error: dprintf failed: %s",
			  tt_strerror(errno));
}
#endif /* ENABLE_BACKTRACE */
