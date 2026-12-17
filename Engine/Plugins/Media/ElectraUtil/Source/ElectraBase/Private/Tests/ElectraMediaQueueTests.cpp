// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Templates/SharedPointer.h"
#include "Core/MediaLock.h"
#include "Core/MediaQueue.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraMediaQueueTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

/*
	The fixed capacity queue is a ring buffer: elements come out in insertion order across the wrap point,
	PushFront() puts an element ahead of the others, and Resize() empties the queue and sets the new capacity.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueRingOrderTest, "Media.Electra.Contract.MediaQueue.RingOrderAndResize", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueRingOrderTest::RunTest(const FString& Parameters)
{
	TMediaQueue<int32> Queue(3);
	TestEqual(TEXT("Initial capacity"), Queue.Capacity(), 3);

	Queue.PushFront(2);
	Queue.PushFront(1);
	Queue.Push(3);
	TestEqual(TEXT("Three elements"), Queue.Num(), 3);
	TestTrue(TEXT("Queue is full at capacity"), Queue.IsFull());
	TestEqual(TEXT("Front is the last PushFront"), Queue.Front(), 1);
	TestEqual(TEXT("Front does not remove"), Queue.Num(), 3);
	TestEqual(TEXT("Pop 1"), Queue.Pop(), 1);
	TestEqual(TEXT("Pop 2"), Queue.Pop(), 2);
	TestEqual(TEXT("Pop 3 after the read index wrapped"), Queue.Pop(), 3);
	TestTrue(TEXT("Empty after popping all"), Queue.IsEmpty());

	Queue.Push(4);
	Queue.Push(5);
	TestEqual(TEXT("Two elements after the write index wrapped"), Queue.Num(), 2);
	TestEqual(TEXT("Front after wrap"), Queue.Front(), 4);

	Queue.Resize(3);
	TestTrue(TEXT("Resize to the same capacity empties the queue"), Queue.IsEmpty());
	TestEqual(TEXT("Resize to the same capacity keeps the capacity"), Queue.Capacity(), 3);

	Queue.Resize(5);
	TestEqual(TEXT("Grown capacity"), Queue.Capacity(), 5);
	for (int32 Value = 10; Value < 15; ++Value)
	{
		Queue.Push(Value);
	}
	TestTrue(TEXT("Full at the grown capacity"), Queue.IsFull());
	TestEqual(TEXT("First of the grown queue"), Queue.Pop(), 10);

	Queue.Resize(0);
	TestEqual(TEXT("Resize to zero frees the storage"), Queue.Capacity(), 0);
	TestTrue(TEXT("Zero capacity queue is empty"), Queue.IsEmpty());
	TestTrue(TEXT("Zero capacity queue is full"), Queue.IsFull());

	return true;
}

/*
	Elements are destroyed when they are popped, when the queue is cleared (also across the wrap point)
	and when the queue is destroyed. The locked variant behaves the same as the lock free one.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueReleasesElementsTest, "Media.Electra.Contract.MediaQueue.ClearAndDestroyReleaseElements", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueReleasesElementsTest::RunTest(const FString& Parameters)
{
	TSharedPtr<int32> Token = MakeShared<int32>(7);
	{
		TMediaQueue<TSharedPtr<int32>, FMediaLockCriticalSection> Queue(3);
		Queue.Push(Token);
		Queue.Push(Token);
		Queue.Push(Token);
		TestEqual(TEXT("Queue holds three references"), Token.GetSharedReferenceCount(), 4);
		TSharedPtr<int32> Popped = Queue.Pop();
		TestTrue(TEXT("Popped element is the token"), Popped == Token);
		Popped.Reset();
		TestEqual(TEXT("Pop releases the queue reference"), Token.GetSharedReferenceCount(), 3);
		TestTrue(TEXT("Front returns the token"), Queue.Front() == Token);
		Queue.Pop();
		Queue.Push(Token);
		Queue.Push(Token);
		TestEqual(TEXT("Three references after the wrap"), Token.GetSharedReferenceCount(), 4);

		Queue.Clear();
		TestEqual(TEXT("Clear releases every element across the wrap point"), Token.GetSharedReferenceCount(), 1);
		TestTrue(TEXT("Cleared queue is empty"), Queue.IsEmpty());
		TestEqual(TEXT("Clear keeps the capacity"), Queue.Capacity(), 3);

		Queue.PushFront(Token);
		Queue.Push(Token);
		TestEqual(TEXT("Two references before destruction"), Token.GetSharedReferenceCount(), 3);
	}
	TestEqual(TEXT("Destroying the queue releases its elements"), Token.GetSharedReferenceCount(), 1);
	return true;
}

/*
	Swap() exchanges storage, capacity, element count and read/write positions of two queues.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueSwapTest, "Media.Electra.Contract.MediaQueue.SwapExchangesContent", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueSwapTest::RunTest(const FString& Parameters)
{
	TMediaQueue<int32> Small(2);
	TMediaQueue<int32> Large(4);
	Small.Push(1);
	Large.Push(7);
	Large.Push(8);
	Large.Push(9);
	Large.Pop();

	Small.Swap(Large);
	TestEqual(TEXT("Small now has the large capacity"), Small.Capacity(), 4);
	TestEqual(TEXT("Small now has two elements"), Small.Num(), 2);
	TestEqual(TEXT("Large now has the small capacity"), Large.Capacity(), 2);
	TestEqual(TEXT("Large now has one element"), Large.Num(), 1);
	TestEqual(TEXT("Small first"), Small.Pop(), 8);
	TestEqual(TEXT("Small second"), Small.Pop(), 9);
	TestEqual(TEXT("Large first"), Large.Pop(), 1);
	Large.Push(2);
	Large.Push(3);
	TestTrue(TEXT("Swapped queue keeps working at its new capacity"), Large.IsFull());
	return true;
}

/*
	The lock free queue gives reference access by logical index across the wrap point, and Erase() removes
	the element at a logical index while it keeps the order of the others.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueNoLockEraseTest, "Media.Electra.Contract.MediaQueue.NoLockIndexAndErase", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueNoLockEraseTest::RunTest(const FString& Parameters)
{
	TMediaQueueNoLock<int32> Queue;
	Queue.Resize(4);
	for (int32 Value = 1; Value <= 4; ++Value)
	{
		Queue.PushRef() = Value;
	}
	Queue.Pop();
	Queue.Pop();
	Queue.PushRef() = 5;
	Queue.PushRef() = 6;
	// Logical order is 3, 4, 5, 6 and the last two are stored at the start of the buffer.
	const TMediaQueueNoLock<int32>& ConstQueue = Queue;
	TestEqual(TEXT("Index 0"), ConstQueue[0], 3);
	TestEqual(TEXT("Index 2 after the wrap"), ConstQueue[2], 5);
	TestEqual(TEXT("Const front"), ConstQueue.FrontRef(), 3);
	TestEqual(TEXT("Const back"), ConstQueue.BackRef(), 6);
	Queue[1] = 40;
	Queue[3] = 60;
	Queue.FrontRef() += 27;
	Queue.BackRef() += 1;
	TestEqual(TEXT("Write through front reference"), Queue[0], 30);
	TestEqual(TEXT("Write through index"), Queue[1], 40);
	TestEqual(TEXT("Write through back reference"), Queue[3], 61);

	Queue.Erase(1);
	TestEqual(TEXT("Three left after erase"), Queue.Num(), 3);
	TestEqual(TEXT("Erase keeps order 0"), Queue[0], 30);
	TestEqual(TEXT("Erase keeps order 1"), Queue[1], 5);
	TestEqual(TEXT("Erase keeps order 2"), Queue[2], 61);
	TestEqual(TEXT("Back after erase"), Queue.BackRef(), 61);

	Queue.Erase(0);
	TestEqual(TEXT("Two left after erasing the front"), Queue.Num(), 2);
	TestEqual(TEXT("New front"), Queue.FrontRef(), 5);
	TestEqual(TEXT("Back after erasing the front"), Queue.BackRef(), 61);

	// The write index is at the start of the buffer now; erasing the last element must move it back to the end.
	Queue.Erase(1);
	TestEqual(TEXT("One left"), Queue.Num(), 1);
	TestEqual(TEXT("Remaining front"), Queue.FrontRef(), 5);
	TestEqual(TEXT("Remaining back"), Queue.BackRef(), 5);
	Queue.PushRef() = 70;
	TestEqual(TEXT("Push after erase goes to the back"), Queue.BackRef(), 70);
	TestEqual(TEXT("Index 1 after push"), Queue[1], 70);
	TestEqual(TEXT("PushRef value initializes the new element"), Queue.PushRef(), 0);
	TestEqual(TEXT("Three after PushRef"), Queue.Num(), 3);
	return true;
}

/*
	AppendFirstElements() and AppendLastElements() copy at most the free space and at most the given limit,
	from the start or from the end of the source queue.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueAppendTest, "Media.Electra.Contract.MediaQueue.AppendRespectsSpaceAndLimit", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueAppendTest::RunTest(const FString& Parameters)
{
	TMediaQueueNoLock<int32> Source;
	Source.Resize(5);
	for (int32 Value = 1; Value <= 5; ++Value)
	{
		Source.Push(Value);
	}

	TMediaQueueNoLock<int32> FirstLimitedBySpace;
	FirstLimitedBySpace.Resize(4);
	FirstLimitedBySpace.Push(9);
	FirstLimitedBySpace.AppendFirstElements(Source, 10);
	TestEqual(TEXT("First: only the free space is filled"), FirstLimitedBySpace.Num(), 4);
	TestEqual(TEXT("First: existing element stays in front"), FirstLimitedBySpace[0], 9);
	TestEqual(TEXT("First: second"), FirstLimitedBySpace[1], 1);
	TestEqual(TEXT("First: last"), FirstLimitedBySpace[3], 3);

	TMediaQueueNoLock<int32> FirstLimitedByCount;
	FirstLimitedByCount.Resize(8);
	FirstLimitedByCount.AppendFirstElements(Source, 2);
	TestEqual(TEXT("First: limit applies"), FirstLimitedByCount.Num(), 2);
	TestEqual(TEXT("First: limited 0"), FirstLimitedByCount[0], 1);
	TestEqual(TEXT("First: limited 1"), FirstLimitedByCount[1], 2);

	TMediaQueueNoLock<int32> LastLimitedBySpace;
	LastLimitedBySpace.Resize(4);
	LastLimitedBySpace.Push(9);
	LastLimitedBySpace.AppendLastElements(Source, 10);
	TestEqual(TEXT("Last: only the free space is filled"), LastLimitedBySpace.Num(), 4);
	TestEqual(TEXT("Last: existing element stays in front"), LastLimitedBySpace[0], 9);
	TestEqual(TEXT("Last: newest three of the source 1"), LastLimitedBySpace[1], 3);
	TestEqual(TEXT("Last: newest three of the source 3"), LastLimitedBySpace[3], 5);

	TMediaQueueNoLock<int32> LastLimitedByCount;
	LastLimitedByCount.Resize(8);
	LastLimitedByCount.AppendLastElements(Source, 2);
	TestEqual(TEXT("Last: limit applies"), LastLimitedByCount.Num(), 2);
	TestEqual(TEXT("Last: limited 0"), LastLimitedByCount[0], 4);
	TestEqual(TEXT("Last: limited 1"), LastLimitedByCount[1], 5);

	TestEqual(TEXT("Source is unchanged"), Source.Num(), 5);
	return true;
}

/*
	The static storage queue keeps ring order, PushFront() works at and away from the buffer start,
	and Clear() and destruction release the elements.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueFixedStaticTest, "Media.Electra.Contract.MediaQueue.FixedStaticRingAndRelease", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueFixedStaticTest::RunTest(const FString& Parameters)
{
	TSharedPtr<int32> ValueA = MakeShared<int32>(1);
	TSharedPtr<int32> ValueB = MakeShared<int32>(2);
	TSharedPtr<int32> ValueC = MakeShared<int32>(3);
	TSharedPtr<int32> ValueD = MakeShared<int32>(4);
	TSharedPtr<int32> ValueE = MakeShared<int32>(5);
	{
		TMediaQueueFixedStatic<TSharedPtr<int32>, 3> Queue;
		Queue.PushFront(ValueA);
		Queue.Push(ValueB);
		Queue.Push(ValueC);
		TestTrue(TEXT("Full at capacity"), Queue.IsFull());
		TestTrue(TEXT("Front is the PushFront element"), Queue.Front() == ValueA);
		TestTrue(TEXT("Pop A"), Queue.Pop() == ValueA);
		TestEqual(TEXT("Pop releases A"), ValueA.GetSharedReferenceCount(), 1);
		TestTrue(TEXT("Pop B"), Queue.Pop() == ValueB);
		Queue.PushFront(ValueD);
		Queue.Push(ValueE);
		TestEqual(TEXT("Three elements"), Queue.Num(), 3);
		TestTrue(TEXT("Front is D"), Queue.Front() == ValueD);

		Queue.Clear();
		TestTrue(TEXT("Cleared queue is empty"), Queue.IsEmpty());
		TestEqual(TEXT("Clear releases C"), ValueC.GetSharedReferenceCount(), 1);
		TestEqual(TEXT("Clear releases D"), ValueD.GetSharedReferenceCount(), 1);
		TestEqual(TEXT("Clear releases E"), ValueE.GetSharedReferenceCount(), 1);

		Queue.Push(ValueA);
		Queue.Push(ValueB);
	}
	TestEqual(TEXT("Destruction releases A"), ValueA.GetSharedReferenceCount(), 1);
	TestEqual(TEXT("Destruction releases B"), ValueB.GetSharedReferenceCount(), 1);
	return true;
}

/*
	The lock free static storage queue gives reference access by logical index across the wrap point and
	Erase() keeps the order of the remaining elements.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueFixedStaticNoLockTest, "Media.Electra.Contract.MediaQueue.FixedStaticNoLockIndexAndErase", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueFixedStaticNoLockTest::RunTest(const FString& Parameters)
{
	TMediaQueueFixedStaticNoLock<int32, 4> Queue;
	for (int32 Value = 1; Value <= 4; ++Value)
	{
		Queue.PushRef() = Value;
	}
	Queue.Pop();
	Queue.Pop();
	Queue.PushRef() = 5;
	Queue.PushRef() = 6;
	const TMediaQueueFixedStaticNoLock<int32, 4>& ConstQueue = Queue;
	TestEqual(TEXT("Index 0"), ConstQueue[0], 3);
	TestEqual(TEXT("Index 2 after the wrap"), ConstQueue[2], 5);
	TestEqual(TEXT("Const front"), ConstQueue.FrontRef(), 3);
	TestEqual(TEXT("Const back"), ConstQueue.BackRef(), 6);
	Queue[2] = 50;
	Queue.FrontRef() = 30;
	Queue.BackRef() = 60;
	TestEqual(TEXT("Write through index"), Queue[2], 50);
	TestEqual(TEXT("Write through front"), Queue[0], 30);
	TestEqual(TEXT("Write through back"), Queue[3], 60);

	Queue.Erase(1);
	TestEqual(TEXT("Three left"), Queue.Num(), 3);
	TestEqual(TEXT("Order 0"), Queue[0], 30);
	TestEqual(TEXT("Order 1"), Queue[1], 50);
	TestEqual(TEXT("Order 2"), Queue[2], 60);
	Queue.Erase(0);
	TestEqual(TEXT("Front after erasing the front"), Queue.FrontRef(), 50);
	TestEqual(TEXT("Back after erasing the front"), Queue.BackRef(), 60);
	Queue.Erase(1);
	TestEqual(TEXT("One left"), Queue.Num(), 1);
	TestEqual(TEXT("Back equals front"), Queue.BackRef(), 50);
	Queue.PushRef() = 70;
	TestEqual(TEXT("Push after erase goes to the back"), Queue[1], 70);
	return true;
}

/*
	The dynamic queue grows by its increment when Push() or PushFront() finds it full, keeps the element
	order while it moves them to the new storage, and releases elements on Clear(), Resize(0) and destruction.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueDynamicGrowTest, "Media.Electra.Contract.MediaQueue.DynamicGrowsAndKeepsOrder", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueDynamicGrowTest::RunTest(const FString& Parameters)
{
	TMediaQueueDynamic<TSharedPtr<int32>> Queue(2, 2);
	TestEqual(TEXT("Initial capacity"), Queue.Capacity(), 2);
	auto Make = [](int32 InValue) { return MakeShared<int32>(InValue); };
	auto PopValue = [&Queue]() { return *Queue.Pop(); };

	Queue.Push(Make(1));
	Queue.Push(Make(2));
	TestTrue(TEXT("Full at initial capacity"), Queue.IsFull());
	TestEqual(TEXT("Pop 1"), PopValue(), 1);
	Queue.Push(Make(3));
	Queue.Push(Make(4));
	TestEqual(TEXT("Grown by the increment on Push"), Queue.Capacity(), 4);
	Queue.PushFront(Make(5));
	TestEqual(TEXT("PushFront into free space does not grow"), Queue.Capacity(), 4);
	Queue.PushFront(Make(6));
	TestEqual(TEXT("Grown by the increment on PushFront"), Queue.Capacity(), 6);
	Queue.PushFront(Make(7));
	TestTrue(TEXT("Full after seven pushes and one pop"), Queue.IsFull());
	Queue.SetIncrement(1);
	Queue.Push(Make(8));
	TestEqual(TEXT("Grown by the new increment"), Queue.Capacity(), 7);
	TestEqual(TEXT("Element count"), Queue.Num(), 7);
	TestEqual(TEXT("Front"), *Queue.Front(), 7);

	const int32 Expected[] = { 7, 6, 5, 2, 3, 4, 8 };
	int32 Position = 0;
	for (const int32 ExpectedValue : Expected)
	{
		TestEqual(FString::Printf(TEXT("Order after growth %d"), Position++), PopValue(), ExpectedValue);
	}
	TestTrue(TEXT("Empty after popping all"), Queue.IsEmpty());

	TSharedPtr<int32> Token = MakeShared<int32>(9);
	{
		TMediaQueueDynamic<TSharedPtr<int32>> Tokens(3, 2);
		Tokens.Push(Token);
		Tokens.Push(Token);
		Tokens.Push(Token);
		Tokens.Pop();
		Tokens.Pop();
		Tokens.Push(Token);
		Tokens.Push(Token);
		TestEqual(TEXT("Three references after the wrap"), Token.GetSharedReferenceCount(), 4);
		Tokens.Clear();
		TestEqual(TEXT("Clear releases every element across the wrap point"), Token.GetSharedReferenceCount(), 1);
		Tokens.Push(Token);
		Tokens.Resize(0);
		TestEqual(TEXT("Resize to zero releases the elements"), Token.GetSharedReferenceCount(), 1);
		TestEqual(TEXT("Resize to zero frees the storage"), Tokens.Capacity(), 0);
		Tokens.Push(Token);
		TestEqual(TEXT("Push into zero capacity grows by the increment"), Tokens.Capacity(), 2);
		Tokens.Push(Token);
	}
	TestEqual(TEXT("Destruction releases the elements"), Token.GetSharedReferenceCount(), 1);
	return true;
}

/*
	The lock free dynamic queue gives reference access by logical index across the wrap point.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaQueueDynamicNoLockTest, "Media.Electra.Contract.MediaQueue.DynamicNoLockIndexAccess", ElectraMediaQueueTests::TestFlags)
bool FElectraMediaQueueDynamicNoLockTest::RunTest(const FString& Parameters)
{
	TMediaQueueDynamicNoLock<int32> Queue;
	Queue.SetIncrement(4);
	for (int32 Value = 1; Value <= 4; ++Value)
	{
		Queue.Push(Value);
	}
	TestEqual(TEXT("First push grows by the increment"), Queue.Capacity(), 4);
	Queue.Pop();
	Queue.Pop();
	Queue.Push(5);
	Queue.Push(6);
	TestEqual(TEXT("No growth while there is space"), Queue.Capacity(), 4);
	const TMediaQueueDynamicNoLock<int32>& ConstQueue = Queue;
	TestEqual(TEXT("Index 1"), ConstQueue[1], 4);
	TestEqual(TEXT("Index 2 after the wrap"), ConstQueue[2], 5);
	TestEqual(TEXT("Const front"), ConstQueue.FrontRef(), 3);
	TestEqual(TEXT("Const back"), ConstQueue.BackRef(), 6);
	Queue[3] = 66;
	Queue[0] = 33;
	Queue.FrontRef() += 1;
	Queue.BackRef() += 1;
	TestEqual(TEXT("Pop after writes 0"), Queue.Pop(), 34);
	TestEqual(TEXT("Pop after writes 1"), Queue.Pop(), 4);
	TestEqual(TEXT("Pop after writes 2"), Queue.Pop(), 5);
	TestEqual(TEXT("Pop after writes 3"), Queue.Pop(), 67);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
