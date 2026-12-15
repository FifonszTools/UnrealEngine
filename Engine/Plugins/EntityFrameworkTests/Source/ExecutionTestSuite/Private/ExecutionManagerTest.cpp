// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ExecutionManager.h"
#include "ExecutionManagerTestUtils.h"
#include "EntityTestUtils.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"

#define LOCTEXT_NAMESPACE "ExecutionManagerTest"

namespace FExecutionManagerTest
{

//----------------------------------------------------------------------//
// Test Setup
//----------------------------------------------------------------------//
#define EXECUTION_MANAGER_TEST_HARNESS \
	FExecutionManager*	ExecutionManager = new FExecutionManager();\
	check(ExecutionManager);                                       \
	UExecTestObject*	Obj = NewObject<UExecTestObject>();        \
	UExecTestObject*	Obj2 = NewObject<UExecTestObject>();       \
	UExecTestObject*	Obj3 = NewObject<UExecTestObject>();       \
	ON_SCOPE_EXIT{ delete ExecutionManager; };

// A parity failure must name the frame and the entries that differ:
// ENTITY_TEST_EQUAL echoes only the compared expressions.
// The frame is the latest entry in square brackets.
// Empty when the two logs match.
static FString DescribeFirstMismatch(const TCHAR* LeftName, const TArray<FString>& Left, const TCHAR* RightName, const TArray<FString>& Right)
{
	FString Frame = TEXT("the placement");
	const int32 NumEntries = FMath::Max(Left.Num(), Right.Num());
	for (int32 Index = 0; Index < NumEntries; ++Index)
	{
		const FString LeftEntry = Left.IsValidIndex(Index) ? Left[Index] : FString(TEXT("<end>"));
		const FString RightEntry = Right.IsValidIndex(Index) ? Right[Index] : FString(TEXT("<end>"));
		if (LeftEntry != RightEntry)
		{
			return FString::Printf(TEXT("%s and %s diverge in %s at entry %d: %s '%s', %s '%s'. %s: [%s]. %s: [%s]"),
				LeftName, RightName, *Frame, Index, LeftName, *LeftEntry, RightName, *RightEntry,
				LeftName, *FString::Join(Left, TEXT(", ")), RightName, *FString::Join(Right, TEXT(", ")));
		}
		if (LeftEntry.StartsWith(TEXT("[")))
		{
			Frame = LeftEntry;
		}
	}
	return FString();
}

static bool ExpectSameSequence(FAutomationTestBase& Test, const TCHAR* LeftName, const TArray<FString>& Left, const TCHAR* RightName, const TArray<FString>& Right)
{
	const FString Mismatch = DescribeFirstMismatch(LeftName, Left, RightName, Right);
	if (!Mismatch.IsEmpty())
	{
		if (FEntityTestHelpers::ShouldDebugBreakAndReturnOnFailure())
		{
			UE_DEBUG_BREAK();
		}
		Test.AddError(Mismatch);
	}
	return Mismatch.IsEmpty();
}

// A cvar held at a higher priority than SetByTemp ignores an FScopedCVar:
// the specs read the value back rather than run under the wrong one
static int32 GetCVarInt(const TCHAR* Name)
{
	return IConsoleManager::Get().FindConsoleVariable(Name)->GetInt();
}

//----------------------------------------------------------------------//
// Tests
//----------------------------------------------------------------------//
	BEGIN_DEFINE_SPEC(FExecutionManagerTestFixture, "ExecutionManager", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	END_DEFINE_SPEC(FExecutionManagerTestFixture)

	void FExecutionManagerTestFixture::Define()
	{
		Describe("Object", [this]()
		{
			It("AddAndExec", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
				FUpdateConnector Connector = ExecutionManager->RegisterObject(Obj,  &UExecTestObject::Update, Deps);
				ExecutionManager->Execute();
				ExecutionManager->Unregister(Connector);

				ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj->bHasRun, true);
			});

			It("AddAndExecMulti", [this]()
				{
					EXECUTION_MANAGER_TEST_HARNESS
					FUpdateDependencies Deps;
					bool bHasRun = false;

					// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
					FUpdateConnector ObjC = ExecutionManager->RegisterObject(Obj, &UExecTestObject::Update, Deps);
					FUpdateConnector Obj2C = ExecutionManager->RegisterObject(Obj2, &UExecTestObject::Update, Deps);
					FUpdateConnector Obj3C = ExecutionManager->RegisterObject(Obj3, &UExecTestObject::Update, Deps);
					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj->bHasRun, true);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj2->bHasRun, true);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj3->bHasRun, true);

					ExecutionManager->Unregister(Obj2C);

					Obj->bHasRun = false;
					Obj2->bHasRun = false;
					Obj3->bHasRun = false;

					ExecutionManager->Execute();
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj->bHasRun, true);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have not executed"), Obj2->bHasRun, false);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj3->bHasRun, true);

					ExecutionManager->Unregister(ObjC);
					Obj->bHasRun = false;
					Obj2->bHasRun = false;
					Obj3->bHasRun = false;

					ExecutionManager->Execute();

					ExecutionManager->Unregister(ObjC);
					ExecutionManager->Unregister(Obj2C);
					ExecutionManager->Unregister(Obj3C);

					Obj->bHasRun = false;
					Obj2->bHasRun = false;
					Obj3->bHasRun = false;

					ExecutionManager->Execute();

					// make sure reregistration works but doesn't dangle anything
					ObjC = ExecutionManager->RegisterObject(Obj, &UExecTestObject::Update, Deps);
					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj->bHasRun, true);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj2->bHasRun, false);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj3->bHasRun, false);

					ExecutionManager->Unregister(ObjC);

				});

			It("AddAndExecMultiWithDependencies", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				bool bHasRun = false;

				// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
				FUpdateConnector SyncC = ExecutionManager->RegisterSyncNode(FName("Sync"), false, FUpdateDependencies());

				Deps.RunAfter.Add(SyncC);
				FUpdateConnector ObjC = ExecutionManager->RegisterObject(Obj, &UExecTestObject::Update, Deps);
				FUpdateConnector Obj2C = ExecutionManager->RegisterObject(Obj2, &UExecTestObject::Update, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj->bHasRun, true);
				ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj2->bHasRun, true);

				ExecutionManager->Unregister(SyncC);
				ExecutionManager->Unregister(ObjC);
				ExecutionManager->Unregister(Obj2C);
			});

			It("AddAndExecMultiWithDivergingPreDependencies", [this]()
				{
					EXECUTION_MANAGER_TEST_HARNESS
					FUpdateDependencies Deps;
					bool bHasRun = false;

					// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
					FUpdateConnector SyncC = ExecutionManager->RegisterSyncNode(FName("Sync"), true, FUpdateDependencies());
					FUpdateConnector SyncC2 = ExecutionManager->RegisterSyncNode(FName("Sync"), true, FUpdateDependencies());

					Deps.RunAfter.Add(SyncC);
					FUpdateConnector ObjC = ExecutionManager->RegisterObject(Obj, &UExecTestObject::Update, Deps);

					Deps.Clear();
					Deps.RunAfter.Add(SyncC2);
					FUpdateConnector Obj2C = ExecutionManager->RegisterObject(Obj2, &UExecTestObject::Update, Deps);

					ExecutionManager->Signal(SyncC);
					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj->bHasRun, true);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj2->bHasRun, false);

					// to force a reorder
					FUpdateConnector SyncC3 = ExecutionManager->RegisterSyncNode(FName("Sync"), true, FUpdateDependencies());

					Obj->bHasRun = false;
					ExecutionManager->Signal(SyncC2);
					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj->bHasRun, false);
					ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), Obj2->bHasRun, true);
					Obj2->bHasRun = false;

					ExecutionManager->Unregister(SyncC);
					ExecutionManager->Unregister(SyncC2);
					ExecutionManager->Unregister(SyncC3);
					ExecutionManager->Unregister(ObjC);
					ExecutionManager->Unregister(Obj2C);
				});

			It("AddSyncNodeWhileExecuting", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;

				// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
				FUpdateConnector ObjC = ExecutionManager->RegisterObject(Obj,  &UExecTestObject::Update, Deps);

				FUpdateConnector SyncC;
				Obj->Lambda = [ExecutionManager, &SyncC, &Deps](){
					SyncC = ExecutionManager->RegisterSyncNode(FName("Sync"), false, Deps);
				};
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the sync to have been connected"), SyncC.IsConnected(), true);

				ExecutionManager->Unregister(SyncC);
				ExecutionManager->Unregister(ObjC);
			});

			It("AddFunctionWhileExecuting", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;

				// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
				FUpdateConnector ObjC = ExecutionManager->RegisterObject(Obj,  &UExecTestObject::Update, Deps);

				FUpdateConnector Function1;
				Obj->Lambda = [ExecutionManager, &Function1, &Deps](){
					Function1 = ExecutionManager->RegisterFunction([](float DT){}, Deps);
				};
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the sync to have been connected"), Function1.IsConnected(), true);

				ExecutionManager->Unregister(Function1);
				ExecutionManager->Unregister(ObjC);
			});

			It("AddContinutationWhileExecuting", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;

				// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
				FUpdateConnector ObjC = ExecutionManager->RegisterObject(Obj,  &UExecTestObject::Update, Deps);

				FUpdateConnector Continuation1;
				Obj->Lambda = [ExecutionManager, &Continuation1, &Deps](){
					Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				};
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the sync to have been connected"), Continuation1.IsConnected(), true);

				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(ObjC);
			});

			It("RemoveUpdateWhileExecuting", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;

				// @todo-ec: TDelegate uses a virtual to do work around the various types of bindings, we could type erase using a lambda for direct call + lambda for loop-call over a range, to verify
				FUpdateConnector ObjC = ExecutionManager->RegisterObject(Obj,  &UExecTestObject::Update, Deps);
				FUpdateConnector Obj2C = ExecutionManager->RegisterObject(Obj2,  &UExecTestObject::Update, Deps);

				Obj->Lambda = [ExecutionManager, &Obj2C, &Deps](){
					ExecutionManager->Unregister(Obj2C);
				};
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the sync to have been connected"), Obj2C.IsConnected(), false);

				ExecutionManager->Unregister(ObjC);
			});
		});

		Describe("Function", [this]()
		{
			It("AddAndExec", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				bool bHasRun = false;

				FUpdateConnector Connector = ExecutionManager->RegisterFunction([&bHasRun](float DT)
				{
					bHasRun = true;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the function to have executed"), bHasRun, true);

				ExecutionManager->Unregister(Connector);
				bHasRun = false;
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the function to have not executed"), bHasRun, false);

			});

			It("AddSimpleSequenceAndExec", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// 3 -> 1 -> 2

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func1Order = ExecutionOrder++;
					}, Deps);


				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func2Order = ExecutionOrder++;
					}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Connector1);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func3Order = ExecutionOrder++;
					}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 1st"), Func3Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 2nd"), Func1Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);

			});

			It("AddSimpleGraphAndExec", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;
				int  Func4Order = 0;

				// 3 -> 1  ----> 2
				//   |           ^
				//	 +-> 4-------+
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func1Order = ExecutionOrder++;
					}, Deps);


				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func2Order = ExecutionOrder++;
					}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Connector1);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func3Order = ExecutionOrder++;
					}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector3);
				Deps.RunBefore.Add(Connector2);
				FUpdateConnector Connector4 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func4Order = ExecutionOrder++;
					}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 1st"), Func3Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 2nd"), Func1Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function4 to be executed 3rd"), Func4Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 4th"), Func2Order, 4);

				//////////
				ExecutionOrder = 1;
				Func1Order = 0;
				Func2Order = 0;
				Func3Order = 0;
				Func4Order = 0;

				ExecutionManager->Unregister(Connector4);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 1st"), Func3Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 2nd"), Func1Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function4 to not be executed"), Func4Order, 0);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
			});
		});

		Describe("SignalPropagation", [this]()
		{
			It("Taken", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> 2, with 1 -> 2 ordering in the same graph
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector1);
				Deps.SignaledBy.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				// 1st run builds the graphs, function2 is gated by its signal source and skipped
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);

				// Signaling the source propagates to function2 which runs on the next execution
				ExecutionManager->Signal(SyncConnector);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed again"), Func1Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed after function1"), Func2Order, 3);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SyncConnector);
			});

			It("NotTaken", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> 2, with 1 -> 2 ordering in the same graph, the source is never signaled
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector1);
				Deps.SignaledBy.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed twice"), Func1Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SyncConnector);
			});

			It("AcrossGraphs", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// Graph A: 1 -> S, the source is raised during function1's first update
				// Graph B: 2, gated by S through a signal propagation dependency only
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SyncConnector;

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					if (Func1Order == 0)
					{
						ExecutionManager->Signal(SyncConnector);
					}
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector1);
				SyncConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.Clear();
				Deps.SignaledBy.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				// The signal raised in graph A propagates to function2 in graph B, which runs exactly once
				ExecutionManager->Execute();
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1's second run to carry order stamp 3"), Func1Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2's single run to carry order stamp 2"), Func2Order, 2);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SyncConnector);
			});

			It("OnlyTheSignaledHeadReadsSignaled", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// Two signalable heads sharing a graph: the graph-level signaled flag must not
				// leak one head's signal to the other, GetSignalSerial reads the node's own stamp
				FUpdateDependencies Deps;
				int  JoinRunCount = 0;

				FUpdateConnector SyncA = ExecutionManager->RegisterSyncNode("HeadA", true, Deps);
				FUpdateConnector SyncB = ExecutionManager->RegisterSyncNode("HeadB", true, Deps);

				Deps.RunAfter.Add(SyncA);
				Deps.RunAfter.Add(SyncB);
				FUpdateConnector Join = ExecutionManager->RegisterFunction([&](float DT)
				{
					JoinRunCount++;
				}, Deps);

				ExecutionManager->Execute();

				const uint64 SyncASerialBefore = ExecutionManager->GetSignalSerial(SyncA);
				const uint64 SyncBSerialBefore = ExecutionManager->GetSignalSerial(SyncB);

				ExecutionManager->Signal(SyncA);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the signaled head's serial to move"), ExecutionManager->GetSignalSerial(SyncA), SyncASerialBefore);
				ENTITY_TEST_EQUAL(TEXT("Expecting the unsignaled head's serial to be untouched"), ExecutionManager->GetSignalSerial(SyncB), SyncBSerialBefore);

				ExecutionManager->Unregister(SyncA);
				ExecutionManager->Unregister(SyncB);
				ExecutionManager->Unregister(Join);
			});

			It("MixedPredecessorsClassifyUnconditional", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// A node with any unconditional in-graph predecessor is unconditional, whatever
				// order the predecessor set iterates in. Several instances with distinct
				// unconditional predecessors so a classification that depends on set order
				// cannot get lucky on every one of them.
				constexpr int32 NumTargets = 6;
				FUpdateDependencies Deps;
				int  TargetRunCounts[NumTargets] = {};

				FUpdateConnector Source = ExecutionManager->RegisterSyncNode("Source", true, Deps);

				FUpdateConnector Unconditional[NumTargets];
				FUpdateConnector Targets[NumTargets];
				for (int32 i = 0; i < NumTargets; ++i)
				{
					Deps.Clear();
					Unconditional[i] = ExecutionManager->RegisterFunction([](float DT)
					{
					}, Deps);

					Deps.Clear();
					Deps.RunAfter.Add(Source);
					Deps.RunAfter.Add(Unconditional[i]);
					Targets[i] = ExecutionManager->RegisterFunction([&TargetRunCounts, i](float DT)
					{
						TargetRunCounts[i]++;
					}, Deps);
				}

				ExecutionManager->Execute();

				for (int32 i = 0; i < NumTargets; ++i)
				{
					ENTITY_TEST_EQUAL(TEXT("Expecting a target with an unconditional predecessor to run unconditionally"), TargetRunCounts[i], 1);
				}

				ExecutionManager->Unregister(Source);
				for (int32 i = 0; i < NumTargets; ++i)
				{
					ExecutionManager->Unregister(Unconditional[i]);
					ExecutionManager->Unregister(Targets[i]);
				}
			});

			It("ChainedThroughGates", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> M ---(signal)---> T ---(signal)---> F, all living in separate graphs
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  FuncMOrder = 0;
				int  FuncFOrder = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);
				FUpdateConnector RelayConnector = ExecutionManager->RegisterSyncNode("SignalRelay", true, Deps);

				// The middle node relays the source's signal onward to the relay connector
				Deps.SignaledBy.Add(SourceConnector);
				Deps.Signaling.Add(RelayConnector);
				FUpdateConnector ConnectorM = ExecutionManager->RegisterFunction([&](float DT)
				{
					FuncMOrder = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.SignaledBy.Add(RelayConnector);
				FUpdateConnector ConnectorF = ExecutionManager->RegisterFunction([&](float DT)
				{
					FuncFOrder = ExecutionOrder++;
				}, Deps);

				// 1st run builds the graphs, nothing is signaled
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("FunctionM should not be executed"), FuncMOrder, 0);
				ENTITY_TEST_EQUAL(TEXT("FunctionF should not be executed"), FuncFOrder, 0);

				// The signal chains from the source through the gated middle node to the final consumer
				ExecutionManager->Signal(SourceConnector);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting functionM to be executed first"), FuncMOrder, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting functionF to be executed second"), FuncFOrder, 2);

				ExecutionManager->Unregister(ConnectorM);
				ExecutionManager->Unregister(ConnectorF);
				ExecutionManager->Unregister(SourceConnector);
				ExecutionManager->Unregister(RelayConnector);
			});

			It("DeferredToNextContinue", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> F2, F2 anchored behind a continuation in a host graph: F1 -> C1 -> F2
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);

				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				// Frame 1: a signal raised before the continue point is consumed in the same frame
				ExecutionManager->Signal(SourceConnector);
				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to consume the signal at the frame's continue"), Func2Order, 2);

				// Frame 2: no signal, the gated node is skipped by the continue
				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed without a signal"), Func2Order, 2);

				// Signal raised after this frame's continue point already ran
				ExecutionManager->Signal(SourceConnector);

				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed on the signal alone"), Func2Order, 2);

				// Frame 3: the late signal is not consumed at the frame start, only at the continue point
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed at the frame start"), Func2Order, 2);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to consume the late signal on the next frame's continue"), Func2Order, 5);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SourceConnector);
				ExecutionManager->Unregister(Continuation1);
			});

			It("KeptWhenRaisedPastTheConsumePoint", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> F2, F2 gated in a host graph: C1 -> {F2, F3}. F3 runs after F2's
				// consume point and raises the signal mid-run: the signal missed this frame's check,
				// so it must be kept and consumed at the next frame's window run.
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func2Order = 0;
				int  Func3Order = 0;
				bool bRaiseSignal = true;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);

				Deps.RunAfter.Add(Continuation1);
				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
					if (bRaiseSignal)
					{
						ExecutionManager->Signal(SourceConnector);
					}
				}, Deps);

				// Frame 1: the signal is raised from F3, after F2's consume point already ran
				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function3 should have executed and raised the signal"), Func3Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not consume a signal raised past its consume point in the same frame"), Func2Order, 0);

				// Frame 2: the kept signal is consumed at the next frame's window run
				bRaiseSignal = false;
				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to consume the kept signal at the next frame's window run"), Func2Order, 2);

				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(SourceConnector);
				ExecutionManager->Unregister(Continuation1);
			});

			It("ReSignalDuringOwnRunIsKeptForTheNextFrame", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// Signalable graph: S2 -> F3. F3 re-raises S2's signal during the graph's own run,
				// after S2's consume point: the re-signal must queue the graph again next frame.
				FUpdateDependencies Deps;
				int  Func3RunCount = 0;
				bool bRaiseSignal = true;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.RunAfter.Add(SourceConnector);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3RunCount++;
					if (bRaiseSignal)
					{
						bRaiseSignal = false;
						ExecutionManager->Signal(SourceConnector);
					}
				}, Deps);

				// Frame 1: the graph runs from the external signal; F3 re-signals mid-run
				ExecutionManager->Signal(SourceConnector);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function3 should have executed on the first signal"), Func3RunCount, 1);

				// Frame 2: the re-signal was raised past S2's consume point and must have been kept
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the re-signal to run the graph again at the next frame"), Func3RunCount, 2);

				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("DeliveredToAConsumerRegisteredTheSameFrame", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S is placed; F2 registers gated by S and is signaled in the same frame, before its
				// placement: the signal must be delivered at F2's first opportunity to run.
				FUpdateDependencies Deps;
				int  Func2RunCount = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				// Settle: place the source
				ExecutionManager->Execute();

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2RunCount++;
				}, Deps);

				// The consumer is not placed yet; the signal propagates through S and must be kept
				ExecutionManager->Signal(SourceConnector);

				ENTITY_TEST_EQUAL(TEXT("Function2 should not run before its placement"), Func2RunCount, 0);

				// Next frame places the consumer; the kept signal is consumed at its first run
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to consume the signal at its first execute"), Func2RunCount, 1);

				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("UnplacedOrderingSuccessorReceivesTheDeferredSignal", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S placed; T (signalable, RunAfter S) and C (gated by T) register mid-frame and stay
				// unplaced until the next Execute. Signal(S) must reach T like an unplaced signaling
				// target - deferred - so the drain delivers it through T to C at that Execute.
				FUpdateDependencies Deps;
				int  FuncCRunCount = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				// Settle: place the source
				ExecutionManager->Execute();

				Deps.RunAfter.Add(SourceConnector);
				FUpdateConnector Successor = ExecutionManager->RegisterSyncNode("Successor", true, Deps);

				Deps.Clear();
				Deps.SignaledBy.Add(Successor);
				FUpdateConnector ConnectorC = ExecutionManager->RegisterFunction([&](float DT)
				{
					FuncCRunCount++;
				}, Deps);

				ExecutionManager->Signal(SourceConnector);

				ENTITY_TEST_EQUAL(TEXT("Expecting the unplaced successor to see the pending signal"),
					ExecutionManager->GetSignalSerial(Successor), ExecutionManager->GetSignalSerial(SourceConnector));

				// Placement + drain: the deferred signal propagates from the successor to its consumer
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the consumer gated by the successor to run"), FuncCRunCount, 1);

				ExecutionManager->Unregister(ConnectorC);
				ExecutionManager->Unregister(Successor);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("DeferredSignalsAreDeliveredBeforeTheFirstNodeRuns", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S and A are placed, and G (RunAfter A, gated by S) registers afterwards and stays pending
				// until the next Execute places it in A's non signalable graph, which runs at step 2.
				// The signal deferred on G meanwhile must be delivered before that run,
				// so G runs at that Execute, not the next.
				FUpdateDependencies Deps;
				int  FuncGRunCount = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);
				FUpdateConnector Anchor = ExecutionManager->RegisterFunction([](float DT) {}, Deps);

				// Settle: place the source and the anchor
				ExecutionManager->Execute();

				Deps.RunAfter.Add(Anchor);
				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector ConnectorG = ExecutionManager->RegisterFunction([&FuncGRunCount](float DT)
				{
					FuncGRunCount++;
				}, Deps);

				// G is pending: the signal is deferred
				ExecutionManager->Signal(SourceConnector);

				// Placement, delivery, then step 2 runs the anchor's graph with G signaled
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the gated node placed by this Execute to consume last frame's signal now"), FuncGRunCount, 1);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the signal to be consumed once"), FuncGRunCount, 1);

				ExecutionManager->Unregister(ConnectorG);
				ExecutionManager->Unregister(Anchor);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("DeferredSignalsReachAPlacedNodeAFrameLateOnFallback", [this]()
			{
				// Fallback order: Execute delivers the deferred signals after the non signalable graphs ran,
				// so G, placed by that Execute into A's graph, consumes last frame's signal only at the next Execute.
				FScopedCVar<int32> FallbackDeliveryCVar(TEXT("EntityFrameWork.Execution.DeliverDeferredSignalsBeforeGraphs"), 0);

				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  FuncGRunCount = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);
				FUpdateConnector Anchor = ExecutionManager->RegisterFunction([](float DT) {}, Deps);
				ExecutionManager->Execute();

				Deps.RunAfter.Add(Anchor);
				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector ConnectorG = ExecutionManager->RegisterFunction([&FuncGRunCount](float DT)
				{
					FuncGRunCount++;
				}, Deps);

				ExecutionManager->Signal(SourceConnector);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the delivery after the graphs to leave the placed gated node unrun this Execute"), FuncGRunCount, 0);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the gated node to consume the signal at the next Execute"), FuncGRunCount, 1);

				ExecutionManager->Unregister(ConnectorG);
				ExecutionManager->Unregister(Anchor);
				ExecutionManager->Unregister(SourceConnector);
			});
		});

		Describe("SignalSerials", [this]()
		{
			It("BumpsOnEverySignalIncludingRepeats", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// The serial must move on EVERY Signal(S) - a repeat on an already-signaled node
				// included - so pollers can tell a new signal from one they already processed
				// (the pending signaled state looks the same for both until the consume).
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				// Settle: place the source
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting a zero serial before any signal"), ExecutionManager->GetSignalSerial(SourceConnector), uint64(0));

				ExecutionManager->Signal(SourceConnector);
				const uint64 FirstSerial = ExecutionManager->GetSignalSerial(SourceConnector);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting a non-zero serial after the first signal"), FirstSerial, uint64(0));
				ENTITY_TEST_EQUAL(TEXT("Expecting a never-processed poller to need an update"), ExecutionManager->NeedsUpdate(SourceConnector), true);

				ExecutionManager->Signal(SourceConnector);
				const uint64 RepeatSerial = ExecutionManager->GetSignalSerial(SourceConnector);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the serial to move on a repeat signal while still signaled"), RepeatSerial, FirstSerial);
				ENTITY_TEST_EQUAL(TEXT("Expecting a poller that processed the first signal to need an update again"),
					ExecutionManager->NeedsUpdate(SourceConnector, FirstSerial), true);

				ExecutionManager->Unregister(SourceConnector);
			});

			It("PropagatedSerialRefreshesOnRepeatSignals", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> F2: delivery must restamp the whole subtree on every event, so
				// a poller on the gated node also observes repeat signals raised while its own
				// signaled bit was already set.
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT) {}, Deps);

				// Settle: place both nodes
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting a zero serial on the gated node before any signal"), ExecutionManager->GetSignalSerial(Connector2), uint64(0));

				ExecutionManager->Signal(SourceConnector);
				const uint64 FirstSerial = ExecutionManager->GetSignalSerial(Connector2);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the propagated signal to stamp the gated node"), FirstSerial, uint64(0));

				ExecutionManager->Signal(SourceConnector);
				const uint64 RepeatSerial = ExecutionManager->GetSignalSerial(Connector2);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting a repeat source signal to restamp the already-signaled gated node"), RepeatSerial, FirstSerial);

				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("SerialSurvivesTheConsumingExecute", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// Serials are never consumed: after the run the serial still names the last
				// processed event, so a serial-comparing poller does not recompute again where a
				// level-triggered signaled check would have.
				FUpdateDependencies Deps;
				int Func2RunCount = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2RunCount++;
				}, Deps);

				// Settle: place both nodes
				ExecutionManager->Execute();

				ExecutionManager->Signal(SourceConnector);
				const uint64 SignaledSerial = ExecutionManager->GetSignalSerial(SourceConnector);

				// The consuming run clears the pending state but must not touch the serial
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the gated function to have consumed the signal"), Func2RunCount, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the serial to survive the consuming execute"), ExecutionManager->GetSignalSerial(SourceConnector), SignaledSerial);

				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("StampsWhileDeferred", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// Signals raised before the node is placed sit in the deferred list; the serial
				// must move on each of them too, and the drain's re-delivery may only move it
				// forward (it counts as its own event).
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				ExecutionManager->Signal(SourceConnector);
				const uint64 FirstSerial = ExecutionManager->GetSignalSerial(SourceConnector);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the deferred signal to stamp the unplaced node"), FirstSerial, uint64(0));

				ExecutionManager->Signal(SourceConnector);
				const uint64 RepeatSerial = ExecutionManager->GetSignalSerial(SourceConnector);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting a repeat deferred signal to restamp the unplaced node"), RepeatSerial, FirstSerial);

				// Build + drain: the kept signal is delivered at placement
				ExecutionManager->Execute();

				ENTITY_TEST_LARGER_THAN_OR_EQUAL(TEXT("Expecting the drain delivery to keep the serial monotonic"),
					ExecutionManager->GetSignalSerial(SourceConnector), RepeatSerial);

				ExecutionManager->Unregister(SourceConnector);
			});

			It("InheritsPendingUpstreamSerialBeforePlacement", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> F2 with NO Execute in between: everything stays unplaced and
				// the signal sits in the deferred list, so no stamp has propagated. The gated node
				// must still observe the pending upstream serial through the dependency walk,
				// not just read its own unstamped serial.
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT) {}, Deps);

				ENTITY_TEST_EQUAL(TEXT("Expecting a zero serial before any signal"), ExecutionManager->GetSignalSerial(Connector2), uint64(0));

				ExecutionManager->Signal(SourceConnector);
				const uint64 InheritedSerial = ExecutionManager->GetSignalSerial(Connector2);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the gated node to inherit the pending deferred serial before placement"), InheritedSerial, uint64(0));
				ENTITY_TEST_EQUAL(TEXT("Expecting the inherited serial to match the pending source's"), InheritedSerial, ExecutionManager->GetSignalSerial(SourceConnector));

				// Placement + drain delivers the signal; the serial may only move forward
				ExecutionManager->Execute();

				ENTITY_TEST_LARGER_THAN_OR_EQUAL(TEXT("Expecting delivery to keep the serial monotonic"), ExecutionManager->GetSignalSerial(Connector2), InheritedSerial);

				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("InheritsPendingSerialThroughAChain", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> F2 ---> F3 (RunAfter), all unplaced: the pending serial must
				// be inherited transitively through the chain.
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT) {}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT) {}, Deps);

				ExecutionManager->Signal(SourceConnector);

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the chained node to inherit the pending serial transitively"), ExecutionManager->GetSignalSerial(Connector3), uint64(0));

				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("SourceUnregistrationLeavesAnUpdatePending", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> F2: NeedsUpdate answers both trigger classes - a signal
				// event newer than the poller's captured serial, and the loss of signal gating
				// when a dependency unregisters, which moves no serial. The strip lands at the
				// next Execute's pending-removal flush, where the ungated node also free-runs.
				FUpdateDependencies Deps;
				int Func2RunCount = 0;

				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2RunCount++;
				}, Deps);

				uint64 LastSerial = ExecutionManager->GetSignalSerial(Connector2);

				ENTITY_TEST_EQUAL(TEXT("Expecting no pending update while gated and unsignaled"), ExecutionManager->NeedsUpdate(Connector2, LastSerial), false);

				ExecutionManager->Signal(SourceConnector);

				ENTITY_TEST_EQUAL(TEXT("Expecting a pending update after a signal"), ExecutionManager->NeedsUpdate(Connector2, LastSerial), true);

				// Process it: capture the serial the way a poller would
				LastSerial = ExecutionManager->GetSignalSerial(Connector2);

				ENTITY_TEST_EQUAL(TEXT("Expecting no pending update once the serial is consumed"), ExecutionManager->NeedsUpdate(Connector2, LastSerial), false);

				ExecutionManager->Unregister(SourceConnector);

				// The strip lands at the flush: the ungated node free-runs, and the gating loss
				// keeps the update pending with no serial movement
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting a pending update once the node lost its signal gating"), ExecutionManager->NeedsUpdate(Connector2, LastSerial), true);
				ENTITY_TEST_EQUAL(TEXT("Expecting the ungated node to free-run without a signal"), Func2RunCount, 1);

				ExecutionManager->Unregister(Connector2);

				ENTITY_TEST_EQUAL(TEXT("Expecting no pending update on a disconnected connector"), ExecutionManager->NeedsUpdate(Connector2, LastSerial), false);
			});

			It("InheritsTheNewestOfSeveralPendingSources", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// F3 gated by two unplaced sources A and B, nothing executed: a poller that captured
				// the serial after Signal(A) must see Signal(B) as a new event whichever source the
				// walk visits first - the walk reports the newest pending serial, not the first found
				FUpdateDependencies Deps;
				FUpdateConnector SourceA = ExecutionManager->RegisterSyncNode("SourceA", true, Deps);
				FUpdateConnector SourceB = ExecutionManager->RegisterSyncNode("SourceB", true, Deps);

				Deps.SignaledBy.Add(SourceA);
				Deps.SignaledBy.Add(SourceB);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT) {}, Deps);

				ExecutionManager->Signal(SourceA);
				const uint64 CapturedSerial = ExecutionManager->GetSignalSerial(Connector3);

				ENTITY_TEST_EQUAL(TEXT("Expecting the capture to reflect the pending signal on A"), CapturedSerial, ExecutionManager->GetSignalSerial(SourceA));
				ENTITY_TEST_EQUAL(TEXT("Expecting no update right after the capture"), ExecutionManager->NeedsUpdate(Connector3, CapturedSerial), false);

				ExecutionManager->Signal(SourceB);

				ENTITY_TEST_EQUAL(TEXT("Expecting the newest pending source serial to be inherited"),
					ExecutionManager->GetSignalSerial(Connector3), ExecutionManager->GetSignalSerial(SourceB));
				ENTITY_TEST_EQUAL(TEXT("Expecting a newer signal on the sibling source to need an update"), ExecutionManager->NeedsUpdate(Connector3, CapturedSerial), true);

				uint64 ReportedSerial = 0;
				ExecutionManager->NeedsUpdate(Connector3, CapturedSerial, &ReportedSerial);
				ENTITY_TEST_EQUAL(TEXT("Expecting NeedsUpdate to report the serial it compared"), ReportedSerial, ExecutionManager->GetSignalSerial(Connector3));

				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(SourceB);
				ExecutionManager->Unregister(SourceA);
			});

			It("InheritsANewerUpstreamSerialOverItsOwnDeferredSignal", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// S ---(signal)---> F2, both unplaced: F2 carries its own deferred signal AND a newer
				// signal is pending upstream on S - the newer one must win over F2's own stamp
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT) {}, Deps);

				ExecutionManager->Signal(SourceConnector);
				ExecutionManager->Signal(Connector2);
				const uint64 CapturedSerial = ExecutionManager->GetSignalSerial(Connector2);

				ENTITY_TEST_EQUAL(TEXT("Expecting no update right after the capture"), ExecutionManager->NeedsUpdate(Connector2, CapturedSerial), false);

				ExecutionManager->Signal(SourceConnector);

				ENTITY_TEST_EQUAL(TEXT("Expecting the newer upstream serial to win over the node's own deferred stamp"),
					ExecutionManager->GetSignalSerial(Connector2), ExecutionManager->GetSignalSerial(SourceConnector));
				ENTITY_TEST_EQUAL(TEXT("Expecting the newer upstream signal to need an update"), ExecutionManager->NeedsUpdate(Connector2, CapturedSerial), true);

				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("PendingRegistrationInsideExecuteIsNotAGatingLoss", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// A node registered from inside a running node has its dependencies wired only at the next
				// Execute's drain: until then it is neither gated nor un-gated, and a poller must not read
				// that limbo as a lost gating (a full refresh on every poll)
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);
				FUpdateConnector GatedConnector;
				bool bRegistered = false;
				bool bPolled = false;
				bool bPolledNeedsUpdate = true;

				FUpdateConnector RegistrarConnector = ExecutionManager->RegisterFunction([&](float DT)
				{
					if (!bRegistered)
					{
						bRegistered = true;
						FUpdateDependencies GatedDeps;
						GatedDeps.SignaledBy.Add(SourceConnector);
						GatedConnector = ExecutionManager->RegisterFunction([](float DT) {}, GatedDeps);
					}
				}, Deps);

				// Runs after the registrar in the same Execute, while the registration is still pending
				Deps.RunAfter.Add(RegistrarConnector);
				FUpdateConnector PollerConnector = ExecutionManager->RegisterFunction([&](float DT)
				{
					if (bRegistered && !bPolled)
					{
						bPolled = true;
						bPolledNeedsUpdate = ExecutionManager->NeedsUpdate(GatedConnector);
					}
				}, Deps);

				// The registrar registers the gated node mid-run and the poller reads it while it is pending
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the poller to have read the pending registration"), bPolled, true);
				ENTITY_TEST_EQUAL(TEXT("Expecting a pending registration to need no update"), bPolledNeedsUpdate, false);
				ENTITY_TEST_EQUAL(TEXT("Expecting a registration still pending after the Execute to need no update"), ExecutionManager->NeedsUpdate(GatedConnector), false);

				// The next Execute's drain wires and places the gated node
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting the placed gated node to need no update"), ExecutionManager->NeedsUpdate(GatedConnector), false);

				ExecutionManager->Signal(SourceConnector);

				ENTITY_TEST_EQUAL(TEXT("Expecting the placed gated node to need an update once signaled"), ExecutionManager->NeedsUpdate(GatedConnector), true);

				ExecutionManager->Unregister(GatedConnector);
				ExecutionManager->Unregister(PollerConnector);
				ExecutionManager->Unregister(RegistrarConnector);
				ExecutionManager->Unregister(SourceConnector);
			});

			It("DisconnectedConnectorReadsZero", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);
				ExecutionManager->Execute();
				ExecutionManager->Signal(SourceConnector);
				ExecutionManager->Unregister(SourceConnector);

				ENTITY_TEST_EQUAL(TEXT("Expecting a zero serial on a disconnected connector"), ExecutionManager->GetSignalSerial(SourceConnector), uint64(0));
			});

			It("ContinueDoesNotRestampADeferredSignal", [this]()
			{
#if DO_CHECK
				// This Continue runs with a deferred signal pending, the case ValidateDeferredSignalsInContinue checks.
				FScopedCVar<int32> ValidateInContinueCVar(TEXT("EntityFrameWork.Execution.ValidateDeferredSignalsInContinue"), 1);
#endif // DO_CHECK

				EXECUTION_MANAGER_TEST_HARNESS
				// S is placed and a root continuation is suspended by a settling Execute,
				// then G (gated by S) registers and stays pending.
				// Nothing is placed between two Executes, so a Continue has no deferred signal to deliver
				// and must leave G's stamp alone: a deferred signal stamps the serial at raise and at delivery,
				// never per Continue (see NeedsUpdate).
				FUpdateDependencies Deps;
				FUpdateConnector SourceConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				ExecutionManager->Execute();

				Deps.SignaledBy.Add(SourceConnector);
				FUpdateConnector ConnectorG = ExecutionManager->RegisterFunction([](float DT) {}, Deps);

				ExecutionManager->Signal(SourceConnector);
				const uint64 DeferredSerial = ExecutionManager->GetSignalSerial(ConnectorG);
				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the deferred signal to stamp the pending node"), DeferredSerial, uint64(0));

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting a Continue to leave a deferred signal's serial untouched"), ExecutionManager->GetSignalSerial(ConnectorG), DeferredSerial);

				ExecutionManager->Unregister(ConnectorG);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(SourceConnector);
			});
		});

		Describe("OutOfGraphSignalable", [this]()
		{
			It("Taken", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// sync -> 2
				//
				// 1

				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalableSync", true, Deps);

				Deps.RunAfter.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func2Order = ExecutionOrder++;
					}, Deps);

				Deps.Clear();
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
					{
						ExecutionManager->Signal(SyncConnector);
						Func1Order = ExecutionOrder++;
					}, Deps);

				//@todo-ec: Decides if the adjoint graph formed by SyncConnector->Connector2 is automatically run a the
				//end of the execution or if we automatically drain all ready graphs
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SyncConnector);
			});

			It("NotTaken", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// sync -> 2
				//
				// 1

				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalableSync", true, Deps);

				Deps.RunAfter.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func2Order = ExecutionOrder++;
					}, Deps);

				Deps.Clear();
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
					{
						//ExecutionManager->Signal(SyncConnector);
						Func1Order = ExecutionOrder++;
					}, Deps);


				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to not be executed"), Func2Order, 0);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(SyncConnector);
			});

			It("Partial", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				//				   sync4 -> 3
				//       				    ^
				// sync1 -> 2 ---> sync3 ---|
				//			^
				// sync2 ---|
				//
				// 1


				//				   LocalC --> 3 -> GlobalC
				//       				      ^
				// LocalA  -> 2 -> GlobalA ---|
				//			  ^
				// GlobalB ---|
				//
				// 1

				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				FUpdateConnector SyncConnector1 = ExecutionManager->RegisterSyncNode("Sync1", true, Deps);
				FUpdateConnector SyncConnector2 = ExecutionManager->RegisterSyncNode("Sync2", true, Deps);
				FUpdateConnector SyncConnector3 = ExecutionManager->RegisterSyncNode("Sync3", true, Deps);
				FUpdateConnector SyncConnector4 = ExecutionManager->RegisterSyncNode("Sync4", true, Deps);

				Deps.RunAfter.Add(SyncConnector1);
				Deps.RunAfter.Add(SyncConnector2);
				Deps.RunBefore.Add(SyncConnector3);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func2Order = ExecutionOrder++;
					}, Deps);
				Deps.Clear();

				Deps.RunAfter.Add(SyncConnector3);
				Deps.RunAfter.Add(SyncConnector4);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func3Order = ExecutionOrder++;
					}, Deps);
				Deps.Clear();

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
					{
						ExecutionManager->Signal(SyncConnector1);
						Func1Order = ExecutionOrder++;
					}, Deps);

				//@todo-ec: Decides if the adjoint graph formed by SyncConnector->Connector2 is automatically run a the
				//end of the execution or if we automatically drain all ready graphs
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3nd"), Func3Order, 3);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(SyncConnector1);
				ExecutionManager->Unregister(SyncConnector2);
				ExecutionManager->Unregister(SyncConnector3);
				ExecutionManager->Unregister(SyncConnector4);
			});
		});

		Describe("PostRegistrationChanges", [this]()
		{
			It("RunAfter", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector Connector = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->RunAfter(Connector, Connector2);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 1st"), Func2Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 2nd"), Func1Order, 2);

				ExecutionManager->Unregister(Connector);
				ExecutionManager->Unregister(Connector2);
			});

			It("RunAfterAlreadyInGraph", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector Connector = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func1Order = ExecutionOrder++;
					}, Deps);

				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func2Order = ExecutionOrder++;
					}, Deps);

				ExecutionManager->Execute();

				ExecutionOrder = 1;
				Func1Order = 0;
				Func2Order = 0;

				ExecutionManager->RunAfter(Connector, Connector2);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 1st"), Func2Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 2nd"), Func1Order, 2);

				ExecutionManager->Unregister(Connector);
				ExecutionManager->Unregister(Connector2);
			});

			It("DuplicateRunAfter", [this]()
				{
					EXECUTION_MANAGER_TEST_HARNESS
					FUpdateDependencies Deps;\
					int  ExecutionOrder = 1;
					int  Func1Order = 0;
					int  Func2Order = 0;

					FUpdateConnector Connector = ExecutionManager->RegisterFunction([&](float DT)
						{
							Func1Order = ExecutionOrder++;
						}, Deps);


					Deps.RunBefore.Add(Connector);
					FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
						{
							Func2Order = ExecutionOrder++;
						}, Deps);
					
					ExecutionManager->RunAfter(Connector, Connector2);
					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 1st"), Func2Order, 1);
					ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 2nd"), Func1Order, 2);

					ExecutionManager->Unregister(Connector);

					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed"), Func2Order, 3);
					ENTITY_TEST_EQUAL(TEXT("Expecting function1 to not be executed"), Func1Order, 2);

					ExecutionManager->Unregister(Connector2);
				});

			It("SignalSerialOnUnbuiltGraph", [this]()
				{
					EXECUTION_MANAGER_TEST_HARNESS
					// sync ---> 2
					FUpdateDependencies Deps;
					int  ExecutionOrder = 1;
					int  Func1Order = 0;
					
					FUpdateConnector SyncC = ExecutionManager->RegisterSyncNode(FName("Sync"), true, FUpdateDependencies());

					Deps.RunAfter.Add(SyncC);
					FUpdateConnector Connector = ExecutionManager->RegisterFunction([&](float DT)
						{
							Func1Order = ExecutionOrder++;
						}, Deps);
								
					uint64 SyncSerial = ExecutionManager->GetSignalSerial(SyncC);
					uint64 ConnectorSerial = ExecutionManager->GetSignalSerial(Connector);

					ENTITY_TEST_EQUAL(TEXT("Expecting SyncC not to be signaled"), SyncSerial, uint64(0));
					ENTITY_TEST_EQUAL(TEXT("Expecting Connector not to be signaled"), ConnectorSerial, uint64(0));

					ExecutionManager->Signal(SyncC);
					SyncSerial = ExecutionManager->GetSignalSerial(SyncC);
					ConnectorSerial = ExecutionManager->GetSignalSerial(Connector);

					ENTITY_TEST_NOT_EQUAL(TEXT("Expecting SyncC to be signaled"), SyncSerial, uint64(0));
					ENTITY_TEST_NOT_EQUAL(TEXT("Expecting Connector to be signaled through its unbuilt dependency"), ConnectorSerial, uint64(0));

					ExecutionManager->Execute();

					// Built and consumed: a new signal must move both serials again
					SyncSerial = ExecutionManager->GetSignalSerial(SyncC);
					ConnectorSerial = ExecutionManager->GetSignalSerial(Connector);
					ExecutionManager->Signal(SyncC);

					ENTITY_TEST_NOT_EQUAL(TEXT("Expecting SyncC to be signaled again"), ExecutionManager->GetSignalSerial(SyncC), SyncSerial);
					ENTITY_TEST_NOT_EQUAL(TEXT("Expecting Connector to be signaled again"), ExecutionManager->GetSignalSerial(Connector), ConnectorSerial);

					ExecutionManager->Unregister(SyncC);
					ExecutionManager->Unregister(Connector);

				});

			It("GainedSignalSourceGatesAPlacedTarget", [this]()
				{
					// The reclassification gap only exists on the incremental insert path: the
					// legacy path dirties every subgraph on any registration, and the resulting
					// full rebuild reclassifies the target as a side effect. bIncrementalInsert is
					// set from the cvar at manager construction, so set it before the harness.
					FScopedCVar<int32> IncrementalInsertsCVar(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts"), 1);

					EXECUTION_MANAGER_TEST_HARNESS
					// K -> T live in their own graph, away from the root graph: a newly registered
					// signal source stages alone, and the staging sweep dirties (and thereby
					// reclassifies) the root graph, which would hide the transition for a
					// root-graph target. A source registering with Signaling={T} must gate the
					// already-placed T immediately: from then on T only runs when signaled.
					FUpdateDependencies Deps;
					int  FuncKRunCount = 0;
					int  TargetRunCount = 0;

					FUpdateConnector ConnectorK = ExecutionManager->RegisterFunction([&](float DT)
						{
							FuncKRunCount++;
						}, Deps);

					Deps.RunAfter.Add(ConnectorK);
					FUpdateConnector Target = ExecutionManager->RegisterFunction([&](float DT)
						{
							TargetRunCount++;
						}, Deps);

					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting the target to run unconditionally before it has a signal source"), TargetRunCount, 1);

					Deps.Clear();
					Deps.Signaling.Add(Target);
					FUpdateConnector Source = ExecutionManager->RegisterSyncNode("Source", true, Deps);

					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting the target's graph to keep running for its other nodes"), FuncKRunCount, 2);
					ENTITY_TEST_EQUAL(TEXT("Expecting the target to be signal gated as soon as it gains a signal source"), TargetRunCount, 1);

					ExecutionManager->Signal(Source);
					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL(TEXT("Expecting the gated target to run when its source is signaled"), TargetRunCount, 2);

					ExecutionManager->Unregister(ConnectorK);
					ExecutionManager->Unregister(Target);
					ExecutionManager->Unregister(Source);
				});
		});

		Describe("ChangesDuringExecution", [this]()
		{
			It("RegistrationWithDependencies", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// 1 -> 2
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				FUpdateConnector Connector3;

				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Deps.Clear();
					Deps.RunAfter.Add(Connector2);
					Connector3 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func3Order = ExecutionOrder++;
					}, Deps);

					Func2Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to not be executed"), Func3Order, 0);

				// Graph is now...
				// 1 -> 2 -> 3

				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3rd"), Func3Order, 5);


				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
			});

			It("RegistrationWithDependenciesAndUnregistrationOnPendingRegister", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// 1 -> 2
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				FUpdateConnector Connector3;

				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Deps.Clear();
					Deps.RunAfter.Add(Connector2);
					Connector3 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func3Order = ExecutionOrder++;
					}, Deps);

					Func2Order = ExecutionOrder++;
				}, Deps);

				// Add a continuation to prevent ExecutionManager from thinking all graphs are ran and that it can execute the pending ops in the Execute() call
				Deps.Clear();
				Deps.RunAfter.Add(Connector2);
				FUpdateConnector Continuation = ExecutionManager->RegisterContinuation(FName("Continuation"), Deps);

				// 1 -> 2 -> C

				ExecutionManager->Execute();

				// 1 -> 2 +--> C
				//        |--> 3
				
				// continue to null out the suspended node in the execution graph (to ensure unregister goes in the suspended ops, because it has a pending register not because we have suspended graphs)
				ExecutionManager->Continue(Continuation);
				ExecutionManager->Unregister(Connector3);

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to not be executed"), Func3Order, 0);


				// Graph is now...
				// 1 -> 2 -> C

				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation);

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to not be executed"), Func3Order, 0);


				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Continuation);
			});

			It("RegistrationWithDependenciesObjectNode", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;
				int	 Func4Order = 0;

				// 1 -> 2
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				FUpdateConnector Connector3;

				Obj->Lambda = [&Func3Order, &ExecutionOrder]()
				{
					Func3Order = ExecutionOrder++;
				};

				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					if (Func2Order == 0)
					{
						Deps.Clear();
						Deps.RunAfter.Add(Connector2);
						Connector3 = ExecutionManager->RegisterObject(Obj,  &UExecTestObject::Update, Deps);
					}

					Func2Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to not be executed"), Func3Order, 0);

				// Graph is now...
				// 1 -> 2 -> 3

				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3rd"), Func3Order, 5);


				Obj2->Lambda = [&Func4Order, &ExecutionOrder]()
				{
					Func4Order = ExecutionOrder++;
				};

				Deps.Clear();
				Deps.RunAfter.Add(Connector2);
				FUpdateConnector Connector4;
				Connector4 = ExecutionManager->RegisterObject(Obj2,  &UExecTestObject::Update, Deps);

				// Graph is now...
				// 1 -> 2 +-> 3
				//		  |
				//		  |-> 4

				// This assertion is only valid until we change the internal behavior of the ExecutionManager, but it's important for now
				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting connector3 and connetor4 to have different nodes"), FExecutionTestUtils::GetNodeFromConnector(Connector3), FExecutionTestUtils::GetNodeFromConnector(Connector4));

				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 6);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 7);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3rd"), Func3Order, 8);
				ENTITY_TEST_EQUAL(TEXT("Expecting function4 to be executed 4th"), Func4Order, 9);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector4);
			});

			It("DependenciesOnUnfinishedObjectNode", [this]()
				{
					EXECUTION_MANAGER_TEST_HARNESS
					FUpdateDependencies Deps;
					int  ExecutionOrder = 1;
					int  Func1Order = 0;
					int  Func2Order = 0;
					int  Func3Order = 0;
					int	 Func4Order = 0;

					// 1 -> 2 -> Cont1
					FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
						{
							Func1Order = ExecutionOrder++;
						}, Deps);

					FUpdateConnector Connector3;

					FUpdateConnector Continuation = ExecutionManager->RegisterContinuation("Cont1", Deps);

					Obj->Lambda = [&Func3Order, &ExecutionOrder]()
						{
							Func3Order = ExecutionOrder++;
						};					

					FUpdateConnector Connector4;

					Deps.RunAfter.Add(Connector1);
					Deps.RunBefore.Add(Continuation);
					FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
						{
							if (Func2Order == 0)
							{
								Deps.Clear();
								Deps.RunAfter.Add(Connector2);
								Deps.RunBefore.Add(Continuation);
								Connector3 = ExecutionManager->RegisterObject(Obj, &UExecTestObject::Update, Deps);
							}
						
							Func2Order = ExecutionOrder++;
						}, Deps);					

					ExecutionManager->Execute();

					Deps.Clear();
					Deps.RunAfter.Add(Connector3);
					Connector4 = ExecutionManager->RegisterFunction([&](float DT)
						{
							Func4Order = ExecutionOrder++;
						}, Deps);

					ExecutionManager->Continue(Continuation);

					ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
					ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
					ENTITY_TEST_EQUAL(TEXT("Expecting function3 to not be executed"), Func3Order, 0);
					ENTITY_TEST_EQUAL(TEXT("Expecting function4 to not be executed"), Func3Order, 0);


					// Graph is now...
					// 1 -> 2 -> 3 -> Continuation
					//			   |
					//			   -> 4

					ExecutionManager->Execute();
					ExecutionManager->Continue(Continuation);
					ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 3);
					ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 4);
					ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3rd"), Func3Order, 5);
					ENTITY_TEST_EQUAL(TEXT("Expecting function4 to be executed 4th"), Func4Order, 6);
					
					ExecutionManager->Unregister(Connector1);
					ExecutionManager->Unregister(Connector2);
					ExecutionManager->Unregister(Connector3);
					ExecutionManager->Unregister(Connector4);
					ExecutionManager->Unregister(Continuation);
				});

			It("SelfUnregistration", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// 1 -> 2 -> 3

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func1Order = ExecutionOrder++;
					}, Deps);


				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
					{
						ExecutionManager->Unregister(Connector2);
						Func2Order = ExecutionOrder++;
					}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
					{
						Func3Order = ExecutionOrder++;
					}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3rd"), Func3Order, 3);

				// Graph is now...
				// 1 -> 3

				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to not be executed"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 2nd"), Func3Order, 5);


				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
			});

			It("SelfOrderChange", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// 1 -> 2
				//	 -> 3

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector3;
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					ExecutionManager->RunAfter(Connector2, Connector3);
					Func2Order = ExecutionOrder++;
				}, Deps);

				Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3rd"), Func3Order, 3);

				// Graph is now...
				// 1 -> 3 -> 2

				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 2nd"), Func3Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 6);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
			});

			It("OtherUnregistration", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// 1 -> 2 -> 3

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector3;
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					ExecutionManager->Unregister(Connector3);
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector2);
				Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be not be executed"), Func3Order, 0);

				// Graph is now...
				// 1 -> 2

				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to not execute"), Func3Order, 0);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
			});

			It("UnregisterWhenSignaledBeforeExecute", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// sync -> 2
				//
				// 1

				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalableSync", true, Deps);

				Deps.RunAfter.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Signal(SyncConnector);
				ExecutionManager->Unregister(SyncConnector);
				ExecutionManager->Execute();

				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting function1 to be executed"), Func1Order, 0);
				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting function2 to be executed"), Func2Order, 0);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);

			});

			It("UnregisterWhenSignaledWhileExecuting", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// sync -> 2
				//
				// 1

				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalableSync", true, Deps);

				Deps.RunAfter.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					ExecutionManager->Signal(SyncConnector);
					ExecutionManager->Unregister(Connector2);

					Func1Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to not be executed"), Func2Order, 0);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(SyncConnector);
			});

			It("UnregistrationBeforeAContinuation", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// Continuation1 -> Func1
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				
				
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				
				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Function1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);


				// 1st run is normal
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ExecutionManager->Continue(Continuation1);
				ENTITY_TEST_EQUAL(TEXT("Function1 should have run"), Func1Order, 1);

				Func1Order = 0;

				// 2nd run we unregister while the continuation is pending
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ExecutionManager->Unregister(Function1);
				ExecutionManager->Continue(Continuation1);
				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);	

				ExecutionManager->Unregister(Continuation1);				
			});

			It("MidFrameSignalIsDeliveredAtTheNextExecute", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// A node registered and signaled from a running node is placed by the next Execute's drain,
				// and its signal is delivered at that Execute's step 1, not before.
				int FRuns = 0;
				FUpdateConnector ConnectorG;
				FUpdateConnector ConnectorF;
				FUpdateConnector Registrar = ExecutionManager->RegisterFunction([&](float DT)
					{
						if (!ConnectorG.IsConnected())
						{
							// G is ordered into the registrar's own graph and F is gated by G
							FUpdateDependencies GDeps;
							GDeps.RunAfter.Add(Registrar);
							ConnectorG = ExecutionManager->RegisterSyncNode("G", true, GDeps);
							FUpdateDependencies FDeps;
							FDeps.SignaledBy.Add(ConnectorG);
							ConnectorF = ExecutionManager->RegisterFunction([&FRuns](float DT) { FRuns++; }, FDeps);
							ExecutionManager->Signal(ConnectorG);
						}
					}, FUpdateDependencies());

				// G and F are registered and G is signaled mid-frame
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting G to be registered by the registrar run"), ConnectorG.IsConnected(), true);
				ENTITY_TEST_EQUAL(TEXT("Expecting F not to run before the signal is delivered"), FRuns, 0);

				// The next Execute places G and F at its drain and delivers the signal at step 1, which reaches F
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting F to run once at the next Execute"), FRuns, 1);

				ExecutionManager->Unregister(ConnectorF);
				ExecutionManager->Unregister(ConnectorG);
				ExecutionManager->Unregister(Registrar);
			});

			It("UnregistrationOfASignaledNodeBeforeAContinuation", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				
				// Continuation1 -> Sync
				// SyncFunc -> Func1
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				
				
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);

				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Sync = ExecutionManager->RegisterSyncNode("Sync", true, Deps);
				
				Deps.Clear();
				FUpdateConnector SyncFunc = ExecutionManager->RegisterSyncNode("SyncFunc", true, Deps);
				
				Deps.Clear();
				Deps.RunAfter.Add(SyncFunc);
				FUpdateConnector Function1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);


				// 1st run is normal
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ExecutionManager->Signal(SyncFunc);
				ExecutionManager->Continue(Continuation1);
				ENTITY_TEST_EQUAL(TEXT("Function1 should be executed"), Func1Order, 1);

				// 2nd run we unregister while the continuation is pending
				Func1Order = 0;
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ExecutionManager->Signal(SyncFunc);
				ExecutionManager->Unregister(Function1);
				ExecutionManager->Continue(Continuation1);
				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);	

				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(SyncFunc);
				ExecutionManager->Unregister(Sync);
			});

		
		});

		Describe("UpdateIntervals", [this]()
		{
			It("OnFunction", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;

				FUpdateConnector Connector = ExecutionManager->RegisterFunction([&](float DT)
				{

					Func1Order = ExecutionOrder++;
				}, Deps);

				//@todo-ec: finish test

				ExecutionManager->Unregister(Connector);
			});
		});

		Describe("InvalidOperations", [this]()
		{
			It("FullCycle", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// 1 -> 2 -> 3 -> 1
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector2);
				Deps.RunBefore.Add(Connector1);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				AddExpectedError(TEXT("Cycle detected in Updates"));
				ExecutionManager->Execute();

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
			});

			It("SubCycle", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func0Order = 0;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				//      <-----cycle---->
				// 0 -> 1 -> 2 -> 3 -> 1
				FUpdateConnector Connector0 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func0Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector0);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector2);
				Deps.RunBefore.Add(Connector1);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				AddExpectedError(TEXT("Cycle detected in Updates"));
				ExecutionManager->Execute();

				ExecutionManager->Unregister(Connector0);
				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);

			});

			It("CycleOnPostModification", [this]()
			{
			});
		});

		Describe("Continuation", [this]()
		{
			It("SimpleSequence", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// F1 -> C1 -> F2 -> C2 -> F3
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);

				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3rd"), Func3Order, 3);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
			});

			It("ParallelSequence", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// F1 -> C1 ->  F2  -> C2 ->  F3
				//     ^    |        ^    |
				// F11-+    +-> F21 -+    +-> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_TRUE(TEXT("Expecting function1 to be executed 1st or second"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Expecting function11 to be executed 2nd"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_TRUE(TEXT("Expecting function2 to be executed 3rd or 4th"), Func2Order == 3 || Func2Order == 4);
				ENTITY_TEST_TRUE(TEXT("Expecting function21 to be executed 3rd or 4th"), Func21Order == 3 || Func21Order == 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function2 should not have run again"), Func2Order == 3 || Func2Order == 4);
				ENTITY_TEST_TRUE(TEXT("Function21 should not have run again"), Func21Order == 3 || Func21Order == 4);
				ENTITY_TEST_TRUE(TEXT("Expecting function3 to be executed 5th or 6th"), Func3Order == 5 || Func3Order == 6);
				ENTITY_TEST_TRUE(TEXT("Expecting function3 to be executed 5th or 6th"), Func31Order == 5 || Func31Order == 6);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
			});

			It("FullParallelSequence", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// F1  -> C1  -> F2  -> C2  -> F3
				//
				// F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation11);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_TRUE(TEXT("Expecting function1 to be executed 1st or 2nd"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Expecting function11 to be executed 1st or 2nd"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 4th"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 5th"), Func31Order, 5);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 6th"), Func3Order, 6);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not have run again"), Func31Order, 5);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("FullParallelSequence2", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// F1  -> C1  -> F2  -> C2  -> F3
				//
				// F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation11);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);


				ExecutionManager->Execute();

				ENTITY_TEST_TRUE(TEXT("Expecting function1 to be executed 1st or 2nd"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Expecting function11 to be executed 1st or 2nd"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 4th"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 5th"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 6th"), Func31Order, 6);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("SimpleSequenceWithSignalable", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// F1 -> C1 -> F2 -> C2 -> F3
				//  |           |           |
				//  V           |           |
				// S1 -> F11    V           |
				//             S2 -> F21    V
				//                         S3 -> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);

				FUpdateConnector Sync1 = ExecutionManager->RegisterSyncNode( TEXT("Sync1"), /*bSignalable*/true, Deps);
				FUpdateConnector Sync2 = ExecutionManager->RegisterSyncNode(TEXT("Sync2"), /*bSignalable*/true, Deps);
				FUpdateConnector Sync3 = ExecutionManager->RegisterSyncNode(TEXT("Sync3"), /*bSignalable*/true, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
					ExecutionManager->Signal(Sync1);
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Sync1);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
					ExecutionManager->Signal(Sync2);
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Sync2);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
					ExecutionManager->Signal(Sync3);
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Sync3);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function11 to be executed 2nd"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 4th"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 5th"), Func3Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 6th"), Func31Order, 6);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Sync1);
				ExecutionManager->Unregister(Sync2);
				ExecutionManager->Unregister(Sync3);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
			});

			It("ParallelSignalableSequence", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// F1  -> C1  -> F2  -> C2  -> F3
				//  |
				//	V
				// S1 - > F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				FUpdateConnector Sync1 = ExecutionManager->RegisterSyncNode(TEXT("Sync1"), /*bSignalable*/true, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
					ExecutionManager->Signal(Sync1);
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Sync1);
				Deps.RunBefore.Add(Continuation11);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function11 to be executed 2nd"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 4th"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 5th"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 6th"), Func31Order, 6);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Sync1);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("ParallelSignalableSequence2", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// F1  -> C1  -> F2  -> C2  -> F3
				//  |
				//	V
				// S1 - > F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				FUpdateConnector Sync1 = ExecutionManager->RegisterSyncNode(TEXT("Sync1"), /*bSignalable*/true, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
					ExecutionManager->Signal(Sync1);
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Sync1);
				Deps.RunBefore.Add(Continuation11);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function11 to be executed 2nd"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 3rd"), Func21Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 4th"), Func31Order, 4);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 5th"), Func2Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not have run again"), Func31Order, 4);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 6th"), Func3Order, 6);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not have run again"), Func31Order, 4);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Sync1);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("FullSignalableParallelSequence", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// S1 -> F1  -> C1  -> F2  -> C2  -> F3
				//
				// S11 -> F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				FUpdateConnector Sync1 = ExecutionManager->RegisterSyncNode(TEXT("Sync1"), /*bSignalable*/true, Deps);
				FUpdateConnector Sync11 = ExecutionManager->RegisterSyncNode(TEXT("Sync11"), /*bSignalable*/true, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				Deps.RunAfter.Add(Sync1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation11);
				Deps.RunAfter.Add(Sync11);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Signal(Sync1);
				ExecutionManager->Signal(Sync11);
				ExecutionManager->Execute(); // Should we allow calling execute more than once per frame?

				ENTITY_TEST_TRUE(TEXT("Expecting function1 to be executed 1st or 2nd"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Expecting function11 to be executed 1st or 2nd"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 4th"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 5th"), Func31Order, 5);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 6th"), Func3Order, 6);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not have run again"), Func31Order, 5);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Sync1);
				ExecutionManager->Unregister(Sync11);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("FullSignalableParallelSequence2", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// S1 -> F1  -> C1  -> F2  -> C2  -> F3
				//
				// S11 -> F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				FUpdateConnector Sync1 = ExecutionManager->RegisterSyncNode(TEXT("Sync1"), /*bSignalable*/true, Deps);
				FUpdateConnector Sync11 = ExecutionManager->RegisterSyncNode(TEXT("Sync11"), /*bSignalable*/true, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				Deps.RunAfter.Add(Sync1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation11);
				Deps.RunAfter.Add(Sync11);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Signal(Sync1);
				ExecutionManager->Signal(Sync11);
				ExecutionManager->Execute(); // Should we allow calling execute more than once per frame?

				ENTITY_TEST_TRUE(TEXT("Expecting function1 to be executed 1st or 2nd"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Expecting function11 to be executed 1st or 2nd"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 4th"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 5th"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_TRUE(TEXT("Function1 should not have run again"), Func1Order == 1 || Func1Order == 2);
				ENTITY_TEST_TRUE(TEXT("Function11 should not have run again"), Func11Order == 1 || Func11Order == 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 6th"), Func31Order, 6);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Sync1);
				ExecutionManager->Unregister(Sync11);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("FullParallelSequenceStartWithContinuation", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// C0 -> F1  -> C1  -> F2  -> C2  -> F3
				//
				// C01 -> F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation0 = ExecutionManager->RegisterContinuation("Cont0", Deps);
				FUpdateConnector Continuation01 = ExecutionManager->RegisterContinuation("Cont01", Deps);
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				Deps.RunAfter.Add(Continuation0);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation11);
				Deps.RunAfter.Add(Continuation01);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation0);

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation01);

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function11 to be executed 2nd"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 3rd"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 4th"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 5th"), Func31Order, 5);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 6th"), Func3Order, 6);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not have run again"), Func31Order, 5);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Continuation0);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation01);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("FullParallelSequenceStartWithContinuation2", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func11Order = 0;
				int  Func2Order = 0;
				int  Func21Order = 0;
				int  Func3Order = 0;
				int  Func31Order = 0;

				// C0 -> F1  -> C1  -> F2  -> C2  -> F3
				//
				// C01 -> F11 -> C11 -> F21 -> C21 -> F31
				FUpdateConnector Continuation0 = ExecutionManager->RegisterContinuation("Cont0", Deps);
				FUpdateConnector Continuation01 = ExecutionManager->RegisterContinuation("Cont01", Deps);
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);
				FUpdateConnector Continuation11 = ExecutionManager->RegisterContinuation("Cont11", Deps);
				FUpdateConnector Continuation21 = ExecutionManager->RegisterContinuation("Cont21", Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation1);
				Deps.RunAfter.Add(Continuation0);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunBefore.Add(Continuation11);
				Deps.RunAfter.Add(Continuation01);
				FUpdateConnector Connector11 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func11Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				Deps.RunBefore.Add(Continuation2);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation11);
				Deps.RunBefore.Add(Continuation21);
				FUpdateConnector Connector21 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func21Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation21);
				FUpdateConnector Connector31 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func31Order = ExecutionOrder++;
				}, Deps);


				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function1 should not be executed"), Func1Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation0);

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not be executed"), Func3Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not be executed"), Func11Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting function3 to be executed 3th"), Func3Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation01);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting function11 to be executed 4th"), Func11Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not be executed"), Func21Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation11);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting function21 to be executed 5th"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Function31 should not be executed"), Func31Order, 0);

				ExecutionManager->Continue(Continuation21);

				ENTITY_TEST_EQUAL(TEXT("Function1 should not have run again"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Function11 should not have run again"), Func11Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again"), Func2Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Function21 should not have run again"), Func21Order, 5);
				ENTITY_TEST_EQUAL(TEXT("Function3 should not have run again"), Func3Order, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting function31 to be executed 6th"), Func31Order, 6);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector11);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector21);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Connector31);
				ExecutionManager->Unregister(Continuation0);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Continuation01);
				ExecutionManager->Unregister(Continuation11);
				ExecutionManager->Unregister(Continuation21);
			});

			It("StandAloneContinuation", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func2Order = 0;

				// S: signal source in its own graph
				// Stand alone graph: C1 -> F2, F2 gated by S through a signal propagation dependency
				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps, /*bStandAlone*/true);

				Deps.RunAfter.Add(Continuation1);
				Deps.SignaledBy.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				// 1st run suspends the stand alone graph on its continuation
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed"), Func2Order, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting the suspended continuation to be continuable"), ExecutionManager->CanBeContinued(Continuation1), true);

				ExecutionManager->Signal(SyncConnector);
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed on continue after the signal"), Func2Order, 1);

				// The stand alone graph is not suspended anymore but can be entered again at any time
				ENTITY_TEST_EQUAL(TEXT("Expecting the stand alone continuation to be continuable on a not suspended graph"), ExecutionManager->CanBeContinued(Continuation1), true);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again without a new signal"), Func2Order, 1);

				// Signal and enter the stand alone graph again mid frame
				ExecutionManager->Signal(SyncConnector);
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed again"), Func2Order, 2);

				ExecutionManager->Unregister(SyncConnector);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Continuation1);
			});

			It("ContinueOnANotRanGraphWithoutOptIn", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;

				// F1 -> C1 -> F2, the continuation does not opt into starting the graph
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps);

				Deps.RunBefore.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				// 1st run is normal
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the suspended continuation to be continuable"), ExecutionManager->CanBeContinued(Continuation1), true);

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed 2nd"), Func2Order, 2);

				// The graph has fully ran and is not suspended anymore, a non flagged continuation can not enter it
				ENTITY_TEST_EQUAL(TEXT("Expecting the continuation to not be continuable on a not ran graph"), ExecutionManager->CanBeContinued(Continuation1), false);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Continuation1);
			});

			It("StandAloneContinuationAcrossFrames", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func2Order = 0;

				// S: signal source in its own graph
				// Stand alone graph: C1 -> F2, F2 gated by S through a signal propagation dependency
				FUpdateConnector SyncConnector = ExecutionManager->RegisterSyncNode("SignalSource", true, Deps);

				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps, /*bStandAlone*/true);

				Deps.RunAfter.Add(Continuation1);
				Deps.SignaledBy.Add(SyncConnector);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				// Frame 1: the graph suspends on its continuation, both continue points run without a signal
				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation1);
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed without a signal"), Func2Order, 0);

				// Signal raised after the frame's last continue point
				ExecutionManager->Signal(SyncConnector);

				// Frame 2: the frame start does not enter the stand alone graph, the pending signal must survive
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Function2 should not be executed at the frame start"), Func2Order, 0);

				// The late signal is consumed at the next frame's first continue point
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to consume the late signal on the next frame's continue"), Func2Order, 1);

				// The second continue point of frame 2 has nothing left to consume
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Function2 should not have run again without a new signal"), Func2Order, 1);

				ExecutionManager->Unregister(SyncConnector);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Continuation1);
			});
		});

		Describe("GraphLinks", [this]()
		{
			It("AutoContinueLinkedGraph", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  ExecutionOrder = 1;
				int  Func1Order = 0;
				int  Func2Order = 0;
				int  Func3Order = 0;

				// Stand alone graph: C1 -> F2; host graph: F1 -> Link(C1)
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps, /*bStandAlone*/true);

				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Link = ExecutionManager->RegisterGraphLink("Link1", Continuation1, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the linked graph to be executed 2nd"), Func2Order, 2);

				// The linked graph stays independently continuable
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function2 to be executed again"), Func2Order, 3);

				// Registering a new node forces a graph rebuild, the link must survive it and fire again
				Deps.Clear();
				FUpdateConnector Connector3 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func3Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed again after the rebuild"), Func1Order, 4);
				ENTITY_TEST_EQUAL(TEXT("Expecting the linked graph to be executed again after the rebuild"), Func2Order, 5);
				ENTITY_TEST_TRUE(TEXT("Expecting function3 to be executed"), Func3Order != 0);

				// The link goes first: unregistering its anchor nodes while it is still scheduled
				// is a teardown-order bug (ensure'd in Unregister)
				ExecutionManager->Unregister(Link);
				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Connector3);
				ExecutionManager->Unregister(Continuation1);
			});

			It("EmptyWindowWithAGraphLinkIsSkippable", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  Func1RunCount = 0;

				// Stand alone graph: C1 -> F1; host window: C2 -> Link(C1) -> End sync. A graph
				// link is not window-owned work (the linked graph can be entered at any time and
				// runs at its other link points): an otherwise empty window stays skippable.
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps, /*bStandAlone*/true);

				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1RunCount++;
				}, Deps);

				Deps.Clear();
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Cont2", Deps);

				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Link = ExecutionManager->RegisterGraphLink("Link1", Continuation1, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Link);
				FUpdateConnector EndSync = ExecutionManager->RegisterSyncNode("End", false, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the window to be skippable: a graph link is not window-owned work"), ExecutionManager->ContinuationIsEmpty(Continuation2), true);

				// With a real update in the window it is not skippable anymore
				Deps.Clear();
				Deps.RunAfter.Add(Continuation2);
				Deps.RunBefore.Add(EndSync);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([](float DT)
				{
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the window to have work once an update is registered in it"), ExecutionManager->ContinuationIsEmpty(Continuation2), false);

				// The link goes first: unregistering its anchor nodes while it is still scheduled
				// is a teardown-order bug (ensure'd in Unregister)
				ExecutionManager->Unregister(Link);
				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(EndSync);
				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Continuation2);
			});

			It("StaleLinkDoesNotRunARecycledContinuationSlot", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// The link holds a weak connector to its stand alone continuation. Unregistering
				// the continuation and letting a new one reuse its pool slot must not let the
				// stale link run the newcomer's graph.
				FUpdateDependencies Deps;
				int  Window1RunCount = 0;
				int  Window2RunCount = 0;

				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Target", Deps, /*bStandAlone*/true);

				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Window1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Window1RunCount++;
				}, Deps);

				Deps.Clear();
				FUpdateConnector Host = ExecutionManager->RegisterFunction([](float DT)
				{
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Host);
				FUpdateConnector Link = ExecutionManager->RegisterGraphLink("Link1", Continuation1, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the linked stand alone window to run inline"), Window1RunCount, 1);

				ExecutionManager->Unregister(Window1);
				ExecutionManager->Unregister(Continuation1);

				// Releases the unregistered nodes' pool slots
				ExecutionManager->Execute();

				// Reuses the released continuation slot (LIFO free list)
				Deps.Clear();
				FUpdateConnector Continuation2 = ExecutionManager->RegisterContinuation("Recycled", Deps, /*bStandAlone*/true);

				Deps.RunAfter.Add(Continuation2);
				FUpdateConnector Window2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Window2RunCount++;
				}, Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting the recycled continuation's graph not to run through the stale link"), Window2RunCount, 0);

				ExecutionManager->Continue(Continuation2);

				ENTITY_TEST_EQUAL(TEXT("Expecting the recycled continuation to still be continuable directly"), Window2RunCount, 1);

				// The link goes first: its anchor (Host) must outlive it
				ExecutionManager->Unregister(Link);
				ExecutionManager->Unregister(Host);
				ExecutionManager->Unregister(Continuation2);
				ExecutionManager->Unregister(Window2);
			});
		});

		Describe("ContinuationReEntry", [this]()
		{
			It("IdleGraphReEntersFromItsFirstNodeContinuation", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				// A continuation that heads its graph re-enters it whenever the graph is idle, declared
				// stand alone or not (see IContinuableExecutionPhase::Continue). Registering the continuation
				// with RunBefore severs the window's Root auto-edge, making it the graph's first node.
				FUpdateDependencies Deps;
				int  WindowRunCount = 0;

				FUpdateConnector Window = ExecutionManager->RegisterFunction([&](float DT)
				{
					WindowRunCount++;
				}, Deps);

				Deps.RunBefore.Add(Window);
				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Head", Deps);

				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Window content should not run before the continuation"), WindowRunCount, 0);
				ENTITY_TEST_TRUE(TEXT("Expecting the suspended graph to be continuable"), ExecutionManager->CanBeContinued(Continuation1));

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting the window content to run on continue"), WindowRunCount, 1);

				// The graph completed; its first-node continuation can re-enter it at any time
				ENTITY_TEST_TRUE(TEXT("Expecting the idle graph to be continuable from its head continuation"), ExecutionManager->CanBeContinued(Continuation1));

				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting the window content to run again on re-entry"), WindowRunCount, 2);

				ExecutionManager->Unregister(Continuation1);
				ExecutionManager->Unregister(Window);
			});
		});

		Describe("PendingRemoval", [this]()
		{
			// A node that has been Unregistered but whose pool slot has not been recycled yet
			// must appear invalid: IsValid() includes !bPendingRemove, so dependency-resolution
			// and edge-edit paths can reject or skip logically-removed nodes instead of wiring
			// edges against a slot that is about to be reused.
			It("PendingRemoveNodeAppearsInvalid", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS

				FUpdateConnector A = ExecutionManager->RegisterSyncNode(FName(TEXT("A")), false, FUpdateDependencies{});
				FUpdateNodeBase* Node = FExecutionTestUtils::GetNodeFromConnector(A);
				ENTITY_TEST_NOT_NULL(TEXT("Registered node must have a valid backing node"), Node);
				if (!Node)
				{
					return;
				}

				ExecutionManager->Unregister(A);
				// The node is now logically removed; its pool slot (Type/Index) stays live until
				// the removal is fully processed at the next Execute.
				ENTITY_TEST_EQUAL(TEXT("Pending-remove node should appear invalid via IsValid()"), Node->IsValid(), false);

				// Drain the deferred removal and recycle the slot: the node must never read as
				// valid across the whole path. Reading the released slot is safe; the pool
				// keeps its memory allocated.
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Released node slot should remain invalid after the drain"), Node->IsValid(), false);
			});

			// A node synchronously unregistered after the frame completed stays in its graph's
			// execution list until the next Execute's removal flush. Re-entering the completed
			// graph through its stand alone continuation must not run it.
			It("UnregisteredNodeDoesNotRunOnStandAloneReEntry", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int  Func1RunCount = 0;

				FUpdateConnector Continuation1 = ExecutionManager->RegisterContinuation("Cont1", Deps, /*bStandAlone*/true);

				Deps.RunAfter.Add(Continuation1);
				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1RunCount++;
				}, Deps);

				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed on the first continue"), Func1RunCount, 1);

				// Synchronous unregistration: all graphs are complete, nothing defers
				ExecutionManager->Unregister(Connector1);

				// Stand alone re-entry before the removal is flushed: the unregistered node must not run
				ExecutionManager->Continue(Continuation1);

				ENTITY_TEST_EQUAL(TEXT("Expecting the unregistered function to not be executed on re-entry"), Func1RunCount, 1);

				ExecutionManager->Unregister(Continuation1);
			});
		});

		Describe("StandaloneSignalableNodes", [this]()
		{
			// A signalable node with no dependencies and no dependents must form its own
			// signalable graph (not join Root's non-signalable one), so GetSignalSerial() reflects
			// Signal() after the graph is built.
			It("DependencyFreeSignalableNodeIsSignaledAfterBuild", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS

				FUpdateConnector Event = ExecutionManager->RegisterSyncNode(FName(TEXT("Event")), true, FUpdateDependencies{});
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Unsignaled event should carry no signal serial"), ExecutionManager->GetSignalSerial(Event), uint64(0));

				ExecutionManager->Signal(Event);
				ENTITY_TEST_NOT_EQUAL(TEXT("Event should carry a signal serial after Signal"), ExecutionManager->GetSignalSerial(Event), uint64(0));

				ExecutionManager->Unregister(Event);
			});
		});

		Describe("RemovalChurn", [this]()
		{
			// A graph that is already dirty when the frame-end flush runs takes the flush's
			// dirty branch: members are compacted out while SubGraphIndex/SignaledNode stay
			// stale until the next Execute's rebuild. A second removal wave against that graph
			// must always be preceded by the rebuild; this pins that ordering.
			It("DirtyGraphRemovalChurnAcrossFlushes", [this]()
			{
				FScopedCVar<int32> ValidateOnRegistrationCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);

				EXECUTION_MANAGER_TEST_HARNESS

				// Chain A -> B -> C in one graph.
				FUpdateDependencies Deps;
				FUpdateConnector A = ExecutionManager->RegisterSyncNode(FName(TEXT("A")), false, FUpdateDependencies{});
				Deps.RunAfter.Add(A);
				FUpdateConnector B = ExecutionManager->RegisterSyncNode(FName(TEXT("B")), false, Deps);
				Deps.Clear();
				Deps.RunAfter.Add(B);
				FUpdateConnector C = ExecutionManager->RegisterSyncNode(FName(TEXT("C")), false, Deps);
				ExecutionManager->Execute();

				// Queue a removal, then dirty the same graph with a contradictory insert
				// (RunAfter C + RunBefore A forces Strategy E): the frame-end flush now takes
				// the dirty branch and compacts B out with the rebuild still pending.
				ExecutionManager->Unregister(B);
				Deps.Clear();
				Deps.RunAfter.Add(C);
				Deps.RunBefore.Add(A);
				FUpdateConnector Contradiction = ExecutionManager->RegisterSyncNode(FName(TEXT("Contradiction")), false, Deps);
				ExecutionManager->Execute();

				// Second wave against the graph that was stale-indexed at the end of the
				// previous frame.
				ExecutionManager->Unregister(C);
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Survivor should still be connected"), A.IsConnected(), true);

				ExecutionManager->Unregister(Contradiction);
				ExecutionManager->Unregister(A);
				ExecutionManager->Execute();
			});
		});

		Describe("IncrementalInserts", [this]()
		{
			It("MidFrameRegistrationDefersToNextExecute", [this]()
			{
				// bIncrementalInsert is set from the cvar at manager construction, so set it before the harness.
				FScopedCVar<int32> IncrementalInsertsCVar(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts"), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int ExecutionOrder = 1;
				int Func1Order = 0;
				int Func2Order = 0;

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func1Order = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Continuation = ExecutionManager->RegisterContinuation(FName("Continuation"), Deps);

				// 1 -> C
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to be executed 1st"), Func1Order, 1);

				// Register while the graph is suspended on the continuation. The graph shape must only
				// change at the next Execute, so the new node cannot run during the Continue() below even
				// though its RunAfter dep sits in the suspended graph (an inline window-insert would have
				// placed it after the continuation, right in the path of the resume).
				Deps.Clear();
				Deps.RunAfter.Add(Connector1);
				FUpdateConnector Connector2 = ExecutionManager->RegisterFunction([&](float DT)
				{
					Func2Order = ExecutionOrder++;
				}, Deps);

				ExecutionManager->Continue(Continuation);

				ENTITY_TEST_EQUAL(TEXT("Function registered mid-frame must not run during Continue"), Func2Order, 0);

				// Next frame: the deferred insert lands after the continuation, so the node runs when
				// the graph resumes.
				ExecutionManager->Execute();
				ExecutionManager->Continue(Continuation);

				ENTITY_TEST_EQUAL(TEXT("Expecting function1 to run again on the next frame"), Func1Order, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting the mid-frame registration to run on the next frame"), Func2Order, 3);

				ExecutionManager->Unregister(Connector1);
				ExecutionManager->Unregister(Connector2);
				ExecutionManager->Unregister(Continuation);
			});

			It("IsAwaitingPlacementUntilTheNextExecute", [this]()
			{
				// A node registered between two Executes, or from a running node, waits for the next Execute's drain.
				// IsAwaitingPlacement is how a caller that cannot wait for that drain knows to act on its own meanwhile.
				FScopedCVar<int32> IncrementalInsertsCVar(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn incremental inserts on"), GetCVarInt(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts")), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;

				FUpdateConnector Disconnected;
				ENTITY_TEST_FALSE(TEXT("A disconnected connector awaits nothing"), ExecutionManager->IsAwaitingPlacement(Disconnected));

				FUpdateConnector Connector1 = ExecutionManager->RegisterFunction([](float DT) {}, Deps);
				ENTITY_TEST_TRUE(TEXT("A node registered between Executes awaits placement"), ExecutionManager->IsAwaitingPlacement(Connector1));

				ExecutionManager->Execute();
				ENTITY_TEST_FALSE(TEXT("The Execute drain places the node"), ExecutionManager->IsAwaitingPlacement(Connector1));

				// Registered from a running node: queued for the next drain, so unplaced for the rest of that Execute
				FUpdateConnector Connector2;
				bool bAwaitingInTheRegisteringFrame = false;
				bool bAwaitingInTheNextFrame = true;
				FUpdateConnector Registrar = ExecutionManager->RegisterFunction([ExecutionManager, &Connector2, &bAwaitingInTheRegisteringFrame, &bAwaitingInTheNextFrame](float DT)
				{
					if (!Connector2.IsConnected())
					{
						Connector2 = ExecutionManager->RegisterFunction([](float DT) {}, FUpdateDependencies());
						bAwaitingInTheRegisteringFrame = ExecutionManager->IsAwaitingPlacement(Connector2);
					}
					else
					{
						bAwaitingInTheNextFrame = ExecutionManager->IsAwaitingPlacement(Connector2);
					}
				}, Deps);

				ExecutionManager->Execute();
				ENTITY_TEST_TRUE(TEXT("A node registered from a running node awaits placement for the rest of the frame"), bAwaitingInTheRegisteringFrame);
				ENTITY_TEST_TRUE(TEXT("It still awaits placement once that Execute returns"), ExecutionManager->IsAwaitingPlacement(Connector2));

				ExecutionManager->Execute();
				ENTITY_TEST_FALSE(TEXT("The next Execute places it ahead of the registering node's run"), bAwaitingInTheNextFrame);

				// A copy kept past the node's release points at a recycled pool slot: stale, so it awaits nothing either
				FUpdateConnectorWeak StaleCopy(Connector2);
				ExecutionManager->Unregister(Registrar);
				ExecutionManager->Unregister(Connector2);
				ENTITY_TEST_FALSE(TEXT("An unregistered connector awaits nothing"), ExecutionManager->IsAwaitingPlacement(Connector2));

				ExecutionManager->Execute();
				ENTITY_TEST_FALSE(TEXT("A stale copy of a released connector awaits nothing"), ExecutionManager->IsAwaitingPlacement(StaleCopy));

				ExecutionManager->Unregister(Connector1);
			});

			It("EdgeToPendingNodeDuringWindowInsert", [this]()
			{
				// Registration wires edges from placed nodes to nodes whose structural insert is
				// still pending. A window insert (Strategy B) into the placed graph in the same
				// drain walks those RunAfter edges; the pending node belongs to no subgraph yet,
				// so the insert bookkeeping must skip it.
				FScopedCVar<int32> IncrementalInsertsCVar(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts"), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;
				int ExecutionOrder = 1;
				int AOrder = 0;
				int YOrder = 0;
				int XOrder = 0;
				int EndOrder = 0;

				FUpdateConnector AC = ExecutionManager->RegisterFunction([&](float DT)
				{
					AOrder = ExecutionOrder++;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(AC);
				FUpdateConnector EndC = ExecutionManager->RegisterFunction([&](float DT)
				{
					EndOrder = ExecutionOrder++;
				}, Deps);

				// A -> End placed in a clean subgraph.
				ExecutionManager->Execute();

				// Y window-inserts between A and End at the next drain.
				Deps.Clear();
				Deps.RunAfter.Add(AC);
				Deps.RunBefore.Add(EndC);
				FUpdateConnector YC = ExecutionManager->RegisterFunction([&](float DT)
				{
					YOrder = ExecutionOrder++;
				}, Deps);

				// X is registered after Y: its registration wires End->RunAfter += X while X's own
				// insert is still pending, so Y's window insert walks End's RunAfter with X unplaced.
				Deps.Clear();
				Deps.RunBefore.Add(EndC);
				FUpdateConnector XC = ExecutionManager->RegisterFunction([&](float DT)
				{
					XOrder = ExecutionOrder++;
				}, Deps);

				ExecutionOrder = 1;
				AOrder = YOrder = XOrder = EndOrder = 0;
				ExecutionManager->Execute();

				ENTITY_TEST_EQUAL(TEXT("Expecting A to run first"), AOrder, 1);
				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting Y to run"), YOrder, 0);
				ENTITY_TEST_NOT_EQUAL(TEXT("Expecting X to run"), XOrder, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting End to run last"), EndOrder, 4);

				ExecutionManager->Unregister(AC);
				ExecutionManager->Unregister(YC);
				ExecutionManager->Unregister(XC);
				ExecutionManager->Unregister(EndC);
			});
		});

		Describe("StandAloneIdleRuns", [this]()
		{
			// Like the world's TransformComputation graph: a stand alone graph of gated nodes with outside sources,
			// run several times a frame through links and flushes with nothing signaled
			It("IdleRunCost", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				constexpr int32 NumGatedNodes = 5000;
				constexpr int32 NumIdleRuns = 200;
				int32 GatedRuns = 0;

				FUpdateDependencies Deps;
				FUpdateConnector Head = ExecutionManager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
				FUpdateConnector Source = ExecutionManager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);

				TArray<FUpdateConnector> GatedNodes;
				GatedNodes.Reserve(NumGatedNodes);
				Deps.RunAfter.Add(Head);
				Deps.SignaledBy.Add(Source);
				for (int32 Index = 0; Index < NumGatedNodes; ++Index)
				{
					GatedNodes.Add(ExecutionManager->RegisterFunction([&GatedRuns](float DT)
					{
						++GatedRuns;
					}, Deps));
				}

				// Places the nodes and, like every frame, leaves the stand alone graph suspended at its head
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting no gated node to run at placement"), GatedRuns, 0);

				const uint64 IdleStartCycles = FPlatformTime::Cycles64();
				for (int32 Run = 0; Run < NumIdleRuns; ++Run)
				{
					ExecutionManager->RunStandAloneGraph(Head);
				}
				const double IdleSecondsPerRun = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - IdleStartCycles) / NumIdleRuns;
				ENTITY_TEST_EQUAL(TEXT("Expecting idle runs to run no gated node"), GatedRuns, 0);

				ExecutionManager->Signal(Source);
				const uint64 SignaledStartCycles = FPlatformTime::Cycles64();
				ExecutionManager->RunStandAloneGraph(Head);
				const double SignaledSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - SignaledStartCycles);
				ENTITY_TEST_EQUAL(TEXT("Expecting the signaled run to run every gated node once"), GatedRuns, NumGatedNodes);

				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the run to have consumed the signal"), GatedRuns, NumGatedNodes);

				const FString Timing = FString::Printf(TEXT("Stand alone graph of %d gated nodes: idle run %.1f us (%.2f ns per node over %d runs), signaled run %.1f us"),
					NumGatedNodes, IdleSecondsPerRun * 1e6, IdleSecondsPerRun / NumGatedNodes * 1e9, NumIdleRuns, SignaledSeconds * 1e6);
				AddInfo(Timing);
				UE_LOGF(LogExecutionManager, Display, "%ls", *Timing);

				for (FUpdateConnector& Gated : GatedNodes)
				{
					ExecutionManager->Unregister(Gated);
				}
				ExecutionManager->Unregister(Source);
				ExecutionManager->Unregister(Head);
			});

			It("UnconditionalNodeKeepsTheGraphRunning", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				int32 GatedRuns = 0;
				int32 UnconditionalRuns = 0;

				FUpdateDependencies Deps;
				FUpdateConnector Head = ExecutionManager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
				FUpdateConnector Source = ExecutionManager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);

				Deps.RunAfter.Add(Head);
				Deps.SignaledBy.Add(Source);
				FUpdateConnector Gated = ExecutionManager->RegisterFunction([&GatedRuns](float DT)
				{
					++GatedRuns;
				}, Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Head);
				FUpdateConnector Unconditional = ExecutionManager->RegisterFunction([&UnconditionalRuns](float DT)
				{
					++UnconditionalRuns;
				}, Deps);

				ExecutionManager->Execute();
				ExecutionManager->RunStandAloneGraph(Head);
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the unconditional node to run on every run"), UnconditionalRuns, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting the gated node to stay idle"), GatedRuns, 0);

				// Removed at the next Execute: the graph holds gated nodes only from there on
				ExecutionManager->Unregister(Unconditional);
				ExecutionManager->Execute();
				ExecutionManager->RunStandAloneGraph(Head);
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the removed node to stop running"), UnconditionalRuns, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting the gated node to stay idle"), GatedRuns, 0);

				ExecutionManager->Signal(Source);
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the signal to reach the gated node of the idle graph"), GatedRuns, 1);

				// Back to a graph with work once the drain places the new unconditional node
				FUpdateConnector Unconditional2 = ExecutionManager->RegisterFunction([&UnconditionalRuns](float DT)
				{
					++UnconditionalRuns;
				}, Deps);
				ExecutionManager->Execute();
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the re-added unconditional node to run"), UnconditionalRuns, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting the gated node to stay idle without a new signal"), GatedRuns, 1);

				ExecutionManager->Unregister(Unconditional2);
				ExecutionManager->Unregister(Gated);
				ExecutionManager->Unregister(Source);
				ExecutionManager->Unregister(Head);
			});

			It("GatedNodeLosingItsSourceRunsUnconditionally", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				int32 GatedRuns = 0;

				FUpdateDependencies Deps;
				FUpdateConnector Head = ExecutionManager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
				FUpdateConnector Source = ExecutionManager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);

				Deps.RunAfter.Add(Head);
				Deps.SignaledBy.Add(Source);
				FUpdateConnector Gated = ExecutionManager->RegisterFunction([&GatedRuns](float DT)
				{
					++GatedRuns;
				}, Deps);

				ExecutionManager->Execute();
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the gated node to stay idle"), GatedRuns, 0);

				// Its only signal source goes away: the node free-runs from the next Execute's rebuild on
				ExecutionManager->Unregister(Source);
				ExecutionManager->Execute();
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the node to run unconditionally once its source is gone"), GatedRuns, 1);

				ExecutionManager->Unregister(Gated);
				ExecutionManager->Unregister(Head);
			});

			It("InnerContinuationStillSuspendsAnIdleGraph", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				int32 GatedRuns = 0;

				FUpdateDependencies Deps;
				FUpdateConnector Head = ExecutionManager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
				FUpdateConnector Source = ExecutionManager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);

				Deps.RunAfter.Add(Head);
				FUpdateConnector Inner = ExecutionManager->RegisterContinuation("Inner", Deps);

				Deps.Clear();
				Deps.RunAfter.Add(Inner);
				Deps.SignaledBy.Add(Source);
				FUpdateConnector Gated = ExecutionManager->RegisterFunction([&GatedRuns](float DT)
				{
					++GatedRuns;
				}, Deps);

				ExecutionManager->Execute();

				// Nothing to run, but the run must still stop at the inner continuation for its own Continue
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_TRUE(TEXT("Expecting the graph to be suspended at the inner continuation"), ExecutionManager->CanBeContinued(Inner));
				ENTITY_TEST_FALSE(TEXT("Expecting the head not to re-enter a graph suspended elsewhere"), ExecutionManager->CanBeContinued(Head));

				ExecutionManager->Signal(Source);
				ExecutionManager->Continue(Inner);
				ENTITY_TEST_EQUAL(TEXT("Expecting the continue to run the signaled node"), GatedRuns, 1);

				ExecutionManager->Unregister(Gated);
				ExecutionManager->Unregister(Inner);
				ExecutionManager->Unregister(Source);
				ExecutionManager->Unregister(Head);
			});
		});

		Describe("OptimizedRuns", [this]()
		{
			// A run visits the signaled and unconditional nodes through the graph's bitsets instead of walking every
			// node (EntityFrameWork.Execution.OptimizedGraphRun).
			// These specs, the timed probe excepted, run with the structural validator on, so every registration and
			// flush checks the gated bits, and they compare the optimized run with the full walk it replaces.

			// The same stand alone graph driven through the same sequence under both walks: unconditional and gated
			// callbacks, an unconditional sync node, an inner continuation, and signals raised from inside a run ahead
			// of and behind the cursor.
			// Built on a fresh manager per walk.
			It("ParityWithTheFullWalk", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				auto RunScenario = [](int32 OptimizedGraphRun, TArray<FString>& OutLog)
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), OptimizedGraphRun);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), OptimizedGraphRun);
					FExecutionManager* Manager = new FExecutionManager();
					ON_SCOPE_EXIT{ delete Manager; };

					bool bRaiseLateSignal = false;
					auto Record = [&OutLog](const TCHAR* Name)
					{
						return [&OutLog, Name](float DT) { OutLog.Add(Name); };
					};

					FUpdateDependencies Deps;
					FUpdateConnector Head = Manager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
					FUpdateConnector Source = Manager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);
					FUpdateConnector LateSource = Manager->RegisterSyncNode(FName("LateSource"), /*bSignalable*/true, Deps);

					// Runs every time, and raises the late signal when the sequence asks for it
					Deps.RunAfter.Add(Head);
					FUpdateConnector Unconditional = Manager->RegisterFunction([&OutLog, &bRaiseLateSignal, Manager, &LateSource](float DT)
					{
						OutLog.Add(TEXT("Unconditional"));
						if (bRaiseLateSignal)
						{
							Manager->Signal(LateSource);
						}
					}, Deps);

					Deps.Clear();
					Deps.RunAfter.Add(Head);
					Deps.SignaledBy.Add(Source);
					FUpdateConnector Gated1 = Manager->RegisterFunction(Record(TEXT("Gated1")), Deps);
					FUpdateConnector Gated2 = Manager->RegisterFunction(Record(TEXT("Gated2")), Deps);

					// Signalable through its predecessor only: runs when Gated1 runs and propagates to it
					Deps.Clear();
					Deps.RunAfter.Add(Gated1);
					FUpdateConnector Chained = Manager->RegisterFunction(Record(TEXT("Chained")), Deps);

					// Nothing to record: both walks visit it
					Deps.Clear();
					Deps.RunAfter.Add(Head);
					FUpdateConnector Sync = Manager->RegisterSyncNode(FName("Sync"), /*bSignalable*/false, Deps);

					// Gated by the late signal and ordered before the node raising it: the raise reaches it behind the
					// cursor, so it runs at the next run only
					Deps.Clear();
					Deps.RunAfter.Add(Head);
					Deps.RunBefore.Add(Unconditional);
					Deps.SignaledBy.Add(LateSource);
					FUpdateConnector Early = Manager->RegisterFunction(Record(TEXT("Early")), Deps);

					// Gated by the late signal and ordered after the node raising it: runs in the same run
					Deps.Clear();
					Deps.RunAfter.Add(Unconditional);
					Deps.SignaledBy.Add(LateSource);
					FUpdateConnector Late = Manager->RegisterFunction(Record(TEXT("Late")), Deps);

					// Inner continuation behind the callbacks, with a gated node behind it
					Deps.Clear();
					Deps.RunAfter.Add(Chained);
					Deps.RunAfter.Add(Gated2);
					Deps.RunAfter.Add(Late);
					FUpdateConnector Inner = Manager->RegisterContinuation("Inner", Deps);

					Deps.Clear();
					Deps.RunAfter.Add(Inner);
					Deps.SignaledBy.Add(Source);
					FUpdateConnector Gated3 = Manager->RegisterFunction(Record(TEXT("Gated3")), Deps);

					// Places the graph and leaves it suspended at its head
					Manager->Execute();
					OutLog.Reset();

					// 1. Nothing signaled: the unconditional node runs and the run stops at the inner continuation
					OutLog.Add(TEXT("[run 1]"));
					Manager->RunStandAloneGraph(Head);
					OutLog.Add(TEXT("[continue 1]"));
					Manager->Continue(Inner);

					// 2. Source signaled and the late signal raised mid-run: Late runs this run, Early at the next
					OutLog.Add(TEXT("[run 2]"));
					Manager->Signal(Source);
					bRaiseLateSignal = true;
					Manager->RunStandAloneGraph(Head);
					bRaiseLateSignal = false;
					OutLog.Add(TEXT("[continue 2]"));
					Manager->Continue(Inner);

					// 3. Nothing new: Early consumes the signal raised behind the cursor in run 2
					OutLog.Add(TEXT("[run 3]"));
					Manager->RunStandAloneGraph(Head);
					OutLog.Add(TEXT("[continue 3]"));
					Manager->Continue(Inner);

					Manager->Unregister(Gated3);
					Manager->Unregister(Inner);
					Manager->Unregister(Late);
					Manager->Unregister(Early);
					Manager->Unregister(Sync);
					Manager->Unregister(Gated2);
					Manager->Unregister(Chained);
					Manager->Unregister(Gated1);
					Manager->Unregister(Unconditional);
					Manager->Unregister(LateSource);
					Manager->Unregister(Source);
					Manager->Unregister(Head);
				};

				TArray<FString> OptimizedLog;
				RunScenario(1, OptimizedLog);
				TArray<FString> FullLog;
				RunScenario(0, FullLog);

				if (!ExpectSameSequence(*this, TEXT("the optimized run"), OptimizedLog, TEXT("the full walk"), FullLog))
				{
					return;
				}

				auto CountOf = [&OptimizedLog](const TCHAR* Name)
				{
					int32 Count = 0;
					for (const FString& Entry : OptimizedLog)
					{
						Count += Entry == Name ? 1 : 0;
					}
					return Count;
				};
				ENTITY_TEST_EQUAL(TEXT("Expecting the unconditional node to run in every run"), CountOf(TEXT("Unconditional")), 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting the gated nodes to run once each"), CountOf(TEXT("Gated1")) + CountOf(TEXT("Gated2")) + CountOf(TEXT("Gated3")), 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting the chained node to run once, with its predecessor"), CountOf(TEXT("Chained")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Late to run once"), CountOf(TEXT("Late")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Early to run once"), CountOf(TEXT("Early")), 1);
				auto IndexFrom = [&OptimizedLog](const TCHAR* Name, int32 From) -> int32
				{
					for (int32 Index = FMath::Max(From, 0); Index < OptimizedLog.Num(); ++Index)
					{
						if (OptimizedLog[Index] == Name)
						{
							return Index;
						}
					}
					return INDEX_NONE;
				};
				const int32 Run2 = IndexFrom(TEXT("[run 2]"), 0);
				const int32 Continue2 = IndexFrom(TEXT("[continue 2]"), 0);
				const int32 Run3 = IndexFrom(TEXT("[run 3]"), 0);
				const int32 LateIndex = IndexFrom(TEXT("Late"), 0);
				const int32 Gated3Index = IndexFrom(TEXT("Gated3"), 0);
				ENTITY_TEST_TRUE(TEXT("Expecting Late to run in run 2, after the node raising its signal"), LateIndex > IndexFrom(TEXT("Unconditional"), Run2) && LateIndex < Continue2);
				ENTITY_TEST_TRUE(TEXT("Expecting Gated3 to run after continue 2"), Gated3Index > Continue2 && Gated3Index < Run3);
				ENTITY_TEST_TRUE(TEXT("Expecting Early to run in run 3, the run after its signal"), IndexFrom(TEXT("Early"), 0) > Run3);
			});

			// A linked graph run inline signals a node of the graph hosting the link: the host run, optimized or full,
			// consumes that signal in the same run
			It("LinkRunSignalIntoTheHostGraphRunsThisFrame", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				auto RunScenario = [](int32 OptimizedGraphRun, int32& OutGatedRuns)
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), OptimizedGraphRun);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), OptimizedGraphRun);
					FExecutionManager* Manager = new FExecutionManager();
					ON_SCOPE_EXIT{ delete Manager; };
					OutGatedRuns = 0;

					FUpdateDependencies Deps;
					FUpdateConnector LinkedHead = Manager->RegisterContinuation("LinkedHead", Deps, /*bStandAlone*/true);
					FUpdateConnector HostHead = Manager->RegisterContinuation("HostHead", Deps, /*bStandAlone*/true);
					FUpdateConnector Source = Manager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);

					// The linked graph raises the signal when it runs
					Deps.RunAfter.Add(LinkedHead);
					FUpdateConnector Raiser = Manager->RegisterFunction([Manager, &Source](float DT)
					{
						Manager->Signal(Source);
					}, Deps);

					// The host graph runs the linked graph through its link, then a node gated by the signal
					Deps.Clear();
					Deps.RunAfter.Add(HostHead);
					FUpdateConnector Link = Manager->RegisterGraphLink(FName("Link"), LinkedHead, Deps);
					Deps.Clear();
					Deps.RunAfter.Add(Link);
					Deps.SignaledBy.Add(Source);
					FUpdateConnector Gated = Manager->RegisterFunction([&OutGatedRuns](float DT)
					{
						++OutGatedRuns;
					}, Deps);

					Manager->Execute();
					Manager->RunStandAloneGraph(HostHead);

					Manager->Unregister(Gated);
					Manager->Unregister(Link);
					Manager->Unregister(Raiser);
					Manager->Unregister(Source);
					Manager->Unregister(HostHead);
					Manager->Unregister(LinkedHead);
				};

				int32 OptimizedGatedRuns = 0;
				RunScenario(1, OptimizedGatedRuns);
				int32 FullGatedRuns = 0;
				RunScenario(0, FullGatedRuns);
				ENTITY_TEST_EQUAL(TEXT("Expecting the optimized host run to consume the link's signal this run"), OptimizedGatedRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the full walk to consume the link's signal this run"), FullGatedRuns, 1);
			});

			// The gated bits follow the nodes through a window insert, a removal compaction and a merge, each
			// checked by the validator and proven by the run that follows
			It("BitsFollowInsertsRemovalsAndMerges", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				int32 GatedRuns = 0;
				int32 InsertedRuns = 0;

				FUpdateDependencies Deps;
				FUpdateConnector Head = ExecutionManager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
				FUpdateConnector Source = ExecutionManager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(Head);
				Deps.SignaledBy.Add(Source);
				FUpdateConnector Gated1 = ExecutionManager->RegisterFunction([&GatedRuns](float DT)
				{
					++GatedRuns;
				}, Deps);
				FUpdateConnector Gated2 = ExecutionManager->RegisterFunction([&GatedRuns](float DT)
				{
					++GatedRuns;
				}, Deps);
				ExecutionManager->Execute();

				// Window insert into the placed graph, between the head and a gated node: the new node is unconditional
				// (an unconditional predecessor, no signal source) and is ungated from its placement on
				Deps.Clear();
				Deps.RunAfter.Add(Head);
				Deps.RunBefore.Add(Gated1);
				FUpdateConnector Inserted = ExecutionManager->RegisterFunction([&InsertedRuns](float DT)
				{
					++InsertedRuns;
				}, Deps);
				ExecutionManager->Execute();
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the window-inserted unconditional node to run"), InsertedRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the gated nodes to stay idle"), GatedRuns, 0);

				// Removal compaction: the survivors' bits follow their new indices
				ExecutionManager->Unregister(Gated1);
				ExecutionManager->Execute();
				ExecutionManager->Signal(Source);
				ExecutionManager->RunStandAloneGraph(Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting the inserted node to run after the compaction"), InsertedRuns, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting the remaining gated node to run on its signal"), GatedRuns, 1);

				// Merge: two placed graphs bridged by a new node keep every node's bit through the transfer
				int32 LeftRuns = 0;
				int32 RightRuns = 0;
				int32 BridgeRuns = 0;
				Deps.Clear();
				FUpdateConnector Left = ExecutionManager->RegisterFunction([&LeftRuns](float DT)
				{
					++LeftRuns;
				}, Deps);
				FUpdateConnector Right = ExecutionManager->RegisterFunction([&RightRuns](float DT)
				{
					++RightRuns;
				}, Deps);
				Deps.RunAfter.Add(Left);
				Deps.RunAfter.Add(Right);
				FUpdateConnector Bridge = ExecutionManager->RegisterFunction([&BridgeRuns](float DT)
				{
					++BridgeRuns;
				}, Deps);
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting both merged sources to run"), LeftRuns + RightRuns, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting the bridging node to run"), BridgeRuns, 1);
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting the merged graph to keep running its unconditional nodes"), LeftRuns + RightRuns + BridgeRuns, 6);

				ExecutionManager->Unregister(Bridge);
				ExecutionManager->Unregister(Right);
				ExecutionManager->Unregister(Left);
				ExecutionManager->Unregister(Inserted);
				ExecutionManager->Unregister(Gated2);
				ExecutionManager->Unregister(Source);
				ExecutionManager->Unregister(Head);
			});

			// Signals pending on nodes placed after a removed node follow those nodes through the removal compaction,
			// which renumbers the survivors: the next run executes exactly the signaled nodes, in both walks
			It("SignalsSurviveARemovalCompaction", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				auto RunScenario = [](int32 OptimizedGraphRun, TArray<FString>& OutLog)
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), OptimizedGraphRun);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), OptimizedGraphRun);
					FExecutionManager* Manager = new FExecutionManager();
					ON_SCOPE_EXIT{ delete Manager; };

					auto Record = [&OutLog](const TCHAR* Name)
					{
						return [&OutLog, Name](float DT) { OutLog.Add(Name); };
					};

					FUpdateDependencies Deps;
					FUpdateConnector Head = Manager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
					// Registered before the gated chain, so it takes a lower slot than the nodes whose bits the removal moves
					Deps.RunAfter.Add(Head);
					FUpdateConnector Removed = Manager->RegisterFunction(Record(TEXT("Removed")), Deps);
					FUpdateConnector Source = Manager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);
					Deps.Clear();
					Deps.RunAfter.Add(Source);
					FUpdateConnector Gated1 = Manager->RegisterFunction(Record(TEXT("Gated1")), Deps);
					Deps.Clear();
					Deps.RunAfter.Add(Gated1);
					FUpdateConnector Gated2 = Manager->RegisterFunction(Record(TEXT("Gated2")), Deps);
					Deps.Clear();
					Deps.RunAfter.Add(Gated2);
					FUpdateConnector Gated3 = Manager->RegisterFunction(Record(TEXT("Gated3")), Deps);

					// Places the graph and leaves it suspended at its head
					Manager->Execute();

					OutLog.Add(TEXT("[frame 1]"));
					Manager->RunStandAloneGraph(Head);

					// Signaled before the removal, so the compaction runs with the chain's bits set
					Manager->Signal(Source);
					Manager->Unregister(Removed);

					OutLog.Add(TEXT("[frame 2]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 3]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					Manager->Unregister(Gated3);
					Manager->Unregister(Gated2);
					Manager->Unregister(Gated1);
					Manager->Unregister(Source);
					Manager->Unregister(Head);
				};

				TArray<FString> OptimizedLog;
				RunScenario(1, OptimizedLog);
				TArray<FString> FullLog;
				RunScenario(0, FullLog);

				TArray<FString> Expected = { TEXT("[frame 1]"), TEXT("Removed"), TEXT("[frame 2]"), TEXT("Gated1"), TEXT("Gated2"), TEXT("Gated3"), TEXT("[frame 3]") };
				if (!ExpectSameSequence(*this, TEXT("the full walk"), FullLog, TEXT("the expected sequence"), Expected))
				{
					return;
				}
				if (!ExpectSameSequence(*this, TEXT("the optimized run"), OptimizedLog, TEXT("the full walk"), FullLog))
				{
					return;
				}
			});

			// A rebuild re-inits the gated bits and backs up then reapplies the signaled bits: the optimized run after it
			// must visit exactly what the full walk runs, including a signal deferred on a node the rebuild places
			It("PendingSignalsSurviveTheFullRebuild", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				auto RunScenario = [](int32 OptimizedGraphRun, TArray<FString>& OutLog)
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), OptimizedGraphRun);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), OptimizedGraphRun);
					FExecutionManager* Manager = new FExecutionManager();
					ON_SCOPE_EXIT{ delete Manager; };

					auto Record = [&OutLog](const TCHAR* Name)
					{
						return [&OutLog, Name](float DT) { OutLog.Add(Name); };
					};

					FUpdateDependencies Deps;
					FUpdateConnector Head = Manager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
					FUpdateConnector Source = Manager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);

					Deps.RunAfter.Add(Head);
					FUpdateConnector Unconditional = Manager->RegisterFunction(Record(TEXT("Unconditional")), Deps);

					Deps.Clear();
					Deps.RunAfter.Add(Head);
					Deps.SignaledBy.Add(Source);
					FUpdateConnector Gated1 = Manager->RegisterFunction(Record(TEXT("Gated1")), Deps);
					FUpdateConnector Gated2 = Manager->RegisterFunction(Record(TEXT("Gated2")), Deps);

					Deps.Clear();
					Deps.RunAfter.Add(Gated1);
					FUpdateConnector Chained = Manager->RegisterFunction(Record(TEXT("Chained")), Deps);

					Deps.Clear();
					Deps.RunAfter.Add(Head);
					FUpdateConnector Sync = Manager->RegisterSyncNode(FName("Sync"), /*bSignalable*/false, Deps);

					// Places the graph and leaves it suspended at its head
					Manager->Execute();
					OutLog.Reset();

					OutLog.Add(TEXT("[frame 0]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 1]"));
					Manager->Signal(Source);
					Deps.Clear();
					Deps.RunAfter.Add(Head);
					Deps.SignaledBy.Add(Source);
					FUpdateConnector Late1 = Manager->RegisterFunction(Record(TEXT("Late1")), Deps);
					FUpdateConnector Late2 = Manager->RegisterFunction(Record(TEXT("Late2")), Deps);
					Manager->Signal(Late1);
					// Two pending inserts exceed max(threshold 1, 5 percent of the ten live nodes), so the drain dirties every
					// graph and the single ReOrderNodesAndBreakCycles rebuilds them with Source's signal delivered and Late1's
					// deferred: the late nodes are placed by that rebuild's flood-fill, not by a window insert
					{
						FScopedCVar<int32> BulkThresholdCVar(TEXT("EntityFrameWork.Execution.BulkInsertThreshold"), 1);
						ENTITY_TEST_EQUAL(TEXT("Expecting the scope to lower the bulk insert threshold"), GetCVarInt(TEXT("EntityFrameWork.Execution.BulkInsertThreshold")), 1);
						Manager->Execute();
					}
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 2]"));
					// The registration runs the structural validator over the rebuilt graph and window-inserts into it
					FUpdateConnector Late3 = Manager->RegisterFunction(Record(TEXT("Late3")), Deps);
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 3]"));
					Manager->Signal(Source);
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					Manager->Unregister(Late3);
					Manager->Unregister(Late2);
					Manager->Unregister(Late1);
					Manager->Unregister(Sync);
					Manager->Unregister(Chained);
					Manager->Unregister(Gated2);
					Manager->Unregister(Gated1);
					Manager->Unregister(Unconditional);
					Manager->Unregister(Source);
					Manager->Unregister(Head);
				};

				TArray<FString> OptimizedLog;
				RunScenario(1, OptimizedLog);
				TArray<FString> FullLog;
				RunScenario(0, FullLog);

				if (!ExpectSameSequence(*this, TEXT("the optimized run"), OptimizedLog, TEXT("the full walk"), FullLog))
				{
					return;
				}

				auto CountInFrame = [](const TArray<FString>& Log, const TCHAR* FrameTag, const TCHAR* Name) -> int32
				{
					int32 Count = 0;
					bool bInFrame = false;
					for (const FString& Entry : Log)
					{
						if (Entry.StartsWith(TEXT("[")))
						{
							bInFrame = Entry == FrameTag;
						}
						else if (bInFrame && Entry == Name)
						{
							++Count;
						}
					}
					return Count;
				};
				ENTITY_TEST_EQUAL(TEXT("Expecting the unconditional node to run in frame 0"), CountInFrame(FullLog, TEXT("[frame 0]"), TEXT("Unconditional")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the unconditional node to run through the rebuild"), CountInFrame(FullLog, TEXT("[frame 1]"), TEXT("Unconditional")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Gated1 to run on the signal delivered before the rebuild"), CountInFrame(FullLog, TEXT("[frame 1]"), TEXT("Gated1")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Chained to run with its predecessor"), CountInFrame(FullLog, TEXT("[frame 1]"), TEXT("Chained")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Gated2 to run on the signal delivered before the rebuild"), CountInFrame(FullLog, TEXT("[frame 1]"), TEXT("Gated2")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Late1 to run on its signal deferred until the rebuild placed it"), CountInFrame(FullLog, TEXT("[frame 1]"), TEXT("Late1")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Late2, registered after Source's signal, to stay idle"), CountInFrame(FullLog, TEXT("[frame 1]"), TEXT("Late2")), 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting Late3 not to run before its registration"), CountInFrame(FullLog, TEXT("[frame 1]"), TEXT("Late3")), 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting the unconditional node to run in frame 2"), CountInFrame(FullLog, TEXT("[frame 2]"), TEXT("Unconditional")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Gated1 to stay idle once its signal is consumed"), CountInFrame(FullLog, TEXT("[frame 2]"), TEXT("Gated1")), 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting Late1 to stay idle once its deferred signal is consumed"), CountInFrame(FullLog, TEXT("[frame 2]"), TEXT("Late1")), 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting the unconditional node to run in frame 3"), CountInFrame(FullLog, TEXT("[frame 3]"), TEXT("Unconditional")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Gated1 to run on Source's second signal"), CountInFrame(FullLog, TEXT("[frame 3]"), TEXT("Gated1")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Chained to run with its predecessor on Source's second signal"), CountInFrame(FullLog, TEXT("[frame 3]"), TEXT("Chained")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Gated2 to run on Source's second signal"), CountInFrame(FullLog, TEXT("[frame 3]"), TEXT("Gated2")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Late1 to run on Source's second signal"), CountInFrame(FullLog, TEXT("[frame 3]"), TEXT("Late1")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Late2 to run on Source's second signal"), CountInFrame(FullLog, TEXT("[frame 3]"), TEXT("Late2")), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the window-inserted Late3 to run on Source's second signal"), CountInFrame(FullLog, TEXT("[frame 3]"), TEXT("Late3")), 1);
			});

			// Nodes registered from inside Execute are placed by the next Execute's drain, under the validator: singletons
			// flushed by the frame rebuild, a bridge merging the anchor's graph into the spawner's, and a chain tail placed
			// on its own because its head was unregistered before the drain.
			// The nodes unregistered before the drain are never placed and never run.
			// Every other spawned node runs from the frame after its spawn.
			It("StagingGraphsSurviveDestroysFlushesAndMerges", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				int32 SpawnRound = 0;
				int32 SpawnerRuns = 0;
				int32 DoomedRuns = 0;
				int32 FlushedRuns = 0;
				int32 AnchorRuns = 0;
				int32 BridgeRuns = 0;
				int32 ChainHeadRuns = 0;
				int32 ChainTailRuns = 0;
				TArray<FUpdateConnector> Doomed;
				TArray<FUpdateConnector> Flushed;
				TArray<FUpdateConnector> Anchors;
				TArray<FUpdateConnector> Bridges;
				TArray<FUpdateConnector> ChainHeads;
				TArray<FUpdateConnector> ChainTails;

				// Keeps the spawner off the Root auto-edge, so a bridge ordering itself after the spawner does not sever that
				// edge and dirty the root graph: every round then takes the merge path
				FUpdateDependencies Deps;
				FUpdateConnector Base = ExecutionManager->RegisterSyncNode(FName("Base"), /*bSignalable*/false, Deps);

				FUpdateConnector Spawner;
				Deps.RunAfter.Add(Base);
				Spawner = ExecutionManager->RegisterFunction([&SpawnRound, &SpawnerRuns, &DoomedRuns, &FlushedRuns, &AnchorRuns, &BridgeRuns,
					&ChainHeadRuns, &ChainTailRuns, &Doomed, &Flushed, &Anchors, &Bridges, &ChainHeads, &ChainTails, &Spawner, ExecutionManager](float DT)
				{
					++SpawnerRuns;
					if (SpawnRound == 0)
					{
						return;
					}
					SpawnRound = 0;

					// Registered from inside Execute, these wait for the next Execute's drain: Doomed, Flushed, Anchor and ChainHead
					// with no dependency, ChainTail behind ChainHead, and Bridge between the anchor and the spawner
					FUpdateDependencies SpawnDeps;
					Doomed.Add(ExecutionManager->RegisterFunction([&DoomedRuns](float DT) { ++DoomedRuns; }, SpawnDeps));
					Flushed.Add(ExecutionManager->RegisterFunction([&FlushedRuns](float DT) { ++FlushedRuns; }, SpawnDeps));
					Anchors.Add(ExecutionManager->RegisterFunction([&AnchorRuns](float DT) { ++AnchorRuns; }, SpawnDeps));
					SpawnDeps.RunAfter.Add(Anchors.Last());
					SpawnDeps.RunAfter.Add(Spawner);
					Bridges.Add(ExecutionManager->RegisterFunction([&BridgeRuns](float DT) { ++BridgeRuns; }, SpawnDeps));
					SpawnDeps.Clear();
					ChainHeads.Add(ExecutionManager->RegisterFunction([&ChainHeadRuns](float DT) { ++ChainHeadRuns; }, SpawnDeps));
					SpawnDeps.RunAfter.Add(ChainHeads.Last());
					ChainTails.Add(ExecutionManager->RegisterFunction([&ChainTailRuns](float DT) { ++ChainTailRuns; }, SpawnDeps));
				}, Deps);

				// Places Base and the spawner, which spawns nothing yet
				ExecutionManager->Execute();

				SpawnRound = 1;
				ExecutionManager->Execute();
				// Unregistered before the next Execute places them
				ExecutionManager->Unregister(Doomed[0]);
				ExecutionManager->Unregister(ChainHeads[0]);

				SpawnRound = 2;
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting the spawner to run in every frame"), SpawnerRuns, 3);
				ENTITY_TEST_EQUAL(TEXT("Expecting round 1's flushed singleton to run from the frame after its spawn"), FlushedRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting round 1's anchor to run from the frame after its spawn"), AnchorRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting round 1's bridge to run from the frame after its spawn"), BridgeRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting round 1's chain tail, its head unregistered before the drain, to run from the frame after its spawn"), ChainTailRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the doomed nodes never to run"), DoomedRuns, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting the unregistered chain heads never to run"), ChainHeadRuns, 0);
				ExecutionManager->Unregister(Doomed[1]);
				ExecutionManager->Unregister(ChainHeads[1]);

				SpawnRound = 3;
				ExecutionManager->Execute();
				ExecutionManager->Unregister(Doomed[2]);
				ExecutionManager->Unregister(ChainHeads[2]);

				ExecutionManager->Execute();
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting the spawner to run in every frame"), SpawnerRuns, 6);
				ENTITY_TEST_EQUAL(TEXT("Expecting every flushed singleton to run in every frame after its spawn"), FlushedRuns, 9);
				ENTITY_TEST_EQUAL(TEXT("Expecting every anchor to run in every frame after its spawn"), AnchorRuns, 9);
				ENTITY_TEST_EQUAL(TEXT("Expecting every bridge to run in every frame after its spawn"), BridgeRuns, 9);
				ENTITY_TEST_EQUAL(TEXT("Expecting every chain tail to run in every frame after its spawn"), ChainTailRuns, 9);
				ENTITY_TEST_EQUAL(TEXT("Expecting the doomed nodes never to run"), DoomedRuns, 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting the unregistered chain heads never to run"), ChainHeadRuns, 0);

				for (FUpdateConnector& Connector : ChainTails)
				{
					ExecutionManager->Unregister(Connector);
				}
				for (FUpdateConnector& Connector : Bridges)
				{
					ExecutionManager->Unregister(Connector);
				}
				for (FUpdateConnector& Connector : Anchors)
				{
					ExecutionManager->Unregister(Connector);
				}
				for (FUpdateConnector& Connector : Flushed)
				{
					ExecutionManager->Unregister(Connector);
				}
				ExecutionManager->Unregister(Spawner);
				ExecutionManager->Unregister(Base);
				// So the removal flush and the validator run over the emptied graphs
				ExecutionManager->Execute();
			});

			// Mirror of GatedNodeLosingItsSourceRunsUnconditionally: a node running every frame that gains a signal source,
			// directly or through a signalable predecessor, must become gated with its bit and skip unless signaled,
			// identically in both walks
			It("UngatedNodeGainingASourceRunsOnlyWhenSignaled", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				auto RunScenario = [](int32 OptimizedGraphRun, TArray<FString>& OutLog, bool& bOutGainedSourceIsGated, bool& bOutChainedIsGated)
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), OptimizedGraphRun);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), OptimizedGraphRun);
					FExecutionManager* Manager = new FExecutionManager();
					ON_SCOPE_EXIT{ delete Manager; };

					auto Record = [&OutLog](const TCHAR* Name)
					{
						return [&OutLog, Name](float DT) { OutLog.Add(Name); };
					};

					FUpdateDependencies Deps;
					FUpdateConnector Head = Manager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);

					Deps.RunAfter.Add(Head);
					FUpdateConnector X = Manager->RegisterSyncNode(FName("X"), /*bSignalable*/true, Deps);
					FUpdateConnector D = Manager->RegisterFunction(Record(TEXT("D")), Deps);

					// In the root graph: runs during Execute
					Deps.Clear();
					FUpdateConnector E = Manager->RegisterFunction(Record(TEXT("E")), Deps);

					// Places the graph and leaves it suspended at its head
					Manager->Execute();
					OutLog.Reset();

					OutLog.Add(TEXT("[frame 1]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 2]"));
					// D gains a signal source in place: its graph is rebuilt and D is gated from then on
					Deps.Clear();
					Deps.Signaling.Add(D);
					FUpdateConnector Source = Manager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);
					// E leaves the root graph for X's and becomes chain-gated behind it
					Manager->RunAfter(E, X);
					Manager->Execute();
					bOutGainedSourceIsGated = FExecutionTestUtils::GetNodeFromConnector(D)->bIsSignalable;
					bOutChainedIsGated = FExecutionTestUtils::GetNodeFromConnector(E)->bIsSignalable;
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 3]"));
					// A registration after the rebuild runs the structural validator over the rebuilt gated bits
					Deps.Clear();
					FUpdateConnector Probe = Manager->RegisterSyncNode(FName("Probe"), /*bSignalable*/false, Deps);
					Manager->Signal(Source);
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 4]"));
					Manager->Signal(X);
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 5]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					Manager->Unregister(Probe);
					Manager->Unregister(Source);
					Manager->Unregister(E);
					Manager->Unregister(D);
					Manager->Unregister(X);
					Manager->Unregister(Head);
				};

				TArray<FString> OptimizedLog;
				bool bOptimizedGainedSourceIsGated = false;
				bool bOptimizedChainedIsGated = false;
				RunScenario(1, OptimizedLog, bOptimizedGainedSourceIsGated, bOptimizedChainedIsGated);
				TArray<FString> FullLog;
				bool bFullGainedSourceIsGated = false;
				bool bFullChainedIsGated = false;
				RunScenario(0, FullLog, bFullGainedSourceIsGated, bFullChainedIsGated);

				ENTITY_TEST_TRUE(TEXT("Expecting the node gaining a signal source to be gated in the optimized run"), bOptimizedGainedSourceIsGated);
				ENTITY_TEST_TRUE(TEXT("Expecting the node ordered after a signalable node to be gated in the optimized run"), bOptimizedChainedIsGated);
				ENTITY_TEST_TRUE(TEXT("Expecting the node gaining a signal source to be gated in the full walk"), bFullGainedSourceIsGated);
				ENTITY_TEST_TRUE(TEXT("Expecting the node ordered after a signalable node to be gated in the full walk"), bFullChainedIsGated);

				if (!ExpectSameSequence(*this, TEXT("the optimized run"), OptimizedLog, TEXT("the full walk"), FullLog))
				{
					return;
				}

				TArray<FString> Expected = { TEXT("[frame 1]"), TEXT("E"), TEXT("D"), TEXT("[frame 2]"), TEXT("[frame 3]"), TEXT("D"), TEXT("[frame 4]"), TEXT("E"), TEXT("[frame 5]") };
				if (!ExpectSameSequence(*this, TEXT("the full walk"), FullLog, TEXT("the expected sequence"), Expected))
				{
					return;
				}
			});

			// A dependent placed by a window insert after its signalable predecessor was signaled is run by the full walk in
			// the same run, through the dependent-join at the predecessor's visit.
			// The optimized run must do the same: the join schedules the dependent (see VisitNode in RunGraph).
			It("DependentPlacedAfterItsSourceWasSignaledRunsThisRun", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				auto RunScenario = [](int32 OptimizedGraphRun, TArray<FString>& OutLog, bool& bOutDependentIsChainGated)
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), OptimizedGraphRun);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), OptimizedGraphRun);
					FExecutionManager* Manager = new FExecutionManager();
					ON_SCOPE_EXIT{ delete Manager; };

					auto Record = [&OutLog](const TCHAR* Name)
					{
						return [&OutLog, Name](float DT) { OutLog.Add(Name); };
					};

					FUpdateDependencies Deps;
					FUpdateConnector Head = Manager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
					Deps.RunAfter.Add(Head);
					FUpdateConnector X = Manager->RegisterSyncNode(FName("X"), /*bSignalable*/true, Deps);

					// Places the graph and leaves it suspended at its head
					Manager->Execute();
					OutLog.Reset();

					OutLog.Add(TEXT("[frame 1]"));
					Manager->Signal(X);
					// Registered after the signal, so no propagation reached it: the drain window-inserts it behind X as
					// chain-gated with a clear bit
					Deps.Clear();
					Deps.RunAfter.Add(X);
					FUpdateConnector D = Manager->RegisterFunction(Record(TEXT("D")), Deps);
					Manager->Execute();
					bOutDependentIsChainGated = FExecutionTestUtils::GetNodeFromConnector(D)->bIsSignalable;
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 2]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 3]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					Manager->Unregister(D);
					Manager->Unregister(X);
					Manager->Unregister(Head);
				};

				TArray<FString> OptimizedLog;
				bool bOptimizedDependentIsChainGated = false;
				RunScenario(1, OptimizedLog, bOptimizedDependentIsChainGated);
				TArray<FString> FullLog;
				bool bFullDependentIsChainGated = false;
				RunScenario(0, FullLog, bFullDependentIsChainGated);

				// Reported whatever the outcome, so a green result still shows what ran
				AddInfo(FString::Printf(TEXT("Optimized run: [%s]. Full walk: [%s]"), *FString::Join(OptimizedLog, TEXT(", ")), *FString::Join(FullLog, TEXT(", "))));
				ENTITY_TEST_TRUE(TEXT("Expecting the dependent to be chain-gated behind its predecessor in the optimized run"), bOptimizedDependentIsChainGated);
				ENTITY_TEST_TRUE(TEXT("Expecting the dependent to be chain-gated behind its predecessor in the full walk"), bFullDependentIsChainGated);

				TArray<FString> Expected = { TEXT("[frame 1]"), TEXT("D"), TEXT("[frame 2]"), TEXT("[frame 3]") };
				if (!ExpectSameSequence(*this, TEXT("the full walk"), FullLog, TEXT("the expected sequence"), Expected))
				{
					return;
				}

				// Last, so a failure here with the premise and the reference green can only be the dependent-join
				// missing the scheduled-node mask
				if (!ExpectSameSequence(*this, TEXT("the optimized run"), OptimizedLog, TEXT("the full walk"), FullLog))
				{
					return;
				}
			});

			// A dependent that becomes chain-gated after its predecessor was signaled (its unconditional predecessor
			// unregisters) has no signaled bit.
			// The full walk runs it through the dependent-join in the same run, and the optimized run must too.
			It("DependentChainGatedAfterItsSourceWasSignaledRunsThisRun", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting the scope to turn the structural validator on"), GetCVarInt(TEXT("EntityFrameWork.Execution.ValidateOnRegistration")), 1);

				auto RunScenario = [](int32 OptimizedGraphRun, TArray<FString>& OutLog, bool& bOutDependentIsChainGated)
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), OptimizedGraphRun);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), OptimizedGraphRun);
					FExecutionManager* Manager = new FExecutionManager();
					ON_SCOPE_EXIT{ delete Manager; };

					auto Record = [&OutLog](const TCHAR* Name)
					{
						return [&OutLog, Name](float DT) { OutLog.Add(Name); };
					};

					FUpdateDependencies Deps;
					FUpdateConnector Head = Manager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
					Deps.RunAfter.Add(Head);
					FUpdateConnector X = Manager->RegisterSyncNode(FName("X"), /*bSignalable*/true, Deps);
					FUpdateConnector Y = Manager->RegisterFunction(Record(TEXT("Y")), Deps);

					// Unconditional through Y
					Deps.Clear();
					Deps.RunAfter.Add(X);
					Deps.RunAfter.Add(Y);
					FUpdateConnector D = Manager->RegisterFunction(Record(TEXT("D")), Deps);

					// Places the graph and leaves it suspended at its head
					Manager->Execute();
					OutLog.Reset();

					OutLog.Add(TEXT("[frame 1]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 2]"));
					// The signal must land while D is still unconditional, so no propagation reaches it.
					// The removal then recomputes D as chain-gated without a bit.
					Manager->Signal(X);
					Manager->Unregister(Y);
					Manager->Execute();
					bOutDependentIsChainGated = FExecutionTestUtils::GetNodeFromConnector(D)->bIsSignalable;
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 3]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					OutLog.Add(TEXT("[frame 4]"));
					Manager->Execute();
					Manager->RunStandAloneGraph(Head);

					Manager->Unregister(D);
					Manager->Unregister(X);
					Manager->Unregister(Head);
				};

				TArray<FString> OptimizedLog;
				bool bOptimizedDependentIsChainGated = false;
				RunScenario(1, OptimizedLog, bOptimizedDependentIsChainGated);
				TArray<FString> FullLog;
				bool bFullDependentIsChainGated = false;
				RunScenario(0, FullLog, bFullDependentIsChainGated);

				// Reported whatever the outcome, so a green result still shows what ran
				AddInfo(FString::Printf(TEXT("Optimized run: [%s]. Full walk: [%s]"), *FString::Join(OptimizedLog, TEXT(", ")), *FString::Join(FullLog, TEXT(", "))));
				ENTITY_TEST_TRUE(TEXT("Expecting the dependent to be chain-gated once its unconditional predecessor is gone in the optimized run"), bOptimizedDependentIsChainGated);
				ENTITY_TEST_TRUE(TEXT("Expecting the dependent to be chain-gated once its unconditional predecessor is gone in the full walk"), bFullDependentIsChainGated);

				TArray<FString> Expected = { TEXT("[frame 1]"), TEXT("Y"), TEXT("D"), TEXT("[frame 2]"), TEXT("D"), TEXT("[frame 3]"), TEXT("[frame 4]") };
				if (!ExpectSameSequence(*this, TEXT("the full walk"), FullLog, TEXT("the expected sequence"), Expected))
				{
					return;
				}

				// Last, so a failure here with the premise and the reference green can only be the dependent-join
				// missing the scheduled-node mask
				if (!ExpectSameSequence(*this, TEXT("the optimized run"), OptimizedLog, TEXT("the full walk"), FullLog))
				{
					return;
				}
			});

			// Like IdleRunCost: a stand alone graph of 5000 gated nodes, 8 of them signaled through a second source,
			// timed under the optimized run and the full walk (timing logged)
			It("OptimizedRunCost", [this]()
			{
				EXECUTION_MANAGER_TEST_HARNESS
				constexpr int32 NumGatedNodes = 5000;
				constexpr int32 NumHotNodes = 8;
				constexpr int32 NumRuns = 50;
				int32 GatedRuns = 0;
				int32 HotRuns = 0;

				FUpdateDependencies Deps;
				FUpdateConnector Head = ExecutionManager->RegisterContinuation("Head", Deps, /*bStandAlone*/true);
				FUpdateConnector Source = ExecutionManager->RegisterSyncNode(FName("Source"), /*bSignalable*/true, Deps);
				FUpdateConnector HotSource = ExecutionManager->RegisterSyncNode(FName("HotSource"), /*bSignalable*/true, Deps);

				// The hot nodes are spread through the run order
				FUpdateDependencies GatedDeps;
				GatedDeps.RunAfter.Add(Head);
				GatedDeps.SignaledBy.Add(Source);
				FUpdateDependencies HotDeps;
				HotDeps.RunAfter.Add(Head);
				HotDeps.SignaledBy.Add(HotSource);
				TArray<FUpdateConnector> GatedNodes;
				GatedNodes.Reserve(NumGatedNodes);
				for (int32 Index = 0; Index < NumGatedNodes; ++Index)
				{
					if (Index % (NumGatedNodes / NumHotNodes) == 0)
					{
						GatedNodes.Add(ExecutionManager->RegisterFunction([&HotRuns](float DT)
						{
							++HotRuns;
						}, HotDeps));
					}
					else
					{
						GatedNodes.Add(ExecutionManager->RegisterFunction([&GatedRuns](float DT)
						{
							++GatedRuns;
						}, GatedDeps));
					}
				}

				// Places the nodes and leaves the stand alone graph suspended at its head
				ExecutionManager->Execute();

				// Seconds per run, the signal raised outside the timed window
				auto MeasureRuns = [ExecutionManager, &HotSource, &Head](bool bSignalHot) -> double
				{
					double Seconds = 0.0;
					for (int32 Run = 0; Run < NumRuns; ++Run)
					{
						if (bSignalHot)
						{
							ExecutionManager->Signal(HotSource);
						}
						const uint64 StartCycles = FPlatformTime::Cycles64();
						ExecutionManager->RunStandAloneGraph(Head);
						Seconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
					}
					return Seconds / NumRuns;
				};

				double OptimizedIdleSeconds = 0.0;
				double OptimizedHotSeconds = 0.0;
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), 1);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the optimized walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), 1);
					OptimizedIdleSeconds = MeasureRuns(false);
					OptimizedHotSeconds = MeasureRuns(true);
					ENTITY_TEST_EQUAL(TEXT("Expecting the optimized runs to run the hot nodes once per signal"), HotRuns, NumHotNodes * NumRuns);
					ENTITY_TEST_EQUAL(TEXT("Expecting the optimized runs to leave the other gated nodes idle"), GatedRuns, 0);
				}

				HotRuns = 0;
				double FullIdleSeconds = 0.0;
				double FullHotSeconds = 0.0;
				{
					FScopedCVar<int32> OptimizedCVar(TEXT("EntityFrameWork.Execution.OptimizedGraphRun"), 0);
					ENTITY_TEST_EQUAL(TEXT("Expecting the scope to select the full walk"), GetCVarInt(TEXT("EntityFrameWork.Execution.OptimizedGraphRun")), 0);
					FullIdleSeconds = MeasureRuns(false);
					FullHotSeconds = MeasureRuns(true);
					ENTITY_TEST_EQUAL(TEXT("Expecting the full walk to run the hot nodes once per signal"), HotRuns, NumHotNodes * NumRuns);
					ENTITY_TEST_EQUAL(TEXT("Expecting the full walk to leave the other gated nodes idle"), GatedRuns, 0);
				}

				const FString Timing = FString::Printf(TEXT("Stand alone graph of %d gated nodes, %d signaled: optimized run idle %.1f us / signaled %.1f us, full walk idle %.1f us / signaled %.1f us (%d runs each)"),
					NumGatedNodes, NumHotNodes, OptimizedIdleSeconds * 1e6, OptimizedHotSeconds * 1e6, FullIdleSeconds * 1e6, FullHotSeconds * 1e6, NumRuns);
				AddInfo(Timing);
				UE_LOGF(LogExecutionManager, Display, "%ls", *Timing);

				for (FUpdateConnector& Gated : GatedNodes)
				{
					ExecutionManager->Unregister(Gated);
				}
				ExecutionManager->Unregister(HotSource);
				ExecutionManager->Unregister(Source);
				ExecutionManager->Unregister(Head);
			});
		});

		Describe("ScalabilityAndIndices", [this]()
		{
			// Verifies O(N) in-place SignaledGraphs drain in both Execute() and Continue():
			// - re-entrant PropagateSignal growing SignaledGraphs (including reallocation) mid-drain
			// - a later graph re-signaling an already-completed graph in the same flush
			// - self-resignaling kept for the next frame alongside suspended graphs
			It("SignaledGraphsDrainWithReentrantGrowthAndReSignal", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;

				// G0: runs once initially, then gets re-signaled by G1 in the same Execute() flush
				int32 G0Runs = 0;
				FUpdateConnector G0Head = ExecutionManager->RegisterSyncNode(FName("G0Head"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(G0Head);
				FUpdateConnector G0Func = ExecutionManager->RegisterFunction([&G0Runs](float DT)
				{
					++G0Runs;
				}, Deps);

				// Batch of 64 downstream signalable graphs signaled by G1 mid-drain (forces SignaledGraphs growth)
				constexpr int32 NumFanOut = 64;
				TArray<FUpdateConnector> FanOutHeads;
				TArray<FUpdateConnector> FanOutFuncs;
				TArray<int32> FanOutRunCounts;
				FanOutHeads.Reserve(NumFanOut);
				FanOutFuncs.Reserve(NumFanOut);
				FanOutRunCounts.Init(0, NumFanOut);
				for (int32 i = 0; i < NumFanOut; ++i)
				{
					Deps.Clear();
					FUpdateConnector Head = ExecutionManager->RegisterSyncNode(FName(*FString::Printf(TEXT("FanOutHead_%d"), i)), /*bSignalable*/true, Deps);
					Deps.RunAfter.Add(Head);
					FUpdateConnector Func = ExecutionManager->RegisterFunction([&FanOutRunCounts, i](float DT)
					{
						++FanOutRunCounts[i];
					}, Deps);
					FanOutHeads.Add(MoveTemp(Head));
					FanOutFuncs.Add(MoveTemp(Func));
				}

				// G1: signals G0 again (already completed earlier in this flush) and all 64 FanOut graphs,
				// and registers+unregisters a node mid-drain (exercises ConditionalValidate during bFlushingSignaledGraphs).
				int32 G1Runs = 0;
				Deps.Clear();
				FUpdateConnector G1Head = ExecutionManager->RegisterSyncNode(FName("G1Head"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(G1Head);
				FUpdateConnector G1Func = ExecutionManager->RegisterFunction([ExecutionManager, &G1Runs, &G0Head, &FanOutHeads](float DT)
				{
					++G1Runs;
					FUpdateDependencies MidDrainDeps;
					FUpdateConnector MidDrainNode = ExecutionManager->RegisterSyncNode(FName("MidDrainNode"), /*bSignalable*/true, MidDrainDeps);
					ExecutionManager->Unregister(MidDrainNode);
					ExecutionManager->Signal(G0Head);
					for (FUpdateConnector& FanHead : FanOutHeads)
					{
						ExecutionManager->Signal(FanHead);
					}
				}, Deps);

				// GSelf: re-signals its own head during its run so it is kept for the next frame
				int32 GSelfRuns = 0;
				Deps.Clear();
				FUpdateConnector GSelfHead = ExecutionManager->RegisterSyncNode(FName("GSelfHead"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(GSelfHead);
				FUpdateConnector GSelfFunc = ExecutionManager->RegisterFunction([ExecutionManager, &GSelfRuns, &GSelfHead](float DT)
				{
					++GSelfRuns;
					if (GSelfRuns == 1 || GSelfRuns == 3)
					{
						ExecutionManager->Signal(GSelfHead);
					}
				}, Deps);

				// GCont: signalable graph with a continuation to test Continue() drain + re-entrant signal
				int32 GContBefore = 0;
				int32 GContAfter = 0;
				int32 GContTargetRuns = 0;
				Deps.Clear();
				FUpdateConnector GContTargetHead = ExecutionManager->RegisterSyncNode(FName("GContTargetHead"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(GContTargetHead);
				FUpdateConnector GContTargetFunc = ExecutionManager->RegisterFunction([&GContTargetRuns](float DT)
				{
					++GContTargetRuns;
				}, Deps);

				Deps.Clear();
				FUpdateConnector GContHead = ExecutionManager->RegisterSyncNode(FName("GContHead"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(GContHead);
				FUpdateConnector GContPre = ExecutionManager->RegisterFunction([&GContBefore](float DT)
				{
					++GContBefore;
				}, Deps);
				Deps.Clear();
				Deps.RunAfter.Add(GContPre);
				FUpdateConnector GContNode = ExecutionManager->RegisterContinuation("GContNode", Deps);
				Deps.Clear();
				Deps.RunAfter.Add(GContNode);
				FUpdateConnector GContPost = ExecutionManager->RegisterFunction([ExecutionManager, &GContAfter, &GContTargetHead](float DT)
				{
					++GContAfter;
					ExecutionManager->Signal(GContTargetHead);
				}, Deps);

				// Build all graphs first
				ExecutionManager->Execute();

				// Signal G0, G1, GSelf, and GCont
				ExecutionManager->Signal(G0Head);
				ExecutionManager->Signal(G1Head);
				ExecutionManager->Signal(GSelfHead);
				ExecutionManager->Signal(GContHead);

				const bool bFinishedExecute = ExecutionManager->Execute();
				ENTITY_TEST_FALSE(TEXT("Expecting GCont suspension to leave Execute incomplete"), bFinishedExecute);
				ENTITY_TEST_EQUAL(TEXT("Expecting G0 to run twice (initial + re-signaled by G1 in same drain)"), G0Runs, 2);
				ENTITY_TEST_EQUAL(TEXT("Expecting G1 to run once"), G1Runs, 1);
				for (int32 i = 0; i < NumFanOut; ++i)
				{
					ENTITY_TEST_EQUAL(TEXT("Expecting each fan-out graph signaled mid-drain to run once in same Execute"), FanOutRunCounts[i], 1);
				}
				ENTITY_TEST_EQUAL(TEXT("Expecting GSelf to run once this frame (re-signal kept for next frame)"), GSelfRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting GContPre to run once before suspending"), GContBefore, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting GContPost not to have run yet"), GContAfter, 0);

				// Continue GCont: GContPost signals GContTargetHead which must drain in the same Continue(),
				// and GSelf (requeued from KeptSignaledGraphs after Execute) also drains here.
				const bool bFinishedContinue = ExecutionManager->Continue(GContNode);
				ENTITY_TEST_TRUE(TEXT("Expecting Continue to finish GCont, its newly signaled target, and GSelf"), bFinishedContinue);
				ENTITY_TEST_EQUAL(TEXT("Expecting GContPost to run once"), GContAfter, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting GContTarget to run in same Continue drain"), GContTargetRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting GSelf kept signal to drain during Continue"), GSelfRuns, 2);

				// Also verify KeptSignaledGraphs carries directly into a subsequent Execute() without Continue()
				ExecutionManager->Signal(GSelfHead);
				ENTITY_TEST_TRUE(TEXT("Expecting Execute to finish cleanly"), ExecutionManager->Execute());
				ENTITY_TEST_EQUAL(TEXT("Expecting GSelf to run once and keep its self-signal for next Execute"), GSelfRuns, 3);
				ENTITY_TEST_TRUE(TEXT("Expecting next Execute to drain GSelf's kept signal"), ExecutionManager->Execute());
				ENTITY_TEST_EQUAL(TEXT("Expecting GSelf kept signal to run on the following Execute"), GSelfRuns, 4);

				for (int32 i = 0; i < NumFanOut; ++i)
				{
					ExecutionManager->Unregister(FanOutFuncs[i]);
					ExecutionManager->Unregister(FanOutHeads[i]);
				}
				ExecutionManager->Unregister(GContPost);
				ExecutionManager->Unregister(GContNode);
				ExecutionManager->Unregister(GContPre);
				ExecutionManager->Unregister(GContHead);
				ExecutionManager->Unregister(GContTargetFunc);
				ExecutionManager->Unregister(GContTargetHead);
				ExecutionManager->Unregister(GSelfFunc);
				ExecutionManager->Unregister(GSelfHead);
				ExecutionManager->Unregister(G1Func);
				ExecutionManager->Unregister(G1Head);
				ExecutionManager->Unregister(G0Func);
				ExecutionManager->Unregister(G0Head);
			});

			// Verifies O(1) swap-remove back-indices on SubGraphs, SignaledGraphs, and NonSignalableGraphs
			// across front/middle/back removals, Strategy D merges, and mixed staging/clean/dirty graphs.
			It("SubGraphSwapRemoveChurnAcrossRunLists", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				constexpr int32 NumGroups = 60;

				struct FGraphPair
				{
					FUpdateConnector Head;
					FUpdateConnector Func;
					int32 Runs = 0;
				};
				TArray<FGraphPair> SignalableGraphs;
				TArray<FGraphPair> NonSignalablePairs;
				SignalableGraphs.SetNum(NumGroups);
				NonSignalablePairs.SetNum(NumGroups);

				for (int32 i = 0; i < NumGroups; ++i)
				{
					FUpdateDependencies Deps;
					SignalableGraphs[i].Head = ExecutionManager->RegisterSyncNode(FName(*FString::Printf(TEXT("SigHead_%d"), i)), /*bSignalable*/true, Deps);
					Deps.RunAfter.Add(SignalableGraphs[i].Head);
					SignalableGraphs[i].Func = ExecutionManager->RegisterFunction([&SignalableGraphs, i](float DT)
					{
						++SignalableGraphs[i].Runs;
					}, Deps);

					Deps.Clear();
					NonSignalablePairs[i].Head = ExecutionManager->RegisterContinuation(FName(*FString::Printf(TEXT("NonSigHead_%d"), i)), Deps, /*bStandAlone*/true);
					Deps.RunAfter.Add(NonSignalablePairs[i].Head);
					NonSignalablePairs[i].Func = ExecutionManager->RegisterFunction([&NonSignalablePairs, i](float DT)
					{
						++NonSignalablePairs[i].Runs;
					}, Deps);
				}

				ExecutionManager->Execute();

				// Signal half the signalable graphs so they sit in SignaledGraphs before destruction
				for (int32 i = 0; i < NumGroups; i += 2)
				{
					ExecutionManager->Signal(SignalableGraphs[i].Head);
				}

				// Destroy front, middle, and back subgraphs from both run lists
				auto DestroyPair = [ExecutionManager](FGraphPair& Pair)
				{
					ExecutionManager->Unregister(Pair.Func);
					ExecutionManager->Unregister(Pair.Head);
				};
				for (int32 i = 0; i < NumGroups; ++i)
				{
					if (i < 10 || (i >= 25 && i < 35) || i >= NumGroups - 10)
					{
						DestroyPair(SignalableGraphs[i]);
						DestroyPair(NonSignalablePairs[i]);
					}
				}

				// Also merge two surviving signalable graphs via Strategy D
				FUpdateDependencies MergeDeps;
				MergeDeps.RunAfter.Add(SignalableGraphs[12].Func);
				MergeDeps.RunBefore.Add(SignalableGraphs[14].Head);
				int32 BridgeRuns = 0;
				FUpdateConnector Bridge = ExecutionManager->RegisterFunction([&BridgeRuns](float DT)
				{
					++BridgeRuns;
				}, MergeDeps);

				ExecutionManager->Execute();

				// Surviving even signalable graphs that were signaled must have run
				ENTITY_TEST_EQUAL(TEXT("Expecting surviving signaled graph 12 to run"), SignalableGraphs[12].Runs, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting Strategy D bridge to run"), BridgeRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting surviving signaled graph 14 to run"), SignalableGraphs[14].Runs, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting surviving signaled graph 40 to run"), SignalableGraphs[40].Runs, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting destroyed graph 0 not to run"), SignalableGraphs[0].Runs, 0);

				// Surviving non-signalable graphs must also remain runnable after swap-removals
				ExecutionManager->RunStandAloneGraph(NonSignalablePairs[12].Head);
				ExecutionManager->RunStandAloneGraph(NonSignalablePairs[40].Head);
				ENTITY_TEST_EQUAL(TEXT("Expecting surviving non-signalable graph 12 to run"), NonSignalablePairs[12].Runs, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting surviving non-signalable graph 40 to run"), NonSignalablePairs[40].Runs, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting destroyed non-signalable graph 0 not to run"), NonSignalablePairs[0].Runs, 0);

				// Clean up remaining survivors
				ExecutionManager->Unregister(Bridge);
				for (int32 i = 0; i < NumGroups; ++i)
				{
					if (!(i < 10 || (i >= 25 && i < 35) || i >= NumGroups - 10))
					{
						DestroyPair(SignalableGraphs[i]);
						DestroyPair(NonSignalablePairs[i]);
					}
				}
				ExecutionManager->Execute();
			});

			// Verifies AssignSubGraphs' seed list (dirty subgraph nodes + UnassignedNodes) handles:
			// - newly registered unassigned nodes across pools (IncrementalNodeInserts=0)
			// - unregistering a subset of unassigned nodes BEFORE AssignSubGraphs runs (no dangling pointers)
			// - partial rebuilds leaving unrelated clean subgraphs intact
			It("UnassignedNodesRemovedBeforeAssignSubGraphs", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				FScopedCVar<int32> IncCVar(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts"), 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting IncrementalNodeInserts=1 for partial rebuild portion"), GetCVarInt(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts")), 1);

				EXECUTION_MANAGER_TEST_HARNESS
				FUpdateDependencies Deps;

				// Establish a clean subgraph first under incremental mode
				int32 CleanRuns = 0;
				FUpdateConnector CleanHead = ExecutionManager->RegisterSyncNode(FName("CleanHead"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(CleanHead);
				FUpdateConnector CleanFunc = ExecutionManager->RegisterFunction([&CleanRuns](float DT)
				{
					++CleanRuns;
				}, Deps);
				ExecutionManager->Execute();

				// Switch to non-incremental mode so newly registered nodes fall back to UnassignedNodes
				{
					FScopedCVar<int32> NonIncCVar(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts"), 0);
					ENTITY_TEST_EQUAL(TEXT("Expecting IncrementalNodeInserts=0 for unassigned-node removal portion"), GetCVarInt(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts")), 0);
					FExecutionManager* NonIncMgr = new FExecutionManager();
					ON_SCOPE_EXIT{ delete NonIncMgr; };

					int32 SurvivorFuncRuns = 0;
					Obj->bHasRun = false;
					Obj2->bHasRun = false;
					FUpdateDependencies LocalDeps;
					FUpdateConnector KeepSync = NonIncMgr->RegisterSyncNode(FName("KeepSync"), /*bSignalable*/true, LocalDeps);
					FUpdateConnector DropSync = NonIncMgr->RegisterSyncNode(FName("DropSync"), /*bSignalable*/true, LocalDeps);
					FUpdateConnector DropCont = NonIncMgr->RegisterContinuation("DropCont", LocalDeps, /*bStandAlone*/true);
					FUpdateConnector KeepCont = NonIncMgr->RegisterContinuation("KeepCont", LocalDeps, /*bStandAlone*/true);

					LocalDeps.RunAfter.Add(KeepSync);
					FUpdateConnector KeepFunc = NonIncMgr->RegisterFunction([&SurvivorFuncRuns](float DT)
					{
						++SurvivorFuncRuns;
					}, LocalDeps);
					FUpdateConnector DropFunc = NonIncMgr->RegisterFunction([](float DT) {}, LocalDeps);

					LocalDeps.Clear();
					LocalDeps.RunAfter.Add(KeepSync);
					FUpdateConnector KeepObj = NonIncMgr->RegisterObject(Obj, &UExecTestObject::Update, LocalDeps);
					FUpdateConnector DropObj = NonIncMgr->RegisterObject(Obj2, &UExecTestObject::Update, LocalDeps);

					LocalDeps.Clear();
					LocalDeps.RunAfter.Add(KeepSync);
					FUpdateConnector DropLink = NonIncMgr->RegisterGraphLink(FName("DropLink"), KeepCont, LocalDeps);

					// Unregister half the unassigned nodes BEFORE AssignSubGraphs ever runs
					NonIncMgr->Unregister(DropLink);
					NonIncMgr->Unregister(DropObj);
					NonIncMgr->Unregister(DropFunc);
					NonIncMgr->Unregister(DropCont);
					NonIncMgr->Unregister(DropSync);

					// AssignSubGraphs must place all survivors cleanly without touching released pointers
					NonIncMgr->Signal(KeepSync);
					NonIncMgr->Execute();
					ENTITY_TEST_EQUAL(TEXT("Expecting surviving unassigned function node to run"), SurvivorFuncRuns, 1);
					ENTITY_TEST_TRUE(TEXT("Expecting surviving unassigned object node to run"), Obj->bHasRun);
					ENTITY_TEST_FALSE(TEXT("Expecting dropped unassigned object node not to run"), Obj2->bHasRun);

					NonIncMgr->Unregister(KeepObj);
					NonIncMgr->Unregister(KeepFunc);
					NonIncMgr->Unregister(KeepCont);
					NonIncMgr->Unregister(KeepSync);
					NonIncMgr->Execute();
				}

				// Also verify partial rebuild in incremental mode: trigger Strategy B WindowLo >= WindowHi ->
				// Strategy E -> AddUnassignedNode -> AssignSubGraphs partial rebuild while CleanHead stays clean.
				TArray<int32> DirtyOrder;
				Deps.Clear();
				FUpdateConnector DirtyA = ExecutionManager->RegisterSyncNode(FName("DirtyA"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(DirtyA);
				FUpdateConnector Branch1 = ExecutionManager->RegisterFunction([&DirtyOrder](float DT)
				{
					DirtyOrder.Add(1);
				}, Deps);
				FUpdateConnector Branch2 = ExecutionManager->RegisterFunction([&DirtyOrder](float DT)
				{
					DirtyOrder.Add(2);
				}, Deps);
				ExecutionManager->Execute();

				// Branch1 was inserted before Branch2 (Branch1.TopologicalIndex < Branch2.TopologicalIndex).
				// Inserting ReorderBridge with RunAfter(Branch2) + RunBefore(Branch1) is acyclic but violates
				// the current topological window (WindowLo >= WindowHi), forcing Strategy E fallback into
				// UnassignedNodes and a partial AssignSubGraphs rebuild of DirtyA's subgraph only.
				Deps.Clear();
				Deps.RunAfter.Add(Branch2);
				Deps.RunBefore.Add(Branch1);
				FUpdateConnector ReorderBridge = ExecutionManager->RegisterFunction([&DirtyOrder](float DT)
				{
					DirtyOrder.Add(99);
				}, Deps);

				ExecutionManager->Signal(CleanHead);
				ExecutionManager->Signal(DirtyA);
				ExecutionManager->Execute();
				ENTITY_TEST_EQUAL(TEXT("Expecting clean subgraph to survive partial rebuild and run"), CleanRuns, 1);
				ENTITY_TEST_EQUAL(TEXT("Expecting all 3 dirty-subgraph nodes to run after partial rebuild"), DirtyOrder.Num(), 3);
				if (DirtyOrder.Num() == 3)
				{
					ENTITY_TEST_EQUAL(TEXT("Expecting Branch2 first"), DirtyOrder[0], 2);
					ENTITY_TEST_EQUAL(TEXT("Expecting ReorderBridge second"), DirtyOrder[1], 99);
					ENTITY_TEST_EQUAL(TEXT("Expecting Branch1 third"), DirtyOrder[2], 1);
				}

				ExecutionManager->Unregister(ReorderBridge);
				ExecutionManager->Unregister(Branch2);
				ExecutionManager->Unregister(Branch1);
				ExecutionManager->Unregister(DirtyA);
				ExecutionManager->Unregister(CleanFunc);
				ExecutionManager->Unregister(CleanHead);
			});

			// Verifies a stand-alone continuation stays at UpdateNodeList[0] during full rebuilds
			// even when seeded before another head node (e.g. a signalable sync sharing a successor).
			It("StandAloneContinuationRemainsFirstWithOtherHead", [this]()
			{
				FScopedCVar<int32> ValidateCVar(TEXT("EntityFrameWork.Execution.ValidateOnRegistration"), 1);
				FScopedCVar<int32> NonIncCVar(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts"), 0);
				ENTITY_TEST_EQUAL(TEXT("Expecting IncrementalNodeInserts=0"), GetCVarInt(TEXT("EntityFrameWork.Execution.IncrementalNodeInserts")), 0);

				FExecutionManager* NonIncMgr = new FExecutionManager();
				ON_SCOPE_EXIT{ delete NonIncMgr; };

				int32 FuncRuns = 0;
				FUpdateDependencies Deps;
				FUpdateConnector StandAloneHead = NonIncMgr->RegisterContinuation(FName("StandAloneHead"), Deps, /*bStandAlone*/true);
				FUpdateConnector SignalHead = NonIncMgr->RegisterSyncNode(FName("SignalHead"), /*bSignalable*/true, Deps);
				Deps.RunAfter.Add(StandAloneHead);
				Deps.RunAfter.Add(SignalHead);
				FUpdateConnector CombinedFunc = NonIncMgr->RegisterFunction([&FuncRuns](float DT)
				{
					++FuncRuns;
				}, Deps);

				// Triggers AssignSubGraphs (seeded from StandAloneHead first) + ReOrderNodesAndBreakCycles
				NonIncMgr->Execute();
				ENTITY_TEST_TRUE(TEXT("Expecting StandAloneHead to remain continuable at UpdateNodeList[0]"), NonIncMgr->CanBeContinued(StandAloneHead));

				NonIncMgr->RunStandAloneGraph(StandAloneHead);
				ENTITY_TEST_EQUAL(TEXT("Expecting CombinedFunc to run when StandAloneHead is entered"), FuncRuns, 1);

				NonIncMgr->Unregister(CombinedFunc);
				NonIncMgr->Unregister(SignalHead);
				NonIncMgr->Unregister(StandAloneHead);
				NonIncMgr->Execute();
			});
		});

		//@todo-ec : Tests to write
		// Multi object execution
		// Multi object
		// ObjectUpdate merging
		// ObjectUpdate unmerging
		// Unregistration + registration
		// Cycles handling
	}

} // FExecutionManagerTest

#undef LOCTEXT_NAMESPACE
