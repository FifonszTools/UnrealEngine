// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Benchmark for rad_preprocessor.
//
//    pp_bench [-n runs] [-I dir]... [-D name[=value]]... [-k] [-p] [-s] file...
//
// Preprocesses each 'file' once per run, 'runs' times (default 200) after a few untimed warm-up runs, timing each
// preprocess_file call. Includes are resolved relative to the including file, then the -I directories; anything
// else, such as system headers, is served as an empty file. Every file is loaded into memory during the warm-up,
// so the timed runs don't do any file I/O. Comments are stripped while loading, unless -k is given.
//
// With -p, times preprocess_file_prepare instead: each 'file' is loaded unprepared, and every run prepares a fresh
// copy of it. Includes aren't followed, and -I and -D have no effect.
//
// With more than one file, the report ends with a per-file summary, unless -s is given.
//
// Build it from this directory with, for example:
//
//    clang -O2 -msse4.2 -I../.. pp_bench.c ../../preprocessor.c ../../cond_expr.c ../../rad_ds.c ../../rad_alloc.c -o pp_bench
//    cl /O2 /arch:SSE4.2 /DPREPROCESSOR_USE_SSE4_2=1 /I..\.. pp_bench.c ..\..\preprocessor.c ..\..\cond_expr.c ..\..\rad_ds.c ..\..\rad_alloc.c
//
// and run it on the library's own source:
//
//    pp_bench ../../preprocessor.c ../../cond_expr.c ../../rad_ds.c ../../rad_alloc.c

#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "preprocessor.h"
#include "rad_alloc.h"
#include "rad_ds.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

//////////////////////////////////////////////////////////////////////////////
//
//  Timer
//

static double now_seconds(void)
{
#ifdef _WIN32
	static LARGE_INTEGER frequency;
	LARGE_INTEGER counter;
	if (frequency.QuadPart == 0)
		QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&counter);
	return (double)counter.QuadPart / (double)frequency.QuadPart;
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

//////////////////////////////////////////////////////////////////////////////
//
//  In-memory file cache
//

// unresolved includes are all served this empty file, which can't collide with a real path
#define EMPTY_FILE "<empty>"
#define MAX_INCLUDE_DIRS 16

static const char empty_text[16] = {0};

typedef struct
{
	char* text;	 // padded with zeroes for the preprocessor's SSE reads
	size_t length;
} cached_file;

typedef struct
{
	char* key;	// candidate path
	int value;	// index into bench_context.files, or -1 if there's no such file
} path_entry;

typedef struct
{
	cached_file* files;	 // rad_ds array
	path_entry* paths;	 // rad_ds string hash map; its keys are the file names handed to the preprocessor
	size_t total_length;
	int strip;
	const char* include_dirs[MAX_INCLUDE_DIRS];
	int num_include_dirs;
	int unresolved_includes;  // includes not found anywhere, e.g. <stdio.h>
	size_t loaded_length;	  // bytes handed to the preprocessor by bench_load, reset before each call
} bench_context;

// Looks 'path' up in the cache, loading it from disk the first time it is seen. Returns the cached name to hand to
// the preprocessor, or NULL if there is no such file. Failed lookups are cached too, so after the warm-up nothing
// here touches the disk.
static const char* find_file(bench_context* ctx, const char* path)
{
	ptrdiff_t index = shgeti(ctx->paths, path);
	cached_file file;
	FILE* f;
	long size;

	if (index >= 0)
		return ctx->paths[index].value >= 0 ? ctx->paths[index].key : NULL;

	f = fopen(path, "rb");
	if (f == NULL)
	{
		shput(ctx->paths, path, -1);
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	if (size < 0)
	{
		fclose(f);
		shput(ctx->paths, path, -1);
		return NULL;
	}
	fseek(f, 0, SEEK_SET);

	// zero filling the tail provides the NUL terminator and the SSE read padding
	file.text = (char*)calloc((size_t)size + 16, 1);
	if (file.text == NULL || fread(file.text, 1, (size_t)size, f) != (size_t)size)
	{
		fprintf(stderr, "Couldn't read '%s'\n", path);
		free(file.text);
		fclose(f);
		shput(ctx->paths, path, -1);
		return NULL;
	}
	fclose(f);

	if (ctx->strip)
	{
	    size = preprocess_file_prepare(file.text, size);
	}

	file.length = (size_t) size;
	ctx->total_length += file.length;

	arrput(ctx->files, file);
	shput(ctx->paths, path, (int)arrlen(ctx->files) - 1);
	return ctx->paths[shgeti(ctx->paths, path)].key;
}

static const char* bench_load(const char* filename, void* custom_context, size_t* out_length)
{
	bench_context* ctx = (bench_context*)custom_context;
	ptrdiff_t index;

	if (strcmp(filename, EMPTY_FILE) == 0)
	{
		*out_length = 0;
		return empty_text;
	}
	index = shgeti(ctx->paths, filename);
	if (index < 0 || ctx->paths[index].value < 0)
		return NULL;
	*out_length = ctx->files[ctx->paths[index].value].length;
	ctx->loaded_length += *out_length;
	return ctx->files[ctx->paths[index].value].text;
}

static void bench_free(const char* filename, const char* loaded_file, void* custom_context)
{
	// the cache owns everything
	(void)filename;
	(void)loaded_file;
	(void)custom_context;
}

// Tries 'dir' + 'path' as an include candidate
static const char* try_include(bench_context* ctx, const char* dir, size_t dir_len, const char* path, unsigned int path_len)
{
	char candidate[1024];

	if (dir_len + 1 + path_len + 1 > sizeof(candidate))
		return NULL;

	memcpy(candidate, dir, dir_len);
	if (dir_len > 0 && dir[dir_len - 1] != '/' && dir[dir_len - 1] != '\\')
		candidate[dir_len++] = '/';
	memcpy(candidate + dir_len, path, path_len);
	candidate[dir_len + path_len] = 0;

	return find_file(ctx, candidate);
}

// Absolute paths as-is, then relative to the including file, then each -I directory; anything else is served
// as an empty file, so system headers don't make the benchmark depend on the machine
static const char* bench_resolve(const char* path, unsigned int path_len, const char* parent, void* custom_context)
{
	bench_context* ctx = (bench_context*)custom_context;
	const char* parent_end = parent;
	const char* resolved;
	const char* p;
	int i;

	if (path[0] == '/' || path[0] == '\\' || (path_len > 1 && path[1] == ':'))
	{
		resolved = try_include(ctx, "", 0, path, path_len);
	}
	else
	{
		for (p = parent; *p; ++p)
			if (*p == '/' || *p == '\\')
				parent_end = p + 1;

		resolved = try_include(ctx, parent, (size_t)(parent_end - parent), path, path_len);
		for (i = 0; resolved == NULL && i < ctx->num_include_dirs; ++i)
			resolved = try_include(ctx, ctx->include_dirs[i], strlen(ctx->include_dirs[i]), path, path_len);
	}

	if (resolved != NULL)
		return resolved;
	ctx->unresolved_includes += 1;
	return EMPTY_FILE;
}

//////////////////////////////////////////////////////////////////////////////
//
//  main
//

typedef struct
{
	const char* name;  // cached name of the file
	size_t output_size;
	size_t input_size;	// bytes of the file and everything it includes, or with -p just the file
	int num_diagnostics;
	double min_time;
	double total_time;
} input_stats;

static int usage(const char* program)
{
	fprintf(stderr, "usage: %s [-n runs] [-I dir]... [-D name[=value]]... [-k] [-p] [-s] file...\n", program);
	fprintf(stderr, "  -n runs   number of timed runs, each preprocessing every file once (default 200)\n");
	fprintf(stderr, "  -I dir    directory to search for includes, after the including file's directory\n");
	fprintf(stderr, "  -D def    predefined macro, as NAME or NAME=VALUE\n");
	fprintf(stderr, "  -k        keep comments; by default they are stripped while loading\n");
	fprintf(stderr, "  -p        time preprocess_file_prepare on each file instead of preprocess_file\n");
	fprintf(stderr, "  -s        skip the per-file summary at the end of the report\n");
	return 2;
}

// Returns the value of an option given either as "-Xvalue" or "-X value"
static const char* option_value(int argc, char** argv, int* i)
{
	if (argv[*i][2] != 0)
		return argv[*i] + 2;
	if (*i + 1 < argc)
		return argv[++*i];
	return NULL;
}

int main(int argc, char** argv)
{
	bench_context ctx;
	struct rad_arena macro_arena;
	struct macro_definition** macros = NULL;  // rad_ds array, rebuilt before every preprocess_file call
	const char** defines = NULL;			  // rad_ds array of "NAME VALUE" strings
	input_stats* inputs = NULL;				  // rad_ds array
	char* scratch = NULL;					  // with -p, the copy of each file that gets prepared
	int prepare_only = 0;
	int per_file_summary = 1;
	int runs = 200;
	int warmup_runs = 5;
	double min_time = 1e30, max_time = 0.0, total_time = 0.0;
	size_t output_size = 0;
	size_t input_size = 0;
	int num_diagnostics = 0;
	int i, j;

	memset(&ctx, 0, sizeof(ctx));
	memset(&macro_arena, 0, sizeof(macro_arena));
	ctx.strip = 1;
	sh_new_strdup(ctx.paths);

	for (i = 1; i < argc; ++i)
	{
		const char* value;
		if (argv[i][0] != '-')
		{
			// loaded once all options are known, since -k affects how
			input_stats input = {0};
			input.name = argv[i];
			input.min_time = 1e30;
			arrput(inputs, input);
		}
		else if (strcmp(argv[i], "-k") == 0)
		{
			ctx.strip = 0;
		}
		else if (strcmp(argv[i], "-p") == 0)
		{
			prepare_only = 1;
		}
		else if (strcmp(argv[i], "-s") == 0)
		{
			per_file_summary = 0;
		}
		else if (argv[i][1] == 'n' && (value = option_value(argc, argv, &i)) != NULL)
		{
			runs = atoi(value);
			if (runs <= 0 || runs >= 1000000000)
			{
				fprintf(stderr, "Invalid number of runs specified (%d)\n", runs);
				return -1;
			}
		}
		else if (argv[i][1] == 'I' && (value = option_value(argc, argv, &i)) != NULL)
		{
			if (ctx.num_include_dirs < MAX_INCLUDE_DIRS)
			{
				ctx.include_dirs[ctx.num_include_dirs++] = value;
			}
			else
			{
				fprintf(stderr, "Too many include directories specified (max is %d)\n", MAX_INCLUDE_DIRS);
				return -1;
			}
		}
		else if (argv[i][1] == 'D' && (value = option_value(argc, argv, &i)) != NULL)
		{
			// pp_define takes the text of a #define line, so "NAME=VALUE" becomes "NAME VALUE"
			char* def = (char*)malloc(strlen(value) + 1);
			char* equals;
			if (def == NULL) return -1; // unlikely
			strcpy(def, value);
			equals = strchr(def, '=');
			if (equals != NULL)
				*equals = ' ';
			arrput(defines, def);
		}
		else
		{
			return usage(argv[0]);
		}
	}

	if (arrlen(inputs) == 0)
		return usage(argv[0]);

	// the files must be loaded unprepared, so there's something left for the timed calls to do
	if (prepare_only)
		ctx.strip = 0;

	for (i = 0; i < (int)arrlen(inputs); ++i)
	{
		const char* name = find_file(&ctx, inputs[i].name);
		if (name == NULL)
		{
			fprintf(stderr, "Couldn't open '%s'\n", inputs[i].name);
			return 1;
		}
		inputs[i].name = name;
	}

	if (prepare_only)
	{
		// big enough for any of the files, with the same zero padding find_file gives them
		size_t max_length = 0;
		for (i = 0; i < (int)arrlen(ctx.files); ++i)
			if (ctx.files[i].length > max_length)
				max_length = ctx.files[i].length;
		scratch = (char*)malloc(max_length + 16);
		if (scratch == NULL) return -1; // unlikely
	}

	// no custom macros are registered, so the custom macro callbacks are never called
	init_preprocessor(bench_load, bench_free, bench_resolve, NULL, NULL);

	for (i = -warmup_runs; i < runs; ++i)
	{
		double run_time = 0.0;
		size_t run_output = 0;
		size_t run_input_size = 0;

		for (j = 0; j < (int)arrlen(inputs); ++j)
		{
			input_stats* input = &inputs[j];
			pp_diagnostic* pd = NULL;
			int num_pd = 0;
			char* output;
			double start, elapsed;
			size_t size, file_input_size;
			int k;

			if (prepare_only)
			{
				// preprocess_file_prepare works in place, and does nothing to text it has already prepared, so each
				// run prepares a fresh copy, made untimed
				const cached_file* file = &ctx.files[shget(ctx.paths, input->name)];
				memcpy(scratch, file->text, file->length + 16);

				start = now_seconds();
				size = preprocess_file_prepare(scratch, file->length);
				elapsed = now_seconds() - start;
				file_input_size = file->length;
			}
			else
			{
				// pp_define definitions are only valid for a single preprocess_file call, so make fresh ones untimed
				rad_arena_free(&macro_arena);
				arrsetlen(macros, 0);
				for (k = 0; k < (int)arrlen(defines); ++k)
					arrput(macros, pp_define(&macro_arena, defines[k]));
				ctx.loaded_length = 0;

				start = now_seconds();
				output = preprocess_file(input->name, &ctx, macros, (int)arrlen(macros), &pd, &num_pd, NULL, 0);
				elapsed = now_seconds() - start;

				// with a single file, show its diagnostics once; with more, only the per-file counts are reported
				if (i == -warmup_runs && num_pd > 0 && arrlen(inputs) == 1)
				{
					fprintf(stderr, "Diagnostics for '%s'%s:\n", input->name, output == NULL ? " (stopped with no output)" : "");
					for (k = 0; k < num_pd; ++k)
					{
						if (pd[k].where != NULL)
							fprintf(stderr, "    %s(%d): %s\n", pd[k].where[0].filename, pd[k].where[0].line_number, pd[k].message);
						else
							fprintf(stderr, "    %s\n", pd[k].message);
					}
				}

				// errors that stop preprocessing leave no output, which counts as empty
				size = output != NULL ? (size_t)preprocessor_file_size(output) - 1 : 0;	// without the NUL terminator
				preprocessor_file_free(output, pd);
				file_input_size = ctx.loaded_length;
			}

			// every run must do the same work
			if (i == -warmup_runs)
			{
				input->output_size = size;
				input->input_size = file_input_size;
				input->num_diagnostics = num_pd;
				num_diagnostics += num_pd;
			}
			else if (size != input->output_size || num_pd != input->num_diagnostics)
			{
				fprintf(stderr, "Output of '%s' changed between runs (%zu bytes and %d diagnostics, then %zu and %d)\n",
						input->name, input->output_size, input->num_diagnostics, size, num_pd);
				return 1;
			}

			if (i >= 0)
			{
				if (elapsed < input->min_time)
					input->min_time = elapsed;
				input->total_time += elapsed;
			}
			run_time += elapsed;
			run_output += size;
			run_input_size += file_input_size;
		}

		if (i == -warmup_runs)
		{
			output_size = run_output;
			input_size = run_input_size;
		}

		if (i < 0)
			continue;  // warm-up runs aren't measured

		if (run_time < min_time)
			min_time = run_time;
		if (run_time > max_time)
			max_time = run_time;
		total_time += run_time;
	}

	printf("input:    %d files given, %d loaded in total, %zu bytes", (int)arrlen(inputs), (int)arrlen(ctx.files),
		   ctx.total_length);
	printf(" (%d unresolved includes per run served empty)\n", ctx.unresolved_includes / (runs + warmup_runs));
	printf("output:   %zu bytes per run, from %zu bytes of input, with %d diagnostics\n", output_size, input_size,
		   num_diagnostics);
	printf("runs:     %d (after %d warm-up runs), each %s every file once\n", runs, warmup_runs,
		   prepare_only ? "running preprocess_file_prepare on" : "preprocessing");
	printf("time:     min %.3f ms, max %.3f ms, average %.3f ms per run\n", min_time * 1e3, max_time * 1e3,
		   total_time / runs * 1e3);

	printf("speed:    %.1f MB/s of input on average, %.1f MB/s best (1 MB = 10^6 bytes)\n",
		   (double)input_size * runs / total_time / 1e6, (double)input_size / min_time / 1e6);

	if (per_file_summary && arrlen(inputs) > 1)
	{
		printf("\n%-90s %12s %12s %12s %12s %12s %12s\n", "file", "input", "output", "diagnostics", "min ms", "avg ms", "avg MB/s");
		for (i = 0; i < (int)arrlen(inputs); ++i)
		{
			printf("%-90s %12zu %12zu %12d %12.3f %12.3f %12.1f\n", inputs[i].name, inputs[i].input_size, inputs[i].output_size,
				   inputs[i].num_diagnostics, inputs[i].min_time * 1e3, inputs[i].total_time / runs * 1e3,
				   (double)inputs[i].input_size * runs / inputs[i].total_time / 1e6);
		}
	}
	for (i = 0; i < (int)arrlen(ctx.files); ++i)
		free(ctx.files[i].text);
	for (i = 0; i < (int)arrlen(defines); ++i)
		free((void*)defines[i]);
	free(scratch);
	arrfree(ctx.files);
	shfree(ctx.paths);
	arrfree(defines);
	arrfree(macros);
	arrfree(inputs);
	rad_arena_free(&macro_arena);
	return 0;
}
