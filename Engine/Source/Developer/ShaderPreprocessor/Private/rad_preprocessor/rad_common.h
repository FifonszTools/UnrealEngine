// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#define RAD_COMMON_XSTR(s) RAD_COMMON_STR(s)
#define RAD_COMMON_STR(s) #s
#ifdef RAD_CONFIG
#include RAD_COMMON_XSTR(RAD_CONFIG)
#endif

// The following macros can be defined to override memory allocation for preprocessor/radds operation:
// RAD_COMMON_MALLOC
// RAD_COMMON_REALLOC
// RAD_COMMON_FREE
// RAD_COMMON_STRDUP
// Note that overriding these is all-or-nothing and so will error if only some are defined.
// By default (if not specified) malloc/realloc/free/strdup will be used.
#if !defined(RAD_COMMON_MALLOC) && !defined(RAD_COMMON_REALLOC) && !defined(RAD_COMMON_FREE) && !defined(RAD_COMMON_STRDUP)
#include <stdlib.h>
#define RAD_COMMON_MALLOC(s)        malloc(s)
#define RAD_COMMON_REALLOC(p, s)    realloc(p, s)
#define RAD_COMMON_FREE(p)          free(p)
#define RAD_COMMON_STRDUP(s)        ((s) != NULL ? strdup(s) : NULL)
#elif defined(RAD_COMMON_MALLOC) && defined(RAD_COMMON_REALLOC) && defined(RAD_COMMON_FREE) && defined(RAD_COMMON_STRDUP)
// all are defined
#else
#error "You must define all or none of RAD_COMMON_MALLOC/RAD_COMMON_REALLOC/RAD_COMMON_FREE/RAD_COMMON_STRDUP"
#endif

#if defined(_Analysis_assume_)
#define RAD_ASSUME(expr) _Analysis_assume_(expr)
#else
#define RAD_ASSUME(expr)
#endif

// The following macros can be defined to override assertion handling:
// RAD_COMMON_ASSERT(expr)
// RAD_COMMON_ASSERTF(expr, fmt, ...)     -- printf-style message describing the failure
// Both forms must be defined together if overriding; the override receives a printf-style format string and varargs
// suitable for routing to a host application's diagnostic system.
// By default (if not specified) <assert.h> is used and the format string is discarded.
#if !defined(RAD_COMMON_ASSERT) && !defined(RAD_COMMON_ASSERTF)
#include <assert.h>
#define RAD_COMMON_ASSERT(expr) assert(expr)
#define RAD_COMMON_ASSERTF(expr, fmt, ...) assert(expr)
#elif defined(RAD_COMMON_ASSERT) && defined(RAD_COMMON_ASSERTF)
// both are defined
#else
#error "You must define both or neither of RAD_COMMON_ASSERT/RAD_COMMON_ASSERTF"
#endif

// The following macro can be defined to override the seed source for rad_ds hash tables:
// RAD_LCG_NEXT()     -- returns a size_t seed, called each time a hash table is created
// By default (if not specified) a fixed seed is used, which is thread safe and deterministic. If adversarial input
// is a concern, define it to return random values (see the notes in rad_ds.h).
#if !defined(RAD_LCG_NEXT)
#define RAD_LCG_NEXT() (0x31415926u)
#endif