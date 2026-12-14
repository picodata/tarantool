#include "memory.h"
#include "coll/coll.h"
#include "fiber.h"
#include "box/session.h"
#include "box/space_cache.h"
#include "box/box.h"
#include "box/execute.h"
#include "box/sql.h"
#include "box/sql/sqlInt.h"
#include "box/sql/table_func.h"
#include "box/sql/vdbeInt.h"
#include "box/sql/mem.h"
#include "msgpuck.h"
#include "mp_datetime.h"
#include "mp_decimal.h"
#include "mp_interval.h"

#define UNIT_TAP_COMPATIBLE 1
#include "unit.h"

static int live_contexts;
static bool fail_open;
static bool fail_next;

static int
resolve_schema(struct ExprList *args, struct field_def *fields)
{
	(void)args;
	fields[0].type = FIELD_TYPE_INTEGER;
	return 0;
}

static uint64_t
estimate_zero(struct ExprList *args)
{
	(void)args;
	return 0;
}

/** A per-call field count that does not depend on the arguments. */
static uint32_t
field_count_one(struct ExprList *args)
{
	(void)args;
	return 1;
}

static uint64_t
estimate_one(struct ExprList *args)
{
	(void)args;
	return 1;
}

static const enum field_type *
integer_param_types(struct ExprList *args)
{
	(void)args;
	static const enum field_type types[] = {FIELD_TYPE_INTEGER};
	return types;
}

static int
open_iterator(const char *args, const char *args_end, void **ctx)
{
	(void)args;
	(void)args_end;
	int *state = xmalloc(sizeof(*state));
	if (fail_open) {
		free(state);
		diag_set(IllegalParams, "test open error");
		return -1;
	}
	*state = 3;
	*ctx = state;
	live_contexts++;
	return 0;
}

static int
next_row(void *ctx, const char **row, const char **end)
{
	int *left = ctx;
	if (fail_next) {
		diag_set(IllegalParams, "test next error");
		return -1;
	}
	static const char result[] = "\x91\x01";
	*row = (*left)-- > 0 ? result : NULL;
	*end = *row == NULL ? NULL : result + 2;
	return 0;
}

static void
close_iterator(void *ctx)
{
	free(ctx);
	live_contexts--;
}

static struct sql_table_func_ops ops = {
	.resolve_schema = resolve_schema,
	.estimate_rows = estimate_zero,
	.open = open_iterator,
	.next = next_row,
	.close = close_iterator,
};

static const struct field_def fields[] = {
	{.name = "VALUE", .type = FIELD_TYPE_INTEGER},
};

static struct sql_table_func_def defs[] = {
	{.name = "TEST_ZERO", .param_count = 0, .fields = fields,
	 .field_count = 1, .ops = &ops},
};

static void
execute(const char *query, int expected_rows, bool expect_error)
{
	sql_stmt *stmt = NULL;
	int rc = sql_stmt_compile_wrapper(query, strlen(query), &stmt);
	fail_unless(rc == 0);
	int rows = 0;
	while ((rc = sql_step(stmt)) == SQL_ROW)
		rows++;
	is(rows, expected_rows, "%s: row count", query);
	is(rc, expect_error ? -1 : SQL_DONE, "%s: completion", query);
	sql_stmt_finalize(stmt);
	is(live_contexts, 0, "%s: contexts released", query);
}

/**
 * GENERATE_SERIES does not open with arguments whose types do not make
 * a series, also when the caller did not cast them.
 */
static void
check_generate_series_open(void)
{
	const struct sql_table_func_def *series =
		sql_table_func_find("GENERATE_SERIES", 15, false);
	struct datetime dt;
	memset(&dt, 0, sizeof(dt));
	struct interval itv;
	memset(&itv, 0, sizeof(itv));
	itv.day = 1;
	decimal_t dec;
	decimal_from_int64(&dec, 1);
	char args[128];
	char *end;
	void *ctx = NULL;

	end = mp_encode_array(args, 2);
	end = mp_encode_interval(end, &itv);
	end = mp_encode_interval(end, &itv);
	is(series->ops->open(args, end, &ctx), -1,
	   "GENERATE_SERIES rejects INTERVAL bounds");
	is(ctx, NULL, "failed GENERATE_SERIES open leaves ctx empty");

	end = mp_encode_array(args, 3);
	end = mp_encode_interval(end, &itv);
	end = mp_encode_interval(end, &itv);
	end = mp_encode_interval(end, &itv);
	is(series->ops->open(args, end, &ctx), -1,
	   "GENERATE_SERIES rejects INTERVAL bounds with a step");

	end = mp_encode_array(args, 2);
	end = mp_encode_datetime(end, &dt);
	end = mp_encode_datetime(end, &dt);
	is(series->ops->open(args, end, &ctx), -1,
	   "GENERATE_SERIES rejects DATETIME bounds with no step");

	end = mp_encode_array(args, 3);
	end = mp_encode_datetime(end, &dt);
	end = mp_encode_datetime(end, &dt);
	end = mp_encode_uint(end, 1);
	is(series->ops->open(args, end, &ctx), -1,
	   "GENERATE_SERIES rejects a number as the step of DATETIME");

	end = mp_encode_array(args, 3);
	end = mp_encode_uint(end, 1);
	end = mp_encode_uint(end, 2);
	end = mp_encode_interval(end, &itv);
	is(series->ops->open(args, end, &ctx), -1,
	   "GENERATE_SERIES rejects INTERVAL as the step of numbers");

	end = mp_encode_array(args, 2);
	end = mp_encode_uint(end, 1);
	end = mp_encode_decimal(end, &dec);
	is(series->ops->open(args, end, &ctx), -1,
	   "GENERATE_SERIES rejects bounds of different types");
	is(ctx, NULL, "failed GENERATE_SERIES open leaves ctx empty");

	end = mp_encode_array(args, 3);
	end = mp_encode_datetime(end, &dt);
	end = mp_encode_datetime(end, &dt);
	end = mp_encode_interval(end, &itv);
	is(series->ops->open(args, end, &ctx), 0,
	   "GENERATE_SERIES opens with DATETIME bounds and INTERVAL step");
	series->ops->close(ctx);
}

int
main(void)
{
	memory_init();
	fiber_init(fiber_c_invoke);
	coll_init();
	plan(104);
	struct sql_table_func_ops saved = ops;
#define CHECK_REQUIRED(method) do { \
	ops = saved; \
	ops.method = NULL; \
	is(sql_table_func_register(defs, 1), -1, #method " is mandatory"); \
} while (0)
	CHECK_REQUIRED(resolve_schema);
	CHECK_REQUIRED(estimate_rows);
	CHECK_REQUIRED(open);
	CHECK_REQUIRED(next);
	CHECK_REQUIRED(close);
#undef CHECK_REQUIRED
	ops = saved;
	struct sql_table_func_def range_def = defs[0];
	range_def.param_count = 2;
	range_def.param_count_max = 2;
	is(sql_table_func_register(&range_def, 1), -1,
	   "param_count_max must be greater than param_count");
	range_def.param_count = -1;
	range_def.param_count_max = 3;
	is(sql_table_func_register(&range_def, 1), -1,
	   "variadic function has no param_count_max");
	ops.param_types = integer_param_types;
	is(sql_table_func_register(defs, 1), -1,
	   "function with param_types has arguments");
	range_def = defs[0];
	range_def.param_count = -1;
	is(sql_table_func_register(&range_def, 1), -1,
	   "variadic function has no param_types");
	ops = saved;
	ops.field_count = field_count_one;
	range_def = defs[0];
	range_def.field_count = 2;
	is(sql_table_func_register(&range_def, 1), -1,
	   "function with per-call fields has one template field");
	ops = saved;
	is(sql_table_func_register(defs, 1), 0, "register during startup");
	box_init();
	space_cache_init();
	sql_init();
	is(sql_table_func_register(defs, 1), -1,
	   "registry sealed after startup");
	execute("SELECT * FROM TEST_ZERO()", 3, false);
	/* Fault injection is local to this unit executable. */
	ops.estimate_rows = estimate_one;
	execute("SELECT * FROM TEST_ZERO()", 3, false);
	execute("SELECT * FROM TEST_ZERO() LIMIT 1", 1, false);
	execute("SELECT t.VALUE FROM GENERATE_SERIES(1, 2) g CROSS JOIN "
		"TEST_ZERO() t", 6, false);
	fail_next = true;
	execute("SELECT * FROM TEST_ZERO()", 0, true);
	fail_next = false;
	fail_open = true;
	execute("SELECT * FROM TEST_ZERO()", 0, true);
	fail_open = false;
	execute("SELECT * FROM TEST_ZERO()", 3, false);
	const char *group = "SELECT t.VALUE FROM GENERATE_SERIES(1, 2) g "
		"LEFT JOIN (TEST_ZERO() t JOIN GENERATE_SERIES(1, g.VALUE) h "
		"ON true) ON true";
	execute(group, 9, false);
	execute("SELECT t.VALUE FROM GENERATE_SERIES(1, 2) g LEFT JOIN "
		"(TEST_ZERO() t JOIN GENERATE_SERIES(1, g.VALUE) h ON true) "
		"ON true LIMIT 1", 1, false);
	fail_next = true;
	execute(group, 0, true);
	fail_next = false;
	fail_open = true;
	execute(group, 0, true);
	fail_open = false;
	execute(group, 9, false);
	/* Reset and finalize while a group is suspended at its first row. */
	sql_stmt *suspended;
	fail_unless(sql_stmt_compile_wrapper(group, strlen(group),
					     &suspended) == 0);
	is(sql_step(suspended), SQL_ROW, "group returns its first row");
	is(live_contexts, 1, "suspended group keeps its iterator");
	sql_stmt_reset(suspended);
	is(live_contexts, 0, "reset closes the suspended group");
	is(sql_step(suspended), SQL_ROW, "group restarts after reset");
	sql_stmt_finalize(suspended);
	is(live_contexts, 0, "finalize closes the suspended group");
	/* Reach the uint64 boundary without iterating 2^64 rows. */
	sql_stmt *stmt;
	const char *query = "SELECT * FROM TEST_ZERO() WITH ORDINALITY";
	fail_unless(sql_stmt_compile_wrapper(query, strlen(query), &stmt) == 0);
	is(sql_step(stmt), SQL_ROW, "ordinality starts normally");
	struct Vdbe *vdbe = (struct Vdbe *)stmt;
	for (int i = 0; i < vdbe->nCursor; i++) {
		struct VdbeCursor *cursor = vdbe->apCsr[i];
		if (cursor != NULL && cursor->eCurType == CURTYPE_TABLEFUNC)
			cursor->uc.pTFunc->ordinality = UINT64_MAX;
	}
	is(sql_step(stmt), SQL_ROW, "maximum ordinality is valid");
	is(vdbe->pResultSet[1].u.u, UINT64_MAX, "maximum is preserved");
	is(sql_step(stmt), -1, "ordinality does not wrap to zero");
	sql_stmt_finalize(stmt);
	is(live_contexts, 0, "ordinality error releases the iterator");
	const struct sql_table_func_def *unnest =
		sql_table_func_find("UNNEST", 6, false);
	void *ctx = NULL;
	static const char args[] = "\x91\x01";
	is(unnest->ops->open(args, args + 2, &ctx), -1,
	   "invalid UNNEST argument");
	is(ctx, NULL, "failed open leaves ctx empty");
	const struct sql_table_func_def *each =
		sql_table_func_find("JSON_EACH", 9, false);
	is(each->ops->open(args, args + 2, &ctx), -1,
	   "invalid JSON_EACH argument");
	is(ctx, NULL, "failed JSON_EACH open leaves ctx empty");
	/* JSON scalars reach the branch which allocates before rejecting. */
	static const char json_args[] = "\x91\xc7\x01\x14\x01";
	is(unnest->ops->open(json_args, json_args + 5, &ctx), -1,
	   "UNNEST rejects a JSON scalar after allocation");
	is(ctx, NULL, "partial UNNEST state is not transferred");
	const char *row;
	const char *row_end;
	is(each->ops->open(json_args, json_args + 5, &ctx), 0,
	   "JSON_EACH opens a JSON scalar");
	is(each->ops->next(ctx, &row, &row_end), 0,
	   "JSON_EACH reads the row of a scalar");
	/* An array of nil and a JSON value: fixext1 of the type MP_JSON. */
	ok(row_end - row == 5 && memcmp(row, "\x92\xc0\xd4\x14\x01", 5) == 0,
	   "the row of a scalar is a NULL key and the scalar");
	is(each->ops->next(ctx, &row, &row_end), 0,
	   "JSON_EACH reaches the end of a scalar");
	is(row, NULL, "a scalar gives one row");
	each->ops->close(ctx);
	/* A JSON array of the numbers 10 and 20: ext8 of length 3. */
	static const char array_args[] = "\x91\xc7\x03\x14\x92\x0a\x14";
	is(each->ops->open(array_args, array_args + 7, &ctx), 0,
	   "JSON_EACH opens a JSON array");
	is(each->ops->next(ctx, &row, &row_end), 0,
	   "JSON_EACH reads the first element");
	/* An array of the string '0' (0x30) and a JSON value. */
	ok(row_end - row == 6 &&
	   memcmp(row, "\x92\xa1\x30\xd4\x14\x0a", 6) == 0,
	   "the first row is the index 0 as text and the element");
	is(each->ops->next(ctx, &row, &row_end), 0,
	   "JSON_EACH reads the second element");
	ok(row_end - row == 6 &&
	   memcmp(row, "\x92\xa1\x31\xd4\x14\x14", 6) == 0,
	   "the second row is the index 1 as text and the element");
	is(each->ops->next(ctx, &row, &row_end), 0,
	   "JSON_EACH reaches the end of an array");
	is(row, NULL, "there is no row after the last element of an array");
	each->ops->close(ctx);
	ctx = NULL;
	const struct sql_table_func_def *elements =
		sql_table_func_find("JSON_ARRAY_ELEMENTS", 19, false);
	is(elements->ops->open(args, args + 2, &ctx), -1,
	   "invalid JSON_ARRAY_ELEMENTS argument");
	is(elements->ops->open(json_args, json_args + 5, &ctx), -1,
	   "JSON_ARRAY_ELEMENTS rejects a JSON scalar");
	is(ctx, NULL, "failed JSON_ARRAY_ELEMENTS open leaves ctx empty");
	/* A JSON object: ext8 of length 1 with an empty map. */
	static const char object_args[] = "\x91\xc7\x01\x14\x80";
	is(elements->ops->open(object_args, object_args + 5, &ctx), -1,
	   "JSON_ARRAY_ELEMENTS rejects a JSON object");
	is(ctx, NULL, "ctx is empty after the open of a JSON object");
	is(elements->ops->open(array_args, array_args + 7, &ctx), 0,
	   "JSON_ARRAY_ELEMENTS opens a JSON array");
	is(elements->ops->next(ctx, &row, &row_end), 0,
	   "JSON_ARRAY_ELEMENTS reads a row");
	/* A row is an array of one JSON value: fixext1 of the type MP_JSON. */
	is(row_end - row, 4, "a row is an array of one small JSON value");
	is((unsigned char)row[0], 0x91, "a row is a MsgPack array");
	is((unsigned char)row[2], MP_JSON, "the element has the JSON type");
	is((unsigned char)row[3], 0x0a, "the first element is 10");
	is(elements->ops->next(ctx, &row, &row_end), 0,
	   "JSON_ARRAY_ELEMENTS reads the second row");
	is((unsigned char)row[3], 0x14, "the second element is 20");
	is(elements->ops->next(ctx, &row, &row_end), 0,
	   "JSON_ARRAY_ELEMENTS reaches the end");
	is(row, NULL, "there is no row after the last element");
	elements->ops->close(ctx);
	/* NULL: an array of one nil. */
	static const char null_args[] = "\x91\xc0";
	is(elements->ops->open(null_args, null_args + 2, &ctx), 0,
	   "JSON_ARRAY_ELEMENTS opens NULL");
	is(elements->ops->next(ctx, &row, &row_end), 0,
	   "JSON_ARRAY_ELEMENTS reaches the end of NULL");
	is(row, NULL, "NULL gives no rows");
	elements->ops->close(ctx);
	check_generate_series_open();
	is(live_contexts, 0, "all iterator contexts released");
	space_cache_destroy();
	return check_plan();
}
