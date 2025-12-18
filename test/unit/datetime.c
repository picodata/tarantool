#include "dt.h"
#include <assert.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>

#include "datetime.h"
#include "mp_datetime.h"
#include "msgpuck.h"
#include "mp_extension_types.h"
#include "trivia/util.h"
#include "tzcode/timezone.h"
#include "tzcode/tzcode.h"

#define UNIT_TAP_COMPATIBLE 1
#include "unit.h"

#define TAP_TEST_LOCATION() note("%s [%zu]", __func__, index)

static const char sample[] = "2012-12-24T15:30Z";

void
cord_on_yield(void) {}

struct datetime_sample {
	const char *str;
	size_t len;
};

#define S(s) {s, sizeof(s) - 1}
/** Literals accepted in full, all of them denoting the same moment. */
struct datetime_sample tests[] = {
	S("2012-12-24 15:30Z"),
	S("2012-12-24 15:30z"),
	S("2012-12-24 15:30"),
	S("2012-12-24 16:30+01:00"),
	S("2012-12-24 16:30+0100"),
	S("2012-12-24 16:30+01"),
	S("2012-12-24 14:30-01:00"),
	S("2012-12-24 14:30-0100"),
	S("2012-12-24 14:30-01"),
	S("2012-12-24 15:30:00Z"),
	S("2012-12-24 15:30:00z"),
	S("2012-12-24 15:30:00"),
	S("2012-12-24 16:30:00+01:00"),
	S("2012-12-24 16:30:00+0100"),
	S("2012-12-24 14:30:00-01:00"),
	S("2012-12-24 14:30:00-0100"),
	S("2012-12-24 15:30:00.123456Z"),
	S("2012-12-24 15:30:00.123456z"),
	S("2012-12-24 15:30:00.123456"),
	S("2012-12-24 16:30:00.123456+01:00"),
	S("2012-12-24 16:30:00.123456+01"),
	S("2012-12-24 14:30:00.123456-01:00"),
	S("2012-12-24 14:30:00.123456-01"),
	S("2012-12-24t15:30Z"),
	S("2012-12-24t15:30z"),
	S("2012-12-24t15:30"),
	S("2012-12-24t16:30+01:00"),
	S("2012-12-24t16:30+0100"),
	S("2012-12-24t14:30-01:00"),
	S("2012-12-24t14:30-0100"),
	S("2012-12-24t15:30:00Z"),
	S("2012-12-24t15:30:00z"),
	S("2012-12-24t15:30:00"),
	S("2012-12-24t16:30:00+01:00"),
	S("2012-12-24t16:30:00+0100"),
	S("2012-12-24t14:30:00-01:00"),
	S("2012-12-24t14:30:00-0100"),
	S("2012-12-24t15:30:00.123456Z"),
	S("2012-12-24t15:30:00.123456z"),
	S("2012-12-24t16:30:00.123456+01:00"),
	S("2012-12-24t14:30:00.123456-01:00"),
	S("2012-12-24 16:30 +01:00"),
	S("2012-12-24 14:30 -01:00"),
	S("2012-12-24 15:30 UTC"),
	S("2012-12-24 15:30 GMT"),
	S("2012-12-24 14:30 -01:00"),
	S("2012-12-24 16:30:00 +01:00"),
	S("2012-12-24 14:30:00 -01:00"),
	S("2012-12-24 16:30:00.123456 +01:00"),
	S("2012-12-24 14:30:00.123456 -01:00"),
	S("2012-12-24 15:30:00.123456 -00:00"),
	S("20121224T1630+01:00"),
	S("2012-12-24T1630+01:00"),
	S("20121224T16:30+01"),
	S("20121224T16:30 +01"),
};

/**
 * A numeric offset attached to a zone name is not recognized yet.
 */
struct datetime_sample unsupported_tests[] = {
	S("2012-12-24 16:30 UTC+1"),
	S("2012-12-24 16:30 UTC+01"),
	S("2012-12-24 16:30 UTC+0100"),
	S("2012-12-24 16:30 UTC+01:00"),
	S("2012-12-24 14:30 UTC-1"),
	S("2012-12-24 14:30 UTC-01"),
	S("2012-12-24 14:30 UTC-01:00"),
	S("2012-12-24 14:30 UTC-09:00"),
	S("2012-12-24 14:30 UTC-09:30"), /* Marquesas */
	S("2012-12-24 14:30 UTC-0100"),
	S("2012-12-24 16:30 GMT+1"),
	S("2012-12-24 16:30 GMT+01"),
	S("2012-12-24 16:30 GMT+0100"),
	S("2012-12-24 16:30 GMT+01:00"),
	S("2012-12-24 16:30 GMT+03:00"),
	S("2012-12-24 16:30 GMT+03:30"), /* Iran */
	S("2012-12-24 16:30 GMT+05:00"),
	S("2012-12-24 16:30 GMT+05:45"), /* Nepal */
	S("2012-12-24 14:30 GMT-1"),
	S("2012-12-24 14:30 GMT-01"),
	S("2012-12-24 14:30 GMT-01:00"),
	S("2012-12-24 14:30 GMT-0100"),
};
#undef S

static void
datetime_test(void)
{
	size_t index;
	struct datetime date_expected;

	plan(7 * lengthof(tests) + lengthof(unsupported_tests));
	datetime_parse_full(&date_expected, sample, sizeof(sample) - 1);

	for (index = 0; index < lengthof(tests); index++) {
		struct datetime date = {.epoch = 0};
		ssize_t rc = datetime_parse_full(&date, tests[index].str,
						 tests[index].len);
		is(rc, (ssize_t)tests[index].len,
		   "correct parse_datetime return value "
		   "for '%s'", tests[index].str);
		is(date.epoch, date_expected.epoch,
		   "correct parse_datetime output "
		   "seconds for '%s",
		   tests[index].str);

		/*
		 * check that stringized literal produces the same date
		 * time fields
		 */
		static char buff[DT_TO_STRING_BUFSIZE];
		size_t len = datetime_strftime(&date, buff, sizeof(buff),
					       "%F %T%z");
		ok(len > 0, "strftime");
		struct datetime date_strp = {.epoch = 0};
		len = datetime_strptime(&date_strp, buff, "%F %T%z");
		is(len, strlen(buff), "correct parse_strptime return value "
		   "for '%s'", buff);
		is(date.epoch, date_strp.epoch,
		   "reversible seconds via datetime_strptime for '%s'", buff);
		struct datetime date_parsed = {.epoch = 0};
		rc = datetime_parse_full(&date_parsed, buff, len);
		is(rc, (ssize_t)len, "correct datetime_parse_full return value "
		   "for '%s'", buff);
		is(date.epoch, date_parsed.epoch,
		   "reversible seconds via datetime_parse_full for '%s'", buff);
	}

	for (index = 0; index < lengthof(unsupported_tests); index++) {
		struct datetime date = {.epoch = 0};
		ssize_t rc = datetime_parse_full(&date,
						 unsupported_tests[index].str,
						 unsupported_tests[index].len);
		is(rc, -1, "rejected zone offset in parse_datetime "
		   "for '%s'", unsupported_tests[index].str);
	}
	check_plan();
}

static void
tostring_datetime_test(void)
{
	static struct {
		const char *string;
		int64_t     secs;
		uint32_t    nsec;
		uint32_t    offset;
	} tests[] = {
		{"1970-01-01T02:00:00+0200",        0,         0,  120},
		{"1970-01-01T01:30:00+0130",        0,         0,   90},
		{"1970-01-01T01:00:00+0100",        0,         0,   60},
		{"1970-01-01T00:01:00+0001",        0,         0,    1},
		{"1970-01-01T00:00:00Z",            0,         0,    0},
		{"1969-12-31T23:59:00-0001",        0,         0,   -1},
		{"1969-12-31T23:00:00-0100",        0,         0,  -60},
		{"1969-12-31T22:30:00-0130",        0,         0,  -90},
		{"1969-12-31T22:00:00-0200",        0,         0, -120},
		{"1970-01-01T00:00:00.123456789Z",  0, 123456789,    0},
		{"1970-01-01T00:00:00.123456Z",     0, 123456000,    0},
		{"1970-01-01T00:00:00.123Z",        0, 123000000,    0},
		{"1973-11-29T21:33:09Z",    123456789,         0,    0},
		{"2013-10-28T17:51:56Z",   1382982716,         0,    0},
		{"9999-12-31T23:59:59Z", 253402300799,         0,    0},
		{"10000-01-01T00:00:00Z", 253402300800,        0,    0},
		{"5879611-07-11T00:00:00Z", 185480451417600,   0,    0},
	};
	size_t index;

	plan(17);
	for (index = 0; index < lengthof(tests); index++) {
		struct datetime date = {
			tests[index].secs,
			tests[index].nsec,
			tests[index].offset,
			0
		};
		char buf[48];
		datetime_to_string(&date, buf, sizeof(buf));
		is(strcmp(buf, tests[index].string), 0,
		   "string '%s' expected, received '%s'",
		   tests[index].string, buf);
	}
	check_plan();
}

static int64_t
_dt_to_epoch(dt_t dt)
{
	return ((int64_t)dt_rdn(dt) - DT_EPOCH_1970_OFFSET) * SECS_PER_DAY;
}

static void
parse_date_test(void)
{
	plan(154);

	static struct {
		int64_t epoch;
		const char *string;
		size_t len; /* expected parsed length, may be not full */
	} const valid_tests[] = {
		{ 1356307200, "20121224", 8 },
		{ 1356307200, "20121224  Foo bar", 8 },
		{ 1356307200, "2012-12-24", 10 },
		{ 1356307200, "2012-12-24 23:59:59", 10 },
		{ 1356307200, "2012-12-24T00:00:00+00:00", 10 },
		{ 1356307200, "2012359", 7 },
		{ 1356307200, "2012359T235959+0130", 7 },
		{ 1356307200, "2012-359", 8 },
		{ 1356307200, "2012W521", 8 },
		{ 1356307200, "2012-W52-1", 10 },
		{ 1356307200, "2012Q485", 8 },
		{ 1356307200, "2012-Q4-85", 10 },
		{ -62135596800, "0001-Q1-01", 10 },
		{ -62135596800, "0001-W01-1", 10 },
		{ -62135596800, "0001-01-01", 10 },
		{ -62135596800, "0001-001", 8 },

		/* Tarantool extra ranges */
		{ -62167219200, "0000-01-01", 10 },
		{ -62167046400, "0000-W01-1", 10 },
		{ -62167219200, "0000-Q1-01", 10 },
		{ -68447116800, "-200-12-31", 10 },
		{ -377705203200, "-10000-12-31", 12 },
		{ -185604722870400, "-5879610-06-22", 14 },
		{ -185604706627200, "-5879610W521", 12 },
		{ 253402214400, "9999-12-31", 10 },
		{ 253402300800, "10000-01-01", 11 },
		{ 185480451417600, "5879611-07-11", 13 },
		{ 185480434915200, "5879611Q101", 11 },
	};
	size_t index;

	for (index = 0; index < lengthof(valid_tests); index++) {
		dt_t dt = 0;
		const char *str = valid_tests[index].string;
		size_t expected_len = valid_tests[index].len;
		int64_t expected_epoch = valid_tests[index].epoch;
		size_t len = tnt_dt_parse_iso_date(str, expected_len, &dt);
		int64_t epoch = _dt_to_epoch(dt);
		is(len, expected_len, "string '%s' parse, len %lu", str,
		   len);
		is(epoch, expected_epoch, "string '%s' parse, epoch %" PRId64,
		   str, epoch);
	}

	static const char *const invalid_tests[] = {
		"20121232",    /* Invalid day of month */
		"2012-12-310", /* Invalid day of month */
		"2012-13-24",  /* Invalid month */
		"2012367",     /* Invalid day of year */
		"2012-000",    /* Invalid day of year */
		"2012W533",    /* Invalid week of year */
		"2012-W52-8",  /* Invalid day of week */
		"2012Q495",    /* Invalid day of quarter */
		"2012-Q5-85",  /* Invalid quarter */
		"20123670",    /* Trailing digit */
		"201212320",   /* Trailing digit */
		"2012-12",     /* Reduced accuracy */
		"2012-Q4",     /* Reduced accuracy */
		"2012-Q42",    /* Invalid */
		"2012-Q1-1",   /* Invalid day of quarter */
		"2012Q/* 420", /* Invalid */
		"2012-Q-420",  /* Invalid */
		"2012Q11",     /* Incomplete */
		"2012Q1234",   /* Trailing digit */
		"2012W12",     /* Incomplete */
		"2012W1234",   /* Trailing digit */
		"2012W-123",   /* Invalid */
		"2012-W12",    /* Incomplete */
		"2012-W12-12", /* Trailing digit */
		"2012U1234",   /* Invalid */
		"2012-1234",   /* Invalid */
		"2012-X1234",  /* Invalid */
	};
	for (index = 0; index < lengthof(invalid_tests); index++) {
		dt_t dt = 0;
		const char *str = invalid_tests[index];
		size_t len = tnt_dt_parse_iso_date(str, strlen(str), &dt);
		is(len, 0, "expected failure of string '%s' parse, len %lu",
		   str, len);
	}

	/* Check strptime valid formats. */
	const struct {
		const char *fmt;
		const char *text;
	} format_tests[] = {
		{ "%A",                      "Thursday" },
		{ "%a",                      "Thu" },
		{ "%B",                      "January" },
		{ "%b",                      "Jan" },
		{ "%h",                      "Jan" },
		{ "%c",                      "Thu Jan  1 03:00:00 1970" },
		{ "%D",                      "01/01/70" },
		{ "%m/%d/%y",                "01/01/70" },
		{ "%d",                      "01" },
		{ "%Ec",                     "Thu Jan  1 03:00:00 1970" },
		{ "%Ex",                     "01/01/70" },
		{ "%EX",                     "03:00:00" },
		{ "%Ey",                     "70" },
		{ "%EY",                     "1970" },
		{ "%Od",                     "01" },
		{ "%OH",                     "03" },
		{ "%OI",                     "03" },
		{ "%Om",                     "01" },
		{ "%OM",                     "00" },
		{ "%OS",                     "00" },
		{ "%Ou",                     "4" },
		{ "%OU",                     "00" },
		{ "%Ow",                     "4" },
		{ "%OW",                     "00" },
		{ "%Oy",                     "70" },
		{ "%e",                      " 1" },
		{ "%F",                      "1970-01-01" },
		{ "%Y-%m-%d",                "1970-01-01" },
		{ "%H",                      "03" },
		{ "%I",                      "03" },
		{ "%j",                      "001" },
		{ "%k",                      " 3" },
		{ "%l",                      " 3" },
		{ "%M",                      "00" },
		{ "%m",                      "01" },
		{ "%n",                      "\n" },
		{ "%p",                      "AM" },
		{ "%R",                      "03:00" },
		{ "%H:%M",                   "03:00" },
		{ "%r",                      "03:00:00 AM" },
		{ "%I:%M:%S %p",             "03:00:00 AM" },
		{ "%S",                      "00" },
		{ "%s",                      "10800" },
		{ "%f",                      "125" },
		{ "%T",                      "03:00:00" },
		{ "%H:%M:%S",                "03:00:00" },
		{ "%t",                      "\t" },
		{ "%U",                      "00" },
		{ "%u",                      "4" },
		{ "%G",                      "1970" },
		{ "%g",                      "70" },
		{ "%v",                      " 1-Jan-1970" },
		{ "%e-%b-%Y",                " 1-Jan-1970" },
		{ "%W",                      "00" },
		{ "%w",                      "4" },
		{ "%X",                      "03:00:00" },
		{ "%x",                      "01/01/70" },
		{ "%y",                      "70" },
		{ "%Y",                      "1970" },
		{ "%z",                      "+0300" },
		{ "%%",                      "%" },
		{ "%Y-%m-%dT%H:%M:%S.%9f%z", "1970-01-01T03:00:00.125000000+0300" },
		{ "%Y-%m-%dT%H:%M:%S.%f%z",  "1970-01-01T03:00:00.125+0300" },
		{ "%Y-%m-%dT%H:%M:%S.%f",    "1970-01-01T03:00:00.125" },
		{ "%FT%T.%f",                "1970-01-01T03:00:00.125" },
		{ "%FT%T.%f%z",              "1970-01-01T03:00:00.125+0300" },
		{ "%FT%T.%9f%z",             "1970-01-01T03:00:00.125000000+0300" },
		{ "%Y-%m-%d",                "0000-01-01" },
		{ "%Y-%m-%d",                "0001-01-01" },
		{ "%Y-%m-%d",                "9999-01-01" },
		{ "%Y-%m-%d",                "10000-01-01" },
		{ "%Y-%m-%d",                "10000-01-01" },
		{ "%Y-%m-%d",                "5879611-07-11" },
	};

	for (index = 0; index < lengthof(format_tests); index++) {
		const char *fmt = format_tests[index].fmt;
		const char *text = format_tests[index].text;
		struct tnt_tm date = { .tm_epoch = 0};
		char *ptr = tnt_strptime(text, fmt, &date);
		static char buff[DT_TO_STRING_BUFSIZE];
		tnt_strftime(buff, sizeof(buff), "%FT%T%z", &date);
		isnt(ptr, NULL, "parse string '%s' using '%s' (result '%s')",
		     text, fmt, buff);
	}

	check_plan();
}

static void
parse_date_strptime_invalid_test(void)
{
	/* Check strptime invalid formats. */
	const struct {
		const char *fmt;
		const char *text;
		const char *fail_case;
	} format_fail_tests[] = {
		/* 2000-001 is 2000-01-01. */
		{
			"%m%g%j",
			"07001",
			"%j %m both are used and their months are different"
		},
		/* 2025-321 is 2025-11-17. */
		{
			"%G-%j %m",
			"2025-321 12",
			"%j %m both are used and their months are different"
		},
		/* 2025-091 is 2025-04-01, i.e. March 32. */
		{
			"%Y-%j %m",
			"2025-091 03",
			"%j %m both are used and their months are different"
		},
	};

	const unsigned tap_tests_per_iter = 2;
	plan(tap_tests_per_iter * lengthof(format_fail_tests));
	for (size_t index = 0; index < lengthof(format_fail_tests); index++) {
		TAP_TEST_LOCATION();
		const char *fmt = format_fail_tests[index].fmt;
		const char *text = format_fail_tests[index].text;
		const char *fail_case = format_fail_tests[index].fail_case;

		struct tnt_tm tm = { 0 };
		char *ptr = tnt_strptime(text, fmt, &tm);
		is(ptr, NULL, "tnt_strptime parse string '%s' "
		   "using '%s' must fail on: %s",
		   text, fmt, fail_case);

		struct datetime date = { 0 };
		size_t res = datetime_strptime(&date, text, fmt);
		is(res, 0, "datetime_strptime fail to"
		   " parse string '%s' using '%s'",
		   text, fmt);
	}

	check_plan();
}

static void
mp_datetime_test()
{
	static struct {
		int64_t     secs;
		uint32_t    nsec;
		uint32_t    offset;
		uint32_t    len;
	} tests[] = {
		{ /* '1970-01-01T02:00+02:00' */ 0, 0, 120, 18 },
		{ /* '1970-01-01T01:30+01:30' */ 0, 0, 90, 18 },
		{ /* '1970-01-01T01:00+01:00' */ 0, 0, 60, 18 },
		{ /* '1970-01-01T00:01+00:01' */ 0, 0, 1, 18 },
		{ /* '1970-01-01T00:00Z' */ 0, 0, 0, 10 },
		{ /* '1969-12-31T23:59-00:01' */ 0, 0, -1, 18 },
		{ /* '1969-12-31T23:00-01:00' */ 0, 0, -60, 18 },
		{ /* '1969-12-31T22:30-01:30' */ 0, 0, -90, 18 },
		{ /* '1969-12-31T22:00-02:00' */ 0, 0, -120, 18 },
		{ /* '1970-01-01T00:00:00.123456789Z' */ 0, 123456789, 0, 18 },
		{ /* '1970-01-01T00:00:00.123456Z' */ 0, 123456000, 0, 18 },
		{ /* '1970-01-01T00:00:00.123Z' */ 0, 123000000, 0, 18 },
		{ /* '1973-11-29T21:33:09Z' */ 123456789, 0, 0, 10 },
		{ /* '2013-10-28T17:51:56Z' */ 1382982716, 0, 0, 10 },
		{ /* '9999-12-31T23:59:59Z' */ 253402300799, 0, 0, 10 },
		{ /* '9999-12-31T23:59:59.123456789Z' */ 253402300799,
		  123456789, 0, 18 },
		{ /* '9999-12-31T23:59:59.123456789-02:00' */ 253402300799,
		  123456789, -120, 18 },
	};
	size_t index;

	plan(85);
	for (index = 0; index < lengthof(tests); index++) {
		struct datetime date = {
			tests[index].secs,
			tests[index].nsec,
			tests[index].offset,
			0
		};
		char buf[24], *data = buf;
		const char *data1 = buf;
		struct datetime ret;

		char *end = mp_encode_datetime(data, &date);
		uint32_t len = mp_sizeof_datetime(&date);
		is(len, tests[index].len, "len %u, expected len %u",
		   len, tests[index].len);
		is(end - data, len,
		   "tnt_mp_sizeof_datetime(%d) == encoded length %ld",
		   len, end - data);

		struct datetime *rc = mp_decode_datetime(&data1, &ret);
		is(rc, &ret, "mp_decode_datetime() return code");
		is(data1, end, "data1 == end (%lu)", data1 - end);
		is(datetime_compare(&date, &ret), 0, "datetime_compare(&date, &ret)");
	}
	check_plan();
}

static void
mp_datetime_unpack_valid_checks(void)
{
	/* Binary, message-pack representation of datetime
	 * payload in MP value
	 */
	struct binary_datetime {
		/** Seconds since Epoch. */
		int64_t epoch;
		/** Nanoseconds, if any. */
		int32_t nsec;
		/** Offset in minutes from UTC. */
		int16_t tzoffset;
		/** Olson timezone id */
		int16_t tzindex;
	};

	static struct binary_datetime invalid_values[] = {
		{.epoch = MAX_EPOCH_SECS_VALUE + 1},
		{.epoch = MIN_EPOCH_SECS_VALUE - 1},
		{.nsec = MAX_NANOS_PER_SEC},
		{.nsec = -1},
		{.tzoffset = MIN_TZOFFSET - 1},
		{.tzoffset = MAX_TZOFFSET + 1},
		{.tzindex = MAX_TZINDEX + 1},
		{.tzindex = -1},
	};

	static struct binary_datetime valid_values[] = {
		{.epoch = MAX_EPOCH_SECS_VALUE},
		{.epoch = MIN_EPOCH_SECS_VALUE},
		{.nsec = MAX_NANOS_PER_SEC - 1},
		{.nsec = 0},
		{.tzoffset = MIN_TZOFFSET},
		{.tzoffset = MAX_TZOFFSET},
		{.tzindex = MAX_TZINDEX},
		{.tzindex = 0},
	};
	size_t index;
	const char *p;
	struct datetime date;

	plan(24);
	for (index = 0; index < lengthof(valid_values); index++) {
		struct binary_datetime value = valid_values[index];
		p = (char *)&value;
		memset(&date, 0, sizeof(date));
		struct datetime *dt = datetime_unpack(&p, sizeof(value), &date);
		isnt(dt, NULL, "datetime_unpack() is not NULL");
		is((int64_t)dt->epoch, value.epoch, "epoch value expected");
	}

	for (index = 0; index < lengthof(valid_values); index++) {
		struct binary_datetime value = invalid_values[index];
		p = (char *)&value;
		memset(&date, 0, sizeof(date));
		struct datetime *dt = datetime_unpack(&p, sizeof(value), &date);
		is(dt, NULL, "datetime_unpack() is NULL");
	}
	check_plan();
}

static void
datetime_local_time_out_of_range_checks(void)
{
	/* Iproto and storage take them: the epoch is in range. */
	static const struct datetime local_out_of_range[] = {
		{.epoch = MIN_EPOCH_SECS_VALUE, .tzoffset = -1},
		{.epoch = MIN_EPOCH_SECS_VALUE, .tzoffset = MIN_TZOFFSET},
	};
	char buf[DT_TO_STRING_BUFSIZE];
	size_t i;

	plan(2 * lengthof(local_out_of_range));
	for (i = 0; i < lengthof(local_out_of_range); i++) {
		const struct datetime *date = &local_out_of_range[i];
		uint32_t len = datetime_pack(buf, date) - buf;
		ok(datetime_validate(date), "valid");
		is(mp_validate_datetime(buf, len), 0, "valid msgpack");
	}
	check_plan();
}

static void
datetime_local_day_out_of_range_test(void)
{
	/* Storage keeps it: its local time is a day before the range. */
	struct datetime date = {
		.epoch = MIN_EPOCH_SECS_VALUE,
		.tzoffset = MIN_TZOFFSET,
	};
	char buf[DT_TO_STRING_BUFSIZE];

	plan(4);
	datetime_to_string(&date, buf, sizeof(buf));
	is_str(buf, "-5879610-06-22T12:00:00-1200", "the first day");
	is(datetime_year(&date), -5879610, "year");
	is(datetime_month(&date), 6, "month");
	is(datetime_day(&date), 22, "day");
	check_plan();
}

static int
mp_fprint_ext_test(FILE *file, const char **data, int depth)
{
	(void)depth;
	int8_t type;
	uint32_t len = mp_decode_extl(data, &type);
	if (type != MP_DATETIME)
		return fprintf(file, "undefined");
	return mp_fprint_datetime(file, data, len);
}

static int
mp_snprint_ext_test(char *buf, int size, const char **data, int depth)
{
        (void)depth;
        int8_t type;
        uint32_t len = mp_decode_extl(data, &type);
        if (type != MP_DATETIME)
                return snprintf(buf, size, "undefined");
        return mp_snprint_datetime(buf, size, data, len);
}

static void
mp_print_test(void)
{
	plan(5);
	header();

	mp_snprint_ext = mp_snprint_ext_test;
	mp_fprint_ext = mp_fprint_ext_test;

	char sample[64];
	char buffer[64];
	char str[64];
	struct datetime date = {0, 0, 0, 0}; // 1970-01-01T00:00Z

	mp_encode_datetime(buffer, &date);
	int sz = datetime_to_string(&date, str, sizeof(str));
	int rc = mp_snprint(NULL, 0, buffer);
	is(rc, sz, "correct mp_snprint size %u with empty buffer", rc);
	rc = mp_snprint(str, sizeof(str), buffer);
	is(rc, sz, "correct mp_snprint size %u", rc);
	datetime_to_string(&date, sample, sizeof(sample));
	is(strcmp(str, sample), 0, "correct mp_snprint result");

	FILE *f = tmpfile();
	rc = mp_fprint(f, buffer);
	is(rc, sz, "correct mp_fprint size %u", sz);
	rewind(f);
	rc = fread(str, 1, sizeof(str), f);
	str[rc] = 0;
	is(strcmp(str, sample), 0, "correct mp_fprint result %u", rc);
	fclose(f);

	mp_snprint_ext = mp_snprint_ext_default;
	mp_fprint_ext = mp_fprint_ext_default;

	footer();
	check_plan();
}

static void
interval_from_map_test(void)
{
	plan(12);
	header();

	struct interval iv;
	char buffer[128];
	int rc = mp_format(buffer, sizeof(buffer), "{%s%d}", "year", 100);
	fail_if(rc >= (int)sizeof(buffer));
	rc = interval_from_map(&iv, buffer);
	is(rc, 0, "normal year");
	const char *suboptimal_data =
		"\x81\xa4year\xd3\x00\xff\xff\xff\xff\xff\xff\xff";
	rc = interval_from_map(&iv, suboptimal_data);
	is(rc, -1, "too big year inside mp_int");

	mp_format(buffer, sizeof(buffer), "{%s%d}", "years", 1);
	is(interval_from_map(&iv, buffer), -1, "unknown key");
	mp_format(buffer, sizeof(buffer), "{%s%d%s%d}", "day", 1, "x", 1);
	is(interval_from_map(&iv, buffer), -1, "unknown key after a field");
	mp_format(buffer, sizeof(buffer), "{%s%d}", "ye", 1);
	is(interval_from_map(&iv, buffer), -1, "start of the name of a field");
	mp_format(buffer, sizeof(buffer), "{%s%d}", "", 1);
	is(interval_from_map(&iv, buffer), -1, "empty key");
	mp_format(buffer, sizeof(buffer), "{%d%d}", 1, 1);
	is(interval_from_map(&iv, buffer), -1, "key is not a string");
	mp_format(buffer, sizeof(buffer), "{%s%s}", "adjust", "la");
	is(interval_from_map(&iv, buffer), -1, "start of an adjust value");
	mp_format(buffer, sizeof(buffer), "{%s%s}", "adjust", "last");
	is(interval_from_map(&iv, buffer) == 0 && iv.adjust == DT_SNAP, true,
	   "adjust value");
	mp_format(buffer, sizeof(buffer), "{%s%s}", "adjust", "LAST");
	is(interval_from_map(&iv, buffer), -1, "adjust value in upper case");
	mp_format(buffer, sizeof(buffer), "{%s%s}", "day", "1");
	is(interval_from_map(&iv, buffer), -1, "value is a string");
	mp_format(buffer, sizeof(buffer), "{%s%d%s%d}", "day", 1, "day", 2);
	is(interval_from_map(&iv, buffer), -1, "repeated key");

	footer();
	check_plan();
}

static void
datetime_from_map_test(void)
{
	plan(7);
	header();

	struct datetime dt;
	char buffer[128];
	mp_format(buffer, sizeof(buffer), "{%s%d}", "day", 2);
	is(datetime_from_map(&dt, buffer) == 0 &&
	   dt.epoch == SECS_PER_DAY, true, "day");
	mp_format(buffer, sizeof(buffer), "{%s%d}", "days", 2);
	is(datetime_from_map(&dt, buffer), -1, "unknown key");
	mp_format(buffer, sizeof(buffer), "{%s%d%s%d}", "day", 2, "x", 1);
	is(datetime_from_map(&dt, buffer), -1, "unknown key after a field");
	mp_format(buffer, sizeof(buffer), "{%s%d}", "d", 2);
	is(datetime_from_map(&dt, buffer), -1, "start of the name of a field");
	mp_format(buffer, sizeof(buffer), "{%s%d}", "", 2000);
	is(datetime_from_map(&dt, buffer), -1, "empty key");
	mp_format(buffer, sizeof(buffer), "{%d%d}", 1, 1);
	is(datetime_from_map(&dt, buffer), -1, "key is not a string");
	mp_format(buffer, sizeof(buffer), "{%s%d%s%d}", "day", 2, "day", 3);
	is(datetime_from_map(&dt, buffer), -1, "repeated key");

	footer();
	check_plan();
}

static void
datetime_parse_unterminated_test(void)
{
	const char *samples[] = {
		"2012-12-24T15:30:00Z",
		"2012-12-24 15:30 MSK",
		"2012-12-24 15:30 Europe/Moscow",
		"2012-12-24 15:30 America/New_York",
		"2012-12-24 15:30 Europe/Paris",
		"2012-12-24 15:30 Asia/Tokyo",
		"2012-12-24 15:30 Africa/Accra",
	};

	plan(3 * lengthof(samples));
	header();

	for (size_t i = 0; i < lengthof(samples); i++) {
		const char *s = samples[i];
		size_t len = strlen(s);

		char buf[64];
		fail_if(len >= sizeof(buf));
		memset(buf, 'x', sizeof(buf));
		memcpy(buf, s, len);

		struct datetime got;
		ssize_t rc = datetime_parse_full(&got, buf, len);
		is(rc, (ssize_t)len, "consumes the trailing zone of '%s'", s);

		struct datetime ref;
		datetime_parse_full(&ref, s, len);
		is(got.epoch, ref.epoch,
		   "same epoch as NUL-terminated input for '%s'", s);
		is(got.tzoffset, ref.tzoffset,
		   "same tzoffset as NUL-terminated input for '%s'", s);
	}

	footer();
	check_plan();
}

static void
datetime_parse_exact_buffer_test(void)
{
	const char *samples[] = {
		"2012-12-24",
		"2012-12-24T17",
		"2012-12-24 17",
		"2012-12-24T17:30",
		"2012-12-24T17:30:00",
		"2012-12-24T17:30+01",
		"2012-12-24T17:30 MSK",
	};

	plan(lengthof(samples));
	header();

	for (size_t i = 0; i < lengthof(samples); i++) {
		size_t len = strlen(samples[i]);
		char *buf = xmalloc(len);
		memcpy(buf, samples[i], len);

		struct datetime date = {.epoch = 0};
		ssize_t rc = datetime_parse_full(&date, buf, len);
		is(rc, (ssize_t)len, "consumes '%s' without looking past it",
		   samples[i]);
		free(buf);
	}

	footer();
	check_plan();
}

static void
datetime_parse_trailer_test(void)
{
#define S(s) {s, sizeof(s) - 1}
	struct datetime_sample rejected[] = {
		S("2012-12-24 15:30Z 12:00"),
		S("2012-12-24 15:30 MSK 12:00"),
		S("2012-12-24 15:30 MSK, note"),
		S("2012-12-24 15:30 UTC 12:00"),
		S("2012-12-24 15:30 Europe/Moscow 12:00"),
		S("2012-12-24 15:30 America/New_York 12:00"),
		S("2012-12-24 15:30:00Z "),
		S("2012-12-24T "),
		S("2024-07-31T17/P1DT1H"),
		S("2021-08-20 22:59:59 +180"),
		S("2024-08-28 00:00:00.0 +00:00:"),
		S("2024-08-28 00:00:00.0 +00:00:01"),
		S("2024-08-28 00:00:00.0 +05:30:45"),
		S("2012-12-24 15:30Z\0junk"),
	};

	struct datetime_sample accepted[] = {
		S("2012-12-24T"),
		S("2012-12-24t"),
		S("2012-12-24 "),
		S("2012-12-24 15:30 "),
		S("2012-12-24 15:30:00 "),
		S("2024-07-31T17.5"),
		S("2024-07-31T17.5+03:00"),
		S("2024-07-31T17:30.5"),
		S("2024-08-28 00:00:00.0 +00:00:00"),
		S("2024-08-28 00:00:00.0 -05:30:00"),
	};
#undef S

	plan(2 * lengthof(rejected) + lengthof(accepted));
	header();

	for (size_t i = 0; i < lengthof(rejected); i++) {
		struct datetime date = {.epoch = INT64_MIN};
		ssize_t rc = datetime_parse_full(&date, rejected[i].str,
						 rejected[i].len);
		is(rc, -1, "rejected trailer in '%s'", rejected[i].str);
		is(date.epoch, INT64_MIN, "output is intact for '%s'",
		   rejected[i].str);
	}

	for (size_t i = 0; i < lengthof(accepted); i++) {
		struct datetime date = {.epoch = 0};
		ssize_t rc = datetime_parse_full(&date, accepted[i].str,
						 accepted[i].len);
		is(rc, (ssize_t)accepted[i].len, "consumes '%s' in full",
		   accepted[i].str);
	}

	footer();
	check_plan();
}

/*
 * A datetime from MsgPack may carry a zone index unknown to this version:
 * a hole in the zone table or MAX_TZINDEX, which is past its end. Such a
 * datetime works as one with a fixed offset.
 */
static void
datetime_unknown_tzindex_test(void)
{
	int16_t hole = 1;
	while (timezone_name(hole) != NULL)
		hole++;
	const int16_t indexes[] = {hole, MAX_TZINDEX};

	plan(6 * lengthof(indexes));
	header();

	for (size_t i = 0; i < lengthof(indexes); i++) {
		int16_t tzindex = indexes[i];
		struct datetime date = {.tzoffset = 180, .tzindex = tzindex};
		char buf[DT_TO_STRING_BUFSIZE];

		datetime_to_string(&date, buf, sizeof(buf));
		is(strcmp(buf, "1970-01-01T03:00:00+0300"), 0,
		   "tzindex %d: string '%s'", tzindex, buf);
		datetime_strftime(&date, buf, sizeof(buf), "%z%Z");
		is(strcmp(buf, "+0300"), 0, "tzindex %d: format '%s'",
		   tzindex, buf);
		ok(!datetime_isdst(&date), "tzindex %d: no DST", tzindex);

		struct interval hour = {.hour = 1};
		is(datetime_increment_by(&date, 1, &hour), 0,
		   "tzindex %d: add an hour", tzindex);
		is(date.epoch, 3600, "tzindex %d: epoch after an hour",
		   tzindex);
		is(date.tzoffset, 180, "tzindex %d: offset after an hour",
		   tzindex);
	}

	footer();
	check_plan();
}

/*
 * The rules of each zone are cached by its index: switching zones and
 * resetting the cache must give the same offsets.
 */
static void
datetime_zone_cache_test(void)
{
	static const struct {
		const char *str;
		int tzoffset;
	} zones[] = {
		{"2026-09-24 10:00 Europe/Moscow", 180},
		{"2026-09-24 10:00 America/New_York", -240},
	};

	plan(2 * lengthof(zones));
	header();

	/* Resetting an empty cache must not free anything. */
	timezone_reload();
	timezone_reload();

	for (int round = 0; round < 2; round++) {
		int mismatches[lengthof(zones)] = {0};
		for (int i = 0; i < 1000; i++) {
			for (size_t z = 0; z < lengthof(zones); z++) {
				const char *s = zones[z].str;
				struct datetime date;
				ssize_t len = (ssize_t)strlen(s);
				if (datetime_parse_full(&date, s, len) != len ||
				    date.tzoffset != zones[z].tzoffset)
					mismatches[z]++;
			}
		}
		for (size_t z = 0; z < lengthof(zones); z++)
			is(mismatches[z], 0, "round %d: '%s'", round,
			   zones[z].str);
		timezone_reload();
	}

	footer();
	check_plan();
}

/*
 * A failure to read the rules of a zone that can be temporary, like
 * EMFILE, is not cached: the zone works once the descriptors are back.
 */
static void
datetime_zone_retry_test(void)
{
	const char *s = "2026-09-24 10:00 America/New_York";
	ssize_t len = (ssize_t)strlen(s);
	struct datetime date;

	plan(2);
	header();

	timezone_reload();
	struct rlimit limit;
	fail_if(getrlimit(RLIMIT_NOFILE, &limit) != 0);
	struct rlimit low = limit;
	low.rlim_cur = MIN(limit.rlim_cur, (rlim_t)64);
	fail_if(setrlimit(RLIMIT_NOFILE, &low) != 0);
	int fds[64];
	size_t count = 0;
	while (count < lengthof(fds) &&
	       (fds[count] = open("/dev/null", O_RDONLY)) >= 0)
		count++;
	is(datetime_parse_full(&date, s, len), -1,
	   "no zone without free descriptors");
	for (size_t i = 0; i < count; i++)
		close(fds[i]);
	fail_if(setrlimit(RLIMIT_NOFILE, &limit) != 0);
	is(datetime_parse_full(&date, s, len), len,
	   "the zone is read once descriptors are free");

	footer();
	check_plan();
}

/*
 * A format that ends with '%' or with '%' and digits ends there. The bytes
 * after the terminating 0 must not get into the result or its length.
 */
static void
datetime_strftime_format_end_test(void)
{
	static const struct {
		const char fmt[16];
		const char *res;
	} tests[] = {
		{"abc%\0XYZ", "abc"},
		{"abc%3\0XYZ", "abc3"},
		{"abc%12\0XYZ", "abc12"},
	};

	plan(2 * lengthof(tests));
	header();

	struct datetime date = {0};
	for (size_t i = 0; i < lengthof(tests); i++) {
		char buf[64];
		size_t len = datetime_strftime(&date, buf, sizeof(buf),
					       tests[i].fmt);
		is(len, strlen(tests[i].res), "length for '%s'",
		   tests[i].fmt);
		is(strcmp(buf, tests[i].res), 0, "result for '%s' is '%s'",
		   tests[i].fmt, buf);
	}

	footer();
	check_plan();
}

/*
 * Counts the buffer sizes from 0 to the full length + 1 where the result or
 * the buffer of tnt_strftime() differs from snprintf() of the same text.
 */
static int
strftime_mismatches(const char *fmt, const struct tnt_tm *tm, const char *want)
{
	int mismatches = 0;
	size_t want_len = strlen(want);
	for (size_t size = 0; size <= want_len + 1; size++) {
		char buf_result[32], buf_expected[32];
		memset(buf_result, 'x', sizeof(buf_result));
		memset(buf_expected, 'x', sizeof(buf_expected));
		size_t got_len = tnt_strftime(buf_result, size, fmt, tm);
		snprintf(buf_expected, size, "%s", want);
		if (got_len != want_len ||
		    memcmp(buf_result, buf_expected, sizeof(buf_result)) != 0)
			mismatches++;
	}
	return mismatches;
}

/*
 * 2-digit fields and literal characters skip snprintf(), the other values
 * and the small buffers do not: the results must be the same.
 */
static void
datetime_strftime_fast_path_test(void)
{
	plan(3);
	header();

	int mismatches = 0;
	for (int n = -11; n <= 111; n++) {
		struct tnt_tm tm = {.tm_mday = n};
		char want[16];
		snprintf(want, sizeof(want), "%02d", n);
		mismatches += strftime_mismatches("%d", &tm, want);
	}
	is(mismatches, 0, "%%d is snprintf(\"%%02d\") for -11..111");

	mismatches = 0;
	struct tnt_tm tm = {0};
	for (int c = 1; c <= 255; c++) {
		if (c == '%')
			continue;
		char fmt[2] = {c, '\0'};
		mismatches += strftime_mismatches(fmt, &tm, fmt);
	}
	is(mismatches, 0, "a literal is snprintf(\"%%c\") for all bytes");

	tm = (struct tnt_tm){.tm_year = 2026 - 1900, .tm_mon = 0,
			     .tm_mday = 2, .tm_hour = 3, .tm_min = 4};
	is(strftime_mismatches("%Y-%m-%d %H:%M", &tm, "2026-01-02 03:04"), 0,
	   "'%%Y-%%m-%%d %%H:%%M' for each buffer size");

	footer();
	check_plan();
}

int
main(void)
{
	plan(19);
	datetime_test();
	tostring_datetime_test();
	parse_date_test();
	parse_date_strptime_invalid_test();
	mp_datetime_unpack_valid_checks();
	datetime_local_time_out_of_range_checks();
	datetime_local_day_out_of_range_test();
	mp_datetime_test();
	mp_print_test();
	interval_from_map_test();
	datetime_from_map_test();
	datetime_parse_unterminated_test();
	datetime_parse_exact_buffer_test();
	datetime_parse_trailer_test();
	datetime_unknown_tzindex_test();
	datetime_zone_cache_test();
	datetime_zone_retry_test();
	datetime_strftime_format_end_test();
	datetime_strftime_fast_path_test();

	return check_plan();
}
