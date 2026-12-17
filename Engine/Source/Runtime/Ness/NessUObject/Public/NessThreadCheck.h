// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"


#define NESS_THREAD_CHECKS 0


// Thread-safety checks for the Ness runtime globals.
//
// NESS_READ_PROBE(), NESS_WRITE_PROBE() and NESS_PENDING_PROBE() open a region
// at an entry point.
// NESS_ASSERT_READING(), NESS_ASSERT_WRITING() and NESS_ASSERT_UNLOCKED() assert
// the region in leaf code.
// Overlapping regions, nested regions and failed asserts are Fatal errors.
//
// Enabled in Debug and Development builds with editor-only data. Override
// NESS_THREAD_CHECKS as a global definition so every module agrees.
#ifndef NESS_THREAD_CHECKS
	#if WITH_EDITORONLY_DATA && (UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT)
		#define NESS_THREAD_CHECKS 1
	#else
		#define NESS_THREAD_CHECKS 0
	#endif
#endif

#if NESS_THREAD_CHECKS

#include "HAL/PreprocessorHelpers.h"

#define UE_API NESSUOBJECT_API

namespace Ness::UE::ThreadCheck
{

// Source location of a region or assert
struct FSite
{
	const ANSICHAR*		Function;
	int32				Line;
};

// Regions on the runtime globals. Nesting or upgrading one fails.
class FReadScope
{
public:
	UE_NONCOPYABLE(FReadScope);
	UE_API explicit FReadScope(const FSite& Site);
	explicit FReadScope(const FSite&&) = delete;
	UE_API ~FReadScope();
private:
	bool			bEntered = false;
	int8			ReaderSlot = -1;
};

class FWriteScope
{
public:
	UE_NONCOPYABLE(FWriteScope);
	UE_API explicit FWriteScope(const FSite& Site);
	explicit FWriteScope(const FSite&&) = delete;
	UE_API ~FWriteScope();
private:
	bool			bEntered = false;
};

// Exclusive region on the pending data-defined types
class FPendingScope
{
public:
	UE_NONCOPYABLE(FPendingScope);
	explicit FPendingScope(const FSite& Site);
	explicit FPendingScope(const FSite&&) = delete;
	~FPendingScope();
private:
	bool			bEntered = false;
};

// Read and write asserts are ignored until armed
void Arm(bool bArmed);
UE_API void AssertReading(const FSite& Site);
UE_API void AssertWriting(const FSite& Site);
UE_API void AssertUnlocked(const FSite& Site);

// Continue mode logs each distinct failure once instead of a Fatal error.
// Defaults to -NessThreadCheckContinue.
bool IsContinueMode();
void SetContinueMode(bool bContinue);

// Distinct failures reported, by kind
struct FReportCounts
{
	uint32 Contention = 0;
	uint32 Nesting = 0;
	uint32 Unguarded = 0;

	uint32 Total() const
	{
		return Contention + Nesting + Unguarded;
	}
};
UE_API FReportCounts GetReportCounts();

} // namespace Ness::UE::ThreadCheck

#undef UE_API

#define UE_PRIVATE_NESS_SITE(Name) static constexpr ::Ness::UE::ThreadCheck::FSite Name{__FUNCTION__, __LINE__}

#define UE_PRIVATE_NESS_SCOPE(ScopeType) UE_PRIVATE_NESS_SCOPE_N(ScopeType, __COUNTER__)
#define UE_PRIVATE_NESS_SCOPE_N(ScopeType, N) \
	UE_PRIVATE_NESS_SITE(UE_JOIN(NessSite, N)); \
	::Ness::UE::ThreadCheck::ScopeType UE_JOIN(NessScope, N)(UE_JOIN(NessSite, N))

#define UE_PRIVATE_NESS_ASSERT(Function) \
	do { UE_PRIVATE_NESS_SITE(NessSite); ::Ness::UE::ThreadCheck::Function(NessSite); } while (false)

#define NESS_TRACE_PROBE(x) TRACE_CPUPROFILER_EVENT_SCOPE(NessLock_Probe_##x)

// Tell the thread checker which region this thread is in. Not really intended
// for direct use, they are issued as part of the lock macros.
#define NESS_READ_PROBE()		UE_PRIVATE_NESS_SCOPE(FReadScope)
#define NESS_WRITE_PROBE()		UE_PRIVATE_NESS_SCOPE(FWriteScope)
#define NESS_PENDING_PROBE()	UE_PRIVATE_NESS_SCOPE(FPendingScope)

// Makes and assertion that the expectation is that this thread holds the GUE
// lock for reading (shared or exclusive).
#define NESS_ASSERT_READING()	NESS_TRACE_PROBE(Read);		UE_PRIVATE_NESS_ASSERT(AssertReading)

// Asserts that this thread holds GUE.Lock exclusive
#define NESS_ASSERT_WRITING()	NESS_TRACE_PROBE(Write);	UE_PRIVATE_NESS_ASSERT(AssertWriting)

// Asserts that this thread holds no GUE lock what so ever at this point of
// execution. The intent is to annotate and ensure that will be safe should
// execution re-enter Ness when calling out to non-trivial external code.
#define NESS_ASSERT_UNLOCKED()	NESS_TRACE_PROBE(Unlock);	UE_PRIVATE_NESS_ASSERT(AssertUnlocked)

#else

#define NESS_READ_PROBE()
#define NESS_WRITE_PROBE()
#define NESS_PENDING_PROBE()
#define NESS_ASSERT_READING()
#define NESS_ASSERT_WRITING()
#define NESS_ASSERT_UNLOCKED()

#endif // NESS_THREAD_CHECKS
