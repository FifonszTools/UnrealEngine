// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "rad_ds.h"
#include <assert.h>
#include <string.h>

#ifndef RADDS_ASSERT
#define RADDS_ASSERT_WAS_UNDEFINED
#define RADDS_ASSERT(x) ((void)0)
#endif

#ifdef RADDS_STATISTICS
#define RADDS_STATS(x) x
size_t radds_array_grow;
size_t radds_hash_grow;
size_t radds_hash_probes;
size_t radds_hash_alloc;
size_t radds_rehash_probes;
size_t radds_rehash_items;
#else
#define RADDS_STATS(x)
#endif

//
// radds_arr implementation
//

// int *prev_allocs[65536];
// int num_prev;

ptrdiff_t radds_arrcheckcount(ptrdiff_t count)
{
	RAD_COMMON_ASSERTF(count >= 0, "negative array length or capacity (%lld)", (long long)count);
	return count;
}

void* radds_arrinlinef(size_t* buf, size_t elemsize, size_t elemcount)
{
	radds_array_header* h = (radds_array_header*)buf;

	h->length = 0;
	h->capacity = elemcount;
	h->hash_table = 0;
	h->temp = 0;
	h->elemsize = elemsize;
	h->inlinealloc = 1;

	return h + 1;
}

void* radds_arrgrowf(void* a, size_t elemsize, size_t addlen, size_t min_cap)
{
	radds_array_header temp = {0};	// force debugging
	void* b;
	size_t min_len;
	(void)sizeof(temp);

	// Last chance to catch a length that underflowed upstream: every array allocation funnels through here, and
	// without this the request reaches the allocator and surfaces as a multi-exabyte out-of-memory report.
	RAD_COMMON_ASSERTF((ptrdiff_t)addlen >= 0 && (ptrdiff_t)min_cap >= 0,
					   "invalid array growth request (addlen=%lld, min_cap=%lld)", (long long)addlen, (long long)min_cap);

	min_len = radds_arrlen(a) + addlen;

	// compute the minimum capacity needed
	if (min_len > min_cap)
		min_cap = min_len;

	if (min_cap <= (size_t)(radds_arrcap(a)))
		return a;

	// increase needed capacity to guarantee O(1) amortized
	if (min_cap < 2 * (size_t)(radds_arrcap(a)))
		min_cap = 2 * (size_t)(radds_arrcap(a));
	else if (min_cap < 4)
		min_cap = 4;

	// if (num_prev < 65536) if (a) prev_allocs[num_prev++] = (int *) ((char *) a+1);
	// if (num_prev == 2201)
	//   num_prev = num_prev;
	if (a && radds_header(a)->inlinealloc)
	{
		b = RAD_COMMON_MALLOC(elemsize * min_cap + sizeof(radds_array_header));
		RAD_ASSUME(b != NULL);
		memcpy(b, radds_header(a), elemsize * radds_header(a)->length + sizeof(radds_array_header));
		((radds_array_header*)b)->inlinealloc = 0;
	}
	else
	{
		b = RAD_COMMON_REALLOC((a) ? radds_header(a) : 0, elemsize * min_cap + sizeof(radds_array_header));
	}
	RAD_ASSUME(b != NULL);

	// if (num_prev < 65536) prev_allocs[num_prev++] = (int *) (char *) b;
	b = (char*)b + sizeof(radds_array_header);
	if (a == NULL)
	{
		radds_header(b)->length = 0;
		radds_header(b)->hash_table = 0;
		radds_header(b)->temp = 0;
		radds_header(b)->elemsize = elemsize;
		radds_header(b)->inlinealloc = 0;
	}
	else
	{
		RADDS_STATS(++radds_array_grow);
	}
	radds_header(b)->capacity = min_cap;

	return b;
}

//
// radds_hm string hash table implementation
//

#ifdef RADDS_INTERNAL_SMALL_BUCKET
#define RADDS_BUCKET_LENGTH 4
#else
#define RADDS_BUCKET_LENGTH 8
#endif

#define RADDS_BUCKET_SHIFT (RADDS_BUCKET_LENGTH == 8 ? 3 : 2)
#define RADDS_BUCKET_MASK (RADDS_BUCKET_LENGTH - 1)
#define RADDS_CACHE_LINE_SIZE 64

#define RADDS_ALIGN_FWD(n, a) (((n) + (a)-1) & ~((a)-1))

typedef struct
{
	size_t hash[RADDS_BUCKET_LENGTH];
	ptrdiff_t index[RADDS_BUCKET_LENGTH];
} radds_hash_bucket;  // in 32-bit, this is one 64-byte cache line; in 64-bit, each array is one 64-byte cache line

typedef struct
{
	size_t slot_count;
	size_t used_count;
	size_t used_count_threshold;
	size_t seed;
	size_t slot_count_log2;
	radds_string_arena string;
	radds_hash_bucket* storage;	 // not a separate allocation, just 64-byte aligned storage after this struct
} radds_hash_index;

#define RADDS_INDEX_EMPTY -1
#define RADDS_INDEX_IN_USE(x) ((x) >= 0)

#define RADDS_HASH_EMPTY 0

#define RADDS_SIZE_T_BITS ((sizeof(size_t)) * 8)

static size_t radds_probe_position(size_t hash, size_t slot_count, size_t slot_log2)
{
	size_t pos;
	RADDS_NOTUSED(slot_log2);
	pos = hash & (slot_count - 1);
#ifdef RADDS_INTERNAL_BUCKET_START
	pos &= ~RADDS_BUCKET_MASK;
#endif
	return pos;
}

static size_t radds_log2(size_t slot_count)
{
	size_t n = 0;
	while (slot_count > 1)
	{
		slot_count >>= 1;
		++n;
	}
	return n;
}

static radds_hash_index* radds_make_hash_index(size_t slot_count, radds_hash_index* ot)
{
	radds_hash_index* t;
	t = (radds_hash_index*)RAD_COMMON_REALLOC(0,
		(slot_count >> RADDS_BUCKET_SHIFT) * sizeof(radds_hash_bucket) + sizeof(radds_hash_index) + RADDS_CACHE_LINE_SIZE - 1);
	RAD_ASSUME(t != NULL);

	t->storage = (radds_hash_bucket*)RADDS_ALIGN_FWD((size_t)(t + 1), RADDS_CACHE_LINE_SIZE);
	t->slot_count = slot_count;
	t->slot_count_log2 = radds_log2(slot_count);
	t->used_count = 0;

	// grow once 12/16th of the table is occupied (computed without overflowing)
	t->used_count_threshold = slot_count - (slot_count >> 2);

	// to avoid infinite loop, we need to guarantee that at least one slot is empty and will terminate probes
	RADDS_ASSERT(t->used_count_threshold < t->slot_count);
	RADDS_STATS(++radds_hash_alloc);
	if (ot)
	{
		t->string = ot->string;
		// reuse old seed so we can reuse old hashes so below "copy out old data" doesn't do any hashing
		t->seed = ot->seed;
	}
	else
	{
		memset(&t->string, 0, sizeof(t->string));
		t->seed = RAD_LCG_NEXT();
	}

	{
		size_t i, j;
		for (i = 0; i < slot_count >> RADDS_BUCKET_SHIFT; ++i)
		{
			radds_hash_bucket* b = &t->storage[i];
			for (j = 0; j < RADDS_BUCKET_LENGTH; ++j)
				b->hash[j] = RADDS_HASH_EMPTY;
			for (j = 0; j < RADDS_BUCKET_LENGTH; ++j)
				b->index[j] = RADDS_INDEX_EMPTY;
		}
	}

	// copy out the old data, if any
	if (ot)
	{
		size_t i, j;
		t->used_count = ot->used_count;
		for (i = 0; i < ot->slot_count >> RADDS_BUCKET_SHIFT; ++i)
		{
			radds_hash_bucket* ob = &ot->storage[i];
			for (j = 0; j < RADDS_BUCKET_LENGTH; ++j)
			{
				if (RADDS_INDEX_IN_USE(ob->index[j]))
				{
					size_t hash = ob->hash[j];
					size_t pos = radds_probe_position(hash, t->slot_count, t->slot_count_log2);
					size_t step = RADDS_BUCKET_LENGTH;
					RADDS_STATS(++radds_rehash_items);
					for (;;)
					{
						size_t limit, z;
						radds_hash_bucket* bucket;
						bucket = &t->storage[pos >> RADDS_BUCKET_SHIFT];
						RADDS_STATS(++radds_rehash_probes);

						for (z = pos & RADDS_BUCKET_MASK; z < RADDS_BUCKET_LENGTH; ++z)
						{
							if (bucket->hash[z] == 0)
							{
								bucket->hash[z] = hash;
								bucket->index[z] = ob->index[j];
								goto done;
							}
						}

						limit = pos & RADDS_BUCKET_MASK;
						for (z = 0; z < limit; ++z)
						{
							if (bucket->hash[z] == 0)
							{
								bucket->hash[z] = hash;
								bucket->index[z] = ob->index[j];
								goto done;
							}
						}

						pos += step;  // quadratic probing
						step += RADDS_BUCKET_LENGTH;
						pos &= (t->slot_count - 1);
					}
				}
			done:;
			}
		}
	}

	return t;
}

#define RADDS_ROTATE_LEFT(val, n) (((val) << (n)) | ((val) >> (RADDS_SIZE_T_BITS - (n))))
#define RADDS_ROTATE_RIGHT(val, n) (((val) >> (n)) | ((val) << (RADDS_SIZE_T_BITS - (n))))

size_t radds_hash_string(char* str, size_t seed)
{
	size_t hash = seed;
	while (*str)
		hash = RADDS_ROTATE_LEFT(hash, 9) + (unsigned char)*str++;

	// Thomas Wang 64-to-32 bit mix function, hopefully also works in 32 bits
	hash ^= seed;
	hash = (~hash) + (hash << 18);
	hash ^= hash ^ RADDS_ROTATE_RIGHT(hash, 31);
	hash = hash * 21;
	hash ^= hash ^ RADDS_ROTATE_RIGHT(hash, 11);
	hash += (hash << 6);
	hash ^= RADDS_ROTATE_RIGHT(hash, 22);
	return hash + seed;
}

static int radds_is_key_equal(void* a, size_t elemsize, char* key, size_t i)
{
	return 0 == strcmp(key, *(char**)((char*)a + elemsize * i));
}

#define RADDS_HASH_TO_ARR(x, elemsize) ((char*)(x) - (elemsize))
#define RADDS_ARR_TO_HASH(x, elemsize) ((char*)(x) + (elemsize))

#define radds_hash_table(a) ((radds_hash_index*)radds_header(a)->hash_table)

void radds_hmfree_func(void* a, size_t elemsize)
{
	if (a == NULL)
		return;
	if (radds_hash_table(a) != NULL)
	{
		if (radds_hash_table(a)->string.mode == RADDS_SH_STRDUP)
		{
			size_t i;
			// skip 0th element, which is default
			for (i = 1; i < (size_t)(radds_header(a)->length); ++i)
				RAD_COMMON_FREE(*(char**)((char*)a + elemsize * i));
		}
		radds_strreset(&radds_hash_table(a)->string);
	}
	RAD_COMMON_FREE(radds_header(a)->hash_table);
	RAD_COMMON_FREE(radds_header(a));
}

static ptrdiff_t radds_hm_find_slot(void* a, size_t elemsize, char* key)
{
	void* raw_a = RADDS_HASH_TO_ARR(a, elemsize);
	radds_hash_index* table = radds_hash_table(raw_a);
	size_t hash = radds_hash_string(key, table->seed);
	size_t step = RADDS_BUCKET_LENGTH;
	size_t limit, i;
	size_t pos;
	radds_hash_bucket* bucket;

	if (hash == RADDS_HASH_EMPTY)
		hash = 1;	// stored hash values are forbidden from being 0, so we can detect empty slots

	pos = radds_probe_position(hash, table->slot_count, table->slot_count_log2);

	for (;;)
	{
		RADDS_STATS(++radds_hash_probes);
		bucket = &table->storage[pos >> RADDS_BUCKET_SHIFT];

		// start searching from pos to end of bucket, this should help performance on small hash tables that fit in cache
		for (i = pos & RADDS_BUCKET_MASK; i < RADDS_BUCKET_LENGTH; ++i)
		{
			if (bucket->hash[i] == hash)
			{
				if (radds_is_key_equal(a, elemsize, key, bucket->index[i]))
				{
					return (pos & ~RADDS_BUCKET_MASK) + i;
				}
			}
			else if (bucket->hash[i] == RADDS_HASH_EMPTY)
			{
				return -1;
			}
		}

		// search from beginning of bucket to pos
		limit = pos & RADDS_BUCKET_MASK;
		for (i = 0; i < limit; ++i)
		{
			if (bucket->hash[i] == hash)
			{
				if (radds_is_key_equal(a, elemsize, key, bucket->index[i]))
				{
					return (pos & ~RADDS_BUCKET_MASK) + i;
				}
			}
			else if (bucket->hash[i] == RADDS_HASH_EMPTY)
			{
				return -1;
			}
		}

		// quadratic probing
		pos += step;
		step += RADDS_BUCKET_LENGTH;
		pos &= (table->slot_count - 1);
	}
	/* NOTREACHED */
}

void* radds_hmget_key(void* a, size_t elemsize, char* key)
{
	ptrdiff_t index = RADDS_INDEX_EMPTY;
	if (a == NULL)
	{
		// make it non-empty so we can return a temp
		a = radds_arrgrowf(0, elemsize, 0, 1);
		radds_header(a)->length += 1;
		memset(a, 0, elemsize);
		// adjust a to point after the default element
		a = RADDS_ARR_TO_HASH(a, elemsize);
	}
	else
	{
		radds_hash_index* table = radds_hash_table(RADDS_HASH_TO_ARR(a, elemsize));
		if (table != NULL)
		{
			ptrdiff_t slot = radds_hm_find_slot(a, elemsize, key);
			if (slot >= 0)
			{
				index = table->storage[slot >> RADDS_BUCKET_SHIFT].index[slot & RADDS_BUCKET_MASK];
			}
		}
	}
	radds_temp(RADDS_HASH_TO_ARR(a, elemsize)) = index;
	return a;
}

static char* radds_strdup(char* str);

void* radds_hmput_key(void* a, size_t elemsize, char* key)
{
	void* raw_a;
	radds_hash_index* table;

	if (a == NULL)
	{
		a = radds_arrgrowf(0, elemsize, 0, 1);
		memset(a, 0, elemsize);
		radds_header(a)->length += 1;
		// adjust a to point AFTER the default element
		a = RADDS_ARR_TO_HASH(a, elemsize);
	}

	// adjust a to point to the default element
	raw_a = a;
	a = RADDS_HASH_TO_ARR(a, elemsize);

	table = (radds_hash_index*)radds_header(a)->hash_table;

	if (table == NULL || table->used_count >= table->used_count_threshold)
	{
		radds_hash_index* nt;
		size_t slot_count;

		slot_count = (table == NULL) ? RADDS_BUCKET_LENGTH : table->slot_count * 2;
		nt = radds_make_hash_index(slot_count, table);
		if (table)
			RAD_COMMON_FREE(table);
		radds_header(a)->hash_table = table = nt;
		RADDS_STATS(++radds_hash_grow);
	}

	// we iterate the hash table explicitly rather than using radds_hm_find_slot, because on a miss we need the empty slot to insert into
	{
		size_t hash = radds_hash_string(key, table->seed);
		size_t step = RADDS_BUCKET_LENGTH;
		size_t pos;
		radds_hash_bucket* bucket;

		// stored hash values are forbidden from being 0, so we can detect empty slots to early out quickly
		if (hash == RADDS_HASH_EMPTY)
			hash = 1;

		pos = radds_probe_position(hash, table->slot_count, table->slot_count_log2);

		for (;;)
		{
			size_t limit, i;
			RADDS_STATS(++radds_hash_probes);
			bucket = &table->storage[pos >> RADDS_BUCKET_SHIFT];

			// start searching from pos to end of bucket
			for (i = pos & RADDS_BUCKET_MASK; i < RADDS_BUCKET_LENGTH; ++i)
			{
				if (bucket->hash[i] == hash)
				{
					if (radds_is_key_equal(raw_a, elemsize, key, bucket->index[i]))
					{
						radds_temp(a) = bucket->index[i];
						return RADDS_ARR_TO_HASH(a, elemsize);
					}
				}
				else if (bucket->hash[i] == RADDS_HASH_EMPTY)
				{
					pos = (pos & ~RADDS_BUCKET_MASK) + i;
					goto found_empty_slot;
				}
			}

			// search from beginning of bucket to pos
			limit = pos & RADDS_BUCKET_MASK;
			for (i = 0; i < limit; ++i)
			{
				if (bucket->hash[i] == hash)
				{
					if (radds_is_key_equal(raw_a, elemsize, key, bucket->index[i]))
					{
						radds_temp(a) = bucket->index[i];
						return RADDS_ARR_TO_HASH(a, elemsize);
					}
				}
				else if (bucket->hash[i] == RADDS_HASH_EMPTY)
				{
					pos = (pos & ~RADDS_BUCKET_MASK) + i;
					goto found_empty_slot;
				}
			}

			// quadratic probing
			pos += step;
			step += RADDS_BUCKET_LENGTH;
			pos &= (table->slot_count - 1);
		}
	found_empty_slot:
		++table->used_count;

		{
			ptrdiff_t j = (ptrdiff_t)radds_arrlen(a);
			// we want to do radds_arraddn(1), but we can't use the macros since we don't have something of the right type
			if ((size_t)j + 1 > (size_t)(radds_arrcap(a)))
				*(void**)&a = radds_arrgrowf(a, elemsize, 1, 0);
			raw_a = RADDS_ARR_TO_HASH(a, elemsize);

			RADDS_ASSERT((size_t)j + 1 <= (size_t)(radds_arrcap(a)));
			radds_header(a)->length = j + 1;
			bucket = &table->storage[pos >> RADDS_BUCKET_SHIFT];
			bucket->hash[pos & RADDS_BUCKET_MASK] = hash;
			bucket->index[pos & RADDS_BUCKET_MASK] = j - 1;
			radds_temp(a) = j - 1;

			switch (table->string.mode)
			{
				case RADDS_SH_STRDUP:
					*(char**)((char*)a + elemsize * j) = radds_strdup(key);
					break;
				case RADDS_SH_ARENA:
					*(char**)((char*)a + elemsize * j) = radds_stralloc(&table->string, key);
					break;
				default:
					*(char**)((char*)a + elemsize * j) = key;
					break;
			}
		}
		return RADDS_ARR_TO_HASH(a, elemsize);
	}
}

void* radds_shmode_func(size_t elemsize, int mode)
{
	void* a = radds_arrgrowf(0, elemsize, 0, 1);
	radds_hash_index* h;
	memset(a, 0, elemsize);
	radds_header(a)->length = 1;
	radds_header(a)->hash_table = h = (radds_hash_index*)radds_make_hash_index(RADDS_BUCKET_LENGTH, NULL);
	h->string.mode = (unsigned char)mode;
	return RADDS_ARR_TO_HASH(a, elemsize);
}

static char* radds_strdup(char* str)
{
	// to keep replaceable allocator simple, we don't want to use strdup.
	// rolling our own also avoids problem of strdup vs _strdup
	size_t len = strlen(str) + 1;
	char* p = (char*)RAD_COMMON_REALLOC(0, len);
	memmove(p, str, len);
	return p;
}

#ifndef RADDS_STRING_ARENA_BLOCKSIZE_MIN
#define RADDS_STRING_ARENA_BLOCKSIZE_MIN 512u
#endif
#ifndef RADDS_STRING_ARENA_BLOCKSIZE_MAX
#define RADDS_STRING_ARENA_BLOCKSIZE_MAX (1u << 20)
#endif

char* radds_stralloc(radds_string_arena* a, char* str)
{
	char* p;
	size_t len = strlen(str) + 1;
	if (len > a->remaining)
	{
		// compute the next blocksize
		size_t blocksize = a->block;

		// size is 512, 512, 1024, 1024, 2048, 2048, 4096, 4096, etc., so that
		// there are log(SIZE) allocations to free when we destroy the table
		blocksize = (size_t)(RADDS_STRING_ARENA_BLOCKSIZE_MIN) << (blocksize >> 1);

		// if size is under 1M, advance to next blocktype
		if (blocksize < (size_t)(RADDS_STRING_ARENA_BLOCKSIZE_MAX))
			++a->block;

		if (len > blocksize)
		{
			// if string is larger than blocksize, then just allocate the full size.
			// note that we still advance string_block so block size will continue
			// increasing, so e.g. if somebody only calls this with 1000-long strings,
			// eventually the arena will start doubling and handling those as well
			radds_string_block* sb = (radds_string_block*)RAD_COMMON_REALLOC(0, sizeof(*sb) + len);
			if (!sb)
				return NULL;
			memmove(sb->storage, str, len);
			if (a->storage)
			{
				// insert it after the first element, so that we don't waste the space there
				sb->next = a->storage->next;
				a->storage->next = sb;
			}
			else
			{
				sb->next = 0;
				a->storage = sb;
				a->remaining = 0;  // this is redundant, but good for clarity
			}
			return sb->storage;
		}
		else
		{
			radds_string_block* sb = (radds_string_block*)RAD_COMMON_REALLOC(0, sizeof(*sb) + blocksize);
			if (!sb)
				return NULL;
			sb->next = a->storage;
			a->storage = sb;
			a->remaining = blocksize;
		}
	}

	RADDS_ASSERT(len <= a->remaining);
	p = a->storage->storage + a->remaining - len;
	a->remaining -= len;
	memmove(p, str, len);
	return p;
}

void radds_strreset(radds_string_arena* a)
{
	radds_string_block *x, *y;
	x = a->storage;
	while (x)
	{
		y = x->next;
		RAD_COMMON_FREE(x);
		x = y;
	}
	memset(a, 0, sizeof(*a));
}

//////////////////////////////////////////////////////////////////////////////
//
//   UNIT TESTS
//

#ifdef RADDS_UNIT_TESTS
#include <stdio.h>
#ifdef RADDS_ASSERT_WAS_UNDEFINED
#undef RADDS_ASSERT
#endif
#ifndef RADDS_ASSERT
#define RADDS_ASSERT assert
#include <assert.h>
#endif

static char buffer[256];
char* strkey(int n)
{
#if defined(_WIN32) && defined(__STDC_WANT_SECURE_LIB__)
	sprintf_s(buffer, sizeof(buffer), "test_%d", n);
#else
	sprintf(buffer, "test_%d", n);
#endif
	return buffer;
}

void radds_unit_tests(void)
{
#if defined(_MSC_VER) && _MSC_VER <= 1200 && defined(__cplusplus)
	// VC6 C++ doesn't like the template<> trick on unnamed structures, so do nothing!
	RADDS_ASSERT(0);
#else
	const int testsize = 100000;
	int* arr = NULL;
	struct
	{
		char* key;
		int value;
	}* strmap = NULL;
	radds_string_arena sa = {0};

	int i, j;

	RADDS_ASSERT(arrlen(arr) == 0);
	for (i = 0; i < 20000; i += 50)
	{
		for (j = 0; j < i; ++j)
			arrpush(arr, j);
		arrfree(arr);
	}

	for (i = 0; i < 4; ++i)
	{
		arrpush(arr, 1);
		arrpush(arr, 2);
		arrpush(arr, 3);
		arrpush(arr, 4);
		arrdel(arr, i);
		arrfree(arr);
		arrpush(arr, 1);
		arrpush(arr, 2);
		arrpush(arr, 3);
		arrpush(arr, 4);
		arrdelswap(arr, i);
		arrfree(arr);
	}

	for (i = 0; i < 5; ++i)
	{
		arrpush(arr, 1);
		arrpush(arr, 2);
		arrpush(arr, 3);
		arrpush(arr, 4);
		radds_arrins(arr, i, 5);
		RADDS_ASSERT(arr[i] == 5);
		if (i < 4)
			RADDS_ASSERT(arr[4] == 4);
		arrfree(arr);
	}

	for (i = 0; i < testsize; ++i)
	{
		stralloc(&sa, strkey(i));
	}
	strreset(&sa);

	// lookups on a NULL map allocate an empty map that returns the zeroed default
	RADDS_ASSERT(shgeti(strmap, "foo") == -1);
	RADDS_ASSERT(shget(strmap, "foo") == 0);
	shfree(strmap);

	// strkey() reuses a single buffer, so these maps must copy their keys
	for (j = 0; j < 2; ++j)
	{
		if (j == 0)
		{
			sh_new_strdup(strmap);
		}
		else
		{
			sh_new_arena(strmap);
		}
		RADDS_ASSERT(shgeti(strmap, "foo") == -1);
		for (i = 0; i < testsize; i += 2)
		{
			shput(strmap, strkey(i), i * 3);
		}
		for (i = 0; i < testsize; i += 1)
		{
			if (i & 1)
			{
				RADDS_ASSERT(shgeti(strmap, strkey(i)) == -1);
				RADDS_ASSERT(shget(strmap, strkey(i)) == 0);
			}
			else
			{
				RADDS_ASSERT(shget(strmap, strkey(i)) == i * 3);
			}
		}
		for (i = 0; i < testsize; i += 2)
		{
			shput(strmap, strkey(i), i * 5);  // update existing entries in place
		}
		for (i = 0; i < testsize; i += 2)
		{
			RADDS_ASSERT(shget(strmap, strkey(i)) == i * 5);
		}
		// entries are stored in insertion order
		RADDS_ASSERT(strcmp(strmap[0].key, "test_0") == 0);
		RADDS_ASSERT(strcmp(strmap[1].key, "test_2") == 0);
		shfree(strmap);
	}

	// without sh_new_strdup/sh_new_arena, the map stores the caller's key pointers
	{
		struct
		{
			char* key;
			char value;
		}* hash = NULL;
		char name[4] = "jen";
		shput(hash, "bob", 'h');
		shput(hash, "sally", 'e');
		shput(hash, "fred", 'l');
		shput(hash, "jen", 'x');
		shput(hash, "doug", 'o');

		shput(hash, name, 'l');
		RADDS_ASSERT(shget(hash, "jen") == 'l');
		RADDS_ASSERT(shget(hash, "fred") == 'l');
		RADDS_ASSERT(shgeti(hash, "bob") == 0);
		RADDS_ASSERT(shgeti(hash, "doug") == 4);
		shfree(hash);
	}
#endif
}
#endif
