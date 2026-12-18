// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "Async/ParallelFor.h"
#include "Common/StringStore.h"
#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Hash/xxhash.h"
#include "Tests/TestHarnessAdapter.h"
#include "Tests/TraceServicesTestNames.h"
#include "TraceServices/Containers/SlabAllocator.h"

namespace UE::Insights::Tests
{

TEST_CASE_NAMED(
	FStringStoreStoreTest,
	TRACESERVICES_TEST_NAME("StringStore.Store"),
	"[EditorContext][ProgramContext][EngineFilter]")
{
	using namespace TraceServices;

	FSlabAllocator Allocator(1 << 20);
	FStringStore StringStore(Allocator);

	const TCHAR* Foo = StringStore.Store(TEXT("Foo"));
	CHECK_MESSAGE(TEXT("stored text"), FStringView(Foo).Equals(TEXT("Foo"), ESearchCase::CaseSensitive));
	CHECK_MESSAGE(TEXT("equal strings share one copy"), StringStore.Store(TEXT("Foo")) == Foo);
	CHECK_MESSAGE(TEXT("a different case is another string"), StringStore.Store(TEXT("FOO")) != Foo);
	CHECK_MESSAGE(TEXT("a prefix is another string"), StringStore.Store(TEXT("Fo")) != Foo);

	const TCHAR* Empty = StringStore.Store(TEXT(""));
	CHECK_MESSAGE(TEXT("empty string"), FStringView(Empty).IsEmpty());
	CHECK_MESSAGE(TEXT("empty strings share one copy"), StringStore.Store(FStringView()) == Empty);

	const TCHAR* Middle = StringStore.Store(FStringView(TEXT("xxBarxx")).Mid(2, 3));
	CHECK_MESSAGE(TEXT("a view is stored null-terminated"), FStringView(Middle).Equals(TEXT("Bar"), ESearchCase::CaseSensitive));
	CHECK_MESSAGE(TEXT("a view matches the same text"), StringStore.Store(TEXT("Bar")) == Middle);

	const FString Long = FString::ChrN(1 << 20, TEXT('L'));
	const TCHAR* StoredLong = StringStore.Store(*Long);
	CHECK_MESSAGE(TEXT("a string longer than a block"), FStringView(StoredLong).Equals(Long, ESearchCase::CaseSensitive));
	CHECK_MESSAGE(TEXT("the store continues after a long string"), StringStore.Store(TEXT("Foo")) == Foo);
	const TCHAR* AfterLong = StringStore.Store(TEXT("AfterLong"));
	CHECK_MESSAGE(TEXT("a new string after a long string"), FStringView(AfterLong).Equals(TEXT("AfterLong"), ESearchCase::CaseSensitive));
	CHECK_MESSAGE(TEXT("the long string is intact"), FStringView(StoredLong).Equals(Long, ESearchCase::CaseSensitive));

	// FStringStore::FKey hashes the same way.
	const uint32 FirstHash = GetTypeHash(FXxHash64::HashBuffer(TEXT("00112690"), 8 * sizeof(TCHAR)));
	const uint32 SecondHash = GetTypeHash(FXxHash64::HashBuffer(TEXT("00166912"), 8 * sizeof(TCHAR)));
	CHECK_MESSAGE(TEXT("the colliding strings have the same hash"), FirstHash == SecondHash);
	const TCHAR* First = StringStore.Store(TEXT("00112690"));
	const TCHAR* Second = StringStore.Store(TEXT("00166912"));
	CHECK_MESSAGE(TEXT("colliding strings are stored apart"), First != Second);
	CHECK_MESSAGE(TEXT("first colliding string"), FStringView(First).Equals(TEXT("00112690"), ESearchCase::CaseSensitive));
	CHECK_MESSAGE(TEXT("second colliding string"), FStringView(Second).Equals(TEXT("00166912"), ESearchCase::CaseSensitive));
	CHECK_MESSAGE(TEXT("first colliding string is found"), StringStore.Find(TEXT("00112690")) == First);
	CHECK_MESSAGE(TEXT("second colliding string is found"), StringStore.Find(TEXT("00166912")) == Second);
}

TEST_CASE_NAMED(
	FStringStoreFindTest,
	TRACESERVICES_TEST_NAME("StringStore.Find"),
	"[EditorContext][ProgramContext][EngineFilter]")
{
	using namespace TraceServices;

	FSlabAllocator Allocator(1 << 20);
	FStringStore StringStore(Allocator);

	CHECK_MESSAGE(TEXT("not stored"), StringStore.Find(TEXT("Foo")) == nullptr);
	const TCHAR* Foo = StringStore.Store(TEXT("Foo"));
	CHECK_MESSAGE(TEXT("stored"), StringStore.Find(TEXT("Foo")) == Foo);
	CHECK_MESSAGE(TEXT("a different case is not found"), StringStore.Find(TEXT("foo")) == nullptr);
	CHECK_MESSAGE(TEXT("a longer string is not found"), StringStore.Find(TEXT("Food")) == nullptr);
}

TEST_CASE_NAMED(
	FStringStoreConcurrentTest,
	TRACESERVICES_TEST_NAME("StringStore.Concurrent"),
	"[EditorContext][ProgramContext][EngineFilter]")
{
	using namespace TraceServices;

	constexpr int32 NumStrings = 4096;
	constexpr int32 NumTasks = 8;
	TArray<FString> Strings;
	Strings.Reserve(NumStrings);
	for (int32 Index = 0; Index < NumStrings; ++Index)
	{
		Strings.Add(FString::Printf(TEXT("String%d"), Index));
	}

	FSlabAllocator Allocator(1 << 20);
	FStringStore StringStore(Allocator);
	TArray<TArray<const TCHAR*>> Results;
	Results.SetNum(NumTasks);
	ParallelFor(NumTasks, [&Strings, &StringStore, &Results](int32 Task)
	{
		TArray<const TCHAR*>& TaskResults = Results[Task];
		TaskResults.SetNumZeroed(NumStrings);
		for (int32 Step = 0; Step < NumStrings; ++Step)
		{
			const int32 Index = (Step * 7 + Task * 613) % NumStrings;
			TaskResults[Index] = StringStore.Store(*Strings[Index]);
		}
	});

	int32 NumMismatches = 0;
	for (int32 Index = 0; Index < NumStrings; ++Index)
	{
		const TCHAR* Stored = StringStore.Find(*Strings[Index]);
		NumMismatches += (Stored == nullptr || !FStringView(Stored).Equals(Strings[Index], ESearchCase::CaseSensitive)) ? 1 : 0;
		for (int32 Task = 0; Task < NumTasks; ++Task)
		{
			NumMismatches += (Results[Task][Index] != Stored) ? 1 : 0;
		}
	}
	CHECK_MESSAGE(TEXT("every task got the one stored copy of each string"), NumMismatches == 0);
}

} // namespace UE::Insights::Tests

#endif // WITH_TESTS
