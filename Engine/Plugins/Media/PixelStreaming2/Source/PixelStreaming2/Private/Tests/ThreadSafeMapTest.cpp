// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Async/Async.h"
#include "Containers/Set.h"
#include "Misc/AutomationTest.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/AutomationCommon.h"
#include "ThreadSafeMap.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::PixelStreaming2
{
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapAddFind, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapAddFind", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapAddFind::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;

		// Add copy
		const FString CopyValue = TEXT("copy");
		Map.Add(1, CopyValue);

		// Add move
		Map.Add(2, FString(TEXT("move")));

		FString* One = Map.Find(1);
		TestNotNull(TEXT("Find(1) returns non-null"), One);
		if (One)
		{
			TestEqual(TEXT("Find(1) value is 'copy'"), *One, FString(TEXT("copy")));
		}

		TestEqual(TEXT("FindRef(2) returns 'move'"), Map.FindRef(2), FString(TEXT("move")));

		TestNull(TEXT("Find(missing) returns null"), Map.Find(42));
		TestEqual(TEXT("FindRef(missing) returns default"), Map.FindRef(42), FString());

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapContainsAndEmpty, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapContainsAndEmpty", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapContainsAndEmpty::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;

		TestTrue(TEXT("New map is empty"), Map.IsEmpty());
		TestFalse(TEXT("New map does not contain key"), Map.Contains(1));

		Map.Add(1, TEXT("a"));
		TestFalse(TEXT("Map not empty after Add"), Map.IsEmpty());
		TestTrue(TEXT("Contains(1) after Add"), Map.Contains(1));

		Map.Empty();
		TestTrue(TEXT("Map empty after Empty()"), Map.IsEmpty());
		TestFalse(TEXT("Contains(1) false after Empty()"), Map.Contains(1));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapRemove, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapRemove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapRemove::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("a"));
		Map.Add(2, TEXT("b"));

		TestEqual(TEXT("Remove existing returns 1"), Map.Remove(1), 1);
		TestNull(TEXT("Find after Remove returns null"), Map.Find(1));
		TestEqual(TEXT("Remove missing returns 0"), Map.Remove(1), 0);
		TestTrue(TEXT("Key 2 still present"), Map.Contains(2));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapRemoveAndCopyValue, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapRemoveAndCopyValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapRemoveAndCopyValue::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("hello"));

		FString Out;
		TestTrue(TEXT("RemoveAndCopyValue returns true for existing"), Map.RemoveAndCopyValue(1, Out));
		TestEqual(TEXT("Out value is 'hello'"), Out, FString(TEXT("hello")));
		TestFalse(TEXT("Key 1 no longer present"), Map.Contains(1));

		FString Untouched = TEXT("sentinel");
		TestFalse(TEXT("RemoveAndCopyValue returns false for missing"), Map.RemoveAndCopyValue(99, Untouched));
		TestEqual(TEXT("Out unchanged on failure"), Untouched, FString(TEXT("sentinel")));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapFindAndRemoveChecked, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapFindAndRemoveChecked", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapFindAndRemoveChecked::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(7, TEXT("seven"));

		FString Removed = Map.FindAndRemoveChecked(7);
		TestEqual(TEXT("Returned value is 'seven'"), Removed, FString(TEXT("seven")));
		TestFalse(TEXT("Key 7 no longer present"), Map.Contains(7));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapFindOrAdd, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapFindOrAdd", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapFindOrAdd::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("one"));

		FString& Existing = Map.FindOrAdd(1);
		TestEqual(TEXT("FindOrAdd returns existing value"), Existing, FString(TEXT("one")));

		FString& NewlyAdded = Map.FindOrAdd(2);
		TestEqual(TEXT("FindOrAdd inserts default for missing key"), NewlyAdded, FString());
		TestTrue(TEXT("Map now contains new key"), Map.Contains(2));

		// Reference should be writable and reflected on next Find.
		NewlyAdded = TEXT("two");
		TestEqual(TEXT("Mutation through reference persists"), Map.FindRef(2), FString(TEXT("two")));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapOperatorSquareBracket, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapOperatorSquareBracket", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapOperatorSquareBracket::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("one"));

		// Mutable overload — read and write.
		TestEqual(TEXT("Mutable operator[] read"), Map[1], FString(TEXT("one")));
		Map[1] = TEXT("ONE");
		TestEqual(TEXT("Mutable operator[] write reflected in Find"), Map.FindRef(1), FString(TEXT("ONE")));

		// Const overload.
		const TThreadSafeMap<int32, FString>& ConstMap = Map;
		TestEqual(TEXT("Const operator[] read"), ConstMap[1], FString(TEXT("ONE")));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapRangedFor, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapRangedFor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapRangedFor::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("a"));
		Map.Add(2, TEXT("b"));
		Map.Add(3, TEXT("c"));

		TMap<int32, FString> Seen;
		for (const TPair<int32, FString>& Pair : Map)
		{
			Seen.Add(Pair.Key, Pair.Value);
		}

		TestEqual(TEXT("Loop saw 3 entries"), Seen.Num(), 3);
		TestEqual(TEXT("Entry 1"), Seen.FindRef(1), FString(TEXT("a")));
		TestEqual(TEXT("Entry 2"), Seen.FindRef(2), FString(TEXT("b")));
		TestEqual(TEXT("Entry 3"), Seen.FindRef(3), FString(TEXT("c")));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapIteratorRemoveCurrent, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapIteratorRemoveCurrent", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapIteratorRemoveCurrent::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("keep"));
		Map.Add(2, TEXT("remove"));
		Map.Add(3, TEXT("remove"));

		int32 Visited = 0;
		for (auto It = Map.CreateIterator(); It; ++It)
		{
			++Visited;
			if (It.Value() == TEXT("remove"))
			{
				It.RemoveCurrent();
			}
		}

		TestEqual(TEXT("Removing does not skip entries"), Visited, 3);
		TestTrue(TEXT("Key 1 kept"), Map.Contains(1));
		TestFalse(TEXT("Key 2 removed from the live map"), Map.Contains(2));
		TestFalse(TEXT("Key 3 removed from the live map"), Map.Contains(3));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapIteratorMutateInLoop, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapIteratorMutateInLoop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapIteratorMutateInLoop::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("a"));
		Map.Add(2, TEXT("b"));

		// The loop body calls back into the map. It iterates a snapshot, so it neither deadlocks
		// nor sees the entries it adds or loses the ones it empties.
		int32 Visited = 0;
		for (const TPair<int32, FString>& Pair : Map)
		{
			++Visited;
			Map.Add(Pair.Key + 100, Pair.Value);
			if (Visited == 1)
			{
				Map.Empty();
			}
		}

		TestEqual(TEXT("Loop visits only the entries present when it started"), Visited, 2);
		TestTrue(TEXT("Entries added during the loop reach the live map"), Map.Contains(102) || Map.Contains(101));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapIteratorNoLockInLoop, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapIteratorNoLockInLoop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapIteratorNoLockInLoop::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("a"));

		// The map's mutex is recursive, so only another thread can show whether the loop body runs with the lock held.
		bool bOtherThreadFinished = false;
		for (const TPair<int32, FString>& Pair : Map)
		{
			const int32	  NewKey = Pair.Key + 1;
			TFuture<void> OtherThread = Async(EAsyncExecution::Thread, [&Map, NewKey]() {
				Map.Add(NewKey, TEXT("b"));
			});
			bOtherThreadFinished = OtherThread.WaitFor(FTimespan::FromSeconds(5.0));
		}

		TestTrue(TEXT("Another thread can write to the map while a loop body runs"), bOtherThreadFinished);
		TestTrue(TEXT("The other thread's write reached the live map"), Map.Contains(2));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapIteratorRemoveCurrentKeepsReplacement, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapIteratorRemoveCurrentKeepsReplacement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapIteratorRemoveCurrentKeepsReplacement::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(1, TEXT("old"));

		for (auto It = Map.CreateIterator(); It; ++It)
		{
			// Simulates another thread replacing the entry after the snapshot was taken
			Map.Add(1, TEXT("new"));
			It.RemoveCurrent();
		}

		TestEqual(TEXT("RemoveCurrent keeps a value replaced after the snapshot"), Map.FindRef(1), FString(TEXT("new")));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapAppendMove, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapAppendMove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapAppendMove::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Dest;
		Dest.Add(1, TEXT("dest-1"));
		Dest.Add(2, TEXT("dest-2"));

		TThreadSafeMap<int32, FString> Source;
		Source.Add(2, TEXT("source-2")); // collision — source should win
		Source.Add(3, TEXT("source-3"));

		Dest.Append(MoveTemp(Source));

		TestTrue(TEXT("Source is empty after move-append"), Source.IsEmpty());
		TestTrue(TEXT("Dest contains key 1"), Dest.Contains(1));
		TestTrue(TEXT("Dest contains key 2"), Dest.Contains(2));
		TestTrue(TEXT("Dest contains key 3"), Dest.Contains(3));
		TestEqual(TEXT("Dest key 1 preserved"), Dest.FindRef(1), FString(TEXT("dest-1")));
		TestEqual(TEXT("Dest key 2 overwritten by source"), Dest.FindRef(2), FString(TEXT("source-2")));
		TestEqual(TEXT("Dest key 3 from source"), Dest.FindRef(3), FString(TEXT("source-3")));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapAppendCopy, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapAppendCopy", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapAppendCopy::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Dest;
		Dest.Add(1, TEXT("dest-1"));
		Dest.Add(2, TEXT("dest-2"));

		TThreadSafeMap<int32, FString> Source;
		Source.Add(2, TEXT("source-2"));
		Source.Add(3, TEXT("source-3"));

		Dest.Append(Source);

		TestFalse(TEXT("Source retains entries after copy-append"), Source.IsEmpty());
		TestTrue(TEXT("Source still contains key 2"), Source.Contains(2));
		TestTrue(TEXT("Source still contains key 3"), Source.Contains(3));

		TestEqual(TEXT("Dest key 1 preserved"), Dest.FindRef(1), FString(TEXT("dest-1")));
		TestEqual(TEXT("Dest key 2 overwritten by source"), Dest.FindRef(2), FString(TEXT("source-2")));
		TestEqual(TEXT("Dest key 3 from source"), Dest.FindRef(3), FString(TEXT("source-3")));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapGetKeys, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapGetKeys", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapGetKeys::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map;
		Map.Add(10, TEXT("a"));
		Map.Add(20, TEXT("b"));
		Map.Add(30, TEXT("c"));

		TSet<int32> Keys;
		const int32 Returned = Map.GetKeys(Keys);

		TestEqual(TEXT("GetKeys returned count equals set size"), Returned, Keys.Num());
		TestEqual(TEXT("Keys set has 3 entries"), Keys.Num(), 3);
		TestTrue(TEXT("Keys contains 10"), Keys.Contains(10));
		TestTrue(TEXT("Keys contains 20"), Keys.Contains(20));
		TestTrue(TEXT("Keys contains 30"), Keys.Contains(30));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPS2ThreadSafeMapInitializerList, "System.Plugins.PixelStreaming2.FPS2ThreadSafeMapInitializerList", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)
	bool FPS2ThreadSafeMapInitializerList::RunTest(const FString& Parameters)
	{
		TThreadSafeMap<int32, FString> Map = {
			{ 1, FString(TEXT("one")) },
			{ 2, FString(TEXT("two")) },
		};

		TestTrue(TEXT("Map populated from initializer_list contains key 1"), Map.Contains(1));
		TestTrue(TEXT("Map populated from initializer_list contains key 2"), Map.Contains(2));
		TestEqual(TEXT("Key 1 value"), Map.FindRef(1), FString(TEXT("one")));
		TestEqual(TEXT("Key 2 value"), Map.FindRef(2), FString(TEXT("two")));

		Map = {
			{ 10, FString(TEXT("ten")) },
		};

		TestFalse(TEXT("After re-assignment, key 1 gone"), Map.Contains(1));
		TestTrue(TEXT("After re-assignment, key 10 present"), Map.Contains(10));
		TestEqual(TEXT("Key 10 value"), Map.FindRef(10), FString(TEXT("ten")));

		return true;
	}
} // namespace UE::PixelStreaming2

#endif // WITH_DEV_AUTOMATION_TESTS
