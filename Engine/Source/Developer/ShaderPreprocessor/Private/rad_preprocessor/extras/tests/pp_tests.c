// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Self-contained test suite for rad_preprocessor. All input comes from in-memory strings.
//
// The library sources are compiled into this file, so it builds with a single command from this directory:
//
//    clang -O2 -msse4.2 pp_tests.c -o pp_tests
//    cl /O2 pp_tests.c
//
// Run with no arguments to run every test, or with a substring to run only the tests whose names contain it.
// Failures are reported on stderr, the pass/fail counts on stdout. Exits with 0 only if every test passed.
//
// The file can also be #included into a C++ test framework that already defines CHECK(condition) such as
// Catch2 or similar frameworks. In that case:
//  - the library isn't compiled in; the includer links against its own build of it,
//  - CHECK is the framework's, so every CHECK below must also be a valid Catch2 assertion (wrap any
//    expression using && or || in an extra pair of parentheses), and must not be used as a value,
//  - there is no main(): the includer installs test_load, test_free, test_resolve, test_custom_begin and
//    test_custom_end as the preprocessor callbacks, runs the entries of pp_tests_list with pp_tests_run, and
//    defines pp_tests_expect_asserts_begin/end.

#ifndef CHECK
#define PP_TESTS_STANDALONE 1
#endif

#ifdef PP_TESTS_STANDALONE
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef PP_TESTS_STANDALONE

// Route library asserts to the harness, so a test can expect them (e.g. for a malformed pp_define) and an
// unexpected one fails the current test instead of aborting the run.
static void test_assert_failed(const char* file, int line, const char* expression, const char* format);
#define RAD_COMMON_ASSERT(expr) ((expr) ? (void)0 : test_assert_failed(__FILE__, __LINE__, #expr, ""))
#define RAD_COMMON_ASSERTF(expr, fmt, ...) ((expr) ? (void)0 : test_assert_failed(__FILE__, __LINE__, #expr, fmt))

#include "../../preprocessor.c"
#include "../../cond_expr.c"
#include "../../rad_ds.c"
#include "../../rad_alloc.c"

#else

#include "../../preprocessor.h"
#include "../../cond_expr.h"
#include "../../rad_alloc.h"
#include "../../rad_ds.h"

#endif

//////////////////////////////////////////////////////////////////////////////
//
//  Harness
//

// Library asserts expected by a test are counted between these calls. 'match' is a substring of the expected
// assert messages; the result is the number of matching asserts.
void pp_tests_expect_asserts_begin(const char* match);
int pp_tests_expect_asserts_end(void);

#ifdef PP_TESTS_STANDALONE

static const char* g_test_name;
static int g_test_failed;
static int g_quiet;	 // don't report failed checks (used for known issues)
static int g_num_checks;
static int g_asserts;  // asserts that no test expected
static int g_matched_asserts;
static const char* g_assert_match;
static char g_last_assert[512];

static void print_context(void);

static void test_assert_failed(const char* file, int line, const char* expression, const char* format)
{
	if (g_assert_match != NULL && (strstr(expression, g_assert_match) != NULL || strstr(format, g_assert_match) != NULL))
	{
		++g_matched_asserts;
		return;
	}
	++g_asserts;
	snprintf(g_last_assert, sizeof(g_last_assert), "%s(%d): assert(%s) %s", file, line, expression, format);
}

void pp_tests_expect_asserts_begin(const char* match)
{
	g_assert_match = match;
	g_matched_asserts = 0;
}

int pp_tests_expect_asserts_end(void)
{
	g_assert_match = NULL;
	return g_matched_asserts;
}

// extra information for the next failed check
static void pp_note(const char* text)
{
	if (!g_quiet)
		fprintf(stderr, "    %s\n", text);
}

static int check_impl(int ok, const char* expression, const char* file, int line)
{
	++g_num_checks;
	if (!ok && !g_quiet)
	{
		fprintf(stderr, "%s(%d): [%s] check failed: %s\n", file, line, g_test_name, expression);
		// show what the preprocessor produced the first time a test fails
		if (!g_test_failed)
			print_context();
	}
	if (!ok)
		g_test_failed = 1;
	return ok;
}

#define CHECK(cond) check_impl((cond) != 0, #cond, __FILE__, __LINE__)

#else

static void pp_note(const char* text)
{
	UNSCOPED_INFO(text);
}

#endif // PP_TESTS_STANDALONE

//////////////////////////////////////////////////////////////////////////////
//
//  In-memory files and callbacks
//

#define MAIN_FILE "main.hlsl"
#define MAX_FILES 8

typedef struct
{
	const char* name;
	const char* text;
	size_t size;  // bytes of 'text' to provide, which may extend past its first NUL; 0 means strlen(text)
} test_file;

typedef struct
{
	test_file files[MAX_FILES];
	int num_files;
	int loads;
	int frees;
	char last_parent[256];

	// custom macro handler state
	int echo;  // return the invocation text unchanged
	int fail;  // return NULL
	int begin_calls;
	int end_calls;
	int end_original_matched;	  // end was passed the same text pointer that begin received
	int end_substitution_matched;  // end was passed the same substitution pointer that begin returned
	int saw_marker;			// the handler was handed the preprocessor's private 0x01 marker
	const char* begin_text;
	const char* begin_result;
	char invocation[1024];
} test_context;

// the callback contract requires 15 readable bytes past the NUL
static const char custom_substitution[64] = "CUSTOM_SUBSTITUTION";

static const char* test_load(const char* filename, void* custom_context, size_t* out_length)
{
	test_context* ctx = (test_context*)custom_context;
	int i;
	for (i = 0; i < ctx->num_files; ++i)
	{
		const test_file* f = &ctx->files[i];
		if (strcmp(f->name, filename) == 0)
		{
			size_t size = f->size ? f->size : strlen(f->text);
			// copy into a fresh, exactly sized allocation so memory checkers catch reads past the padding
			char* data = (char*)calloc(size + 16, 1);
			if (data == NULL)
			{
				continue;
			}
			memcpy(data, f->text, size);
			*out_length = strlen(f->text);
			++ctx->loads;
			return data;
		}
	}
	return NULL;
}

static void test_free(const char* filename, const char* loaded_file, void* custom_context)
{
	(void)filename;
	++((test_context*)custom_context)->frees;
	free((void*)loaded_file);
}

static const char* test_resolve(const char* path, unsigned int path_len, const char* parent, void* custom_context)
{
	test_context* ctx = (test_context*)custom_context;
	int i;
	snprintf(ctx->last_parent, sizeof(ctx->last_parent), "%s", parent);
	for (i = 0; i < ctx->num_files; ++i)
		if (strlen(ctx->files[i].name) == path_len && strncmp(ctx->files[i].name, path, path_len) == 0)
			return ctx->files[i].name;	// stable for the lifetime of the run, as required
	return NULL;
}

static const char* test_custom_begin(const char* original_text, void* custom_context)
{
	test_context* ctx = (test_context*)custom_context;
	++ctx->begin_calls;
	snprintf(ctx->invocation, sizeof(ctx->invocation), "%s", original_text);
	if (strchr(original_text, '\x01') != NULL)
		ctx->saw_marker = 1;
	ctx->begin_text = original_text;
	ctx->begin_result = ctx->fail ? NULL : ctx->echo ? original_text : custom_substitution;
	return ctx->begin_result;
}

static void test_custom_end(const char* original_text, void* custom_context, const char* substitution_text)
{
	test_context* ctx = (test_context*)custom_context;
	++ctx->end_calls;
	ctx->end_original_matched = (original_text == ctx->begin_text);
	ctx->end_substitution_matched = (substitution_text == ctx->begin_result);
}

//////////////////////////////////////////////////////////////////////////////
//
//  Running the preprocessor
//

typedef struct
{
	char* out;
	pp_diagnostic* pd;
	int num_pd;
	char* norm;	 // 'out' with whitespace normalized, see normalize_whitespace
	test_context ctx;
} pp_result;

static pp_result g_result;

// Collapses each run of spaces and tabs to one space and drops leading and trailing runs, so expectations only
// say where the preprocessor leaves a gap, not how wide it is. Line breaks are kept. The expectations are
// written with the gaps the preprocessor actually emits around substituted arguments, e.g. "x = a b ;".
static char* normalize_whitespace(const char* text)
{
	char* result = (char*)malloc(strlen(text) + 1);
	char* d = result;
	int gap = 0;
	for (; *text; ++text)
	{
		if (*text == ' ' || *text == '\t')
		{
			gap = (d != result);
		}
		else
		{
			if (gap)
				*d++ = ' ';
			gap = 0;
			*d++ = *text;
		}
	}
	*d = 0;
	return result;
}

static void reset_result(void)
{
	preprocessor_file_free(g_result.out, g_result.pd);
	free(g_result.norm);
	memset(&g_result, 0, sizeof(g_result));
}

// Prepares a fresh context; add files to it before calling run_context
static test_context* new_context(void)
{
	reset_result();
	return &g_result.ctx;
}

static void add_file(test_context* ctx, const char* name, const char* text)
{
	ctx->files[ctx->num_files].name = name;
	ctx->files[ctx->num_files].text = text;
	ctx->num_files++;
}

static pp_result* run_context(struct macro_definition** macros, int num_macros, char* inline_buffer, size_t inline_size)
{
	g_result.out = preprocess_file(MAIN_FILE, &g_result.ctx, macros, num_macros, &g_result.pd, &g_result.num_pd, inline_buffer, inline_size);
	g_result.norm = normalize_whitespace(g_result.out ? g_result.out : "");
	return &g_result;
}

static pp_result* run_with_macros(const char* source, struct macro_definition** macros, int num_macros, int run_prepare)
{
	char* copy = NULL;
	if (run_prepare)
	{
		// make a local copy so we can modify the text in-place
		copy = RAD_COMMON_STRDUP(source);
		preprocess_file_prepare(copy, strlen(source));
		source = copy;
	}

	add_file(new_context(), MAIN_FILE, source);
	pp_result* result = run_context(macros, num_macros, NULL, 0);
	if (run_prepare)
	{
		RAD_COMMON_FREE(copy);
	}
	return result;
}

static pp_result* run(const char* source)
{
	return run_with_macros(source, NULL, 0, 0);
}

static pp_result* run_with_prepare(const char* source)
{
	return run_with_macros(source, NULL, 0, 1);
}


#ifdef PP_TESTS_STANDALONE
static void print_context(void)
{
	int i;
	if (g_asserts != 0 && g_last_assert[0])
		fprintf(stderr, "    last library assert: %s\n", g_last_assert);
	if (g_result.ctx.num_files == 0)
		return;
	for (i = 0; i < g_result.num_pd; ++i)
		fprintf(stderr, "    diagnostic: %s\n", g_result.pd[i].message);
	fprintf(stderr, "    output (whitespace normalized):\n%s\n", g_result.out ? g_result.norm : "    <null>");
}
#endif

// output contains 'text' verbatim
static int contains(const pp_result* r, const char* text)
{
	return r->out != NULL && strstr(r->out, text) != NULL;
}

// normalized output contains 'text', which is written with single spaces
static int ncontains(const pp_result* r, const char* text)
{
	return strstr(r->norm, text) != NULL;
}

// as contains, but searching the whole reported size rather than stopping at a NUL
static int buffer_contains(const pp_result* r, const char* text)
{
	int size = preprocessor_file_size(r->out);
	int len = (int)strlen(text);
	int i;
	for (i = 0; i + len <= size; ++i)
		if (memcmp(r->out + i, text, len) == 0)
			return 1;
	return 0;
}

static int has_diag(const pp_result* r, const char* text)
{
	int i;
	for (i = 0; i < r->num_pd; ++i)
		if (r->pd[i].message != NULL && strstr(r->pd[i].message, text) != NULL)
			return 1;
	return 0;
}

static int diag_line(const pp_result* r, int index)
{
	return (index < r->num_pd && r->pd[index].where != NULL) ? r->pd[index].where[0].line_number : -1;
}

static int has_errors(const pp_result* r)
{
	int i;
	for (i = 0; i < r->num_pd; ++i)
		if (r->pd[i].error_level == PP_RESULT_MODE_error)
			return 1;
	return 0;
}

static int evaluate(const char* expression, int* error)
{
	char buffer[256];
	snprintf(buffer, sizeof(buffer), "%s", expression);
	return evaluate_integer_constant_expression(buffer, error);
}

// Builds 'open' x depth + 'middle' + 'close' x depth into an allocated string
static char* repeat_around(const char* open, int depth, const char* middle, const char* close)
{
	size_t open_length = strlen(open), middle_length = strlen(middle), close_length = strlen(close);
	char* s = (char*)malloc((open_length + close_length) * depth + middle_length + 1);
	char* d = s;
	int i;
	for (i = 0; i < depth; ++i, d += open_length)
		memcpy(d, open, open_length);
	memcpy(d, middle, middle_length);
	d += middle_length;
	for (i = 0; i < depth; ++i, d += close_length)
		memcpy(d, close, close_length);
	*d = 0;
	return s;
}

//////////////////////////////////////////////////////////////////////////////
//
//  Conditional expressions
//

static void test_conditional_expression(void)
{
	static const struct
	{
		const char* expression;
		int error;
		int value;	// only checked when error is CE_RESULT_ok
	} cases[] = {
		{"4+3*2", CE_RESULT_ok, 10},
		{"4+3*2==10", CE_RESULT_ok, 1},
		{"4-3*2", CE_RESULT_ok, -2},
		{"-4/2u", CE_RESULT_ok, -2},
		{"4u-5", CE_RESULT_ok, -1},
		{"4U-5", CE_RESULT_ok, -1},
		{"2/1", CE_RESULT_ok, 2},
		{"0x10 + 010", CE_RESULT_ok, 24},
		{"!0 + ~0", CE_RESULT_ok, 0},
		{"(1 < 2) + (2 <= 2) + (3 > 2) + (3 >= 4) + (1 != 2)", CE_RESULT_ok, 4},
		{"6 & 3 | 8 ^ 1", CE_RESULT_ok, 11},
		{"7 % 3", CE_RESULT_ok, 1},
		{"10000000000000000000000", CE_RESULT_overflow, 0},
		{"0xffffffff+1", CE_RESULT_overflow, 0},
		{"0xffffffff*2", CE_RESULT_overflow, 0},
		{"-2147483647 - 2", CE_RESULT_overflow, 0},
		{"1+=1", CE_RESULT_syntax_error, 0},
		{"1+(", CE_RESULT_syntax_error, 0},
		{"(1+", CE_RESULT_syntax_error, 0},
		{"1/0", CE_RESULT_division_by_zero, 0},

		// short-circuit operators don't evaluate the skipped side
		{"1 || 1/0", CE_RESULT_ok, 1},
		{"0 || 1/0", CE_RESULT_division_by_zero, 0},
		{"1 && 1/0", CE_RESULT_division_by_zero, 0},
		{"0 && 1/0", CE_RESULT_ok, 0},
		{"0 ? 1/0 : 2/1", CE_RESULT_ok, 2},
		{"1 ? 1/0 : 2/1", CE_RESULT_division_by_zero, 0},
		{"0 ? 2/1 : 1/0", CE_RESULT_division_by_zero, 0},
		{"1 ? 2/1 : 1/0", CE_RESULT_ok, 2},
		{"1 ? 2 : 3 ? 4 : 5", CE_RESULT_ok, 2},

		// INT_MIN edge cases
		{"-(-2147483647 - 1)", CE_RESULT_overflow, 0},
		{"-(-2147483647)", CE_RESULT_ok, 2147483647},
		{"(-2147483647 - 1) / -1", CE_RESULT_overflow, 0},
		{"(-2147483647 - 1) % -1", CE_RESULT_ok, 0},
		{"(-2147483647 - 1) / 2", CE_RESULT_ok, -1073741824},

		// shift counts must be in [0, 32)
		{"1 << 32", CE_RESULT_overflow, 0},
		{"1 << 64", CE_RESULT_overflow, 0},
		{"1 >> 32", CE_RESULT_overflow, 0},
		{"1 << -1", CE_RESULT_overflow, 0},
		{"1 >> -1", CE_RESULT_overflow, 0},
		{"1 << 0", CE_RESULT_ok, 1},
		{"1 << 31", CE_RESULT_ok, -2147483647 - 1},
		{"-1 << 1", CE_RESULT_ok, -2},
		{"-8 >> 2", CE_RESULT_ok, -2},
		{"1 << 3 >> 2", CE_RESULT_ok, 2},

		// floating point literals are syntax errors wherever they appear
		{"0.5", CE_RESULT_syntax_error, 0},
		{"0.", CE_RESULT_syntax_error, 0},
		{"0.5 + 1", CE_RESULT_syntax_error, 0},
		{"1 + 0.5", CE_RESULT_syntax_error, 0},
		{"(0.5)", CE_RESULT_syntax_error, 0},
		{"1 ? 0.5 : 2", CE_RESULT_syntax_error, 0},
		{"0.5 || 1", CE_RESULT_syntax_error, 0},
	};
	int i;

	for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); ++i)
	{
		int error = -1;
		int value = evaluate(cases[i].expression, &error);
		int ok = error == cases[i].error && (error != CE_RESULT_ok || value == cases[i].value);
		if (!ok)
		{
			char note[256];
			snprintf(note, sizeof(note), "expression \"%s\" gave value %d, error %d; expected value %d, error %d",
					 cases[i].expression, value, error, cases[i].value, cases[i].error);
			pp_note(note);
		}
		CHECK(ok);
	}

	{
		int error = -1;
		CHECK(evaluate_integer_constant_expression_as_condition((char*)"2 + 3", &error) != 0);
		CHECK(error == CE_RESULT_ok);
		CHECK(evaluate_integer_constant_expression_as_condition((char*)"2 - 2", &error) == 0);
		CHECK(error == CE_RESULT_ok);
	}
}

static void test_conditional_expression_nesting_is_bounded(void)
{
	// deep nesting reports a syntax error instead of overflowing the stack
	char* deep_parens = repeat_around("(", 5000, "1", ")");
	char* deep_ternary = repeat_around("1?", 5000, "1", ":0");
	char* modest_parens = repeat_around("(", 20, "2 + 3", ")");
	int error;
	int value;

	error = CE_RESULT_ok;
	evaluate_integer_constant_expression(deep_parens, &error);
	CHECK(error == CE_RESULT_syntax_error);

	error = CE_RESULT_ok;
	evaluate_integer_constant_expression(deep_ternary, &error);
	CHECK(error == CE_RESULT_syntax_error);

	error = CE_RESULT_syntax_error;
	value = evaluate_integer_constant_expression(modest_parens, &error);
	CHECK(error == CE_RESULT_ok);
	CHECK(value == 5);

	free(deep_parens);
	free(deep_ternary);
	free(modest_parens);
}

static void test_conditional_expression_errors(void)
{
	pp_result* r;

	r = run("#if 0xFFFFFFFF+1 == 2\n#error \"Unreachable\"\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 1);
	CHECK(has_diag(r, "Overflow"));

	r = run("#if 1 << 64\n#error \"Unreachable\"\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 1);
	CHECK(has_diag(r, "Overflow"));

	r = run("#if 0.5\n#error \"Unreachable\"\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 1);
	CHECK(has_diag(r, "Syntax error"));

	r = run("#if 1/0\n#error \"Unreachable\"\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 1);
	CHECK(has_diag(r, "Division by zero"));
	CHECK(has_diag(r, "'#if'"));

	// #elif shares the evaluator, and names its own directive
	r = run("#if 0\n#elif 0xFFFFFFFF+1 == 2\n#error \"Unreachable\"\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 2);
	CHECK(has_diag(r, "Overflow"));
	CHECK(has_diag(r, "'#elif'"));

	r = run("#if 0\n#elif 1/0\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 2);
	CHECK(has_diag(r, "Division by zero"));
	CHECK(has_diag(r, "'#elif'"));

	r = run("#if 0\n#elif 0.5\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 2);
	CHECK(has_diag(r, "Syntax error"));
	CHECK(has_diag(r, "'#elif'"));
}

static void test_conditional_directives(void)
{
	pp_result* r = run(
		"#define ONE 1\n"
		"#if ONE + 1 == 2\n"
		"int a_kept;\n"
		"#else\n"
		"int a_dropped;\n"
		"#endif\n"
		"#ifdef ONE\n"
		"int b_kept;\n"
		"#endif\n"
		"#ifndef ONE\n"
		"int c_dropped;\n"
		"#elif ONE == 1\n"
		"int c_kept;\n"
		"#endif\n"
		"#if 0\n"
		"#if 1\n"
		"int d_dropped;\n"
		"#endif\n"
		"#else\n"
		"int d_kept;\n"
		"#endif\n"
		"#if UNDEFINED_NAME\n"
		"int e_dropped;\n"
		"#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "a_kept"));
	CHECK(contains(r, "b_kept"));
	CHECK(contains(r, "c_kept"));
	CHECK(contains(r, "d_kept"));
	CHECK(!contains(r, "dropped"));
}

static void test_defined_operator(void)
{
	pp_result* r;

	r = run("#if defined()\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "expected macro name after keyword 'defined'"));

	r = run("#if defined\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "expected macro name after keyword 'defined'"));

	r = run("#define BLAH 1\n#if defined(BLAH*)\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 2);
	CHECK(has_diag(r, "unexpected character '*'"));

	r = run(
		"#define PRESENT 1\n"
		"#if defined(PRESENT) && defined ABSENT\n"
		"int wrong = 1;\n"
		"#elif defined(PRESENT)\n"
		"int right = 1;\n"
		"#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int right = 1;"));
	CHECK(!contains(r, "int wrong"));
}

// C23 #elifdef NAME and #elifndef NAME are shorthand for #elif defined(NAME) and #elif !defined(NAME)
static void test_elifdef_elifndef(void)
{
	pp_result* r;

	// each directive, taken and not taken, after a skipped #if
	r = run(
		"#define DEF 1\n"
		"#if 0\n"
		"#elifdef DEF\n"
		"int a_kept;\n"
		"#endif\n"
		"#if 0\n"
		"#elifdef UNDEF\n"
		"int b_dropped;\n"
		"#else\n"
		"int b_kept;\n"
		"#endif\n"
		"#if 0\n"
		"#elifndef UNDEF\n"
		"int c_kept;\n"
		"#endif\n"
		"#if 0\n"
		"#elifndef DEF\n"
		"int d_dropped;\n"
		"#else\n"
		"int d_kept;\n"
		"#endif\n"
		"int l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "a_kept"));
	CHECK(contains(r, "b_kept"));
	CHECK(contains(r, "c_kept"));
	CHECK(contains(r, "d_kept"));
	CHECK(!contains(r, "dropped"));
	CHECK(contains(r, "int l = 22;"));

	// only the first true group is kept, and later groups aren't evaluated, so a malformed one isn't diagnosed
	r = run(
		"#define DEF 1\n"
		"#ifdef DEF\n"
		"int first_kept;\n"
		"#elifdef DEF\n"
		"int second_dropped;\n"
		"#elifndef 3 junk\n"
		"int third_dropped;\n"
		"#else\n"
		"int else_dropped;\n"
		"#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "first_kept"));
	CHECK(!contains(r, "dropped"));

	// a chain mixing all three forms of #elif, ending at the first true group
	r = run(
		"#define DEF 1\n"
		"#ifndef DEF\n"
		"int a_dropped;\n"
		"#elif 0\n"
		"int b_dropped;\n"
		"#elifdef UNDEF\n"
		"int c_dropped;\n"
		"#elifndef DEF\n"
		"int d_dropped;\n"
		"#elifndef UNDEF\n"
		"int e_kept;\n"
		"#elif 1\n"
		"int f_dropped;\n"
		"#elifdef DEF\n"
		"int g_dropped;\n"
		"#endif\n"
		"int l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "e_kept"));
	CHECK(!contains(r, "dropped"));
	CHECK(contains(r, "int l = 17;"));

	// whether a name is defined, not its value, is what counts; function-like and empty macros are defined too
	r = run(
		"#define ZERO 0\n"
		"#define EMPTY\n"
		"#define FUNC(x) x\n"
		"#if 0\n#elifdef ZERO\nint zero_kept;\n#endif\n"
		"#if 0\n#elifdef EMPTY\nint empty_kept;\n#endif\n"
		"#if 0\n#elifdef FUNC\nint func_kept;\n#endif\n"
		"#undef FUNC\n"
		"#if 0\n#elifdef FUNC\nint undefined_dropped;\n#endif\n"
		"#if 0\n#elifndef FUNC\nint undefined_kept;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "zero_kept"));
	CHECK(contains(r, "empty_kept"));
	CHECK(contains(r, "func_kept"));
	CHECK(contains(r, "undefined_kept"));
	CHECK(!contains(r, "dropped"));

	// inside a skipped block, nested #elifdef/#elifndef belong to the nested conditional and don't end the outer group
	r = run(
		"#define DEF 1\n"
		"#if 0\n"
		"#ifdef UNDEF\n"
		"#elifdef DEF\n"
		"int nested_a_dropped;\n"
		"#elifndef UNDEF\n"
		"int nested_b_dropped;\n"
		"#endif\n"
		"int outer_dropped;\n"
		"#elifdef DEF\n"
		"int outer_kept;\n"
		"#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "outer_kept"));
	CHECK(!contains(r, "dropped"));

	// nested inside an active group
	r = run(
		"#define DEF 1\n"
		"#ifdef DEF\n"
		"#if 0\n"
		"#elifndef DEF\n"
		"int inner_dropped;\n"
		"#elifdef DEF\n"
		"int inner_kept;\n"
		"#endif\n"
		"#elifdef DEF\n"
		"int outer_dropped;\n"
		"#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "inner_kept"));
	CHECK(!contains(r, "dropped"));

	// whitespace and comments between the '#' and the name, and around the identifier
	r = run("#define DEF\n#if 0\n  #  elifdef /* c */ DEF // c\nint kept;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int kept;"));
}

static void test_elifdef_elifndef_errors(void)
{
	pp_result* r;

	r = run("#elifdef DEF\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Found '#elifdef' without a prior '#if'"));

	r = run("#elifndef DEF\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Found '#elifndef' without a prior '#if'"));

	r = run("#if 0\n#else\n#elifdef DEF\n#endif\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "Found '#elifdef' after previous '#else'"));

	r = run("#if 0\n#else\n#elifndef DEF\n#endif\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "Found '#elifndef' after previous '#else'"));

	// the name is required
	r = run("#if 0\n#elifdef\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 2);
	CHECK(has_diag(r, "after '#elifdef'"));

	r = run("#if 0\n#elifndef 3\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 2);
	CHECK(has_diag(r, "Invalid character '3' after '#elifndef'"));

	// only one name is allowed
	r = run("#define DEF 1\n#if 0\n#elifdef DEF junk\nint kept;\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 3);
	CHECK(has_diag(r, "Expected end of line in #elifdef, but found character 'j'"));

	r = run("#if 0\n#elifndef DEF )\nint kept;\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 2);
	CHECK(has_diag(r, "Expected end of line in #elifndef, but found character ')'"));

	// #ifdef and #ifndef share that diagnostic, and name their own directive
	r = run("#ifdef DEF junk\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected end of line in #ifdef, but found character 'j'"));

	r = run("#ifndef DEF junk\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected end of line in #ifndef, but found character 'j'"));

	// a missing #endif names the last #elifdef/#elifndef of the conditional, from both an active group...
	r = run("#if 0\n#elifndef UNDEF\nint a;\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "No #endif found for previous #elifndef"));
	CHECK(has_diag(r, "Location of #elifndef"));
	CHECK(diag_line(r, 1) == 2);
	// "elifndef" fills its whole slot in the directive name table, so this checks the name doesn't run on into the next
	CHECK(!has_diag(r, "elifndefi"));

	// ...and a skipped one
	r = run("#if 0\n#elifdef UNDEF\nint a;\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "No #endif found for previous #elifdef"));
	CHECK(has_diag(r, "Location of #elifdef"));
	CHECK(diag_line(r, 1) == 2);

	r = run("#if 0\n#elifndef DEF\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "No #endif found for previous #elifndef"));
	CHECK(!has_diag(r, "elifndefi"));
}

// Directives are looked up with a perfect hash, so check every name is still found, and that names one character
// longer or shorter than a directive (which may land on its slot) aren't mistaken for it
static void test_directive_name_lookup(void)
{
	static const char* const directives[] = {
		"define", "undef", "include", "line", "pragma", "error", "warning",
		"if", "ifdef", "ifndef", "elif", "elifdef", "elifndef", "else", "endif",
	};
	char source[64];
	char expected[64];
	pp_result* r;
	int i;

	// every directive runs as itself; each is placed where it does something visible, or at least no diagnostic
	r = run(
		"#define A 1\n"
		"#undef A\n"
		"#pragma once\n"
		"#line 100\n"
		"#if 0\n"
		"#elif 0\n"
		"#elifdef A\n"
		"#elifndef A\n"
		"int elifndef_kept;\n"
		"#else\n"
		"#endif\n"
		"#ifdef A\n"
		"#endif\n"
		"#ifndef A\n"
		"int ifndef_kept;\n"
		"#endif\n"
		"int l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "elifndef_kept"));
	CHECK(contains(r, "ifndef_kept"));
	CHECK(contains(r, "int l = 112;"));

	for (i = 0; i < (int)(sizeof(directives) / sizeof(directives[0])); ++i)
	{
		size_t len = strlen(directives[i]);
		int j;

		snprintf(source, sizeof(source), "#%sz\n", directives[i]);
		snprintf(expected, sizeof(expected), "Unrecognized preprocessor directive '#%sz'", directives[i]);
		r = run(source);
		CHECK(r->num_pd == 1);
		CHECK(has_diag(r, expected));

		// every proper prefix of at least two characters, except those that are themselves directives
		for (j = 2; j < (int)len; ++j)
		{
			int k, is_directive = 0;
			for (k = 0; k < (int)(sizeof(directives) / sizeof(directives[0])); ++k)
				if (strlen(directives[k]) == (size_t)j && strncmp(directives[k], directives[i], j) == 0)
					is_directive = 1;
			if (is_directive)
				continue;
			snprintf(source, sizeof(source), "#%.*s\n", j, directives[i]);
			snprintf(expected, sizeof(expected), "Unrecognized preprocessor directive '#%.*s'", j, directives[i]);
			r = run(source);
			CHECK(r->num_pd == 1);
			CHECK(has_diag(r, expected));
		}
	}

	// a typo of the new directives is suggested as them
	r = run("#elifdeff DEF\n");
	CHECK(has_diag(r, "Unrecognized preprocessor directive '#elifdeff', did you mean 'elifdef'?"));

	r = run("#elifnndef DEF\n");
	CHECK(has_diag(r, "Unrecognized preprocessor directive '#elifnndef', did you mean 'elifndef'?"));
}

// A '/*' comment left open at the end of the file inside a directive is reported as such, rather than the directive
// being parsed from whatever the line buffer held before
static void test_unterminated_comment_in_directive(void)
{
	// directives the skipped-block scanner hands on to be processed, and the text after the name
	static const char* const names[] = { "elif", "elifdef", "elifndef", "else", "endif" };
	static const char* const operands[] = { " 1", " X", " X", "", "" };
	char source[128];
	char expected[128];
	pp_result* r;
	int i;

	for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); ++i)
	{
		snprintf(expected, sizeof(expected), "Unclosed '/*' comment contained in #%s", names[i]);

		snprintf(source, sizeof(source), "#if 0\n#%s%s/*", names[i], operands[i]);
		r = run(source);
		CHECK(has_errors(r));
		CHECK(has_diag(r, expected));
		CHECK(!has_diag(r, "Expected end of line"));
		CHECK(!has_diag(r, "Syntax error"));

		// the comment runs over more lines before the end of the file
		snprintf(source, sizeof(source), "#if 0\n#%s%s /* one\ntwo\n", names[i], operands[i]);
		r = run(source);
		CHECK(has_errors(r));
		CHECK(has_diag(r, expected));

		// a closed comment, even over several lines, is fine
		snprintf(source, sizeof(source), "#if 0\n#%s%s /* one\ntwo */\n%sint l = __LINE__;\n", names[i], operands[i],
			strcmp(names[i], "endif") == 0 ? "" : "#endif\n");
		r = run(source);
		CHECK(r->num_pd == 0);
		CHECK(contains(r, strcmp(names[i], "endif") == 0 ? "int l = 4;" : "int l = 5;"));
	}

	// directives in active code
	r = run("#define A 1/*");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "Unclosed '/*' comment contained in directive"));

	r = run("#if 1\n#elifdef X /* one\ntwo\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "Unclosed '/*' comment contained in directive"));

	// a directive too long for the line buffer is copied separately
	{
		const size_t value_length = 4096;
		char* long_source = (char*)malloc(value_length + 32);
		CHECK(long_source);
		if (long_source)
		{
			memcpy(long_source, "#define A ", 10);
			memset(long_source + 10, 'x', value_length);
			memcpy(long_source + 10 + value_length, " /* open", 9);
			r = run(long_source);
			CHECK(has_errors(r));
			CHECK(has_diag(r, "Unclosed '/*' comment contained in directive"));

			memcpy(long_source + 10 + value_length, " /* c */\n", 10);
			r = run(long_source);
			CHECK(r->num_pd == 0);
			free(long_source);
		}
	}
}

// No group may follow the #else of a conditional; this is diagnosed even while the conditional is being skipped
static void test_group_after_else_in_skipped_block(void)
{
	static const char* const names[] = { "elif", "elifdef", "elifndef" };
	static const char* const operands[] = { " 1", " X", " X" };
	char source[128];
	char expected[128];
	pp_result* r;
	int i;

	for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); ++i)
	{
		snprintf(expected, sizeof(expected), "Found '#%s' after previous '#else'", names[i]);

		// skipped because the #if group was taken
		snprintf(source, sizeof(source), "#if 1\n#else\n#%s%s\n#endif\n", names[i], operands[i]);
		r = run(source);
		CHECK(has_errors(r));
		CHECK(has_diag(r, expected));
		CHECK(diag_line(r, 0) == 3);
		CHECK(has_diag(r, "Location of previous '#else'"));
		CHECK(diag_line(r, 1) == 2);

		// a conditional nested in a skipped block
		snprintf(source, sizeof(source), "#if 0\n#if 1\n#else\n#%s%s\n#endif\n#endif\n", names[i], operands[i]);
		r = run(source);
		CHECK(has_errors(r));
		CHECK(has_diag(r, expected));
		CHECK(diag_line(r, 0) == 4);

		// before the #else is fine, whether the group is taken, skipped, or nested in a skipped block
		snprintf(source, sizeof(source), "#if 1\n#%s%s\n#else\n#endif\n", names[i], operands[i]);
		r = run(source);
		CHECK(r->num_pd == 0);

		snprintf(source, sizeof(source), "#if 0\n#%s%s\n#else\n#endif\n", names[i], operands[i]);
		r = run(source);
		CHECK(r->num_pd == 0);

		snprintf(source, sizeof(source), "#if 0\n#if 1\n#%s%s\n#else\n#endif\n#endif\n", names[i], operands[i]);
		r = run(source);
		CHECK(r->num_pd == 0);
	}

	// the misplaced group must not hide a second #else that follows it
	r = run("#if 1\n#else\n#elifdef X\n#else\n#endif\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "Found '#elifdef' after previous '#else'"));

	// a second #else is diagnosed in a nested skipped conditional too
	r = run("#if 0\n#if 1\n#else\n#else\n#endif\n#endif\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "Multiple #else blocks before #endif."));
	CHECK(diag_line(r, 0) == 4);

	r = run("#if 0\n#if 1\n#else\n#endif\n#else\nint kept;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int kept;"));
}

// A header whose #ifndef guard has another group (#else, #elif, #elifdef or #elifndef) isn't include-guarded: the other
// group can be taken on a later include, so the header must not be cached as included once
static void test_include_guard_with_other_groups(void)
{
	static const char* const groups[] = { "#else", "#elif 1", "#elif defined(OTHER)", "#elifdef OTHER", "#elifndef UNDEFINED_NAME" };
	char header[256];
	test_context* ctx;
	pp_result* r;
	int i;

	for (i = 0; i < (int)(sizeof(groups) / sizeof(groups[0])); ++i)
	{
		ctx = new_context();
		snprintf(header, sizeof(header), "#ifndef GUARD\n#define GUARD\nint first_body;\n%s\nint other_body;\n#endif\n", groups[i]);
		add_file(ctx, "guarded.h", header);
		add_file(ctx, MAIN_FILE, "#include \"guarded.h\"\n#define OTHER\n#include \"guarded.h\"\n");
		r = run_context(NULL, 0, NULL, 0);
		CHECK(r->num_pd == 0);
		CHECK(contains(r, "first_body"));
		CHECK(contains(r, "other_body"));
		// main, and guarded.h twice
		CHECK(r->ctx.loads == 3);
	}

	// groups of a conditional nested inside the guard don't affect it
	ctx = new_context();
	add_file(ctx, "guarded.h",
		"#ifndef GUARD\n#define GUARD\n#ifdef A\nint a;\n#elifdef B\nint b;\n#elif 1\nint c;\n#else\nint d;\n#endif\n#endif\n");
	add_file(ctx, MAIN_FILE, "#include \"guarded.h\"\n#include \"guarded.h\"\n");
	r = run_context(NULL, 0, NULL, 0);
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int c;"));
	CHECK(r->ctx.loads == 2);

	// a plain guard is still cached
	ctx = new_context();
	add_file(ctx, "guarded.h", "#ifndef GUARD\n#define GUARD\nint body;\n#endif\n");
	add_file(ctx, MAIN_FILE, "#include \"guarded.h\"\n#include \"guarded.h\"\n");
	r = run_context(NULL, 0, NULL, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.loads == 2);
}

// A comment that starts on a directive line in a skipped block can run over the following lines, and directives inside
// it must not be seen
static void test_comment_on_skipped_directive_line(void)
{
	pp_result* r;

	// the '#else' on line 3 is in the comment, so the nested conditional has a single #else
	r = run("#if 0\n#if 0 /*\n#else\n*/\n#else\n#endif\n#endif\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 8;"));

	// the same, with the outer #else taken
	r = run("#if 0\n#if 0 /*\n#else\n*/\n#else\n#endif\n#else\nint kept;\n#endif\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int kept;"));
	CHECK(contains(r, "int l = 10;"));

	// a commented-out #else doesn't make a following #elifdef misplaced
	r = run("#if 0\n#if 0 /*\n#else\n*/\n#elifdef X\n#endif\n#endif\n");
	CHECK(r->num_pd == 0);

	// a commented-out #endif doesn't close the nested conditional early
	r = run("#if 0\n#if 1 /*\n#endif\n*/\n#endif\n#else\nint kept;\n#endif\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int kept;"));
	CHECK(contains(r, "int l = 9;"));

	// a commented-out #if doesn't open another conditional
	r = run("#if 0\n#ifdef A /*\n#if 1\n*/\n#endif\n#else\nint kept;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int kept;"));

	// the comment can start after an #else or #endif line too, and end with more text after it
	r = run("#if 0\n#if 1\n#else /*\n#endif\n*/ junk\n#endif /*\n#else\n */\n#else\nint kept;\n#endif\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int kept;"));
	CHECK(contains(r, "int l = 12;"));

	// comments that close on the same line, '//' comments, and a lone '/' don't hide the next line
	r = run("#if 0\n#if 0 /* c */\n#else\n#endif\n#if A/2 // c\n#else\n#endif\n#else\nint kept;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int kept;"));

	// a '//' comment continued with a backslash still covers the next line
	r = run("#if 0\n#if 0 // c \\\n#else\n#else\n#endif\n#endif\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 7;"));

	// the end of the file in such a comment reports the open conditionals
	r = run("#if 0\n#if 0 /*\n#else\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "No #endif found for previous #if"));
}

// comments in skipped blocks are skipped, so quotes, apostrophes and directives in them have no effect
static void test_comments_in_skipped_block(void)
{
	pp_result* r;

	r = run("#if 0\n// don't\n#endif\nint x;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int x;"));

	r = run("#if 0\n/* say \"hi */\n#endif\nint y;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int y;"));

	r = run("#if 0\n/*\n#endif\n*/\n#endif\nint z;\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int z;"));
	CHECK(contains(r, "int l = 7;"));

	// division isn't a comment
	r = run("#if 0\na = b / c; /* it's ** \" */ d = e/f; // x'\n/**/\n#else\nint w;\n#endif\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int w;"));
	CHECK(contains(r, "int l = 7;"));

	// end of file inside a comment reports the missing #endif
	r = run("#if 0\n// comment at eof");
	CHECK(r->num_pd == 2);

	r = run("#if 0\n/* unterminated\n");
	CHECK(r->num_pd == 2);
}

static void test_unterminated_conditional(void)
{
	pp_result* r = run("int a;\n#if 1\nint b;\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "No #endif found for previous #if"));
	// a supplementary diagnostic points at the #if
	CHECK(r->num_pd == 2);
	CHECK((r->num_pd == 2 && r->pd[1].error_level == PP_RESULT_MODE_supplementary));
	CHECK(diag_line(r, 1) == 2);
}

//////////////////////////////////////////////////////////////////////////////
//
//  Directives
//

static void test_undef(void)
{
	pp_result* r;

	r = run("#define GONE 1\n#undef GONE\nint x = GONE;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int x = GONE;"));

	// #undef of an unknown name is silent by default
	r = run("#undef NEVER_DEFINED\n");
	CHECK(r->num_pd == 0);

	pp_set_warning_mode(PP_RESULT_undef_of_undefined_macro, PP_RESULT_MODE_warning);

	r = run("#undef NEVER_DEFINED\n");
	CHECK(r->num_pd == 1);
	CHECK((r->num_pd == 1 && r->pd[0].error_level == PP_RESULT_MODE_warning));
	CHECK(has_diag(r, "not a defined macro name"));

	// a failed parse reports once, without the follow-on report
	r = run("#undef 123\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Invalid character '1' after '#undef'"));
	CHECK(!has_diag(r, "not a defined macro name"));

	// near misses are suggested
	r = run("#define MYMACRO 1\n#undef MYMACR0\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Tried to #undef 'MYMACR0'"));
	CHECK(has_diag(r, "Did you mean 'MYMACRO'?"));

	r = run("#define AC 1\n#undef AB\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Did you mean 'AC'?"));

	r = run("#define ALPHA 1\n#undef ZZZZZZZZ\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Tried to #undef 'ZZZZZZZZ', which is not a defined macro name."));
	CHECK(!has_diag(r, "Did you mean"));

	// names longer than the edit distance buffer are not compared
	r = run(
		"#define ABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJ 1\n"
		"#undef ABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIK\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "which is not a defined macro name."));
	CHECK(!has_diag(r, "Did you mean"));

	r = run("#define TEMPORARY 1\n#undef TEMPORARY\n#undef TEMPORARY\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "However, it was defined previously."));

	pp_set_warning_mode(PP_RESULT_undef_of_undefined_macro, PP_RESULT_MODE_no_warning);
}

static void test_unrecognized_directives(void)
{
	pp_result* r;

	r = run("#defien FOO 1\n");
	CHECK(r->num_pd == 1);
	CHECK(has_errors(r));
	CHECK(has_diag(r, "Unrecognized preprocessor directive '#defien', did you mean 'define'?"));

	r = run(
		"#define NORMAL_DEFINE 1\n"
		"#defineBAD_DEFINE_WITH_A_VERY_LONG_NAME_OVER_64_CHARACTERS_USED_TO_CAUSE_A_CRASH_SO_TEST_IT 1\n"
		"int x = NORMAL_DEFINE;\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Unrecognized preprocessor directive '#defineBAD_DEFINE_WITH_A_VERY_LONG_NAME_OVER_64_CHARACTERS_USED_'"));

	// directives are found by hash, so names that collide with a real directive must not run as it
	r = run("#ifa_ 0\nint x = 1;\n#endif\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Unrecognized preprocessor directive '#ifa_'"));

	r = run("#define2 FOO 1\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Unrecognized preprocessor directive '#define2'"));

	// unknown directives inside skipped blocks are ignored
	r = run("#if 0\nint inside = 1;\n#elsea_\nint outside = 2;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(!contains(r, "inside"));
	CHECK(!contains(r, "outside"));

	r = run("#if 1\nint kept = 1;\n#else\nint dropped = 2;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "kept"));
	CHECK(!contains(r, "dropped"));
}

// A '#' followed only by whitespace or comments is the null directive, which is valid and does nothing
static void test_null_directive(void)
{
	pp_result* r;

	r = run("#\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 2;"));
	CHECK(!contains(r, "\n#\n"));

	r = run("#   \t\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 2;"));

	r = run("# // comment\n# /* comment */\n# /* multi\nline */\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 5;"));

	r = run("#\r\nint l = __LINE__;\r\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 2;"));

	// at the very end of the file, without a newline
	r = run("int a;\n#");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int a;"));

	// inside active and skipped blocks
	r = run("#if 1\n#\n#endif\n#if 0\n#\n#endif\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 7;"));

	// anything else after the '#' is still checked
	r = run("#!\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Invalid character '!' after '#'"));
}

static void test_invalid_characters(void)
{
	pp_result* r;

	r = run("#define");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 1);
	CHECK(has_diag(r, "Invalid character EOF"));

	r = run("#define BLAH(abc,#) abc\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 1);
	CHECK(has_diag(r, "Invalid character '#'"));

	r = run("#define BLAH(abc,\3) abc\n");
	CHECK(r->num_pd == 1);
	CHECK(diag_line(r, 0) == 1);
	CHECK(has_diag(r, "Invalid character value 3"));
}

static void test_error_and_warning_directives(void)
{
	pp_result* r;

	r = run("int a;\n#error custom failure text\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "custom failure text"));
	CHECK(diag_line(r, 0) == 2);
	CHECK((r->num_pd > 0 && r->pd[0].diagnostic_code == PP_RESULT_ERROR));

	r = run("int a;\n#warning custom warning text\nint b;\n");
	CHECK(r->num_pd == 1);
	CHECK(!has_errors(r));
	CHECK((r->num_pd == 1 && r->pd[0].error_level == PP_RESULT_MODE_warning));
	CHECK((r->num_pd == 1 && r->pd[0].diagnostic_code == PP_RESULT_explicit_warning));
	CHECK(has_diag(r, "custom warning text"));
	CHECK(contains(r, "int b;"));
}

static void test_pragmas(void)
{
	pp_result* r;

	r = run("#pragma message(\"hello from pragma\")\nint a;\n");
	CHECK(r->num_pd == 1);
	CHECK((r->num_pd == 1 && r->pd[0].error_level == PP_RESULT_MODE_no_warning));
	CHECK((r->num_pd == 1 && r->pd[0].diagnostic_code == PP_RESULT_ok));
	CHECK((r->num_pd == 1 && r->pd[0].where == NULL));
	CHECK(has_diag(r, "hello from pragma"));
	CHECK(!contains(r, "hello from pragma"));
	CHECK(contains(r, "int a;"));

	r = run("#pragma message hello\n");
	CHECK(has_diag(r, "Malformed #pragma message"));

	// pragmas the preprocessor doesn't handle pass through unchanged
	r = run("#pragma pack_matrix(row_major)\n#pragma warning(disable: 1234)\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "#pragma pack_matrix(row_major)"));
	CHECK(contains(r, "#pragma warning(disable: 1234)"));

	// #pragma pack is macro expanded
	r = run(
		"#define MaxNodes Tree.MaxNodes\n"
		"#define ID(a) a\n"
		"#pragma pack(push, ID(MaxNodes))\n"
		"int pk = 1;\n"
		"#pragma pack(pop)\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "#pragma pack(push, Tree.MaxNodes )"));
	CHECK(ncontains(r, "int pk = 1;"));
	CHECK(ncontains(r, "#pragma pack(pop)"));
}

static void test_directive_not_at_start_of_line(void)
{
	pp_result* r;

	// an error by default
	r = run("float f = 1.#INF;\n");
	CHECK(has_diag(r, "Preprocessor directive must appear at beginning of line."));
	CHECK((r->num_pd > 0 && r->pd[0].diagnostic_code == PP_RESULT_directive_not_at_start_of_line));

	// Allow in special cases, such as for HLSL's 1.#INF constant
	pp_set_warning_mode(PP_RESULT_directive_not_at_start_of_line, PP_RESULT_MODE_no_warning);
	r = run("float f = 1.#INF;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "float f = 1.#INF;"));
	pp_set_warning_mode(PP_RESULT_directive_not_at_start_of_line, PP_RESULT_MODE_error);
}

static void test_warning_modes(void)
{
	pp_result* r;
	const char* source = "#bogus\nint after;\n";

	// an error stops processing
	r = run(source);
	CHECK(has_errors(r));
	CHECK(r->out == NULL);

	pp_set_warning_mode(PP_RESULT_unrecognized_directive, PP_RESULT_MODE_warning);
	r = run(source);
	CHECK(r->num_pd == 1);
	CHECK(!has_errors(r));
	CHECK(contains(r, "int after;"));

	pp_set_warning_mode(PP_RESULT_unrecognized_directive, PP_RESULT_MODE_warning_fast);
	r = run(source);
	CHECK(r->num_pd == 1);
	CHECK((r->num_pd == 1 && r->pd[0].error_level == PP_RESULT_MODE_warning));

	pp_set_warning_mode(PP_RESULT_unrecognized_directive, PP_RESULT_MODE_no_warning);
	r = run(source);
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int after;"));

	pp_set_warning_mode(PP_RESULT_unrecognized_directive, PP_RESULT_MODE_error);
}

//////////////////////////////////////////////////////////////////////////////
//
//  Line numbers and #line
//

static void test_builtin_macros(void)
{
	pp_result* r = run(
		"int A = __LINE__;\n"
		"int B = __COUNTER__;\n"
		"int C = __COUNTER__;\n"
		"const char* F = __FILE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int A = 1"));
	CHECK(contains(r, "int B = 0"));
	CHECK(contains(r, "int C = 1"));
	CHECK(contains(r, "\"" MAIN_FILE "\""));
}

static void test_line_directives_in_output(void)
{
	pp_result* r;
	const char* directive;

	// the output always starts with a #line
	r = run("int A = 0;\n");
	CHECK(r->num_pd == 0);
	CHECK((r->out != NULL && strncmp(r->out, "#line", 5) == 0));

	// a #line is emitted when 12 or more lines are removed by an inactive block; shorter gaps are blank lines
	r = run(
		"#define MYDIR 0\n"
		"#if MYDIR\n"
		"int A = 0;\n"
		"#endif\n"
		"#if MYDIR\n"
		"int B = 0;\n"
		"B++;\nB++;\nB++;\nB++;\nB++;\nB++;\nB++;\nB++;\nB++;\nB++;\nB++;\n"
		"#endif\n"
		"int C = 0;\n");
	CHECK(r->num_pd == 0);
	directive = r->out ? strstr(r->out, "#line") : NULL;
	CHECK((directive != NULL && strstr(directive, "1 \"" MAIN_FILE "\"") != NULL));
	directive = directive ? strstr(directive + 5, "#line") : NULL;
	CHECK((directive != NULL && strstr(directive, "18 \"" MAIN_FILE "\"") != NULL));
	CHECK((directive != NULL && strstr(directive + 5, "#line") == NULL));
}

static void test_line_directive(void)
{
	pp_result* r;

	r = run("float a;\n#line -5\nfloat b;\n");
	CHECK(has_diag(r, "Invalid #line line number"));

	r = run("float a;\n#line -2000000000\nfloat b;\n");
	CHECK(has_diag(r, "Invalid #line line number"));

	r = run("float a;\n#line 2147483647\nfloat b;\n");
	CHECK(has_diag(r, "Invalid #line line number"));

	r = run("float a;\n#line 10 bad.hlsl\n");
	CHECK(has_diag(r, "Malformed #line file name"));

	r = run("float a;\n#line 0\nfloat b;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "#line 0 \"" MAIN_FILE "\""));

	r = run("float a;\n#line 42\nfloat b;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "#line  42 \"" MAIN_FILE "\""));

	// the file name applies to later diagnostics and __FILE__ (see test_line_directive_numbering for the line)
	r = run("float a;\n#line 100 \"other.h\"\nconst char* f = __FILE__;\n#warning here\n");
	CHECK(contains(r, "#line 100 \"other.h\""));
	CHECK(contains(r, "const char* f = \"other.h\";"));
	CHECK((r->num_pd == 1 && strcmp(r->pd[0].where[0].filename, "other.h") == 0));
}

// '#line N' gives the line after the directive the number N, for __LINE__, diagnostics, and the line directive
// written to the output. The expected numbers were cross-checked against clang.
static void test_line_directive_numbering(void)
{
	test_context* ctx;
	pp_result* r;

	r = run("float a;\n#line 100\nint l = __LINE__;\n#warning here\n");
	CHECK(r->num_pd == 1);
	CHECK(contains(r, "int l = 100;"));
	CHECK(diag_line(r, 0) == 101);
	// the output's line directive is followed directly by the line it numbers, so compilers reading the
	// output agree
	CHECK(contains(r, "#line 100 \"" MAIN_FILE "\"\nint l = 100;"));

	// a directive right after #line is still at the start of a line
	r = run("#line 10 \"other.h\"\n#define X __LINE__\nint a = __LINE__;\nint b = X;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int a = 11;"));
	CHECK(contains(r, "int b = 12;"));

	// a small jump forward, which the output covers with blank lines instead of a line directive
	r = run("int a;\n#line 8\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 8;"));

	r = run("int a;\nint b;\nint c;\nint d;\n#line 2\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 2;"));

	r = run("int a;\r\n#line 50\r\nint l = __LINE__;\r\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 50;"));

	r = run("#line \\\n 30\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 30;"));

	// preparing the file first maintains the line count more accurately
	r = run_with_prepare("#line \\\n 30\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 31;"));

	r = run("#line 20\n#line 40\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int l = 40;"));

	// at the very end of the file, without a newline
	r = run("int a;\n#line 7");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int a;"));

	// #line only affects the file it is in
	ctx = new_context();
	add_file(ctx, MAIN_FILE, "#include \"inc.h\"\nint m = __LINE__;\n");
	add_file(ctx, "inc.h", "#line 500\nint i = __LINE__;\n");
	r = run_context(NULL, 0, NULL, 0);
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int i = 500;"));
	CHECK(contains(r, "int m = 2;"));

	// a malformed directive changes nothing, and is reported on its own line
	r = run("float a;\n#line 5 bad\n");
	CHECK(has_diag(r, "Malformed #line file name"));
	CHECK(diag_line(r, 0) == 2);
}

//////////////////////////////////////////////////////////////////////////////
//
//  Macro definition and expansion
//

static void test_object_like_macros(void)
{
	pp_result* r;

	r = run("#define X Y\n#define Y Z\n#define Z 42\nint n = X;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int n = 42;"));

	// an empty body expands to a space, and trailing whitespace is not a body
	r = run("#define EMPTY\n#define EMPTY_WS   \nint a = 1 EMPTY + 2;\nint b = 1 EMPTY_WS + 2;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int a = 1 + 2;"));
	CHECK(ncontains(r, "int b = 1 + 2;"));

	// redefinition replaces the old definition
	r = run("#define V 1\n#define V 2\nint v = V;\n");
	CHECK(ncontains(r, "int v = 2;"));

	// macros are not expanded inside string literals or comments
	r = run("#define V 1\nconst char* s = \"V\"; // V\n");
	CHECK(contains(r, "\"V\""));
}

static void test_function_like_macros(void)
{
	pp_result* r;

	r = run("#define NOARGS() replaced\nint a = NOARGS();\nint b = NOARGS( );\nint L1 = __LINE__;\nint c = NOARGS(\n\n\n\n);\nint L2 = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int a = replaced;"));
	CHECK(ncontains(r, "int b = replaced;"));
	CHECK(ncontains(r, "int c = replaced;"));
	CHECK(!contains(r, ")"));
	// line numbers stay in sync across an invocation spanning lines
	CHECK(contains(r, "int L1 = 4;"));
	CHECK(contains(r, "int L2 = 10;"));

	r = run("#define CAT(a,b) a##b\nint CAT(foo , bar) = 0;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "foobar"));

	r = run("#define TWOARG(a,b) a b\nint x = TWOARG(/**/ /**/, 1);\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "1"));
	CHECK(!contains(r, "TWOARG"));

	// a function-like macro's name without '(' is not an invocation
	r = run("#define foo(x) [x]\nint o = foo(foo);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int o = [ foo ];"));

	// nested parentheses and commas inside them belong to one argument
	r = run("#define FIRST(a, b) a\nint f = FIRST((1, 2), 3);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int f = (1, 2) ;"));

	r = run("#define TWO(a, b) a b\nTWO(1, 2, 3)\n");
	CHECK(has_diag(r, "Too many arguments supplied to macro 'TWO'"));

	r = run("#define TWO(a, b) a b\nTWO(1)\n");
	CHECK(has_diag(r, "Too few arguments supplied to macro 'TWO'"));
}

static void test_macro_argument_errors(void)
{
	pp_result* r;

	r = run("#define INNER(a) a\n#define OUTER(x) x INNER(\nOUTER(1)\n");
	CHECK(r->num_pd >= 1);
	CHECK(has_diag(r, "INNER"));
	CHECK(has_diag(r, "OUTER"));

	r = run("#define ONEARG(a) a\nONEARG(\"unterminated");
	CHECK(r->num_pd >= 1);

	r = run("#define ONEARG(a) a\nONEARG(x /* unterminated");
	CHECK(r->num_pd >= 1);

	r = run("#define ONEARG(a) a\nONEARG(x // unterminated");
	CHECK(r->num_pd >= 1);
}

static void test_stringify(void)
{
	pp_result* r;

	r = run("#define S(a) #a\nconst char* s = S(hello);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "\"hello\""));

	// a stringified argument is never macro expanded
	r = run("#define MaxNodes Tree.MaxNodes\n#define STR(a) #a\nconst char* j = STR(MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "\"MaxNodes\""));

	// __VA_ARGS__ can be stringified, whether it's empty or not, with or without named parameters
	r = run("#define S(...) #__VA_ARGS__\nconst char* a = S(1, 2);\nconst char* b = S();\nconst char* c = S(x  );\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "const char* a = \"1, 2\" ;"));
	CHECK(ncontains(r, "const char* b = \"\" ;"));
	CHECK(ncontains(r, "const char* c = \"x\" ;"));

	r = run("#define LOG(fmt, ...) printf(fmt, #__VA_ARGS__)\nLOG(\"%s\");\nLOG(\"%s\", 1, 2);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "printf( \"%s\" , \"\" );"));
	CHECK(ncontains(r, "printf( \"%s\" , \"1, 2\" );"));

	// each run of white space between the argument's tokens becomes a single space, and white space at either
	// end is deleted (C17 6.10.3.2p2). These use 'contains', as normalizing the output would hide the runs.
	// A comment counts as white space, and so does a newline inside the argument list.
	r = run(
		"#define S(a) #a\n#define V(...) #__VA_ARGS__\n"
		"s01 = V( x   ,   y );\n"
		"s02 = S(a\tb);\n"
		"s03 = S(a /* comment */ b);\n"
		"s04 = S(  first\n        second   );\n"
		"s05 = S(a // line comment\nb);\n"
		"s06 = S(f(  a ,  b  ));\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "\"x , y\""));
	CHECK(contains(r, "\"a b\""));
	CHECK(contains(r, "\"first second\""));
	CHECK(contains(r, "\"f( a , b )\""));
	CHECK(!contains(r, "\"a\tb\""));
	CHECK(!contains(r, "\"a   b\""));
	CHECK(!contains(r, "first\n"));
	CHECK(!contains(r, "\"a\n"));

	// the same for a name that an enclosing expansion marked as never expanding again
	r = run("#define S(a) #a\n#define X(a) S(a)\n#define M M\ns07 = X(M   M);\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "\"M M\""));

	// white space inside a string or character literal keeps its spelling
	r = run("#define S(a) #a\ns08 = S('  '  'a');\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "\"'  ' 'a'\""));

	// a '\' is inserted before each '"' and '\' of a string literal or character constant, including a string's
	// delimiters (C17 6.10.3.2p2); a '\' outside a literal is copied as is. Expected results match clang.
	r = run(
		"#define S(a) #a\n#define V(...) #__VA_ARGS__\n"
		"e01 = S(\"in   string\"   x);\n"
		"e02 = S(\"esc\\\"  q\"   z);\n"
		"e03 = S(\"a\\\\b\");\n"
		"e04 = S(\"\\n\");\n"
		"e05 = S('\"');\n"
		"e06 = S('\\'');\n"
		"e07 = S('\\\\');\n"
		"e08 = S(\"\");\n"
		"e09 = S(a \"b\" c);\n"
		"e10 = V(\"x, y\", 'z');\n"
		"e11 = S(L\"wide\");\n"
		"e12 = S(a\\b);\n"
		"e13 = S('  '  'a');\n"
		"e14 = S(\"it's\");\n"
		"e15 = S('a' \"b\" 'c');\n"
		"e16 = S(  \"lead\"  \"trail\"  );\n");
	CHECK(r->num_pd == 0);
	// reference output needs to be "double escaped, so comments on the side show the actual string
	CHECK(contains(r, "\"\\\"in   string\\\" x\""));		// "\"in   string\" x"
	CHECK(contains(r, "\"\\\"esc\\\\\\\"  q\\\" z\""));		// "\"esc\\\"  q\" z"
	CHECK(contains(r, "\"\\\"a\\\\\\\\b\\\"\""));			// "\"a\\\\b\""
	CHECK(contains(r, "\"\\\"\\\\n\\\"\""));				// "\"\\n\""
	CHECK(contains(r, "\"'\\\"'\""));						// "'\"'"
	CHECK(contains(r, "\"'\\\\''\""));						// "'\\''"
	CHECK(contains(r, "\"'\\\\\\\\'\""));					// "'\\\\'"
	CHECK(contains(r, "\"\\\"\\\"\""));						// "\"\""
	CHECK(contains(r, "\"a \\\"b\\\" c\""));				// "a \"b\" c"
	CHECK(contains(r, "\"\\\"x, y\\\", 'z'\""));			// "\"x, y\", 'z'"
	CHECK(contains(r, "\"L\\\"wide\\\"\""));				// "L\"wide\""
	CHECK(contains(r, "\"a\\b\""));							// "a\b"
	CHECK(contains(r, "\"'  ' 'a'\""));						// "'  ' 'a'"
	CHECK(contains(r, "\"\\\"it's\\\"\""));					// "\"it's\""
	CHECK(contains(r, "\"'a' \\\"b\\\" 'c'\""));			// "'a' \"b\" 'c'"
	CHECK(contains(r, "\"\\\"lead\\\" \\\"trail\\\"\""));	// "\"lead\" \"trail\""

	r = run("#define F(a) #\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a parameter name to follow # character in definition of macro 'F'"));

	r = run("#define F(a) # \n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a parameter name to follow # character in definition of macro 'F'"));

	r = run("#define G(a) #b\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a parameter name to follow # character in definition of macro 'G'"));

	// in an object-like body '#' is just a token
	r = run("#define H #\n");
	CHECK(r->num_pd == 0);
}

static void test_token_pasting(void)
{
	pp_result* r;

	r = run("#define Q(a) a##_suffix\nint Q(x);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "x_suffix"));

	r = run("#define R(a,b) a##b\nint R(x,y);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "xy"));

	r = run("#define M(a) pre##a\nint M(x);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "prex"));

	r = run("#define C(a) a##b##c\nint C(x);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "xbc"));

	r = run("#define P(a) pre##_##a\nint P(x);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "pre_x"));

	r = run("#define Z() a##b\nint Z();\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "ab"));

	r = run("#define P(a) a##\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a token to follow '##' in definition of macro 'P'"));

	r = run("#define P(a) a## \n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a token to follow '##' in definition of macro 'P'"));

	r = run("#define L(a) ##a\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a token to precede '##' in definition of macro 'L'"));

	r = run("#define L(a)    ##a\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a token to precede '##' in definition of macro 'L'"));

	// '#' still requires a parameter even after '##'
	r = run("#define S(a) a## #b\n");
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Expected a parameter name to follow # character in definition of macro 'S'"));

	// pasting forms a macro name, which the rescan expands
	r = run("#define MaxNodes Tree.MaxNodes\n#define CAT(a,b) a##b\nint k = CAT(Max,Nodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int k = Tree.MaxNodes ;"));

	// only the first token of an operand is pasted
	r = run("#define MaxNodes Tree.MaxNodes\n#define ID(a) a\n#define CAT(a,b) a##b\nint k2 = CAT(pre_, ID(MaxNodes));\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int k2 = pre_ID(Tree.MaxNodes) ;"));
}

static void test_pasting_an_expanded_operand(void)
{
	pp_result* r;

	r = run("#define MaxNodes Tree.MaxNodes\n#define CATIT(a,b) a##b\n#define RIGHT(a) CATIT(pre_, a)\nint c1 = RIGHT(MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int c1 = pre_Tree.MaxNodes ;"));

	r = run(
		"#define MaxNodes Tree.MaxNodes\n#define pre_Tree SURPRISE\n"
		"#define CATIT(a,b) a##b\n#define RIGHT(a) CATIT(pre_, a)\nint c2 = RIGHT(MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int c2 = SURPRISE.MaxNodes ;"));

	r = run("#define M M\n#define CATIT(a,b) a##b\n#define RIGHT(a) CATIT(pre_, a)\nint c3 = RIGHT(M);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int c3 = pre_M ;"));

	r = run("#define MaxNodes Tree.MaxNodes\n#define CATIT(a,b) a##b\n#define LEFT(a) CATIT(a, _sfx)\nint c4 = LEFT(MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int c4 = Tree.MaxNodes_sfx ;"));

	r = run("#define M M\n#define M_sfx EXPANDED\n#define CATIT(a,b) a##b\n#define LEFT(a) CATIT(a, _sfx)\nint c5 = LEFT(M);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int c5 = EXPANDED ;"));
}

static void test_self_referential_macros(void)
{
	pp_result* r;

	r = run(
		"#define MaxNodes Tree.MaxNodes\n"
		"#define TmpMacro2(Arg)  TmpMacro(Arg)\n"
		"#define TmpMacro(Arg)   Arg\n"
		"uint A = MaxNodes;\n"
		"uint B = TmpMacro(MaxNodes);\n"
		"uint C = TmpMacro2(MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "uint A = Tree.MaxNodes;"));
	CHECK(ncontains(r, "uint B = Tree.MaxNodes ;"));
	CHECK(ncontains(r, "uint C = Tree.MaxNodes ;"));

	r = run("#define MaxNodes Tree.MaxNodes\n#define TWO(a) a + MaxNodes\nuint D = TWO(MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "uint D = Tree.MaxNodes + Tree.MaxNodes;"));

	r = run("#define MaxNodes Tree.MaxNodes\n#define PAIR(a,b) a | b\nuint E = PAIR(MaxNodes, MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "uint E = Tree.MaxNodes | Tree.MaxNodes ;"));

	r = run("#define MaxNodes Tree.MaxNodes\n#define M1(a) a\n#define M2(a) M1(a)\n#define M3(a) M2(a)\nuint t = M3(MaxNodes);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "uint t = Tree.MaxNodes ;"));

	r = run("#define WRAP(x) inner(WRAP(x))\n#define ID(a) a\nint u = ID(WRAP(1));\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int u = inner(WRAP( 1 )) ;"));

	r = run("#define MaxNodes Tree.MaxNodes\n#define ID(a) a\nuint w = ID(MaxNodes) + ID(MaxNodes) + MaxNodes;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "uint w = Tree.MaxNodes + Tree.MaxNodes + Tree.MaxNodes;"));

	// mutually recursive macros terminate (C17 6.10.3.4 example)
	r = run("#define f(a) a*g\n#define g(a) f(a)\nint r = f(2)(9);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int r = 2 * 9 *g;"));

	// in conditions, a self-referential macro is left as an identifier, which evaluates to 0
	r = run("#define RECUR RECUR\n#if RECUR\nint m = 1;\n#else\nint m = 2;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int m = 2;"));

	r = run("#define VAL VAL\n#define ID(a) a\n#if ID(VAL)\nint m2 = 1;\n#else\nint m2 = 2;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int m2 = 2;"));

	r = run("#define TWO 2\n#define ID(a) a\n#if ID(TWO) + 1 == 3\nint m3 = 1;\n#else\nint m3 = 2;\n#endif\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int m3 = 1;"));
}

static void test_macro_argument_expanded_once(void)
{
	// __COUNTER__ increments per expansion, so it detects an argument being expanded twice
	pp_result* r = run("#define ID(a) a\nint F1 = ID(__COUNTER__);\nint F2 = __COUNTER__;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int F1 = 0 ;"));
	CHECK(ncontains(r, "int F2 = 1;"));
}

static void test_variadic_macros(void)
{
	pp_result* r;

	r = run("#define LOG(fmt,...) printf(fmt, __VA_ARGS__)\nLOG(\"%d %d\", 1, 2);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "printf( \"%d %d\" , 1, 2 );"));
	CHECK(contains(r, "\"%d %d\""));

	r = run("#define F(a, ...) a __VA_ARGS__\nF(42)\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "42"));

	// an empty __VA_ARGS__ removes the preceding ',' (clang extension)
	r = run(
		"#define LOG(fmt, ...) printf(fmt, __VA_ARGS__)\n"
		"LOG(\"zero\")\nLOG(\"one: %d\", 1)\nLOG(\"two: %d %d\", 2, 3)\nLOG(\"three: %d %d %d\", 4, 5, 6)\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "printf( \"zero\" )"));
	CHECK(ncontains(r, "printf( \"one: %d\" , 1 )"));
	CHECK(ncontains(r, "printf( \"two: %d %d\" , 2, 3 )"));
	CHECK(ncontains(r, "printf( \"three: %d %d %d\" , 4, 5, 6 )"));

	// as does ', ## __VA_ARGS__' (gcc/msvc extension)
	r = run(
		"#define LOG(fmt, ...) printf(fmt, ## __VA_ARGS__)\n"
		"LOG(\"zero\")\nLOG(\"one: %d\", 1)\nLOG(\"two: %d %d\", 2, 3)\nLOG(\"three: %d %d %d\", 4, 5, 6)\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "printf( \"zero\" )"));
	CHECK(ncontains(r, "printf( \"one: %d\" ,1 )"));
	CHECK(ncontains(r, "printf( \"two: %d %d\" ,2, 3 )"));
	CHECK(ncontains(r, "printf( \"three: %d %d %d\" ,4, 5, 6 )"));

	// pasting onto __VA_ARGS__
	r = run(
		"#define VAL 42\n#define F(a, ...) a##__VA_ARGS__\n"
		"int a = F(0);\nint b = F(1, 2);\nint c = F(3, 4, 5);\nint d = F(6, 7, 8, 9);\nint e = F(1, VAL);\nint f = F(1, VAL, VAL);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int a = 0 ;"));
	CHECK(ncontains(r, "int b = 12 ;"));
	CHECK(ncontains(r, "int c = 34, 5 ;"));
	CHECK(ncontains(r, "int d = 67, 8, 9 ;"));
	CHECK(ncontains(r, "int e = 1VAL ;"));
	CHECK(ncontains(r, "int f = 1VAL, 42 ;"));

	// a ',' not directly before __VA_ARGS__ stays
	r = run("#define F(a, ...) f(a, g(__VA_ARGS__))\nF(0)\nF(1, 2)\nF(3, 4, 5)\nF(6, 7, 8, 9)\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "f( 0 , g( ))"));
	CHECK(ncontains(r, "f( 1 , g( 2 ))"));
	CHECK(ncontains(r, "f( 3 , g( 4, 5 ))"));
	CHECK(ncontains(r, "f( 6 , g( 7, 8, 9 ))"));
}

static void test_macro_nesting_is_bounded(void)
{
	pp_result* r;
	char* deep = repeat_around("I(", 500, "z", ")");
	char* modest = repeat_around("J(", 10, "deep_ok", ")");
	char* source = (char*)malloc(strlen(deep) + strlen(modest) + 64);

	snprintf(source, strlen(deep) + strlen(modest) + 64, "#define I(x) x\n%s\n", deep);
	r = run(source);
	CHECK(has_diag(r, "nested more than"));

	snprintf(source, strlen(deep) + strlen(modest) + 64, "#define J(x) x\n%s\n", modest);
	r = run(source);
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "deep_ok"));

	// a macro whose expansion keeps growing hits the same limit
	r = run("#define A(x) B(x x)\n#define B(x) A(x x)\nA(1)\n");
	CHECK((r->num_pd == 0 || has_diag(r, "nested more than")));

	reset_result();
	free(source);
	free(deep);
	free(modest);
}

//////////////////////////////////////////////////////////////////////////////
//
//  Literals and comments
//

static void test_unterminated_literals(void)
{
	// Each source has a sentinel past its NUL terminator, opened by the quote that would let a scan which
	// ran past the end resume ordinary copying, so an over-read would show up in the output.
	static const char string_source[] =
		"int before = 1;\nfloat bad = \"never closed\nint after = 2;\n"
		"\0\"~^~^~^\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";
	static const char char_source[] =
		"int before = 1;\nint stray = 1; ' \nint after = 2;\n"
		"\0'~^~^~^\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";
	test_context* ctx;
	pp_result* r;

	ctx = new_context();
	ctx->files[0].name = MAIN_FILE;
	ctx->files[0].text = string_source;
	ctx->files[0].size = sizeof(string_source);
	ctx->num_files = 1;
	r = run_context(NULL, 0, NULL, 0);
	CHECK(!buffer_contains(r, "~^~^~^"));
	CHECK(has_diag(r, "Unclosed string literal"));

	ctx = new_context();
	ctx->files[0].name = MAIN_FILE;
	ctx->files[0].text = char_source;
	ctx->files[0].size = sizeof(char_source);
	ctx->num_files = 1;
	r = run_context(NULL, 0, NULL, 0);
	CHECK(!buffer_contains(r, "~^~^~^"));
	CHECK(has_diag(r, "Unclosed character literal"));

	r = run("int a; /* never closed\nint b;\n");
	CHECK(has_diag(r, "Unclosed '/*' comment."));
}

static void test_comments_and_line_splices(void)
{
	pp_result* r;

	// comments outside directives are copied to the output, without expanding macros inside them, and line
	// numbering continues correctly after a comment spanning lines
	r = run("#define V 1\nint a = V; // V\n/* V\n V */ int b = V;\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int a = 1;"));
	CHECK(contains(r, "int b = 1;"));
	CHECK(contains(r, "int l = 5;"));

    // when prepare the file first, comments are stripped prior to preprocessing
	r = run_with_prepare("#define V 1\nint a = V; // V\n/* V\n V */ int b = V;\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int a = 1;"));
	CHECK(contains(r, "int b = 1;"));
	CHECK(contains(r, "int l = 5;"));

	// a backslash-newline continues a directive
	r = run("#define LONG 1 + \\\n 2\nint s = LONG;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int s = 1 + 2;"));

	// comments inside a directive are ignored
	r = run("#define V /* comment */ 7 // another\nint v = V;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int v = 7;"));
}

static void test_backslashes(void)
{
	pp_result* r;

	// a backslash-newline inside a macro argument joins the lines, and line numbering stays in step
	r = run("#define IDENT(a) a\n#define TWO(a,b) a + b\nint x = IDENT(1 + \\\n2);\nint z = TWO(1\\\n,2);\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int x = 1 + 2 ;"));
	CHECK(ncontains(r, "int z = 1 + 2 ;"));
	CHECK(ncontains(r, "int l = 7;"));

	// same with pre-pass removal of line continuations, ensures line numbers are properly tracked
	r = run_with_prepare("#define IDENT(a) a\n#define TWO(a,b) a + b\nint x = IDENT(1 + \\\n2);\nint z = TWO(1\\\n,2);\nint l = __LINE__;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int x = 1 + 2 ;"));
	CHECK(ncontains(r, "int z = 1 + 2 ;"));
	CHECK(ncontains(r, "int l = 7;"));

	// the same with a CR LF newline
	r = run("#define IDENT(a) a\nint x = IDENT(1 + \\\r\n2);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int x = 1 + 2 ;"));

	// the same with a CR LF newline
	r = run_with_prepare("#define IDENT(a) a\nint x = IDENT(1 + \\\r\n2);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int x = 1 + 2 ;"));

	// a backslash not followed by a newline is an ordinary character in an argument
	r = run("#define IDENT(a) a\n#define TWO(a,b) a + b\nint v = TWO(x\\,y);\nint w = IDENT(a\\b);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int v = x\\ + y ;"));
	CHECK(ncontains(r, "int w = a\\b ;"));

	// a backslash followed by a space doesn't continue a definition, so it stays in the replacement list
	// and is copied through when the macro is expanded
	r = run("#define B a \\ \nint b = B;\n#define F(x) x \\ y\nint f = F(1);\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int b = a \\;"));
	CHECK(ncontains(r, "int f = 1 \\ y;"));

	// a backslash not followed by a newline is copied through outside of macros, without losing the
	// text before it
	r = run("int q = 1 \\ ;\nint t = 2;\n");
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int q = 1 \\ ;"));
	CHECK(ncontains(r, "int t = 2;"));
}

//////////////////////////////////////////////////////////////////////////////
//
//  Includes and file callbacks
//

static void test_include(void)
{
	test_context* ctx = new_context();
	pp_result* r;

	add_file(ctx, MAIN_FILE, "#include \"a.h\"\n#include <b.h>\nint main_line = __LINE__;\n");
	add_file(ctx, "a.h", "int from_a = __LINE__; const char* fa = __FILE__;\n#include \"c.h\"\n");
	add_file(ctx, "b.h", "int from_b;\n");
	add_file(ctx, "c.h", "int from_c;\n");
	r = run_context(NULL, 0, NULL, 0);

	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int from_a = 1;"));
	CHECK(contains(r, "\"a.h\""));
	CHECK(contains(r, "int from_b;"));
	CHECK(contains(r, "int from_c;"));
	CHECK(contains(r, "int main_line = 3;"));
	CHECK(contains(r, "#line   1 \"a.h\""));
	// the resolve callback is handed the path of the including file
	CHECK(strcmp(r->ctx.last_parent, MAIN_FILE) == 0);
	// every load is matched by a free
	CHECK(r->ctx.loads == 4);
	CHECK(r->ctx.frees == r->ctx.loads);
}

static void test_include_once(void)
{
	test_context* ctx = new_context();
	pp_result* r;

	add_file(ctx, MAIN_FILE,
		"#include \"once.h\"\n#include \"once.h\"\n"
		"#include \"guarded.h\"\n#include \"guarded.h\"\n"
		"#include \"plain.h\"\n#include \"plain.h\"\n");
	add_file(ctx, "once.h", "#pragma once\nint once_decl;\n");
	add_file(ctx, "guarded.h", "#ifndef GUARDED_H\n#define GUARDED_H\nint guarded_decl;\n#endif\n");
	add_file(ctx, "plain.h", "int plain_decl;\n");
	r = run_context(NULL, 0, NULL, 0);

	CHECK(r->num_pd == 0);
	CHECK((contains(r, "once_decl") && strstr(strstr(r->out, "once_decl") + 1, "once_decl") == NULL));
	CHECK((contains(r, "guarded_decl") && strstr(strstr(r->out, "guarded_decl") + 1, "guarded_decl") == NULL));
	CHECK((contains(r, "plain_decl") && strstr(strstr(r->out, "plain_decl") + 1, "plain_decl") != NULL));
	// files known to be guarded are not loaded again: main, once.h, guarded.h and plain.h twice
	CHECK(r->ctx.loads == 5);
	CHECK(r->ctx.frees == r->ctx.loads);
}

static void test_include_errors(void)
{
	test_context* ctx;
	pp_result* r;

	r = run("int a;\n#include \"missing.h\"\n");
	CHECK(has_errors(r));
	CHECK(has_diag(r, "File 'missing.h' not found"));
	CHECK(diag_line(r, 0) == 2);

	r = run("#include missing.h\n");
	CHECK(has_diag(r, "Expected filename after '#include'"));

	r = run("#include \"missing.h\n");
	CHECK(has_diag(r, "Missing closing"));

	// a diagnostic inside an include reports its location and the chain back to the main file
	ctx = new_context();
	add_file(ctx, MAIN_FILE, "int a;\n#include \"inner.h\"\n");
	add_file(ctx, "inner.h", "int b;\n#warning inside include\n");
	r = run_context(NULL, 0, NULL, 0);
	CHECK(r->num_pd == 1);
	if (r->num_pd == 1)
	{
		const pp_where* where = r->pd[0].where;
		CHECK(arrlen(where) >= 2);
		if (arrlen(where) >= 2)
		{
			CHECK(strcmp(where[0].filename, "inner.h") == 0);
			CHECK(where[0].line_number == 2);
			CHECK(strcmp(where[1].filename, MAIN_FILE) == 0);
			CHECK(where[1].line_number == 2);
		}
	}

	// a header including itself without a guard is stopped
	ctx = new_context();
	add_file(ctx, MAIN_FILE, "#include \"self.h\"\n");
	add_file(ctx, "self.h", "int x;\n#include \"self.h\"\n");
	r = run_context(NULL, 0, NULL, 0);
	CHECK(has_diag(r, "nested more than"));
	CHECK(r->ctx.frees == r->ctx.loads);

	// the main file failing to load returns NULL with a diagnostic
	ctx = new_context();
	r = run_context(NULL, 0, NULL, 0);
	CHECK(r->out == NULL);
	CHECK(r->num_pd == 1);
	CHECK(has_diag(r, "Couldn't open '" MAIN_FILE "'"));
}

//////////////////////////////////////////////////////////////////////////////
//
//  Predefined and custom macros
//

// pp_define definitions are only valid for one preprocess_file call (see test_known_predefined_macro_reuse),
// so each run gets a fresh set
static struct macro_definition** make_predefined_macros(struct rad_arena* arena, struct macro_definition* macros[5])
{
	rad_arena_free(arena);
	macros[0] = pp_define(arena, "FOO 1");
	macros[1] = pp_define(arena, "BAR 2");
	macros[2] = pp_define(arena, "MAX(a,b) ((a)>(b)?(a):(b))");
	macros[3] = pp_define(arena, "EMPTY");
	macros[4] = NULL;  // NULL entries are skipped
	return macros;
}

static void test_predefined_macros(void)
{
	struct rad_arena arena;
	struct macro_definition* macros[5];
	pp_result* r;

	memset(&arena, 0, sizeof(arena));
	r = run_with_macros("int A = FOO;\nint B = BAR;\nint C = MAX(1, 2);\nint D = 3 EMPTY;\n#if FOO + BAR == 3\nint ok;\n#endif\n",
						make_predefined_macros(&arena, macros), 5, 0);
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int A = 1;"));
	CHECK(contains(r, "int B = 2;"));
	CHECK(ncontains(r, "int C = (( 1 )>( 2 )?( 1 ):( 2 ));"));
	CHECK(ncontains(r, "int D = 3 ;"));
	CHECK(contains(r, "int ok;"));

	// the source can redefine them
	r = run_with_macros("#define FOO 5\nint A = FOO;\n", make_predefined_macros(&arena, macros), 5, 0);
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int A = 5;"));

	// a definition with no value is still defined
	r = run_with_macros("#ifdef EMPTY\nint has_empty;\n#endif\n", make_predefined_macros(&arena, macros), 5, 0);
	CHECK(contains(r, "int has_empty;"));

	reset_result();
	rad_arena_free(&arena);
}

static void test_malformed_predefined_macros(void)
{
	struct rad_arena arena;
	struct macro_definition* macros[4];
	pp_result* r;
	int asserts;

	memset(&arena, 0, sizeof(arena));

	// malformed definitions are a host error, reported through RAD_COMMON_ASSERTF
	pp_tests_expect_asserts_begin("is malformed:");
	macros[0] = pp_define(&arena, "FOO 1");
	macros[1] = pp_define(&arena, "BAR 2");
	macros[2] = pp_define(&arena, "BAD1(a");
	macros[3] = pp_define(&arena, "BAD(a,b    a + b");
	asserts = pp_tests_expect_asserts_end();
	CHECK(macros[2] == NULL);
	CHECK(macros[3] == NULL);
	CHECK(asserts == 2);

	// the well-formed ones still work
	r = run_with_macros("int A = FOO;\nint B = BAR;\n", macros, 4, 0);
	CHECK(r->num_pd == 0);
	CHECK(contains(r, "int A = 1;"));
	CHECK(contains(r, "int B = 2;"));

	reset_result();
	rad_arena_free(&arena);
}

// Custom macros: CustomText pre-expands its arguments, CustomRaw doesn't
static pp_result* run_custom(const char* source, int echo, int fail)
{
	static struct rad_arena arena;
	static struct macro_definition* macros[2];
	test_context* ctx;

	if (macros[0] == NULL)
	{
		macros[0] = pp_define_custom_macro(&arena, "CustomText", 1);
		macros[1] = pp_define_custom_macro(&arena, "CustomRaw", 0);
	}

	ctx = new_context();
	ctx->echo = echo;
	ctx->fail = fail;
	add_file(ctx, MAIN_FILE, source);
	return run_context(macros, 2, NULL, 0);
}

static void test_custom_macros(void)
{
	pp_result* r;
	char* invocation;

	r = run_custom("int s0 = CustomText(a, b);\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 1);
	CHECK(r->ctx.end_calls == 1);
	CHECK(r->ctx.end_original_matched);
	CHECK(r->ctx.end_substitution_matched);
	CHECK(strcmp(r->ctx.invocation, "CustomText(a, b)") == 0);
	CHECK(ncontains(r, "int s0 = CUSTOM_SUBSTITUTION;"));

	// the substitution is preprocessed like source
	r = run_custom("#define CUSTOM_SUBSTITUTION expanded_again\nint s = CustomText(x);\n", 0, 0);
	CHECK(ncontains(r, "int s = expanded_again;"));

	// without parentheses the name is left alone, and the handler isn't called
	r = run_custom("int CustomText;\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 0);
	CHECK(contains(r, "int CustomText;"));

	r = run_custom("int s = CustomText(x);\n", 0, 1);
	CHECK(has_diag(r, "Custom macro handler for 'CustomText' failed"));

	r = run_custom("int s = CustomText(x\n", 0, 0);
	CHECK(has_diag(r, "End-of-file in macro 'CustomText' argument list"));

	// preprocess_args_first expands the arguments before the handler sees them, exactly once
	r = run_custom("#define MaxNodes Tree.MaxNodes\nint s1 = CustomText(MaxNodes);\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 1);
	CHECK(!r->ctx.saw_marker);
	invocation = normalize_whitespace(r->ctx.invocation);
	CHECK(strcmp(invocation, "CustomText(Tree.MaxNodes)") == 0);
	free(invocation);
	CHECK(ncontains(r, "int s1 = CUSTOM_SUBSTITUTION;"));

	r = run_custom("#define MaxNodes Tree.MaxNodes\n#define ID(a) a\nint s2 = ID(CustomText(MaxNodes));\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 1);
	CHECK(!r->ctx.saw_marker);
	invocation = normalize_whitespace(r->ctx.invocation);
	CHECK(strcmp(invocation, "CustomText(Tree.MaxNodes)") == 0);
	free(invocation);
	CHECK(ncontains(r, "int s2 = CUSTOM_SUBSTITUTION ;"));

	r = run_custom("#define MaxNodes Tree.MaxNodes\n#define WRAP(x) CustomText(x)\nint s3 = WRAP(MaxNodes);\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 1);
	CHECK(!r->ctx.saw_marker);
	invocation = normalize_whitespace(r->ctx.invocation);
	CHECK(strcmp(invocation, "CustomText( Tree.MaxNodes )") == 0);
	free(invocation);
	CHECK(ncontains(r, "int s3 = CUSTOM_SUBSTITUTION;"));

	r = run_custom("#define WRAP(x) inner(WRAP(x))\nint s4 = CustomText(WRAP(1));\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 1);
	CHECK(!r->ctx.saw_marker);
	invocation = normalize_whitespace(r->ctx.invocation);
	CHECK(strcmp(invocation, "CustomText( inner(WRAP( 1 )))") == 0);
	free(invocation);
	CHECK(ncontains(r, "int s4 = CUSTOM_SUBSTITUTION;"));

	r = run_custom("#define MaxNodes Tree.MaxNodes\nint s5 = CustomText(MaxNodes, MaxNodes);\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 1);
	CHECK(!r->ctx.saw_marker);
	invocation = normalize_whitespace(r->ctx.invocation);
	CHECK(strcmp(invocation, "CustomText(Tree.MaxNodes, Tree.MaxNodes)") == 0);
	free(invocation);
	CHECK(ncontains(r, "int s5 = CUSTOM_SUBSTITUTION;"));

	// without preprocess_args_first the handler sees the invocation as written
	r = run_custom("#define MaxNodes Tree.MaxNodes\n#define ID(a) a\nint s6 = ID(CustomRaw(MaxNodes));\n", 0, 0);
	CHECK(r->num_pd == 0);
	CHECK(r->ctx.begin_calls == 1);
	CHECK(!r->ctx.saw_marker);
	invocation = normalize_whitespace(r->ctx.invocation);
	CHECK(strcmp(invocation, "CustomRaw(MaxNodes)") == 0);
	free(invocation);
	CHECK(ncontains(r, "int s6 = CUSTOM_SUBSTITUTION ;"));
}

static void test_custom_macro_echo(void)
{
	pp_result* r;

	// a handler may return its input, which is then copied through with the macro disabled
	r = run_custom("#define MaxNodes Tree.MaxNodes\nint e1 = CustomText(MaxNodes);\n", 1, 0);
	CHECK(r->num_pd == 0);
	CHECK(!r->ctx.saw_marker);
	CHECK(r->ctx.end_original_matched);
	CHECK(ncontains(r, "int e1 = CustomText(Tree.MaxNodes);"));

	r = run_custom("#define MaxNodes Tree.MaxNodes\n#define WRAP(x) CustomText(x)\nint e2 = WRAP(MaxNodes);\n", 1, 0);
	CHECK(r->num_pd == 0);
	CHECK(!r->ctx.saw_marker);
	CHECK(ncontains(r, "int e2 = CustomText( Tree.MaxNodes );"));

	// the raw invocation was never expanded, so the rescan is its only expansion
	r = run_custom("#define MaxNodes Tree.MaxNodes\nint e3 = CustomRaw(MaxNodes);\n", 1, 0);
	CHECK(r->num_pd == 0);
	CHECK(ncontains(r, "int e3 = CustomRaw(Tree.MaxNodes);"));
}

//////////////////////////////////////////////////////////////////////////////
//
//  Output buffer API
//

static void test_inline_output_buffer(void)
{
	static size_t buffer[1024];	 // size_t elements keep the array header aligned
	const char* begin = (const char*)buffer;
	const char* end = begin + sizeof(buffer);
	test_context* ctx;
	pp_result* r;
	char* big;

	// small output stays in the caller's buffer
	ctx = new_context();
	add_file(ctx, MAIN_FILE, "int small;\n");
	r = run_context(NULL, 0, (char*)buffer, sizeof(buffer));
	CHECK(r->num_pd == 0);
	CHECK((r->out >= begin && r->out < end));
	CHECK(contains(r, "int small;"));
	reset_result();	 // freeing inline output must be harmless

	// larger output moves to the heap and is still complete
	big = repeat_around("int declaration_x;\n", 1000, "", "");
	ctx = new_context();
	add_file(ctx, MAIN_FILE, big);
	r = run_context(NULL, 0, (char*)buffer, sizeof(buffer));
	CHECK(r->num_pd == 0);
	CHECK((r->out != NULL && (r->out < begin || r->out >= end)));
	CHECK(preprocessor_file_size(r->out) > (int)sizeof(buffer));
	CHECK((r->out != NULL && strstr(r->out, "int declaration_x;\nint declaration_x;\n") != NULL));
	reset_result();
	free(big);
}

static void test_output_size_and_append(void)
{
	pp_result* r = run("int a;\n");
	int size = preprocessor_file_size(r->out);
	static const char extra[] = "// appended\n";

	// the size counts the NUL terminator
	CHECK(size == (int)strlen(r->out) + 1);
	CHECK(preprocessor_file_capacity(r->out) >= size);

	r->out = preprocessor_file_append(r->out, extra, (int)strlen(extra));
	CHECK(preprocessor_file_size(r->out) == size + (int)strlen(extra));
	CHECK(strlen(r->out) + 1 == (size_t)preprocessor_file_size(r->out));
	CHECK(strstr(r->out, "int a;") != NULL);
	CHECK(strcmp(r->out + strlen(r->out) - strlen(extra), extra) == 0);

	CHECK(preprocessor_file_size(NULL) == 0);
	CHECK(preprocessor_file_capacity(NULL) == 0);
	CHECK(preprocessor_file_append(NULL, extra, 1) == NULL);
}

static void test_hash(void)
{
	static const char text[] = "The quick brown fox jumps over the lazy dog";
	unsigned int h = preprocessor_hash(text, strlen(text));
	CHECK(h == preprocessor_hash(text, strlen(text)));
	CHECK(h != preprocessor_hash(text, strlen(text) - 1));
	CHECK(preprocessor_hash("abcd", 4) != preprocessor_hash("abce", 4));
	// only 'len' bytes take part
	CHECK(preprocessor_hash("abcdXYZ", 4) == preprocessor_hash("abcd", 4));
}

//////////////////////////////////////////////////////////////////////////////
//
//  Known issues
//
//  These state the correct behavior for bugs that haven't been fixed yet. They run with their checks
//  silenced and are counted separately, so they don't fail the run; when one starts passing the harness
//  says so, and it should move into the regular tests.
//

// pp_define doesn't mark its definitions as predefined, so the source can #undef them, and at the end of each
// preprocess_file call the expansion of a function-like one is freed. Using such a definition in a second call
// then crashes, so this makes a single call and checks the expansion directly afterwards.
static void test_known_predefined_macro_reuse(void)
{
	struct rad_arena arena;
	struct macro_definition* macros[2];
	pp_result* r;

	memset(&arena, 0, sizeof(arena));
	macros[0] = pp_define(&arena, "FOO 1");
	macros[1] = pp_define(&arena, "MAX(a,b) ((a)>(b)?(a):(b))");

	r = run_with_macros("int c = MAX(1, 2);\n#undef FOO\n", macros, 2, 0);
	CHECK(has_diag(r, "Cannot #undef predefined macro 'FOO'"));
#ifdef PP_TESTS_STANDALONE
	// struct macro_definition is private to preprocessor.c, so this check needs the library compiled in
	CHECK(macros[1]->expansion != NULL);
#endif

	reset_result();
	rad_arena_free(&arena);
}

// When a handler echoes its input after its arguments were pre-expanded, the end callback receives an internal
// buffer rather than the pointer begin returned, so a host that frees a substitution whenever it differs from
// the original text would free the library's memory
static void test_known_custom_macro_end_pointer(void)
{
	pp_result* r = run_custom("#define MaxNodes Tree.MaxNodes\nint e1 = CustomText(MaxNodes);\n", 1, 0);
	CHECK(r->ctx.end_substitution_matched);
}

//////////////////////////////////////////////////////////////////////////////
//
//  Test list
//

typedef struct
{
	const char* name;
	void (*func)(void);
	int known_issue;
} pp_test_entry;

#define PP_TEST(name) {#name, name, 0}
#define PP_KNOWN_ISSUE(name) {#name, name, 1}

static const pp_test_entry pp_tests_list[] = {
	PP_TEST(test_conditional_expression),
	PP_TEST(test_conditional_expression_nesting_is_bounded),
	PP_TEST(test_conditional_expression_errors),
	PP_TEST(test_conditional_directives),
	PP_TEST(test_defined_operator),
	PP_TEST(test_elifdef_elifndef),
	PP_TEST(test_elifdef_elifndef_errors),
	PP_TEST(test_directive_name_lookup),
	PP_TEST(test_unterminated_comment_in_directive),
	PP_TEST(test_group_after_else_in_skipped_block),
	PP_TEST(test_include_guard_with_other_groups),
	PP_TEST(test_comment_on_skipped_directive_line),
	PP_TEST(test_comments_in_skipped_block),
	PP_TEST(test_unterminated_conditional),
	PP_TEST(test_undef),
	PP_TEST(test_unrecognized_directives),
	PP_TEST(test_null_directive),
	PP_TEST(test_invalid_characters),
	PP_TEST(test_error_and_warning_directives),
	PP_TEST(test_pragmas),
	PP_TEST(test_directive_not_at_start_of_line),
	PP_TEST(test_warning_modes),
	PP_TEST(test_builtin_macros),
	PP_TEST(test_line_directives_in_output),
	PP_TEST(test_line_directive),
	PP_TEST(test_line_directive_numbering),
	PP_TEST(test_object_like_macros),
	PP_TEST(test_function_like_macros),
	PP_TEST(test_macro_argument_errors),
	PP_TEST(test_stringify),
	PP_TEST(test_token_pasting),
	PP_TEST(test_pasting_an_expanded_operand),
	PP_TEST(test_self_referential_macros),
	PP_TEST(test_macro_argument_expanded_once),
	PP_TEST(test_variadic_macros),
	PP_TEST(test_macro_nesting_is_bounded),
	PP_TEST(test_unterminated_literals),
	PP_TEST(test_comments_and_line_splices),
	PP_TEST(test_backslashes),
	PP_TEST(test_include),
	PP_TEST(test_include_once),
	PP_TEST(test_include_errors),
	PP_TEST(test_predefined_macros),
	PP_TEST(test_malformed_predefined_macros),
	PP_TEST(test_custom_macros),
	PP_TEST(test_custom_macro_echo),
	PP_TEST(test_inline_output_buffer),
	PP_TEST(test_output_size_and_append),
	PP_TEST(test_hash),

	PP_KNOWN_ISSUE(test_known_predefined_macro_reuse),
	PP_KNOWN_ISSUE(test_known_custom_macro_end_pointer),
};

#define PP_TESTS_COUNT ((int)(sizeof(pp_tests_list) / sizeof(pp_tests_list[0])))

// Runs one test and releases what its last preprocessor run produced
static void pp_tests_run(const pp_test_entry* test)
{
	test->func();
	reset_result();
}

#ifdef PP_TESTS_STANDALONE

//////////////////////////////////////////////////////////////////////////////
//
//  main
//

int main(int argc, char** argv)
{
	const char* filter = argc > 1 ? argv[1] : NULL;
	int passed = 0;
	int failed = 0;
	int known_issues = 0;
	int i;

	init_preprocessor(test_load, test_free, test_resolve, test_custom_begin, test_custom_end);

	for (i = 0; i < PP_TESTS_COUNT; ++i)
	{
		const pp_test_entry* test = &pp_tests_list[i];
		if (filter != NULL && strstr(test->name, filter) == NULL)
			continue;

		g_test_name = test->name;
		g_test_failed = 0;
		g_quiet = test->known_issue;
		g_asserts = 0;
		g_last_assert[0] = 0;

		pp_tests_run(test);

		if (g_asserts != 0)
		{
			fprintf(stderr, "[%s] %d unexpected library asserts; last: %s\n", g_test_name, g_asserts, g_last_assert);
			g_test_failed = 1;
		}

		if (test->known_issue)
		{
			if (g_test_failed)
				++known_issues;
			else
			{
				fprintf(stderr, "[%s] known issue now passes; move it to the regular tests\n", g_test_name);
				++passed;
			}
		}
		else if (g_test_failed)
			++failed;
		else
			++passed;
	}

	printf("%d tests passed, %d failed, %d known issues (%d checks)\n", passed, failed, known_issues, g_num_checks);
	return failed == 0 ? 0 : 1;
}

#endif // PP_TESTS_STANDALONE
