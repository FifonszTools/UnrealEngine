// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Small command line demo of the rad_preprocessor public API.
//
//    pp_demo [-Dname[=value]]... [-Idir]... file
//
// Preprocesses 'file', writing the result to stdout and any diagnostics to stderr. Build it from
// this directory with, for example:
//
//    clang -O2 -msse4.2 -I../.. pp_demo.c ../../preprocessor.c ../../cond_expr.c ../../rad_ds.c ../../rad_alloc.c -o pp_demo
//    cl /O2 /I..\.. pp_demo.c ..\..\preprocessor.c ..\..\cond_expr.c ..\..\rad_ds.c ..\..\rad_alloc.c
//
// and try it on the included sample:
//
//    pp_demo -DQUALITY=2 sample.hlsl

#define _CRT_SECURE_NO_WARNINGS
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "preprocessor.h"
#include "rad_alloc.h"
#include "rad_ds.h"

#define MAX_INCLUDE_DIRS 16

// the preprocessor scans with unaligned 16 byte SSE reads, so every buffer we hand it needs
// 15 readable bytes beyond the NUL terminator
#define PADDING 16

// passed to preprocess_file as 'custom_context', and handed back to every callback
typedef struct
{
	const char* include_dirs[MAX_INCLUDE_DIRS];
	int num_include_dirs;
	struct rad_arena path_arena;  // resolved include paths, which must outlive the preprocess_file call
	int num_custom_macros;
} demo_context;

//////////////////////////////////////////////////////////////////////////////
//
//  File callbacks
//

static const char* load_file(const char* filename, void* custom_context, size_t* out_length)
{
	FILE* f = fopen(filename, "rb");
	char* data;
	long size;

	(void)custom_context;
	if (f == NULL)
		return NULL;

	fseek(f, 0, SEEK_END);
	size = ftell(f);
	if (size < 0)
	{
		fclose(f);
		return NULL;
	}
	fseek(f, 0, SEEK_SET);

	// zero filling the tail provides both the NUL terminator and the padding
	data = (char*)calloc((size_t)size + PADDING, 1);
	if (data == NULL || fread(data, 1, (size_t)size, f) != (size_t)size)
	{
		free(data);
		fclose(f);
		return NULL;
	}

	fclose(f);
	size = preprocess_file_prepare(data, size);
	*out_length = (size_t)size;
	return data;
}

static void free_file(const char* filename, const char* loaded_file, void* custom_context)
{
	(void)filename;
	(void)custom_context;
	free((void*)loaded_file);
}

static int file_exists(const char* path)
{
	FILE* f = fopen(path, "rb");
	if (f != NULL)
		fclose(f);
	return f != NULL;
}

// Try 'dir' + 'path' as an include candidate, returning a copy allocated from the context arena
static const char* try_include(demo_context* ctx, const char* dir, size_t dir_len, const char* path, unsigned int path_len)
{
	char candidate[1024];

	if (dir_len + 1 + path_len + 1 > sizeof(candidate))
		return NULL;

	memcpy(candidate, dir, dir_len);
	if (dir_len > 0 && dir[dir_len - 1] != '/' && dir[dir_len - 1] != '\\')
		candidate[dir_len++] = '/';
	memcpy(candidate + dir_len, path, path_len);
	candidate[dir_len + path_len] = 0;

	return file_exists(candidate) ? rad_arena_alloc_string(&ctx->path_arena, candidate) : NULL;
}

// Resolve an #include: absolute paths as-is, then relative to the including file, then each -I
// directory. The result is how the preprocessor identifies the file for #pragma once and include
// guards. A real host should canonicalize it so different spellings of one path compare equal.
static const char* resolve_include(const char* path, unsigned int path_len, const char* parent, void* custom_context)
{
	demo_context* ctx = (demo_context*)custom_context;
	const char* parent_end = parent;
	const char* p;
	const char* resolved;
	int i;

	if (path[0] == '/' || path[0] == '\\' || (path_len > 1 && path[1] == ':'))
		return try_include(ctx, "", 0, path, path_len);

	for (p = parent; *p; ++p)
		if (*p == '/' || *p == '\\')
			parent_end = p + 1;

	resolved = try_include(ctx, parent, (size_t)(parent_end - parent), path, path_len);
	for (i = 0; resolved == NULL && i < ctx->num_include_dirs; ++i)
		resolved = try_include(ctx, ctx->include_dirs[i], strlen(ctx->include_dirs[i]), path, path_len);

	return resolved;
}

//////////////////////////////////////////////////////////////////////////////
//
//  Custom macro callbacks
//
//  UPPER(text) expands to its argument converted to upper case. It is registered with
//  preprocess_args_first set, so macros in the argument are expanded before we see it.
//

static const char* custom_macro_begin(const char* original_text, void* custom_context)
{
	demo_context* ctx = (demo_context*)custom_context;
	const char* args = strchr(original_text, '(');
	size_t length;
	char* substitution;
	size_t i;

	// original_text is the whole invocation, e.g. "UPPER(hello world)"
	if (args == NULL)
		return NULL;  // reported as a "custom macro handler failed" diagnostic
	++args;
	length = strlen(args) - 1;  // drop the closing parenthesis

	substitution = (char*)calloc(length + PADDING, 1);
	if (substitution == NULL)
		return NULL;
	for (i = 0; i < length; ++i)
		substitution[i] = (char)toupper((unsigned char)args[i]);

	ctx->num_custom_macros += 1;
	return substitution;
}

static void custom_macro_end(const char* original_text, void* custom_context, const char* substitution_text)
{
	(void)original_text;
	(void)custom_context;
	free((void*)substitution_text);
}

//////////////////////////////////////////////////////////////////////////////
//
//  Diagnostics
//

// returns 1 if any diagnostic is an error
static int print_diagnostics(const pp_diagnostic* pd, int num_pd)
{
	static const char* level_names[] = { "error", "warning", "note", "warning", "message" };
	int has_error = 0;
	int i, j;

	for (i = 0; i < num_pd; ++i)
	{
		const pp_diagnostic* d = &pd[i];
		has_error |= (d->error_level == PP_RESULT_MODE_error);

		// #pragma message produces informational diagnostics with no location
		if (d->where == NULL)
		{
			fprintf(stderr, "%s: %s\n", level_names[d->error_level], d->message);
			continue;
		}

		fprintf(stderr, "%s(%d): %s: %s\n", d->where[0].filename, d->where[0].line_number, level_names[d->error_level], d->message);

		// the remaining entries trace back through the enclosing contexts, e.g. the including files;
		// entries without a filename carry no location
		for (j = 1; j < arrlen(d->where); ++j)
			if (d->where[j].filename != NULL)
				fprintf(stderr, "    from %s(%d)\n", d->where[j].filename, d->where[j].line_number);
	}

	return has_error;
}

//////////////////////////////////////////////////////////////////////////////
//
//  main
//

int main(int argc, char** argv)
{
	// optional caller-owned storage for the output; the output moves to the heap if it outgrows this.
	// size_t elements keep it aligned for the array header stored at its start.
	static size_t inline_buffer[64 * 1024 / sizeof(size_t)];

	demo_context ctx = { 0 };
	struct rad_arena macro_arena = { 0 };
	struct macro_definition** macros = NULL;  // rad_ds array
	const char* filename = NULL;
	pp_diagnostic* pd = NULL;
	int num_pd = 0;
	int has_error;
	char* output;
	int i;

	// one-time global setup, before any preprocess_file call
	init_preprocessor(load_file, free_file, resolve_include, custom_macro_begin, custom_macro_end);

	// #undef of an undefined macro is silently accepted by default; report it as a warning instead
	pp_set_warning_mode(PP_RESULT_undef_of_undefined_macro, PP_RESULT_MODE_warning);

	for (i = 1; i < argc; ++i)
	{
		if (strncmp(argv[i], "-D", 2) == 0 && argv[i][2] != 0)
		{
			// pp_define takes the text of a #define line, so "NAME=VALUE" becomes "NAME VALUE"
			char* def = rad_arena_alloc_string(&macro_arena, argv[i] + 2);
			char* equals = strchr(def, '=');
			if (equals != NULL)
				*equals = ' ';
			arrput(macros, pp_define(&macro_arena, def));
		}
		else if (strncmp(argv[i], "-I", 2) == 0 && argv[i][2] != 0 && ctx.num_include_dirs < MAX_INCLUDE_DIRS)
		{
			ctx.include_dirs[ctx.num_include_dirs++] = argv[i] + 2;
		}
		else if (argv[i][0] != '-' && filename == NULL)
		{
			filename = argv[i];
		}
		else
		{
			filename = NULL;
			break;
		}
	}

	if (filename == NULL)
	{
		fprintf(stderr, "usage: %s [-Dname[=value]]... [-Idir]... file\n", argv[0]);
		return 2;
	}

	arrput(macros, pp_define(&macro_arena, "PP_DEMO 1"));
	arrput(macros, pp_define_custom_macro(&macro_arena, "UPPER", 1));

	output = preprocess_file(filename, &ctx, macros, (int)arrlen(macros), &pd, &num_pd, (char*)inline_buffer, sizeof(inline_buffer));

	has_error = print_diagnostics(pd, num_pd);

	if (output != NULL && !has_error)
	{
		static const char trailer[] = "// end of preprocessed output\n";
		unsigned int hash;

		// appending usually fits in slack capacity; always continue with the returned pointer
		output = preprocessor_file_append(output, trailer, (int)strlen(trailer));

		// the size includes the NUL terminator
		fwrite(output, 1, (size_t)preprocessor_file_size(output) - 1, stdout);

		hash = preprocessor_hash(output, (size_t)preprocessor_file_size(output) - 1);
		fprintf(stderr, "%d bytes (capacity %d), %d custom macro expansions, hash %08x\n",
				preprocessor_file_size(output) - 1, preprocessor_file_capacity(output), ctx.num_custom_macros, hash);
	}

	// frees the output (a no-op while it is still in inline_buffer) and the diagnostics
	preprocessor_file_free(output, pd);

	// the macro definitions are no longer referenced once preprocess_file has returned
	arrfree(macros);
	rad_arena_free(&macro_arena);
	rad_arena_free(&ctx.path_arena);

	return has_error ? 1 : 0;
}
