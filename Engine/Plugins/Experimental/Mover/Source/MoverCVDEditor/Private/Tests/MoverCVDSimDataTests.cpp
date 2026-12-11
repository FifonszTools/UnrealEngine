// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVisualDebugger/MoverCVDRuntimeTrace.h"
#include "Misc/AutomationTest.h"
#include "MoverCVDDataWrappers.h"
#include "MoverDataModelTypes.h"
#include "MoverSimulationTypes.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_CHAOS_VISUAL_DEBUGGER

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMoverCVDSimDataRoundTripTest, "Mover.CVD.SimData.RoundTrip",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMoverCVDSimDataRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::MoverUtils;

	FMoverInputCmdContext InputCmd;
	FCharacterDefaultInputs& Inputs = InputCmd.InputCollection.FindOrAddMutableDataByType<FCharacterDefaultInputs>();
	Inputs.SetMoveInput(EMoveInputType::DirectionalIntent, FVector(1.0, 0.0, 0.0));
	Inputs.OrientationIntent = FVector(0.0, 1.0, 0.0);
	Inputs.SuggestedMovementMode = FName(TEXT("Walking"));

	FMoverSyncState SyncState;
	SyncState.SyncStateCollection.FindOrAddMutableDataByType<FMoverDefaultSyncState>().SetTransforms_WorldSpace(
		FVector(10.0, 20.0, 30.0), FRotator(0.0, 90.0, 0.0), FVector(1.0, 2.0, 3.0), FVector::ZeroVector);

	FMoverDataCollection LocalCollection;
	LocalCollection.FindOrAddMutableDataByType<FCharacterDefaultInputs>().OrientationIntent = FVector(0.0, 0.0, 1.0);
	const NamedDataCollections LocalSimData = { { FName(TEXT("Local")), &LocalCollection } };

	FMoverCVDSimDataWrapper Wrapper;
	FMoverCVDRuntimeTrace::WrapSimData(1, 2, InputCmd, SyncState, &LocalSimData, Wrapper);

	TSharedPtr<FMoverInputCmdContext> ReadInputCmd;
	TSharedPtr<FMoverSyncState> ReadSyncState;
	TArray<TPair<FName, TSharedPtr<FMoverDataCollection>>> ReadLocalSimData;
	FMoverCVDRuntimeTrace::UnwrapSimData(Wrapper, ReadInputCmd, ReadSyncState, ReadLocalSimData);

	const FCharacterDefaultInputs* ReadInputs = ReadInputCmd->InputCollection.FindDataByType<FCharacterDefaultInputs>();
	if (TestNotNull(TEXT("The inputs read back"), ReadInputs))
	{
		TestEqual(TEXT("move input"), ReadInputs->GetMoveInput(), Inputs.GetMoveInput());
		TestEqual(TEXT("orientation intent"), ReadInputs->OrientationIntent, Inputs.OrientationIntent);
		TestEqual(TEXT("suggested mode"), ReadInputs->SuggestedMovementMode, Inputs.SuggestedMovementMode);
	}

	const FMoverDefaultSyncState* ReadDefaultSync = ReadSyncState->SyncStateCollection.FindDataByType<FMoverDefaultSyncState>();
	if (TestNotNull(TEXT("The sync state reads back"), ReadDefaultSync))
	{
		TestEqual(TEXT("location"), ReadDefaultSync->GetLocation_WorldSpace(), FVector(10.0, 20.0, 30.0));
		TestEqual(TEXT("velocity"), ReadDefaultSync->GetVelocity_WorldSpace(), FVector(1.0, 2.0, 3.0));
	}

	if (TestEqual(TEXT("One local sim data section"), ReadLocalSimData.Num(), 1))
	{
		TestEqual(TEXT("with its name"), ReadLocalSimData[0].Key, FName(TEXT("Local")));
		const FCharacterDefaultInputs* LocalInputs = ReadLocalSimData[0].Value->FindDataByType<FCharacterDefaultInputs>();
		TestTrue(TEXT("and its data"), LocalInputs && LocalInputs->OrientationIntent == FVector(0.0, 0.0, 1.0));
	}

	// A sync state written for another version of the struct isn't shown at all.
	Wrapper.SyncStateBytes[0] ^= 0xFF;
	ReadLocalSimData.Reset();
	FMoverCVDRuntimeTrace::UnwrapSimData(Wrapper, ReadInputCmd, ReadSyncState, ReadLocalSimData);
	TestNull(TEXT("A mismatched sync state is left out"), ReadSyncState.Get());
	TestNotNull(TEXT("while the inputs still read"), ReadInputCmd.Get());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMoverCVDSimDataRejectsBadBytesTest, "Mover.CVD.SimData.RejectsBadBytes",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMoverCVDSimDataRejectsBadBytesTest::RunTest(const FString& Parameters)
{
	const auto ReadCollection = [](const TArray<uint8>& Bytes)
	{
		FMoverDataCollection Collection;
		FMemoryReader Reader(Bytes);
		const bool bRead = Collection.SerializeDebugData(Reader);
		return TPair<bool, int32>(bRead, Collection.GetDataArray().Num());
	};

	const auto WriteHeader = [](int32 Count, FString StructName)
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		Writer << Count;
		Writer << StructName;
		return Bytes;
	};

	TestFalse(TEXT("A count larger than the bytes left is refused"), ReadCollection(WriteHeader(MAX_int32, TEXT("/Script/Mover.CharacterDefaultInputs"))).Key);
	TestFalse(TEXT("A negative count is refused"), ReadCollection(WriteHeader(-1, TEXT(""))).Key);
	TestFalse(TEXT("A struct that isn't Mover data is refused"), ReadCollection(WriteHeader(1, TEXT("/Script/CoreUObject.Vector"))).Key);
	TestFalse(TEXT("An engine struct with its own serializer is refused"), ReadCollection(WriteHeader(1, TEXT("/Script/CoreUObject.InstancedStruct"))).Key);
	TestFalse(TEXT("A type that doesn't exist is refused"), ReadCollection(WriteHeader(1, TEXT("/Script/Mover.DoesNotExist"))).Key);

	FMoverDataCollection Collection;
	Collection.FindOrAddMutableDataByType<FCharacterDefaultInputs>().OrientationIntent = FVector(1.0, 0.0, 0.0);
	TArray<uint8> Bytes;
	{
		FMemoryWriter Writer(Bytes);
		Collection.SerializeDebugData(Writer);
	}
	const TPair<bool, int32> RoundTrip = ReadCollection(Bytes);
	TestTrue(TEXT("A written collection reads back"), RoundTrip.Key);
	TestEqual(TEXT("with its entry"), RoundTrip.Value, 1);

	// FString itself reports a cut-off type name before refusing it.
	AddExpectedErrorPlain(TEXT("String is too large"), EAutomationExpectedErrorFlags::Contains, 0);
	int32 TruncatedReads = 0;
	for (int32 Length = 0; Length < Bytes.Num(); ++Length)
	{
		TruncatedReads += ReadCollection(TArray<uint8>(Bytes.GetData(), Length)).Key ? 1 : 0;
	}
	TestEqual(TEXT("No truncated collection reads"), TruncatedReads, 0);

	// The same entry twice would trip the duplicate ensure in AddDataByType.
	TArray<uint8> Duplicated = Bytes;
	int32 Two = 2;
	FMemory::Memcpy(Duplicated.GetData(), &Two, sizeof(Two));
	Duplicated.Append(TArrayView<const uint8>(Bytes).RightChop(sizeof(int32)));
	TestFalse(TEXT("A collection holding the same type twice is refused"), ReadCollection(Duplicated).Key);

	// The wrapper's byte arrays can't claim more than the bytes left.
	{
		TArray<uint8> WrapperBytes;
		FMemoryWriter Writer(WrapperBytes);
		bool bHasValidData = true;
		uint32 SolverID = 1;
		uint32 ParticleID = 2;
		int32 HugeCount = MAX_int32;
		Writer << bHasValidData << SolverID << ParticleID << HugeCount;

		FMoverCVDSimDataWrapper Wrapper;
		FMemoryReader Reader(WrapperBytes);
		TestFalse(TEXT("A wrapper byte array claiming 2 GB is refused"), Wrapper.Serialize(Reader));
		TestEqual(TEXT("without allocating it"), Wrapper.SyncStateBytes.Max(), 0);
	}
	return true;
}

#endif
