// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/* stb_ds.h - v0.65 - public domain data structures - Sean Barrett 2019

   This is a single-header-file library that provides easy-to-use
   dynamic arrays and hash tables for C (also works in C++).

   For a gentle introduction:
	  http://nothings.org/stb_ds

TABLE OF CONTENTS

  Table of Contents
  Compile-time options
  License
  Documentation
  Notes
  Notes - Dynamic arrays
  Notes - Hash maps
  Credits

COMPILE-TIME OPTIONS

  #define RADDS_NO_SHORT_NAMES

	 This flag needs to be set globally.

	 By default rad_ds exposes shorter function names that are not qualified
	 with the "radds_" prefix. If these names conflict with the names in your
	 code, define this flag.

  #define RADDS_UNIT_TESTS

	 Defines a function radds_unit_tests() that checks the functioning of the data structures.

  Note that on older versions of gcc (e.g. 5.x.x) you may need to build with '-std=c++0x'
	 (or equivalentally '-std=c++11') when using anonymous structures as seen on the web
	 page or in RADDS_UNIT_TESTS.

LICENSE

  Placed in the public domain and also MIT licensed.
  See end of file for detailed license information.

DOCUMENTATION

  Dynamic Arrays

	Non-function interface:

	  Declare an empty dynamic array of type T
		T* foo = NULL;

	  Access the i'th item of a dynamic array 'foo' of type T, T* foo:
		foo[i]

	Functions (actually macros)

	  arrfree:
		void arrfree(T*);
		  Frees the array.

	  arrlen:
		ptrdiff_t arrlen(T*);
		  Returns the number of elements in the array.

	  arrlenu:
		size_t arrlenu(T*);
		  Returns the number of elements in the array as an unsigned type.

	  arrpop:
		T arrpop(T* a)
		  Removes the final element of the array and returns it.

	  arrput:
		T arrput(T* a, T b);
		  Appends the item b to the end of array a. Returns b.

	  arrins:
		T arrins(T* a, int p, T b);
		  Inserts the item b into the middle of array a, into a[p],
		  moving the rest of the array over. Returns b.

	  arrinsn:
		void arrins(T* a, int p, int n);
		  Inserts n uninitialized items into array a starting at a[p],
		  moving the rest of the array over.

	  arraddnptr:
		T* arraddnptr(T* a, int n)
		  Appends n uninitialized items onto array at the end.
		  Returns a pointer to the first uninitialized item added.

	  arraddnindex:
		size_t arraddnindex(T* a, int n)
		  Appends n uninitialized items onto array at the end.
		  Returns the index of the first uninitialized item added.

	  arrdel:
		void arrdel(T* a, int p);
		  Deletes the element at a[p], moving the rest of the array over.

	  arrdeln:
		void arrdel(T* a, int p, int n);
		  Deletes n elements starting at a[p], moving the rest of the array over.

	  arrdelswap:
		void arrdelswap(T* a, int p);
		  Deletes the element at a[p], replacing it with the element from
		  the end of the array. O(1) performance.

	  arrsetlen:
		void arrsetlen(T* a, int n);
		  Changes the length of the array to n. Allocates uninitialized
		  slots at the end if necessary.

	  arrsetcap:
		size_t arrsetcap(T* a, int n);
		  Sets the length of allocated storage to at least n. It will not
		  change the length of the array.

	  arrcap:
		size_t arrcap(T* a);
		  Returns the number of total elements the array can contain without
		  needing to be reallocated.

  String hash maps

	This copy of rad_ds only supports hash maps keyed by strings (the binary-key
	hm* API of upstream stb_ds has been removed). Given T is a structure type:
	struct { char* key; TV value; }.

	Special interface:

	  radds_hash_string:
		size_t radds_hash_string(char *str, size_t seed);
		  Returns a hash value for a string.

	Non-function interface:

	  Declare an empty hash map of type T
		T* foo = NULL;

	  Access the i'th entry in a hash table T* foo:
		foo[i]

	Function interface (actually macros):

	  shfree
		void shfree(T*);
		  Frees the hashmap and sets the pointer to NULL.

	  shgeti
		ptrdiff_t shgeti(T*, char* key)
		  Returns the index in the hashmap which has the key 'key', or -1
		  if the key is not present.

	  shget
		TV shget(T*, char* key)
		  Returns the value corresponding to 'key' in the hashmap, or a
		  zero-initialized value if the key is not present.
		  The structure must have a 'value' field

	  shgetp
		T* shgetp(T*, char* key)
		  Returns a pointer to the structure corresponding to 'key' in
		  the hashmap. If the key is not present, returns a pointer to a
		  zero-initialized default structure (which does not hold the key).

	  shput
		TV shput(T*, char* key, TV value)
		  Inserts a <key,value> pair into the hashmap. If the key is already
		  present in the hashmap, updates its value.

	  Entries cannot be deleted; free the whole hashmap instead.

	  sh_new_strdup
		void sh_new_strdup(T*);
		  Overwrites the existing pointer with a newly allocated
		  string hashmap which will automatically allocate and free
		  each string key using realloc/free

	  sh_new_arena
		void sh_new_arena(T*);
		  Overwrites the existing pointer with a newly allocated
		  string hashmap which will automatically allocate each string
		  key to a string arena. Every string key ever used by this
		  hash table remains in the arena until the hashmap is freed.

	  If neither is called, the hashmap stores the caller's key pointers
	  directly, so the strings must outlive the hashmap.

NOTES

  * These data structures are realloc'd when they grow, and the macro
	"functions" write to the provided pointer. This means: (a) the pointer
	must be an lvalue, and (b) the pointer to the data structure is not
	stable, and you must maintain it the same as you would a realloc'd
	pointer. For example, if you pass a pointer to a dynamic array to a
	function which updates it, the function must return back the new
	pointer to the caller. This is the price of trying to do this in C.

  * None of the hashmap operations are thread-safe, including lookups: shget
	and shgeti write the found index into the hashmap header.

  * All operations except arrins/arrdel are O(1) amortized, but individual
	operations can be slow, so these data structures may not be suitable
	for real time use. Dynamic arrays double in capacity as needed, so
	elements are copied an average of once. Hash tables double their size
	as needed to maintain O(1) performance.

NOTES - DYNAMIC ARRAY

  * If you know how long a dynamic array is going to be in advance, you can avoid
	extra memory allocations by using arrsetlen to allocate it to that length in
	advance and use foo[n] while filling it out, or arrsetcap to allocate the memory
	for that length and use arrput/arrpush as normal.

  * Unlike some other versions of the dynamic array, this version should
	be safe to use with strict-aliasing optimizations.

NOTES - HASH MAP

  * To test for presence of a key in a hashmap, just do 'shgeti(foo,key) >= 0'.

  * New keys are always added at the end of the array, so the iteration order
	of a hashmap is its insertion order:

	  for (i=0; i < arrlen(foo); ++i)
		 ... foo[i] ...

	You should not attempt to serialize the internal hash table, as the hash is
	not consistent between different platforms.

  * If adversarial input is a serious concern, ensure values returned by the
	RAD_LCG_NEXT implementation are strong random numbers (see rad_common.h).

  * The default value for the hash table is stored in foo[-1], so if you
	use code like 'shgetp(T,k)->value = 5' you can accidentally overwrite
	the default value if 'k' is not present.

CREDITS

  Sean Barrett -- library, idea for dynamic array API/implementation
  Per Vognsen  -- idea for hash table API/implementation
  Rafael Sachetto -- arrpop()
  github:HeroicKatora -- arraddn() reworking

  Bugfixes:
	Andy Durdin
	Shane Liesegang
	Vinh Truong
	Andreas Molzer
	github:hashitaku
	github:srdjanstipic
*/

#pragma once

#ifdef RADDS_UNIT_TESTS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rad_common.h"

#ifndef RADDS_NO_SHORT_NAMES
#define arrlen radds_arrlen
#define arrlennonull radds_arrlennonull
#define arrlenu radds_arrlenu
#define arrput radds_arrput
#define arrpush radds_arrput
#define arrpop radds_arrpop
#define arrfree radds_arrfree
#define arraddn radds_arraddn  // deprecated, use one of the following instead:
#define arraddnptr radds_arraddnptr
#define arraddnindex radds_arraddnindex
#define arrsetlen radds_arrsetlen
#define arrsetlennocap radds_arrsetlennocap
#define arrinitlen radds_arrinitlen
#define arrlast radds_arrlast
#define arrins radds_arrins
#define arrinsn radds_arrinsn
#define arrdel radds_arrdel
#define arrdeln radds_arrdeln
#define arrdelswap radds_arrdelswap
#define arrcap radds_arrcap
#define arrcapnonull radds_arrcapnonull
#define arrsetcap radds_arrsetcap

#define shput radds_shput
#define shget radds_shget
#define shgeti radds_shgeti
#define shgetp radds_shgetp
#define shfree radds_shfree
#define sh_new_arena radds_sh_new_arena
#define sh_new_strdup radds_sh_new_strdup

#define stralloc radds_stralloc
#define strreset radds_strreset
#endif

#ifdef _MSC_VER
#define RADDS_NOTUSED(v) (void)(v)
#else
#define RADDS_NOTUSED(v) (void)sizeof(v)
#endif

#ifdef __cplusplus
extern "C"
{
#endif

	// this is the hash function used internally if you want to test it or use it for other purposes
	extern size_t radds_hash_string(char* str, size_t seed);

	// this is a simple string arena allocator, initialize with e.g. 'radds_string_arena my_arena={0}'.
	typedef struct radds_string_arena radds_string_arena;
	extern char* radds_stralloc(radds_string_arena* a, char* str);
	extern void radds_strreset(radds_string_arena* a);

	// have to #define RADDS_UNIT_TESTS to call this
	extern void radds_unit_tests(void);

	///////////////
	//
	// Everything below here is implementation details
	//

	// Returns 'count' unchanged, asserting it is not negative.  Lengths here are pointer differences, so an
	// inverted pair otherwise becomes an enormous allocation request rather than a diagnosable failure.
	extern ptrdiff_t radds_arrcheckcount(ptrdiff_t count);
	extern void* radds_arrinlinef(size_t* buf, size_t elemsize, size_t elemcount);
	extern void* radds_arrgrowf(void* a, size_t elemsize, size_t addlen, size_t min_cap);
	extern void radds_hmfree_func(void* p, size_t elemsize);
	extern void* radds_hmget_key(void* a, size_t elemsize, char* key);
	extern void* radds_hmput_key(void* a, size_t elemsize, char* key);
	extern void* radds_shmode_func(size_t elemsize, int mode);

#ifdef __cplusplus
}
#endif

#define radds_header(t) ((radds_array_header*)(t)-1)
#define radds_temp(t) radds_header(t)->temp

// Macro to reserve inline stack memory storage for an array
#define radds_arrinline(a, a_type, n) \
	size_t __buf ## a[(sizeof(radds_array_header) + n * sizeof(a_type) + sizeof(size_t) - 1) / sizeof(size_t)];		\
	((radds_array_header*)(&__buf ## a[0]))->length = 0;															\
	((radds_array_header*)(&__buf ## a[0]))->capacity = n;															\
	((radds_array_header*)(&__buf ## a[0]))->hash_table = 0;														\
	((radds_array_header*)(&__buf ## a[0]))->temp = 0;																\
	((radds_array_header*)(&__buf ## a[0]))->elemsize = sizeof(a_type);												\
	((radds_array_header*)(&__buf ## a[0]))->inlinealloc = 1;														\
	a = (a_type*)(((radds_array_header*)(&__buf ## a[0])) + 1)

// Allow a single inline storage buffer to be used for multiple sub-allocations.  Trims current allocation to what's used and returns a new allocation with the remainder if enough capacity exists.
// The logic is specialized for the character type.  Avoids elemsize multiply/divide math and call overhead.
#define radds_arrinline_suballoc_char(a, min_capacity) \
	do {																						    \
		if (a && radds_header(a)->inlinealloc)														\
		{																							\
			radds_array_header* h = radds_header(a);												\
			char* used_end = a + ((h->length + sizeof(size_t) - 1) & ~(sizeof(size_t) - 1));		\
			char* capacity_end = a + h->capacity;													\
			RAD_COMMON_ASSERT(h->length >= 0 && h->capacity >= h->length);							\
			h->capacity = h->length;																\
			if (capacity_end - used_end < sizeof(radds_array_header) + min_capacity)				\
			{																						\
				a = 0;																				\
			}																						\
			else																					\
			{																						\
				radds_array_header* h_suballoc = (radds_array_header*)used_end;						\
				h_suballoc->length = 0;																\
				h_suballoc->capacity = ((capacity_end - used_end) - sizeof(radds_array_header));	\
				h_suballoc->hash_table = 0;															\
				h_suballoc->temp = 0;																\
				h_suballoc->elemsize = 1;															\
				h_suballoc->inlinealloc = 1;														\
				a = (char*)(h_suballoc + 1);														\
			}                                                                                       \
		}																						    \
	} while (0)


#define radds_arrsetcap(a, n) ((!(a) || radds_arrcheckcount(n) > radds_header(a)->capacity) ? (radds_arrgrow(a, 0, n), 0) : 0)
#define radds_arrsetlen(a, n) ((radds_arrcap(a) < radds_arrcheckcount(n) ? radds_arrsetcap((a), (n)), 0 : 0), (a) ? radds_header(a)->length = (n) : 0)
#define radds_arrsetlennocap(a, n) (radds_header(a)->length = radds_arrcheckcount(n))
#define radds_arrinitlen(a, n) ((radds_arrsetcap((a), (n)), radds_header(a)->length = (n)))
#define radds_arrcap(a) ((a) ? radds_header(a)->capacity : 0)
#define radds_arrcapnonull(a) (radds_header(a)->capacity)
#define radds_arrlen(a) ((a) ? (ptrdiff_t)radds_header(a)->length : 0)
#define radds_arrlennonull(a) ((ptrdiff_t)radds_header(a)->length)
#define radds_arrlenu(a) ((a) ? radds_header(a)->length : 0)
#define radds_arrput(a, v) (radds_arrmaybegrow(a, 1), (a)[radds_header(a)->length++] = (v))
#define radds_arrpush radds_arrput	// synonym
#define radds_arrpop(a) (radds_header(a)->length--, (a)[radds_header(a)->length])
#define radds_arraddn(a, n) ((void)(radds_arraddnoff(a, n)))  // deprecated, use one of the following instead:
#define radds_arraddnptr(a, n) (radds_arrmaybegrow(a, n), radds_header(a)->length += (n), &(a)[radds_header(a)->length - (n)])
#define radds_arraddnoff(a, n) (radds_arrmaybegrow(a, n), radds_header(a)->length += (n), radds_header(a)->length - (n))
#define radds_arraddnindex(a, n) radds_arraddnoff(a, n)
#define radds_arrlast(a) ((a)[radds_header(a)->length - 1])
#define radds_arrfree(a) ((void)((a) && !radds_header(a)->inlinealloc ? RAD_COMMON_FREE(radds_header(a)) : (void)0), (a) = NULL)
#define radds_arrdel(a, i) radds_arrdeln(a, i, 1)
#define radds_arrdeln(a, i, n) (memmove(&(a)[i], &(a)[(i) + (n)], sizeof *(a) * (radds_header(a)->length - (n) - (i))), radds_header(a)->length -= (n))
#define radds_arrdelswap(a, i) ((a)[i] = radds_arrlast(a), radds_header(a)->length -= 1)
#define radds_arrinsn(a, i, n)                               \
	((a) ? radds_temp(a) = (i) : 0, radds_arraddn((a), (n)), \
	 memmove(&(a)[radds_temp(a) + (n)], &(a)[radds_temp(a)], sizeof *(a) * (radds_header(a)->length - (n)-radds_temp(a))))
#define radds_arrins(a, i, v) (radds_arrinsn((a), (i), 1), (a)[i] = (v))

#define radds_arrmaybegrow(a, n) ((!(a) || radds_header(a)->length + (n) > radds_header(a)->capacity) ? (radds_arrgrow(a, n, 0), 0) : 0)

#define radds_arrgrow(a, b, c) ((a) = radds_arrgrowf_wrapper((a), sizeof *(a), (b), (c)))

#define radds_shput(t, k, v) ((t) = radds_hmput_key_wrapper((t), sizeof *(t), (char*)(k)), (t)[radds_temp((t)-1)].value = (v))
#define radds_shgeti(t, k) ((t) = radds_hmget_key_wrapper((t), sizeof *(t), (char*)(k)), radds_temp((t)-1))
#define radds_shgetp(t, k) ((void)radds_shgeti(t, k), &(t)[radds_temp((t)-1)])
#define radds_shget(t, k) (radds_shgetp(t, k)->value)
#define radds_shfree(p) ((void)((p) != NULL ? radds_hmfree_func((p)-1, sizeof *(p)), 0 : 0), (p) = NULL)

#define radds_sh_new_arena(t) ((t) = radds_shmode_func_wrapper(t, sizeof *(t), RADDS_SH_ARENA))
#define radds_sh_new_strdup(t) ((t) = radds_shmode_func_wrapper(t, sizeof *(t), RADDS_SH_STRDUP))

typedef struct
{
	int elemsize;
	int inlinealloc;		// Allocated inline, don't free!
	void* hash_table;
	ptrdiff_t temp;
	// Signed, so an underflowed length stays negative and trips radds_arrcheckcount instead of wrapping to a
	// near-SIZE_MAX value on its way to the allocator.
	ptrdiff_t capacity;
	ptrdiff_t length;
} radds_array_header;

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4200)
#endif

typedef struct radds_string_block
{
	struct radds_string_block* next;
	char storage[];
} radds_string_block;

#ifdef _MSC_VER
#pragma warning(pop)
#endif

struct radds_string_arena
{
	radds_string_block* storage;
	size_t remaining;
	unsigned char block;
	unsigned char mode;	 // this isn't used by the string arena itself
};

enum
{
	RADDS_SH_DEFAULT,
	RADDS_SH_STRDUP,
	RADDS_SH_ARENA
};

#ifdef __cplusplus
// in C we use implicit assignment from these void*-returning functions to T*.
// in C++ these templates make the same code work
template <class T>
static T* radds_arrgrowf_wrapper(T* a, size_t elemsize, size_t addlen, size_t min_cap)
{
	return (T*)radds_arrgrowf((void*)a, elemsize, addlen, min_cap);
}
template <class T>
static T* radds_hmget_key_wrapper(T* a, size_t elemsize, char* key)
{
	return (T*)radds_hmget_key((void*)a, elemsize, key);
}
template <class T>
static T* radds_hmput_key_wrapper(T* a, size_t elemsize, char* key)
{
	return (T*)radds_hmput_key((void*)a, elemsize, key);
}
template <class T>
static T* radds_shmode_func_wrapper(T*, size_t elemsize, int mode)
{
	return (T*)radds_shmode_func(elemsize, mode);
}
#else
#define radds_arrgrowf_wrapper radds_arrgrowf
#define radds_hmget_key_wrapper radds_hmget_key
#define radds_hmput_key_wrapper radds_hmput_key
#define radds_shmode_func_wrapper(t, e, m) radds_shmode_func(e, m)
#endif


/*
------------------------------------------------------------------------------
This software is available under 2 licenses -- choose whichever you prefer.
------------------------------------------------------------------------------
ALTERNATIVE A - MIT License
Copyright (c) 2019 Sean Barrett
Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
------------------------------------------------------------------------------
ALTERNATIVE B - Public Domain (www.unlicense.org)
This is free and unencumbered software released into the public domain.
Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.
In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
------------------------------------------------------------------------------
*/
