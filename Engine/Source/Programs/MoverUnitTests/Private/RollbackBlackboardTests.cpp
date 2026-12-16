// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Async/Async.h"
#include "MoveLibrary/RollbackBlackboardWrappers.h"
#include "MoverSimulationTypes.h"
#include "MoverTypes.h"

#if !UE_BUILD_SHIPPING
#include "Debug/RollbackBlackboardDebug.h"
#include "HAL/IConsoleManager.h"
#include "Misc/StringOutputDevice.h"
#include "MoverTestObject.h"
#include "MoverTestObjectSimulation.h"
#include "UObject/StrongObjectPtr.h"
#endif // !UE_BUILD_SHIPPING

#include <catch2/catch_test_macros.hpp>

static int FixedMsPerFrame = 10;
static void AdvanceTimeStepFrame(FMoverTimeStep& TimeStepToModify)
{
	++TimeStepToModify.ServerFrame;
	TimeStepToModify.BaseSimTimeMs += FixedMsPerFrame;
	TimeStepToModify.StepMs = FixedMsPerFrame;
}

TEST_CASE("Mover::RollbackBlackboard::TestOperations", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestRollbackBlackboard"), RF_Transient);

	REQUIRE(RBBB != nullptr);

	FRollbackBlackboardSimWrapper RBBBSimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardExternalWrapper RBBBExternalAccessor(*RBBB);

	FMoverTimeStep CurrentSimTime;
	CurrentSimTime.ServerFrame = 22;
	CurrentSimTime.BaseSimTimeMs = 300;
	CurrentSimTime.StepMs = 10;

	{
		URollbackBlackboard::EntrySettings ModeChangeRecordSettings;
		ModeChangeRecordSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
		ModeChangeRecordSettings.FixedSize = 4;
		ModeChangeRecordSettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
		ModeChangeRecordSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

		RBBBSimAccessor.CreateEntry<FMovementModeChangeRecord>(CommonBlackboard::LastModeChangeRecord, ModeChangeRecordSettings);
	}

	{
		URollbackBlackboard::EntrySettings Integer32TestSettings;
		Integer32TestSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
		Integer32TestSettings.FixedSize = 6;
		Integer32TestSettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
		Integer32TestSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

		bool bWasGetSuccessful, bWasSetSuccessful;

		int32 Int32Val = -1;
		static const FName Integer32TestEntryName = TEXT("Integer32TestEntry");

		// Test: premature read before the element has been created
		bWasGetSuccessful = RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val);
		CHECK(bWasGetSuccessful == false);

		RBBBSimAccessor.CreateEntry<int32>(Integer32TestEntryName, Integer32TestSettings);

		{
			RBBB->BeginSimulationFrame(CurrentSimTime);

			bWasSetSuccessful = RBBBSimAccessor.TrySet(Integer32TestEntryName, 32);
			bWasGetSuccessful = RBBBSimAccessor.TryGet(Integer32TestEntryName, Int32Val);

			CHECK(bWasSetSuccessful == true);
			CHECK(bWasGetSuccessful == true);
			CHECK(Int32Val == 32);

			// Test that the value CANNOT yet be retrieved from an external accessor
			bWasGetSuccessful = RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val);
			CHECK(bWasGetSuccessful == false);

			RBBB->EndSimulationFrame();
		}

		// Test that a value can now be retrieved externally
		bWasGetSuccessful = RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val);
		CHECK(bWasGetSuccessful == true);
		CHECK(Int32Val == 32);

		{
			AdvanceTimeStepFrame(CurrentSimTime);
			RBBB->BeginSimulationFrame(CurrentSimTime);

			bWasSetSuccessful = RBBBSimAccessor.TrySet(Integer32TestEntryName, 64);

			bWasGetSuccessful = RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val);
			CHECK(Int32Val == 32);

			RBBB->EndSimulationFrame();

			bWasGetSuccessful = RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val);
			CHECK(Int32Val == 64);
		}


		// Test predictive use
		AdvanceTimeStepFrame(CurrentSimTime);

		FRollbackBlackboardSimWrapper RBBBPredictiveAccessor(*RBBB, /*bPredictiveMode*/ true);

		const int32 NumFramesToPredict = 10;

		FMoverTimeStep PredictionTime = CurrentSimTime;

		int32 ExternalReadValue = -1;
		int32 EarlyPredictReadValue = -2;
		int32 LatePredictReadValue = -3;
		int32 FinalPredictReadValue = -4;


		const int32 LastNonPredictedValue = 222;
		RBBBExternalAccessor.TrySet(Integer32TestEntryName, LastNonPredictedValue);

		int32 LastWrittenPredictValue = LastNonPredictedValue;

		RBBB->BeginPrediction();

		for (int32 i = 0; i < NumFramesToPredict; ++i)
		{
			AdvanceTimeStepFrame(PredictionTime);

			bool bDidRead(false), bDidWrite(false);

			// Check that EXTERNAL reader is never polluted by predicted writes
			bDidRead = RBBBExternalAccessor.TryGet(Integer32TestEntryName, ExternalReadValue);
			REQUIRE(bDidRead);
			CHECK(ExternalReadValue == LastNonPredictedValue);

			RBBB->BeginPredictionFrame(PredictionTime);
			{
				bDidRead = RBBBPredictiveAccessor.TryGet(Integer32TestEntryName, EarlyPredictReadValue);
				REQUIRE(bDidRead);
				CHECK(EarlyPredictReadValue == LastWrittenPredictValue);

				// Advance predicted value and write it
				LastWrittenPredictValue = LastWrittenPredictValue + (i * 10);
				bDidWrite = RBBBPredictiveAccessor.TrySet(Integer32TestEntryName, LastWrittenPredictValue);
				REQUIRE(bDidWrite);

				// Test that the predictive read is the new value but the external accessor is unaffected
				bDidRead = RBBBPredictiveAccessor.TryGet(Integer32TestEntryName, LatePredictReadValue);
				REQUIRE(bDidRead);
				CHECK(LatePredictReadValue == LastWrittenPredictValue);

				bDidRead = RBBBExternalAccessor.TryGet(Integer32TestEntryName, ExternalReadValue);
				REQUIRE(bDidRead);
				CHECK(ExternalReadValue == LastNonPredictedValue);
			}

			bDidRead = RBBBPredictiveAccessor.TryGet(Integer32TestEntryName, FinalPredictReadValue);
			REQUIRE(bDidRead);
			CHECK(FinalPredictReadValue == LastWrittenPredictValue);

			bDidRead = RBBBExternalAccessor.TryGet(Integer32TestEntryName, ExternalReadValue);
			REQUIRE(bDidRead);
			CHECK(ExternalReadValue == LastNonPredictedValue);
		}

		RBBB->EndPrediction();
	}
}

TEST_CASE("Mover::RollbackBlackboard::TestWriteDuringRollback", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestRollbackBlackboardWriteDuringRollback"), RF_Transient);

	REQUIRE(RBBB != nullptr);

	FRollbackBlackboardSimWrapper RBBBSimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardExternalWrapper RBBBExternalAccessor(*RBBB);

	URollbackBlackboard::EntrySettings Integer32TestSettings;
	Integer32TestSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	Integer32TestSettings.FixedSize = 6;
	Integer32TestSettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	Integer32TestSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	static const FName Integer32TestEntryName = TEXT("Integer32TestEntry");
	RBBBSimAccessor.CreateEntry<int32>(Integer32TestEntryName, Integer32TestSettings);

	FMoverTimeStep CurrentSimTime;
	CurrentSimTime.ServerFrame = 22;
	CurrentSimTime.BaseSimTimeMs = 300;
	CurrentSimTime.StepMs = FixedMsPerFrame;

	const FMoverTimeStep FirstFrameTime = CurrentSimTime;

	// Frames 22, 23 and 24 write 22, 23 and 24
	for (int32 i = 0; i < 3; ++i)
	{
		RBBB->BeginSimulationFrame(CurrentSimTime);
		REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, CurrentSimTime.ServerFrame));
		RBBB->EndSimulationFrame();
		AdvanceTimeStepFrame(CurrentSimTime);
	}

	int32 Int32Val = -1;

	// A rollback to frame 24 leaves frame 23's value, and a write made during it is readable once it ends
	FMoverTimeStep RollbackTime = FirstFrameTime;
	AdvanceTimeStepFrame(RollbackTime);
	AdvanceTimeStepFrame(RollbackTime);

	RBBB->BeginRollback(RollbackTime);
	REQUIRE(RBBBSimAccessor.TryGet(Integer32TestEntryName, Int32Val));
	CHECK(Int32Val == 23);
	REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, 1000));
	RBBB->EndRollback();

	REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
	CHECK(Int32Val == 1000);

	// A second rollback with no simulation frame in between, to frame 23: the write made during the first rollback is gone with frame 23's
	RollbackTime = FirstFrameTime;
	AdvanceTimeStepFrame(RollbackTime);

	RBBB->BeginRollback(RollbackTime);
	RBBB->EndRollback();

	REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
	CHECK(Int32Val == 22);

	// The simulation carries on from there
	RBBB->BeginSimulationFrame(RollbackTime);
	REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, 2000));
	RBBB->EndSimulationFrame();

	REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
	CHECK(Int32Val == 2000);
}

TEST_CASE("Mover::RollbackBlackboard::TestRepeatedRollbackToSameFrame", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestRollbackBlackboardRepeatedRollback"), RF_Transient);

	REQUIRE(RBBB != nullptr);

	FRollbackBlackboardSimWrapper RBBBSimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardExternalWrapper RBBBExternalAccessor(*RBBB);

	URollbackBlackboard::EntrySettings Integer32TestSettings;
	Integer32TestSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	Integer32TestSettings.FixedSize = 6;
	Integer32TestSettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	Integer32TestSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	static const FName Integer32TestEntryName = TEXT("Integer32TestEntry");
	RBBBSimAccessor.CreateEntry<int32>(Integer32TestEntryName, Integer32TestSettings);

	FMoverTimeStep CurrentSimTime;
	CurrentSimTime.ServerFrame = 22;
	CurrentSimTime.BaseSimTimeMs = 300;
	CurrentSimTime.StepMs = FixedMsPerFrame;

	// Frames 22, 23 and 24 write 22, 23 and 24
	for (int32 i = 0; i < 3; ++i)
	{
		RBBB->BeginSimulationFrame(CurrentSimTime);
		REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, CurrentSimTime.ServerFrame));
		RBBB->EndSimulationFrame();
		AdvanceTimeStepFrame(CurrentSimTime);
	}

	// A rollback to frame 24 writes the entry, as a mode change caused by the rollback does
	FMoverTimeStep RollbackTime = CurrentSimTime;
	--RollbackTime.ServerFrame;
	RollbackTime.BaseSimTimeMs -= FixedMsPerFrame;

	RBBB->BeginRollback(RollbackTime);
	REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, 1000));
	RBBB->EndRollback();

	int32 Int32Val = -1;
	REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
	CHECK(Int32Val == 1000);

	// The write is stamped with the frame rolled back to, so another rollback to that frame discards it and leaves frame 23's value.
	// Whoever wrote during the first rollback has to write again during the second for the value to survive.
	SECTION("No simulation frame between the rollbacks")
	{
		RBBB->BeginRollback(RollbackTime);
		RBBB->EndRollback();

		REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
		CHECK(Int32Val == 23);
	}

	SECTION("A simulation frame that does not write between the rollbacks")
	{
		RBBB->BeginSimulationFrame(RollbackTime);
		RBBB->EndSimulationFrame();

		REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
		CHECK(Int32Val == 1000);

		RBBB->BeginRollback(RollbackTime);
		RBBB->EndRollback();

		REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
		CHECK(Int32Val == 23);
	}
}

TEST_CASE("Mover::RollbackBlackboard::TestRollbackWriteHistoryDepth", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestRollbackBlackboardHistoryDepth"), RF_Transient);

	REQUIRE(RBBB != nullptr);

	FRollbackBlackboardSimWrapper RBBBSimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardExternalWrapper RBBBExternalAccessor(*RBBB);

	// Four slots, as LastModeChangeRecord has
	URollbackBlackboard::EntrySettings Integer32TestSettings;
	Integer32TestSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	Integer32TestSettings.FixedSize = 4;
	Integer32TestSettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	Integer32TestSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	static const FName Integer32TestEntryName = TEXT("Integer32TestEntry");
	RBBBSimAccessor.CreateEntry<int32>(Integer32TestEntryName, Integer32TestSettings);

	FMoverTimeStep CurrentSimTime;
	CurrentSimTime.ServerFrame = 22;
	CurrentSimTime.BaseSimTimeMs = 300;
	CurrentSimTime.StepMs = FixedMsPerFrame;

	const FMoverTimeStep FirstFrameTime = CurrentSimTime;

	// Frames 22 to 25 write 22 to 25, filling the four slots
	for (int32 i = 0; i < 4; ++i)
	{
		RBBB->BeginSimulationFrame(CurrentSimTime);
		REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, CurrentSimTime.ServerFrame));
		RBBB->EndSimulationFrame();
		AdvanceTimeStepFrame(CurrentSimTime);
	}

	FMoverTimeStep ShallowRollbackTime = CurrentSimTime;
	--ShallowRollbackTime.ServerFrame;
	ShallowRollbackTime.BaseSimTimeMs -= FixedMsPerFrame;

	FMoverTimeStep DeepRollbackTime = FirstFrameTime;
	AdvanceTimeStepFrame(DeepRollbackTime);

	int32 Int32Val = -1;

	SECTION("A rollback that does not write leaves the resimulated frame its slot")
	{
		RBBB->BeginRollback(ShallowRollbackTime);
		RBBB->EndRollback();

		RBBB->BeginSimulationFrame(ShallowRollbackTime);
		REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, 2000));
		RBBB->EndSimulationFrame();

		// Frame 22's value is still held, for a rollback to frame 23
		RBBB->BeginRollback(DeepRollbackTime);
		RBBB->EndRollback();

		REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
		CHECK(Int32Val == 22);
	}

	SECTION("A rollback that writes takes a slot of its own")
	{
		RBBB->BeginRollback(ShallowRollbackTime);
		REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, 1000));
		RBBB->EndRollback();

		RBBB->BeginSimulationFrame(ShallowRollbackTime);
		REQUIRE(RBBBSimAccessor.TrySet(Integer32TestEntryName, 2000));
		RBBB->EndSimulationFrame();

		REQUIRE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
		CHECK(Int32Val == 2000);

		// The rollback's write was committed when the rollback ended, so the resimulated frame's write went to the next slot, which held
		// frame 22's value. A rollback to frame 23 finds nothing older than it and invalidates the entry.
		RBBB->BeginRollback(DeepRollbackTime);
		RBBB->EndRollback();

		CHECK_FALSE(RBBBExternalAccessor.TryGet(Integer32TestEntryName, Int32Val));
	}
}

// A type with no LexToString or ToString support, used to verify the introspection fallback formatting
struct FUnprintableRollbackBlackboardValue
{
	int32 Number = 0;
};

TEST_CASE("Mover::RollbackBlackboard::ReadsReportWhenTheValueWasWritten", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestWriteTimeRollbackBlackboard"), RF_Transient);
	REQUIRE(RBBB != nullptr);

	FRollbackBlackboardSimWrapper SimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardExternalWrapper ExternalAccessor(*RBBB);

	URollbackBlackboard::EntrySettings Settings;
	Settings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	Settings.FixedSize = 8;
	Settings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	Settings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	const FName EntryName(TEXT("WriteTimeTestEntry"));
	REQUIRE(SimAccessor.CreateEntry<int32>(EntryName, Settings));

	FMoverTimeStep TimeStep;
	TimeStep.ServerFrame = 22;
	TimeStep.BaseSimTimeMs = 300;
	TimeStep.StepMs = FixedMsPerFrame;

	int32 Value = 0;
	URollbackBlackboard::FEntryWriteTime WriteTime;

	// Frame 22 writes the value.
	RBBB->BeginSimulationFrame(TimeStep);
	REQUIRE(SimAccessor.TrySet(EntryName, 32));
	RBBB->EndSimulationFrame();

	// Frame 23 reads it without writing: the write time is still frame 22.
	AdvanceTimeStepFrame(TimeStep);
	RBBB->BeginSimulationFrame(TimeStep);
	REQUIRE(SimAccessor.TryGet(EntryName, Value, WriteTime));
	CHECK(Value == 32);
	CHECK(WriteTime.Frame == 22);
	CHECK(WriteTime.TimeMs == 300.0);
	RBBB->EndSimulationFrame();

	WriteTime = URollbackBlackboard::FEntryWriteTime();
	REQUIRE(ExternalAccessor.TryGet(EntryName, Value, WriteTime));
	CHECK(WriteTime.Frame == 22);
	CHECK(WriteTime.TimeMs == 300.0);

	// Frame 24 writes again and reads its own write.
	AdvanceTimeStepFrame(TimeStep);
	const FMoverTimeStep Frame24TimeStep = TimeStep;
	RBBB->BeginSimulationFrame(TimeStep);
	REQUIRE(SimAccessor.TrySet(EntryName, 64));
	REQUIRE(SimAccessor.TryGet(EntryName, Value, WriteTime));
	CHECK(Value == 64);
	CHECK(WriteTime.Frame == 24);
	RBBB->EndSimulationFrame();

	// A rollback to frame 24 brings back the frame 22 value and its write time.
	RBBB->BeginRollback(Frame24TimeStep);
	RBBB->EndRollback();
	RBBB->BeginSimulationFrame(Frame24TimeStep);
	REQUIRE(SimAccessor.TryGet(EntryName, Value, WriteTime));
	CHECK(Value == 32);
	CHECK(WriteTime.Frame == 22);
	RBBB->EndSimulationFrame();
}

TEST_CASE("Mover::RollbackBlackboard::PredictedWritesReportThePredictedFrame", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestPredictedWriteTimeRollbackBlackboard"), RF_Transient);
	REQUIRE(RBBB != nullptr);

	FRollbackBlackboardSimWrapper SimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardSimWrapper PredictionAccessor(*RBBB, /*bPredictiveMode*/ true);

	URollbackBlackboard::EntrySettings Settings;
	Settings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	Settings.FixedSize = 8;
	Settings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	Settings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	const FName EntryName(TEXT("PredictedWriteTimeTestEntry"));
	REQUIRE(SimAccessor.CreateEntry<int32>(EntryName, Settings));

	FMoverTimeStep TimeStep;
	TimeStep.ServerFrame = 40;
	TimeStep.BaseSimTimeMs = 400;
	TimeStep.StepMs = FixedMsPerFrame;

	int32 Value = 0;
	URollbackBlackboard::FEntryWriteTime WriteTime;

	RBBB->BeginSimulationFrame(TimeStep);
	REQUIRE(SimAccessor.TrySet(EntryName, 40));

	// A prediction of the next three frames, writing in the second one
	FMoverTimeStep PredictedTimeStep = TimeStep;
	RBBB->BeginPrediction();
	for (int32 PredictedStep = 1; PredictedStep <= 3; ++PredictedStep)
	{
		AdvanceTimeStepFrame(PredictedTimeStep);
		RBBB->BeginPredictionFrame(PredictedTimeStep);
		if (PredictedStep == 2)
		{
			REQUIRE(PredictionAccessor.TrySet(EntryName, 42));
		}
		if (PredictedStep == 3)
		{
			REQUIRE(PredictionAccessor.TryGet(EntryName, Value, WriteTime));
			CHECK(Value == 42);
			CHECK(WriteTime.Frame == 42);
			CHECK(WriteTime.TimeMs == 420.0);
		}
	}
	RBBB->EndPrediction();

	// The step's own value and write time are unchanged by the prediction
	REQUIRE(SimAccessor.TryGet(EntryName, Value, WriteTime));
	CHECK(Value == 40);
	CHECK(WriteTime.Frame == 40);
	RBBB->EndSimulationFrame();
}

TEST_CASE("Mover::RollbackBlackboard::ViewQueriesAreTrueOnlyOnTheOwningThread", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestThreadQueriesRollbackBlackboard"), RF_Transient);
	REQUIRE(RBBB != nullptr);

	// Returns { simulation in progress on this thread, prediction in progress on this thread } as seen from another thread
	auto QueryFromOtherThread = [&RBBB]()
	{
		return Async(EAsyncExecution::Thread, [&RBBB]()
		{
			return TPair<bool, bool>(RBBB->IsSimulationInProgressOnThisThread(), RBBB->IsPredictionInProgressOnThisThread());
		}).Get();
	};

	FMoverTimeStep TimeStep;
	TimeStep.ServerFrame = 10;
	TimeStep.BaseSimTimeMs = 100;
	TimeStep.StepMs = FixedMsPerFrame;

	CHECK_FALSE(RBBB->IsSimulationInProgressOnThisThread());
	CHECK_FALSE(RBBB->IsPredictionInProgressOnThisThread());

	RBBB->BeginSimulationFrame(TimeStep);
	CHECK(RBBB->IsSimulationInProgressOnThisThread());
	CHECK_FALSE(RBBB->IsPredictionInProgressOnThisThread());

	RBBB->BeginPrediction();
	RBBB->BeginPredictionFrame(TimeStep);
	CHECK(RBBB->IsPredictionInProgressOnThisThread());

	// Another thread sees both in progress, but may use neither view
	CHECK(RBBB->IsSimulationInProgress());
	CHECK(RBBB->IsPredictionInProgress());
	const TPair<bool, bool> OtherThread = QueryFromOtherThread();
	CHECK_FALSE(OtherThread.Key);
	CHECK_FALSE(OtherThread.Value);

	RBBB->EndPrediction();
	CHECK_FALSE(RBBB->IsPredictionInProgressOnThisThread());
	RBBB->EndSimulationFrame();
	CHECK_FALSE(RBBB->IsSimulationInProgressOnThisThread());

	// A rollback counts as simulation in progress for the thread that began it
	AdvanceTimeStepFrame(TimeStep);
	RBBB->BeginRollback(TimeStep);
	CHECK(RBBB->IsSimulationInProgressOnThisThread());
	CHECK_FALSE(QueryFromOtherThread().Key);
	RBBB->EndRollback();
	CHECK_FALSE(RBBB->IsSimulationInProgressOnThisThread());
}

TEST_CASE("Mover::RollbackBlackboard::TestIntrospection", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestIntrospectionRollbackBlackboard"), RF_Transient);
	FRollbackBlackboardSimWrapper SimAccessor(*RBBB, /*bPredictiveMode*/ false);

	URollbackBlackboard::EntrySettings Settings;
	Settings.FixedSize = 4;
	const FName IntegerEntryName(TEXT("IntrospectionInteger"));
	const FName UnprintableEntryName(TEXT("IntrospectionUnprintable"));
	REQUIRE(SimAccessor.CreateEntry<int32>(IntegerEntryName, Settings));
	REQUIRE(SimAccessor.CreateEntry<FUnprintableRollbackBlackboardValue>(UnprintableEntryName, Settings));

	// Test that entry metadata is reported before any values have been written
	TArray<URollbackBlackboard::FEntryDebugInfo> DebugEntries;
	RBBB->GetEntryDebugInfo(DebugEntries);
	REQUIRE(DebugEntries.Num() == 2);

	for (const URollbackBlackboard::FEntryDebugInfo& Entry : DebugEntries)
	{
		if (Entry.EntryName == IntegerEntryName)
		{
			CHECK(Entry.EntryTypeName == FName(GetGeneratedTypeName<int32>()));
			CHECK(Entry.BufferCapacity == 4);
			CHECK(!Entry.bHasCommittedValue);
			CHECK(Entry.Settings.PersistencePolicy == EBlackboardPersistencePolicy::Forever);
		}
	}

	FMoverTimeStep TimeStep;
	TimeStep.ServerFrame = 22;
	TimeStep.BaseSimTimeMs = 300;
	TimeStep.StepMs = 10;
	RBBB->BeginSimulationFrame(TimeStep);
	REQUIRE(SimAccessor.TrySet(IntegerEntryName, 32));
	REQUIRE(SimAccessor.TrySet(UnprintableEntryName, FUnprintableRollbackBlackboardValue{32}));
	RBBB->EndSimulationFrame();

	// Slots are physical circular buffer positions, so locate the current one rather than assuming an order
	URollbackBlackboard::FEntrySnapshot IntegerSnapshot;
	REQUIRE(RBBB->CaptureEntrySnapshot(IntegerEntryName, /*bIncludeAllSlots*/ true, IntegerSnapshot));
	CHECK(IntegerSnapshot.CommittedSlot.ValueDescription == TEXT("32"));
	REQUIRE(IntegerSnapshot.Slots.Num() == 5);
	CHECK(IntegerSnapshot.CommittedSlot.bIsCommitted);
	CHECK(IntegerSnapshot.CommittedSlot.bIsValid);
	CHECK(IntegerSnapshot.CommittedSlot.Frame == 22);
	CHECK(IntegerSnapshot.CommittedSlot.TimeMs == 300.0);
	CHECK(IntegerSnapshot.InProgressSlot.bIsInProgress);
	CHECK(IntegerSnapshot.InProgressSlot.SlotIndex == IntegerSnapshot.CommittedSlot.SlotIndex);

	// Test that a type without any string conversion falls back to naming its type
	URollbackBlackboard::FEntrySnapshot UnprintableSnapshot;
	REQUIRE(RBBB->CaptureEntrySnapshot(UnprintableEntryName, /*bIncludeAllSlots*/ false, UnprintableSnapshot));
	CHECK(UnprintableSnapshot.CommittedSlot.ValueDescription.Contains(TEXT("unprintable")));
	CHECK(UnprintableSnapshot.CommittedSlot.ValueDescription.Contains(TEXT("FUnprintableRollbackBlackboardValue")));

	CHECK(!RBBB->CaptureEntrySnapshot(FName(TEXT("MissingEntry")), /*bIncludeAllSlots*/ false, UnprintableSnapshot));
	const FString IntegerDebugText = RBBB->GetEntrySnapshotDebugText(IntegerEntryName, /*bIncludeAllSlots*/ true);
	CHECK(IntegerDebugText.Contains(TEXT("Committed:")));
	CHECK(IntegerDebugText.Contains(TEXT("(Prediction)")));
	CHECK(IntegerDebugText.Contains(TEXT("Predicted (inactive)")));

	// Committed and in-progress point at the same slot outside a simulation frame, so only the committed view is reported
	CHECK(!IntegerDebugText.Contains(TEXT("In-progress")));

	// Validity is implied by the presence of a value, so only invalid slots are called out and they carry no timing
	CHECK(!IntegerDebugText.Contains(TEXT("valid Value")));
	CHECK(IntegerDebugText.Contains(TEXT(": Invalid")));
	CHECK(RBBB->GetEntryManifestDebugText().Contains(TEXT("Persistence=Forever")));
	CHECK(RBBB->GetEntryManifestDebugText().Contains(TEXT("Sizing=FixedDeclaredSize(4)")));

	// Test that the same introspection is reachable through the wrappers, which are the usual access seam
	FRollbackBlackboardExternalWrapper ExternalAccessor(*RBBB);
	TArray<URollbackBlackboard::FEntryDebugInfo> WrapperDebugEntries;
	ExternalAccessor.GetEntryDebugInfo(WrapperDebugEntries);
	CHECK(WrapperDebugEntries.Num() == 2);
	CHECK(ExternalAccessor.GetEntryManifestDebugText() == RBBB->GetEntryManifestDebugText());

	URollbackBlackboard::FEntrySnapshot WrapperSnapshot;
	REQUIRE(ExternalAccessor.CaptureEntrySnapshot(IntegerEntryName, /*bIncludeAllSlots*/ false, WrapperSnapshot));
	CHECK(WrapperSnapshot.CommittedSlot.ValueDescription == TEXT("32"));
	CHECK(SimAccessor.GetEntrySnapshotDebugText(IntegerEntryName, /*bIncludeAllSlots*/ false).Contains(TEXT("Committed:")));

	// Test that a wrapper without a blackboard reports empty results instead of crashing
	FRollbackBlackboardExternalWrapper EmptyAccessor;
	TArray<URollbackBlackboard::FEntryDebugInfo> EmptyDebugEntries;
	EmptyAccessor.GetEntryDebugInfo(EmptyDebugEntries);
	CHECK(EmptyDebugEntries.IsEmpty());
	CHECK(EmptyAccessor.GetEntryManifestDebugText().IsEmpty());
	CHECK(!EmptyAccessor.CaptureEntrySnapshot(IntegerEntryName, /*bIncludeAllSlots*/ false, WrapperSnapshot));
}

TEST_CASE("Mover::RollbackBlackboard::TestIntrospectionDuringSimAndPrediction", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestInFlightIntrospectionRollbackBlackboard"), RF_Transient);
	FRollbackBlackboardSimWrapper SimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardSimWrapper PredictiveAccessor(*RBBB, /*bPredictiveMode*/ true);

	URollbackBlackboard::EntrySettings Settings;
	Settings.FixedSize = 4;
	const FName EntryName(TEXT("InFlightInteger"));
	REQUIRE(SimAccessor.CreateEntry<int32>(EntryName, Settings));

	FMoverTimeStep TimeStep;
	TimeStep.ServerFrame = 22;
	TimeStep.BaseSimTimeMs = 300;
	TimeStep.StepMs = FixedMsPerFrame;

	RBBB->BeginSimulationFrame(TimeStep);
	REQUIRE(SimAccessor.TrySet(EntryName, 32));
	RBBB->EndSimulationFrame();

	// Test that a write during an open frame separates the in-progress view from the committed one
	AdvanceTimeStepFrame(TimeStep);
	RBBB->BeginSimulationFrame(TimeStep);
	REQUIRE(SimAccessor.TrySet(EntryName, 64));

	URollbackBlackboard::FEntrySnapshot MidFrameSnapshot;
	REQUIRE(RBBB->CaptureEntrySnapshot(EntryName, /*bIncludeAllSlots*/ true, MidFrameSnapshot));
	CHECK(MidFrameSnapshot.CommittedSlot.ValueDescription == TEXT("32"));
	CHECK(MidFrameSnapshot.CommittedSlot.Frame == 22);
	CHECK(MidFrameSnapshot.InProgressSlot.ValueDescription == TEXT("64"));
	CHECK(MidFrameSnapshot.InProgressSlot.Frame == 23);
	CHECK(MidFrameSnapshot.InProgressSlot.SlotIndex != MidFrameSnapshot.CommittedSlot.SlotIndex);

	const FString MidFrameText = RBBB->GetEntrySnapshotDebugText(EntryName, /*bIncludeAllSlots*/ true);
	CHECK(MidFrameText.Contains(TEXT("Committed: Slot")));
	CHECK(MidFrameText.Contains(TEXT("In-progress: Slot")));
	CHECK(MidFrameText.Contains(TEXT("Value=32")));
	CHECK(MidFrameText.Contains(TEXT("Value=64")));

	RBBB->EndSimulationFrame();

	// Test that an open prediction series is distinguishable from leftover predicted data
	CHECK(!RBBB->IsPredictionInProgress());

	AdvanceTimeStepFrame(TimeStep);
	RBBB->BeginPrediction();
	RBBB->BeginPredictionFrame(TimeStep);
	REQUIRE(PredictiveAccessor.TrySet(EntryName, 128));

	URollbackBlackboard::FEntrySnapshot PredictingSnapshot;
	REQUIRE(RBBB->CaptureEntrySnapshot(EntryName, /*bIncludeAllSlots*/ false, PredictingSnapshot));
	CHECK(RBBB->IsPredictionInProgress());
	CHECK(PredictingSnapshot.bIsPredictionInProgress);
	CHECK(PredictingSnapshot.bHasPredictiveSlot);
	CHECK(PredictingSnapshot.PredictiveSlot.bIsValid);
	CHECK(PredictingSnapshot.PredictiveSlot.bIsPredictive);
	CHECK(PredictingSnapshot.PredictiveSlot.ValueDescription == TEXT("128"));

	// The committed view must remain untouched by predicted writes
	CHECK(PredictingSnapshot.CommittedSlot.ValueDescription == TEXT("64"));

	const FString PredictingText = RBBB->GetEntrySnapshotDebugText(EntryName, /*bIncludeAllSlots*/ false);
	CHECK(PredictingText.Contains(TEXT("Predicted (in-progress): Slot")));
	CHECK(PredictingText.Contains(TEXT("(Prediction)")));
	CHECK(!PredictingText.Contains(TEXT("Predicted (inactive)")));

	RBBB->EndPrediction();

	// Exercise wrapped physical slots: raw indices now exceed the four-slot history capacity.
	for (int32 FrameIndex = 0; FrameIndex < 5; ++FrameIndex)
	{
		AdvanceTimeStepFrame(TimeStep);
		RBBB->BeginSimulationFrame(TimeStep);
		REQUIRE(SimAccessor.TrySet(EntryName, 200 + FrameIndex));
		RBBB->EndSimulationFrame();
	}

	URollbackBlackboard::FEntrySnapshot WrappedSnapshot;
	REQUIRE(RBBB->CaptureEntrySnapshot(EntryName, /*bIncludeAllSlots*/ true, WrappedSnapshot));
	CHECK(WrappedSnapshot.CommittedSlot.SlotIndex < 4);
	int32 CommittedSlotCount = 0;
	for (const URollbackBlackboard::FSnapshotSlot& Slot : WrappedSnapshot.Slots)
	{
		if (Slot.bIsCommitted)
		{
			++CommittedSlotCount;
		}
	}
	CHECK(CommittedSlotCount == 1);

	// Ending the series invalidates the predictive slot, so it reports as inactive again
	URollbackBlackboard::FEntrySnapshot PostPredictionSnapshot;
	REQUIRE(RBBB->CaptureEntrySnapshot(EntryName, /*bIncludeAllSlots*/ false, PostPredictionSnapshot));
	CHECK(!RBBB->IsPredictionInProgress());
	CHECK(!PostPredictionSnapshot.bIsPredictionInProgress);
	CHECK(!PostPredictionSnapshot.PredictiveSlot.bIsValid);
	CHECK(RBBB->GetEntrySnapshotDebugText(EntryName, /*bIncludeAllSlots*/ false).Contains(TEXT("Predicted (inactive): Slot")));
}

TEST_CASE("Mover::RollbackBlackboard::TestFullDumpAcrossVariedEntries", "[Mover][Blackboard]")
{
	TObjectPtr<URollbackBlackboard> RBBB = NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("TestFullDumpRollbackBlackboard"), RF_Transient);
	FRollbackBlackboardSimWrapper SimAccessor(*RBBB, /*bPredictiveMode*/ false);
	FRollbackBlackboardExternalWrapper ExternalAccessor(*RBBB);

	// A spread of sizing, persistence and rollback policies, so the dump has to describe more than one shape of entry
	const FName RollingName(TEXT("DumpRollingVector"));
	const FName EventName(TEXT("DumpEventInteger"));
	const FName SingleFrameName(TEXT("DumpSingleFrameInteger"));
	const FName SingleEntryName(TEXT("DumpSingleEntryInteger"));
	const FName UnprintableName(TEXT("DumpUnprintableValue"));

	URollbackBlackboard::EntrySettings RollingSettings;
	RollingSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	RollingSettings.FixedSize = 8;
	RollingSettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	RollingSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	URollbackBlackboard::EntrySettings EventSettings;
	EventSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	EventSettings.FixedSize = 4;
	EventSettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	EventSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	URollbackBlackboard::EntrySettings SingleFrameSettings;
	SingleFrameSettings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	SingleFrameSettings.FixedSize = 2;
	SingleFrameSettings.PersistencePolicy = EBlackboardPersistencePolicy::CurrentFrameOnly;
	SingleFrameSettings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	URollbackBlackboard::EntrySettings SingleEntrySettings;
	SingleEntrySettings.SizingPolicy = EBlackboardSizingPolicy::SingleEntry;
	SingleEntrySettings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	SingleEntrySettings.RollbackPolicy = EBlackboardRollbackPolicy::IgnoreRollback;

	REQUIRE(SimAccessor.CreateEntry<FVector>(RollingName, RollingSettings));
	REQUIRE(SimAccessor.CreateEntry<int32>(EventName, EventSettings));
	REQUIRE(SimAccessor.CreateEntry<int32>(SingleFrameName, SingleFrameSettings));
	REQUIRE(SimAccessor.CreateEntry<int32>(SingleEntryName, SingleEntrySettings));
	REQUIRE(SimAccessor.CreateEntry<FUnprintableRollbackBlackboardValue>(UnprintableName, EventSettings));

	// Write enough frames that the smaller buffers wrap and the larger ones only partially fill
	FMoverTimeStep TimeStep;
	TimeStep.ServerFrame = 40;
	TimeStep.BaseSimTimeMs = 1000;
	TimeStep.StepMs = FixedMsPerFrame;

	const int32 NumFramesToWrite = 5;
	for (int32 FrameIndex = 0; FrameIndex < NumFramesToWrite; ++FrameIndex)
	{
		RBBB->BeginSimulationFrame(TimeStep);
		REQUIRE(SimAccessor.TrySet(RollingName, FVector(FrameIndex, FrameIndex * 2, FrameIndex * 3)));
		REQUIRE(SimAccessor.TrySet(EventName, 100 + FrameIndex));
		REQUIRE(SimAccessor.TrySet(SingleFrameName, 200 + FrameIndex));
		REQUIRE(SimAccessor.TrySet(SingleEntryName, 300 + FrameIndex));
		REQUIRE(SimAccessor.TrySet(UnprintableName, FUnprintableRollbackBlackboardValue{FrameIndex}));
		RBBB->EndSimulationFrame();
		AdvanceTimeStepFrame(TimeStep);
	}

	// The manifest should describe every entry, one line each, with its own policy set
	const FString Manifest = RBBB->GetEntryManifestDebugText();
	TArray<FString> ManifestLines;
	Manifest.ParseIntoArrayLines(ManifestLines);
	CHECK(ManifestLines.Num() == 5);
	CHECK(Manifest.Contains(TEXT("Sizing=FixedDeclaredSize(8)")));
	CHECK(Manifest.Contains(TEXT("Sizing=FixedDeclaredSize(4)")));
	CHECK(Manifest.Contains(TEXT("Sizing=FixedDeclaredSize(2)")));
	CHECK(Manifest.Contains(TEXT("Sizing=SingleEntry")));
	CHECK(Manifest.Contains(TEXT("Persistence=CurrentFrameOnly")));
	CHECK(Manifest.Contains(TEXT("Rollback=IgnoreRollback")));

	// Dump every entry with its full slot history, driven by the manifest rather than a hardcoded list
	TArray<URollbackBlackboard::FEntryDebugInfo> DebugEntries;
	ExternalAccessor.GetEntryDebugInfo(DebugEntries);
	REQUIRE(DebugEntries.Num() == 5);

	for (const URollbackBlackboard::FEntryDebugInfo& Entry : DebugEntries)
	{
		CHECK(Manifest.Contains(Entry.EntryName.ToString()));
		CHECK(Entry.bHasCommittedValue);

		URollbackBlackboard::FEntrySnapshot Snapshot;
		REQUIRE(ExternalAccessor.CaptureEntrySnapshot(Entry.EntryName, /*bIncludeAllSlots*/ true, Snapshot));

		// Every buffer slot is reported, plus the trailing prediction slot
		CHECK(Snapshot.Slots.Num() == static_cast<int32>(Entry.BufferCapacity) + 1);
		CHECK(Snapshot.CommittedSlot.bIsValid);
		CHECK(Snapshot.CommittedSlot.SlotIndex < Entry.BufferCapacity);

		int32 ValidSlotCount = 0;
		for (const URollbackBlackboard::FSnapshotSlot& Slot : Snapshot.Slots)
		{
			if (Slot.bIsValid && !Slot.bIsPredictive)
			{
				++ValidSlotCount;
			}
		}

		// A buffer can only retain as much history as it has slots, however many frames were written
		CHECK(ValidSlotCount <= static_cast<int32>(Entry.BufferCapacity));
		CHECK(ValidSlotCount == FMath::Min(NumFramesToWrite, static_cast<int32>(Entry.BufferCapacity)));

		const FString EntryDump = ExternalAccessor.GetEntrySnapshotDebugText(Entry.EntryName, /*bIncludeAllSlots*/ true);
		CHECK(EntryDump.Contains(Entry.EntryName.ToString()));
		CHECK(EntryDump.Contains(TEXT("Committed:")));
		CHECK(EntryDump.Contains(TEXT("All slots:")));
		CHECK(EntryDump.Contains(TEXT("(Prediction)")));
	}

	// Values are formatted per type: ToString for FVector, LexToString for int32, and the fallback for the opaque struct
	URollbackBlackboard::FEntrySnapshot RollingSnapshot;
	REQUIRE(ExternalAccessor.CaptureEntrySnapshot(RollingName, /*bIncludeAllSlots*/ false, RollingSnapshot));
	CHECK(RollingSnapshot.CommittedSlot.ValueDescription.Contains(TEXT("X=")));

	URollbackBlackboard::FEntrySnapshot EventSnapshot;
	REQUIRE(ExternalAccessor.CaptureEntrySnapshot(EventName, /*bIncludeAllSlots*/ false, EventSnapshot));
	CHECK(EventSnapshot.CommittedSlot.ValueDescription == TEXT("104"));

	URollbackBlackboard::FEntrySnapshot UnprintableSnapshot;
	REQUIRE(ExternalAccessor.CaptureEntrySnapshot(UnprintableName, /*bIncludeAllSlots*/ false, UnprintableSnapshot));
	CHECK(UnprintableSnapshot.CommittedSlot.ValueDescription.Contains(TEXT("unprintable")));

	// Advance one frame without writing so the current-frame-only value expires for TryGet while remaining in storage for introspection
	RBBB->BeginSimulationFrame(TimeStep);
	RBBB->EndSimulationFrame();

	// Introspection reports what storage holds, not what a policy would let a caller read: this entry has expired for TryGet
	int32 SingleFrameValue = 0;
	CHECK(!ExternalAccessor.TryGet(SingleFrameName, SingleFrameValue));

	URollbackBlackboard::FEntrySnapshot SingleFrameSnapshot;
	REQUIRE(ExternalAccessor.CaptureEntrySnapshot(SingleFrameName, /*bIncludeAllSlots*/ false, SingleFrameSnapshot));
	CHECK(SingleFrameSnapshot.CommittedSlot.bIsValid);
	CHECK(SingleFrameSnapshot.CommittedSlot.ValueDescription == TEXT("204"));
}

#if !UE_BUILD_SHIPPING

TEST_CASE("Mover::RollbackBlackboard::TestConsoleArgParsing", "[Mover][Blackboard]")
{
	using namespace UE::Mover::RollbackBlackboardDebug;

	FDumpRequest Request;
	FString Error;

	// Empty args default to Gameplay Debugger / local player target, all entries, current values only
	REQUIRE(ParseDumpArgs({}, Request, Error));
	CHECK(Error.IsEmpty());
	CHECK(Request.TargetSelector == ETargetSelector::Default);
	CHECK(Request.TargetFilter.IsEmpty());
	CHECK(Request.EntryName == NAME_None);
	CHECK(!Request.bIncludeAllSlots);
	CHECK(!Request.bManifestOnly);

	// Target keywords
	REQUIRE(ParseDumpArgs({ TEXT("local") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::LocalPlayer);

	REQUIRE(ParseDumpArgs({ TEXT("GDT") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::GameplayDebugger);

	REQUIRE(ParseDumpArgs({ TEXT("all") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::All);

	REQUIRE(ParseDumpArgs({ TEXT("*") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::All);

	// Positional target + entry + allslots
	REQUIRE(ParseDumpArgs({ TEXT("BP_MoverPawn_C_0"), TEXT("DashCooldown"), TEXT("1") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::NameOrPath);
	CHECK(Request.TargetFilter == TEXT("BP_MoverPawn_C_0"));
	CHECK(Request.EntryName == FName(TEXT("DashCooldown")));
	CHECK(Request.bIncludeAllSlots);
	CHECK(!Request.bManifestOnly);

	// Entry wildcard with positional allslots
	REQUIRE(ParseDumpArgs({ TEXT("BP_MoverPawn_C_0"), TEXT("*"), TEXT("true") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::NameOrPath);
	CHECK(Request.TargetFilter == TEXT("BP_MoverPawn_C_0"));
	CHECK(Request.EntryName == NAME_None);
	CHECK(Request.bIncludeAllSlots);

	// Bare flags work without consuming target/entry positional slots
	REQUIRE(ParseDumpArgs({ TEXT("allslots") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::Default);
	CHECK(Request.EntryName == NAME_None);
	CHECK(Request.bIncludeAllSlots);

	REQUIRE(ParseDumpArgs({ TEXT("manifest") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::Default);
	CHECK(Request.EntryName == NAME_None);
	CHECK(Request.bManifestOnly);

	REQUIRE(ParseDumpArgs({ TEXT("BP_MoverPawn_C_0"), TEXT("allslots") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::NameOrPath);
	CHECK(Request.TargetFilter == TEXT("BP_MoverPawn_C_0"));
	CHECK(Request.EntryName == NAME_None);
	CHECK(Request.bIncludeAllSlots);

	// Named options bypass keyword/flag ambiguity (e.g. an entry literally named "manifest")
	REQUIRE(ParseDumpArgs({ TEXT("entry=manifest"), TEXT("allslots=1") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::Default);
	CHECK(Request.EntryName == FName(TEXT("manifest")));
	CHECK(Request.bIncludeAllSlots);
	CHECK(!Request.bManifestOnly);

	REQUIRE(ParseDumpArgs({ TEXT("target=all"), TEXT("entry=GroundNormal"), TEXT("manifest=true"), TEXT("allslots=0") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::All);
	CHECK(Request.EntryName == FName(TEXT("GroundNormal")));
	CHECK(Request.bManifestOnly);
	CHECK(!Request.bIncludeAllSlots);

	// Mixed named target with positional entry + boolean
	REQUIRE(ParseDumpArgs({ TEXT("target=GuardPawn"), TEXT("JumpState"), TEXT("false") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::NameOrPath);
	CHECK(Request.TargetFilter == TEXT("GuardPawn"));
	CHECK(Request.EntryName == FName(TEXT("JumpState")));
	CHECK(!Request.bIncludeAllSlots);

	// Quoted named option values strip surrounding quotes
	REQUIRE(ParseDumpArgs({ TEXT("target=\"Hero Guard\""), TEXT("entry=\"Dash Cooldown\"") }, Request, Error));
	CHECK(Request.TargetSelector == ETargetSelector::NameOrPath);
	CHECK(Request.TargetFilter == TEXT("Hero Guard"));
	CHECK(Request.EntryName == FName(TEXT("Dash Cooldown")));

	// Error cases
	CHECK(!ParseDumpArgs({ TEXT("unknownopt=1") }, Request, Error));
	CHECK(!Error.IsEmpty());

	CHECK(!ParseDumpArgs({ TEXT("target=") }, Request, Error));
	CHECK(!ParseDumpArgs({ TEXT("entry=") }, Request, Error));
	CHECK(!ParseDumpArgs({ TEXT("allslots=maybe") }, Request, Error));
	CHECK(!ParseDumpArgs({ TEXT("manifest=nope") }, Request, Error));
	CHECK(!ParseDumpArgs({ TEXT("PawnA"), TEXT("EntryA"), TEXT("notabool") }, Request, Error));
	CHECK(!ParseDumpArgs({ TEXT("PawnA"), TEXT("EntryA"), TEXT("1"), TEXT("ExtraToken") }, Request, Error));
	CHECK(!ParseDumpArgs({ TEXT("manifest"), TEXT("allslots") }, Request, Error));

	const FString OversizedEntryName = FString::ChrN(NAME_SIZE, TEXT('A'));
	CHECK(!ParseDumpArgs({ TEXT("PawnA"), OversizedEntryName }, Request, Error));
	CHECK(Error.Contains(TEXT("FName")));
	CHECK(!ParseDumpArgs({ FString::Printf(TEXT("entry=%s"), *OversizedEntryName) }, Request, Error));
	CHECK(Error.Contains(TEXT("FName")));
}

TEST_CASE("Mover::RollbackBlackboard::TestConsoleTargetMatching", "[Mover][Blackboard]")
{
	using namespace UE::Mover::RollbackBlackboardDebug;

	TStrongObjectPtr<UMoverTestObject> Host1(NewObject<UMoverTestObject>(GetTransientPackage(), TEXT("MatchHost_1"), RF_Transient));
	TStrongObjectPtr<UMoverTestObject> Host10(NewObject<UMoverTestObject>(GetTransientPackage(), TEXT("MatchHost_10"), RF_Transient));
	TStrongObjectPtr<URollbackBlackboard> StandaloneA(NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("MatchStandalone_A"), RF_Transient));
	TStrongObjectPtr<URollbackBlackboard> StandaloneB(NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("MatchStandalone_B"), RF_Transient));

	TArray<FBlackboardInstanceInfo> Candidates;

	// Two blackboards sharing the same non-standalone owner object (Host1)
	FBlackboardInstanceInfo InfoHost1Primary;
	InfoHost1Primary.Blackboard = StandaloneA.Get();
	InfoHost1Primary.OwnerObject = Host1.Get();
	InfoHost1Primary.TargetName = TEXT("Pawn_1");
	InfoHost1Primary.TargetLabel = TEXT("HeroGuard");
	InfoHost1Primary.BlackboardName = TEXT("PrimaryBB");
	InfoHost1Primary.FullPath = TEXT("/Game/Test.Test:PersistentLevel.Pawn_1.PrimaryBB");
	Candidates.Add(InfoHost1Primary);

	FBlackboardInstanceInfo InfoHost1Secondary;
	InfoHost1Secondary.Blackboard = StandaloneB.Get();
	InfoHost1Secondary.OwnerObject = Host1.Get();
	InfoHost1Secondary.TargetName = TEXT("Pawn_1");
	InfoHost1Secondary.TargetLabel = TEXT("HeroGuard");
	InfoHost1Secondary.BlackboardName = TEXT("SecondaryBB");
	InfoHost1Secondary.FullPath = TEXT("/Game/Test.Test:PersistentLevel.Pawn_1.SecondaryBB");
	Candidates.Add(InfoHost1Secondary);

	// Distinct owner whose name starts with Pawn_1 as a prefix
	FBlackboardInstanceInfo InfoHost10;
	InfoHost10.Blackboard = StandaloneA.Get();
	InfoHost10.OwnerObject = Host10.Get();
	InfoHost10.TargetName = TEXT("Pawn_10");
	InfoHost10.TargetLabel = TEXT("EnemyGuard");
	InfoHost10.BlackboardName = TEXT("EnemyBB");
	InfoHost10.FullPath = TEXT("/Game/Test.Test:PersistentLevel.Pawn_10.EnemyBB");
	Candidates.Add(InfoHost10);

	TArray<FBlackboardInstanceInfo> Matches;

	// Exact match takes priority over substring match (Pawn_1 must not collide with Pawn_10),
	// and multiple blackboards on the same owner resolve as one matched target
	CHECK(MatchBlackboardsByName(Candidates, TEXT("pawn_1"), Matches) == ETargetMatchResult::Matched);
	REQUIRE(Matches.Num() == 2);
	CHECK(Matches[0].OwnerObject == Host1.Get());
	CHECK(Matches[1].OwnerObject == Host1.Get());

	// Label substring resolves unambiguously when only one owner matches
	CHECK(MatchBlackboardsByName(Candidates, TEXT("Enemy"), Matches) == ETargetMatchResult::Matched);
	REQUIRE(Matches.Num() == 1);
	CHECK(Matches[0].TargetName == TEXT("Pawn_10"));

	// Substring matching multiple distinct owners is reported as ambiguous
	CHECK(MatchBlackboardsByName(Candidates, TEXT("Guard"), Matches) == ETargetMatchResult::Ambiguous);
	CHECK(Matches.Num() == 3);

	// Exact blackboard name can still isolate one blackboard on a multi-blackboard owner
	CHECK(MatchBlackboardsByName(Candidates, TEXT("SecondaryBB"), Matches) == ETargetMatchResult::Matched);
	REQUIRE(Matches.Num() == 1);
	CHECK(Matches[0].BlackboardName == TEXT("SecondaryBB"));

	// Standalone blackboards (OwnerObject == Blackboard) are distinct owners and report ambiguous when multiple match
	TArray<FBlackboardInstanceInfo> StandaloneCandidates;
	FBlackboardInstanceInfo StandaloneInfoA;
	StandaloneInfoA.Blackboard = StandaloneA.Get();
	StandaloneInfoA.OwnerObject = StandaloneA.Get();
	StandaloneInfoA.TargetName = TEXT("Standalone_A");
	StandaloneInfoA.BlackboardName = TEXT("Standalone_A");
	StandaloneCandidates.Add(StandaloneInfoA);

	FBlackboardInstanceInfo StandaloneInfoB;
	StandaloneInfoB.Blackboard = StandaloneB.Get();
	StandaloneInfoB.OwnerObject = StandaloneB.Get();
	StandaloneInfoB.TargetName = TEXT("Standalone_B");
	StandaloneInfoB.BlackboardName = TEXT("Standalone_B");
	StandaloneCandidates.Add(StandaloneInfoB);

	CHECK(MatchBlackboardsByName(StandaloneCandidates, TEXT("Standalone_"), Matches) == ETargetMatchResult::Ambiguous);
	CHECK(Matches.Num() == 2);

	// Missing or blank query returns NotFound
	CHECK(MatchBlackboardsByName(Candidates, TEXT("DoesNotExist"), Matches) == ETargetMatchResult::NotFound);
	CHECK(Matches.IsEmpty());
	CHECK(MatchBlackboardsByName(Candidates, TEXT("   "), Matches) == ETargetMatchResult::NotFound);

	Host1->MarkAsGarbage();
	Host10->MarkAsGarbage();
	StandaloneA->MarkAsGarbage();
	StandaloneB->MarkAsGarbage();
}

TEST_CASE("Mover::RollbackBlackboard::TestConsoleDiscoveryAndCommands", "[Mover][Blackboard]")
{
	using namespace UE::Mover::RollbackBlackboardDebug;

	// Create live simulation-owned blackboards (created via CreateDefaultSubobject, carrying RF_DefaultSubObject)
	TStrongObjectPtr<UMoverTestObject> HostAlpha(NewObject<UMoverTestObject>(GetTransientPackage(), TEXT("RbbCmdHost_Alpha"), RF_Transient));
	TStrongObjectPtr<UMoverTestObjectSimulation> SimAlpha(NewObject<UMoverTestObjectSimulation>(HostAlpha.Get(), TEXT("RbbCmdSim_Alpha"), RF_Transient));

	TStrongObjectPtr<UMoverTestObject> HostBeta(NewObject<UMoverTestObject>(GetTransientPackage(), TEXT("RbbCmdHost_Beta"), RF_Transient));
	TStrongObjectPtr<UMoverTestObjectSimulation> SimBeta(NewObject<UMoverTestObjectSimulation>(HostBeta.Get(), TEXT("RbbCmdSim_Beta"), RF_Transient));

	// Create a garbage-marked blackboard to confirm GatherBlackboards skips invalid objects
	TStrongObjectPtr<URollbackBlackboard> GarbageBlackboard(NewObject<URollbackBlackboard>(GetTransientPackage(), TEXT("RbbCmdHost_Garbage"), RF_Transient));
	GarbageBlackboard->MarkAsGarbage();

	URollbackBlackboard* AlphaBB = FindObjectFast<URollbackBlackboard>(SimAlpha.Get(), TEXT("MoverSimulationRollbackBlackboard"));
	REQUIRE(AlphaBB != nullptr);

	FRollbackBlackboardSimWrapper AlphaSimAccessor = SimAlpha->GetRollbackBlackboardSimWrapper();
	URollbackBlackboard::EntrySettings Settings;
	Settings.SizingPolicy = EBlackboardSizingPolicy::FixedDeclaredSize;
	Settings.FixedSize = 4;
	Settings.PersistencePolicy = EBlackboardPersistencePolicy::Forever;
	Settings.RollbackPolicy = EBlackboardRollbackPolicy::InvalidatedOnRollback;

	const FName CounterEntryName(TEXT("AlphaCounter"));
	const FName TagEntryName(TEXT("BetaValue"));
	REQUIRE(AlphaSimAccessor.CreateEntry<int32>(CounterEntryName, Settings));
	REQUIRE(AlphaSimAccessor.CreateEntry<int32>(TagEntryName, Settings));

	FMoverTimeStep TimeStep;
	TimeStep.ServerFrame = 10;
	TimeStep.BaseSimTimeMs = 100.0;
	TimeStep.StepMs = FixedMsPerFrame;

	for (int32 FrameIndex = 0; FrameIndex < 3; ++FrameIndex)
	{
		AlphaBB->BeginSimulationFrame(TimeStep);
		REQUIRE(AlphaSimAccessor.TrySet(CounterEntryName, 10 + FrameIndex));
		REQUIRE(AlphaSimAccessor.TrySet(TagEntryName, 900 + FrameIndex));
		AlphaBB->EndSimulationFrame();
		AdvanceTimeStepFrame(TimeStep);
	}

	// Verify TObjectIterator discovery finds live simulation subobjects, skips CDO templates and garbage objects
	TArray<FBlackboardInstanceInfo> AllLive;
	GatherBlackboards(/*World*/ nullptr, AllLive);
	for (const FBlackboardInstanceInfo& Instance : AllLive)
	{
		REQUIRE(Instance.Blackboard != nullptr);
		CHECK(!Instance.Blackboard->IsTemplate());
		CHECK(Instance.Blackboard != GarbageBlackboard.Get());
	}

	TArray<FBlackboardInstanceInfo> Filtered;
	GatherBlackboards(/*World*/ nullptr, Filtered, TEXT("RbbCmdHost_"));
	REQUIRE(Filtered.Num() == 2);
	CHECK(Filtered[0].TargetName == TEXT("RbbCmdHost_Alpha"));
	CHECK(Filtered[0].OwnerSimulation == SimAlpha.Get());
	CHECK(Filtered[0].SimulationClassName == TEXT("MoverTestObjectSimulation"));
	CHECK(Filtered[0].EntryCount == 2);
	CHECK(Filtered[1].TargetName == TEXT("RbbCmdHost_Beta"));
	CHECK(Filtered[1].EntryCount == 0);

	// Exercise the actual registered console commands via IConsoleManager
	IConsoleObject* ListConsoleObj = IConsoleManager::Get().FindConsoleObject(TEXT("Mover.RollbackBlackboard.List"));
	IConsoleObject* DumpConsoleObj = IConsoleManager::Get().FindConsoleObject(TEXT("Mover.RollbackBlackboard.Dump"));
	REQUIRE(ListConsoleObj != nullptr);
	REQUIRE(DumpConsoleObj != nullptr);

	IConsoleCommand* ListCommand = ListConsoleObj->AsCommand();
	IConsoleCommand* DumpCommand = DumpConsoleObj->AsCommand();
	REQUIRE(ListCommand != nullptr);
	REQUIRE(DumpCommand != nullptr);

	auto RunCommand = [](IConsoleCommand* Command, const TArray<FString>& CommandArgs) -> FString
	{
		FStringOutputDevice OutputDevice;
		Command->Execute(CommandArgs, /*InWorld*/ nullptr, OutputDevice);
		return OutputDevice;
	};

	// List command with filter
	const FString ListOutput = RunCommand(ListCommand, { TEXT("RbbCmdHost_") });
	CHECK(ListOutput.Contains(TEXT("RbbCmdHost_Alpha")));
	CHECK(ListOutput.Contains(TEXT("RbbCmdHost_Beta")));
	CHECK(ListOutput.Contains(TEXT("Sim=MoverTestObjectSimulation")));
	CHECK(ListOutput.Contains(TEXT("Entries=2")));
	CHECK(!ListOutput.Contains(TEXT("RbbCmdHost_Garbage")));

	// Dump all entries on Alpha (current values only)
	const FString DumpAllCurrent = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Alpha") });
	CHECK(DumpAllCurrent.Contains(TEXT("RbbCmdHost_Alpha")));
	CHECK(DumpAllCurrent.Contains(TEXT("AlphaCounter")));
	CHECK(DumpAllCurrent.Contains(TEXT("Value=12")));
	CHECK(DumpAllCurrent.Contains(TEXT("BetaValue")));
	CHECK(DumpAllCurrent.Contains(TEXT("Value=902")));
	CHECK(!DumpAllCurrent.Contains(TEXT("All slots:")));

	// Dump all entries on Alpha with full circular buffer
	const FString DumpAllSlots = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Alpha"), TEXT("allslots") });
	CHECK(DumpAllSlots.Contains(TEXT("All slots:")));
	CHECK(DumpAllSlots.Contains(TEXT("Value=10")));
	CHECK(DumpAllSlots.Contains(TEXT("Value=11")));
	CHECK(DumpAllSlots.Contains(TEXT("Value=12")));
	CHECK(DumpAllSlots.Contains(TEXT("Value=900")));

	// Dump manifest only
	const FString DumpManifest = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Alpha"), TEXT("manifest") });
	CHECK(DumpManifest.Contains(TEXT("Persistence=Forever")));
	CHECK(DumpManifest.Contains(TEXT("Sizing=FixedDeclaredSize(4)")));
	CHECK(!DumpManifest.Contains(TEXT("Value=12")));

	// Isolate a single entry (current values only)
	const FString DumpSingleCurrent = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Alpha"), TEXT("AlphaCounter") });
	CHECK(DumpSingleCurrent.Contains(TEXT("AlphaCounter")));
	CHECK(DumpSingleCurrent.Contains(TEXT("Value=12")));
	CHECK(!DumpSingleCurrent.Contains(TEXT("BetaValue")));
	CHECK(!DumpSingleCurrent.Contains(TEXT("All slots:")));

	// Isolate a single entry with full circular buffer
	const FString DumpSingleAllSlots = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Alpha"), TEXT("AlphaCounter"), TEXT("1") });
	CHECK(DumpSingleAllSlots.Contains(TEXT("AlphaCounter")));
	CHECK(DumpSingleAllSlots.Contains(TEXT("All slots:")));
	CHECK(DumpSingleAllSlots.Contains(TEXT("Value=10")));
	CHECK(DumpSingleAllSlots.Contains(TEXT("Value=11")));
	CHECK(DumpSingleAllSlots.Contains(TEXT("Value=12")));
	CHECK(!DumpSingleAllSlots.Contains(TEXT("BetaValue")));

	// Missing entry lists available entries to aid correction
	const FString DumpMissingEntry = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Alpha"), TEXT("NonExistentEntry") });
	CHECK(DumpMissingEntry.Contains(TEXT("was not found")));
	CHECK(DumpMissingEntry.Contains(TEXT("AlphaCounter")));
	CHECK(DumpMissingEntry.Contains(TEXT("BetaValue")));

	// Single-entry manifest
	const FString DumpSingleManifest = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Alpha"), TEXT("entry=AlphaCounter"), TEXT("manifest") });
	CHECK(DumpSingleManifest.Contains(TEXT("AlphaCounter")));
	CHECK(DumpSingleManifest.Contains(TEXT("Persistence=Forever")));
	CHECK(!DumpSingleManifest.Contains(TEXT("BetaValue")));

	// Empty blackboard reports cleanly
	const FString DumpEmpty = RunCommand(DumpCommand, { TEXT("RbbCmdHost_Beta") });
	CHECK(DumpEmpty.Contains(TEXT("RbbCmdHost_Beta")));
	CHECK(DumpEmpty.Contains(TEXT("(no entries)")));

	// Wildcard/all target dumps every discovered blackboard
	const FString DumpAllTargets = RunCommand(DumpCommand, { TEXT("all"), TEXT("AlphaCounter") });
	CHECK(DumpAllTargets.Contains(TEXT("RbbCmdHost_Alpha")));
	CHECK(DumpAllTargets.Contains(TEXT("Value=12")));
	CHECK(DumpAllTargets.Contains(TEXT("RbbCmdHost_Beta")));
	CHECK(DumpAllTargets.Contains(TEXT("was not found")));

	// Ambiguous target lists matching candidates
	const FString DumpAmbiguous = RunCommand(DumpCommand, { TEXT("RbbCmdHost_") });
	CHECK(DumpAmbiguous.Contains(TEXT("ambiguous")));
	CHECK(DumpAmbiguous.Contains(TEXT("RbbCmdHost_Alpha")));
	CHECK(DumpAmbiguous.Contains(TEXT("RbbCmdHost_Beta")));

	// Missing target and invalid arguments report cleanly
	const FString DumpNotFound = RunCommand(DumpCommand, { TEXT("RbbCmdHost_DoesNotExist") });
	CHECK(DumpNotFound.Contains(TEXT("No rollback blackboard matched")));

	const FString DumpBadArgs = RunCommand(DumpCommand, { TEXT("badopt=1") });
	CHECK(DumpBadArgs.Contains(TEXT("Invalid arguments")));
	CHECK(DumpBadArgs.Contains(TEXT("Usage:")));

	const FString DumpHelp = RunCommand(DumpCommand, { TEXT("help") });
	CHECK(DumpHelp.Contains(TEXT("Usage:")));

	// World-dependent selectors degrade cleanly when no UWorld is active
	CHECK(RunCommand(DumpCommand, {}).Contains(TEXT("No active world")));
	CHECK(RunCommand(DumpCommand, { TEXT("local") }).Contains(TEXT("No local player controller")));
	const FString DumpGdtOutput = RunCommand(DumpCommand, { TEXT("gdt") });
	CHECK((DumpGdtOutput.Contains(TEXT("No active world")) || DumpGdtOutput.Contains(TEXT("not enabled"))));

	// Clean up test objects so subsequent tests do not see them
	AlphaBB->MarkAsGarbage();
	SimAlpha->MarkAsGarbage();
	HostAlpha->MarkAsGarbage();
	if (URollbackBlackboard* BetaBB = FindObjectFast<URollbackBlackboard>(SimBeta.Get(), TEXT("MoverSimulationRollbackBlackboard")))
	{
		BetaBB->MarkAsGarbage();
	}
	SimBeta->MarkAsGarbage();
	HostBeta->MarkAsGarbage();
}

#endif // !UE_BUILD_SHIPPING
