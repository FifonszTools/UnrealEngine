// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "NetPhysTransportRows.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::FlowTransportMore
{
	static const TCHAR* StatefulDeltaCVar = TEXT("np2.Resim.StatefulDeltaSerialization.Enable");
	static const TCHAR* DeltaSourceSyncTimeCVar = TEXT("np2.Resim.StatefulDeltaSerialization.TimeToSyncStatefulDeltaSource");
	static const TCHAR* ReliableFlowCVar = TEXT("np2.Resim.EnableReliableFlow");

	/** What one run of the legacy pawn flow delivered, with frames counted from the frame the pawn spawned on. */
	struct FDeltaRun
	{
		bool bRan = false;
		TransportRows::FChannelComparison OwnerStates;
		TransportRows::FChannelComparison ObserverStates;
		TransportRows::FChannelComparison ObserverInputs;
		FNetPhysInputComparison Applied;
		int32 NumServerSources = 0;
		int32 NumClientSources = 0;
		uint64 RowHashes[3] = { 0, 0, 0 };
		int32 NumRows[3] = { 0, 0, 0 };
	};

	/** The frames a channel log holds, oldest first. */
	static TArray<int32> GetSortedFrames(const TransportRows::FChannelLog& Log)
	{
		TArray<int32> Frames;
		Log.ValueByFrame.GenerateKeyArray(Frames);
		Frames.Sort();
		return Frames;
	}

	static constexpr uint8 ReceivedFlag = 1;
	static constexpr uint8 AlteredFlag = 2;
	static constexpr uint8 ImportantFlag = 4;
}

/** Flow.Transport, second part: stateful delta, the reliable flow, a low net update frequency and a pawn the replication delays. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTransportMoreSpec, "Flow.Transport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	bool SetUpWorlds(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	UE::NetPhysics::Tests::Private::FlowTransportMore::FDeltaRun RunDeltaFlow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bStatefulDelta);
	void RunDeltaOnAndOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunDeltaSourceInterval(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunDeltaSourceLost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, bool bJudgeRecovery);
	void RunReliableFlow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunReliableFlowToObserver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunReliableFlowFlipped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLowUpdateFrequency(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeClients);
	void RunServerSilent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, int32 NumSilentFrames);
	void RunOwnerSilent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	/** Server frames of [FromFrame, ToFrame] the period divides on which the server applied, in a forward step, the input the owner built for the frame, flagged received. */
	int32 CountImportantInputsApplied(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 FromFrame, int32 ToFrame, int32& OutNumImportantFrames);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 ServerWorld = 0;
	static constexpr int32 OwnerWorld = 1;
	static constexpr int32 ObserverWorld = 2;
	static constexpr int32 NumWorlds = 3;
	static constexpr int32 ImportantPeriod = 4;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTransportMoreSpec)

void FNetPhysFlowTransportMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TRN-04 Stateful delta on and off deliver the same, legacy"), [this, Context]()
		{
			RunDeltaOnAndOff(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-04b A delta source every 5 s, legacy"), [this, Context]()
		{
			RunDeltaSourceInterval(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-04c A delta source update lost to the observer: nothing is decoded against another source, legacy"), [this, Context]()
		{
			RunDeltaSourceLost(Context, TEXT("TRN-04c"), /*bJudgeRecovery*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-04d A delta source update lost to the observer: the flow recovers, legacy"), [this, Context]()
		{
			RunDeltaSourceLost(Context, TEXT("TRN-04d"), /*bJudgeRecovery*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-05 Reliable flow under loss: important entries arrive, legacy"), [this, Context]()
		{
			RunReliableFlow(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-05b Reliable flow: important inputs of a client's pawn and the observer, legacy"), [this, Context]()
		{
			RunReliableFlowToObserver(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-05c Reliable flow switched on after the pawn began play, legacy"), [this, Context]()
		{
			RunReliableFlowFlipped(Context);
		}, ENetPhysHostCapability::Pawn);

		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysFlowTransportMoreSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString FrequencyId = FString::Printf(TEXT("TRN-09%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Pawn net update frequency 10 Hz at 30 physics steps a second, generic replication system: the owner's inputs reach the server, %s"), *FrequencyId, *ModelName), [this, Context, FrequencyId, Model]()
	{
		RunLowUpdateFrequency(Context, FrequencyId, Model, /*bJudgeClients*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString FrequencyClientsId = FString::Printf(TEXT("TRN-09b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Pawn net update frequency 10 Hz at 30 physics steps a second, generic replication system: states and remote inputs reach the clients, %s"), *FrequencyClientsId, *ModelName), [this, Context, FrequencyClientsId, Model]()
	{
		RunLowUpdateFrequency(Context, FrequencyClientsId, Model, /*bJudgeClients*/ true);
	}, ENetPhysHostCapability::Pawn);


	const FString CoveredId = FString::Printf(TEXT("TRN-10%s"), *Suffix);
	Case(FString::Printf(TEXT("%s The server's updates of the pawn miss one frame: the redundant remote input covers it, %s"), *CoveredId, *ModelName), [this, Context, CoveredId, Model]()
	{
		RunServerSilent(Context, CoveredId, Model, 1);
	}, ENetPhysHostCapability::Pawn);

	const FString BeyondId = FString::Printf(TEXT("TRN-10b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s The server's updates of the pawn miss four frames: holes beyond the redundancy, %s"), *BeyondId, *ModelName), [this, Context, BeyondId, Model]()
	{
		RunServerSilent(Context, BeyondId, Model, 4);
	}, ENetPhysHostCapability::Pawn);

	const FString OwnerId = FString::Printf(TEXT("TRN-10c%s"), *Suffix);
	Case(FString::Printf(TEXT("%s The owner's input calls miss two frames: the redundant inputs cover it, %s"), *OwnerId, *ModelName), [this, Context, OwnerId, Model]()
	{
		RunOwnerSilent(Context, OwnerId, Model);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowTransportMoreSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

bool FNetPhysFlowTransportMoreSpec::SetUpWorlds(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	return Fixture.SetUp(*this, Options) && Fixture.TickUntilSynced();
}

UE::NetPhysics::Tests::Private::FlowTransportMore::FDeltaRun FNetPhysFlowTransportMoreSpec::RunDeltaFlow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bStatefulDelta)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	FDeltaRun Run;
	/** A source every half second, so the run crosses several of them. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ FString(StatefulDeltaCVar), bStatefulDelta ? TEXT("1") : TEXT("0") });
	Options.CVars.Add({ FString(DeltaSourceSyncTimeCVar), TEXT("0.5") });
	if (!SetUpWorlds(Options))
	{
		return Run;
	}
	IHost& Host = Fixture.GetHost();
	const int32 SpawnFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return Run;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 75, Log);

	Run.bRan = true;
	Run.OwnerStates = Compare(Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyStates), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates));
	Run.ObserverStates = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates));
	Run.ObserverInputs = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs));
	Run.Applied = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	Run.NumServerSources = Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput).NumFrames() + Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState).NumFrames();
	Run.NumClientSources = Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput).NumFrames() + Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState).NumFrames()
		+ Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput).NumFrames() + Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyDeltaSourceState).NumFrames();
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		FNetPhysRecorderHash RowHash;
		NpcRows::AddToHash(RowHash, Host.GetPawnCallbackRows(Pawn, WorldIndex), SpawnFrame);
		Run.RowHashes[WorldIndex] = RowHash.GetValue();
		Run.NumRows[WorldIndex] = RowHash.GetNumRows();
	}
	return Run;
}

void FNetPhysFlowTransportMoreSpec::RunDeltaOnAndOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	const FDeltaRun On = RunDeltaFlow(Context, /*bStatefulDelta*/ true);
	if (!On.bRan)
	{
		return;
	}
	const FDeltaRun Off = RunDeltaFlow(Context, /*bStatefulDelta*/ false);
	if (!Off.bRan)
	{
		return;
	}
	/** Measured 69 frames on the observer's remote input channel and 12 sources in the run; the floors are those over 1.5. */
	const int32 MinFrames = 46;
	const int32 MinSources = 8;
	LogValue(TEXT("SourcesOnServerWithDelta"), On.NumServerSources);
	LogValue(TEXT("SourcesOnClientsWithDelta"), On.NumClientSources);
	LogValue(TEXT("ObserverInputFramesWithDelta"), On.ObserverInputs.NumFrames);
	LogValue(TEXT("ObserverInputFramesWithoutDelta"), Off.ObserverInputs.NumFrames);
	Check(TEXT("TRN-04.1"), On.OwnerStates.IsClean() && On.ObserverStates.IsClean() && On.ObserverInputs.IsClean() && On.ObserverInputs.NumFrames >= MinFrames && On.OwnerStates.NumFrames >= MinFrames && On.NumServerSources >= MinSources,
		FString::Printf(TEXT("stateful delta on: the owner's states: %s; the observer's states: %s; the observer's remote inputs: %s; the server synced %d delta sources; expected at least %d frames on each channel, nothing the server did not hold, and at least %d sources"),
			*DescribeComparison(On.OwnerStates), *DescribeComparison(On.ObserverStates), *DescribeComparison(On.ObserverInputs), On.NumServerSources, MinFrames, MinSources));
	Check(TEXT("TRN-04.2"), Off.OwnerStates.IsClean() && Off.ObserverStates.IsClean() && Off.ObserverInputs.IsClean() && Off.ObserverInputs.NumFrames >= MinFrames && Off.OwnerStates.NumFrames >= MinFrames && Off.NumServerSources == 0 && Off.NumClientSources == 0,
		FString::Printf(TEXT("stateful delta off: the owner's states: %s; the observer's states: %s; the observer's remote inputs: %s; delta sources on the server %d and on the clients %d; expected at least %d frames on each channel, nothing the server did not hold, and no source"),
			*DescribeComparison(Off.OwnerStates), *DescribeComparison(Off.ObserverStates), *DescribeComparison(Off.ObserverInputs), Off.NumServerSources, Off.NumClientSources, MinFrames));

	const bool bSameChannels = On.OwnerStates.NumFrames == Off.OwnerStates.NumFrames && On.ObserverStates.NumFrames == Off.ObserverStates.NumFrames && On.ObserverInputs.NumFrames == Off.ObserverInputs.NumFrames;
	const bool bSameRows = On.RowHashes[0] == Off.RowHashes[0] && On.RowHashes[1] == Off.RowHashes[1] && On.RowHashes[2] == Off.RowHashes[2];
	Check(TEXT("TRN-04.3"), bSameChannels && bSameRows && On.Applied.NumEqual == 20 && Off.Applied.NumEqual == 20,
		FString::Printf(TEXT("on against off: frames on the channels %d, %d, %d against %d, %d, %d; callback rows of the server, owner and observer %d, %d, %d against %d, %d, %d, the same rows in %d, %d, %d (1 = same); the server applied the owner's input on %d and %d of its last 20 frames; expected the same in everything"),
			On.OwnerStates.NumFrames, On.ObserverStates.NumFrames, On.ObserverInputs.NumFrames, Off.OwnerStates.NumFrames, Off.ObserverStates.NumFrames, Off.ObserverInputs.NumFrames,
			On.NumRows[0], On.NumRows[1], On.NumRows[2], Off.NumRows[0], Off.NumRows[1], Off.NumRows[2],
			On.RowHashes[0] == Off.RowHashes[0] ? 1 : 0, On.RowHashes[1] == Off.RowHashes[1] ? 1 : 0, On.RowHashes[2] == Off.RowHashes[2] ? 1 : 0, On.Applied.NumEqual, Off.Applied.NumEqual));

	TransportRows::AddToHash(RecorderHash, On.ObserverInputs);
	TransportRows::AddToHash(RecorderHash, Off.ObserverInputs);
	RecorderHash.Add(On.NumRows[0]);
	RecorderHash.Add(On.NumRows[1]);
	RecorderHash.Add(On.NumRows[2]);
	RecorderHash.Add(bSameRows ? 1 : 0);
}

void FNetPhysFlowTransportMoreSpec::RunDeltaSourceInterval(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	if (!SetUpWorlds(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	/** 11 seconds of server time at one step per engine frame: the first source, and one 5 s and one 10 s after it. */
	const int32 NumFrames = 330;
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumFrames, Log);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;

	const int32 StepsPerInterval = FMath::RoundToInt32(5.0f / Fixture.GetStepSeconds());
	const TArray<int32> InputSources = GetSortedFrames(Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput));
	const TArray<int32> StateSources = GetSortedFrames(Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState));
	int32 ShortestInterval = MAX_int32;
	int32 LongestInterval = 0;
	for (int32 Index = 1; Index < InputSources.Num(); ++Index)
	{
		ShortestInterval = FMath::Min(ShortestInterval, InputSources[Index] - InputSources[Index - 1]);
		LongestInterval = FMath::Max(LongestInterval, InputSources[Index] - InputSources[Index - 1]);
	}
	for (int32 Index = 1; Index < StateSources.Num(); ++Index)
	{
		ShortestInterval = FMath::Min(ShortestInterval, StateSources[Index] - StateSources[Index - 1]);
		LongestInterval = FMath::Max(LongestInterval, StateSources[Index] - StateSources[Index - 1]);
	}
	LogValue(TEXT("InputSources"), InputSources.Num());
	LogValue(TEXT("StateSources"), StateSources.Num());
	LogValue(TEXT("ShortestIntervalFrames"), ShortestInterval);
	LogValue(TEXT("LongestIntervalFrames"), LongestInterval);
	Check(TEXT("TRN-04b.1"), InputSources.Num() == 3 && StateSources.Num() == 3 && ShortestInterval >= StepsPerInterval && LongestInterval <= StepsPerInterval + 2,
		FString::Printf(TEXT("the server synced %d input sources and %d state sources in %d frames, %d to %d frames apart; expected 3 of each, %d to %d frames apart"),
			InputSources.Num(), StateSources.Num(), NumFrames, ShortestInterval, LongestInterval, StepsPerInterval, StepsPerInterval + 2));

	const FChannelComparison OwnerSources = Compare(Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput));
	const FChannelComparison ObserverSources = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput));
	const FChannelComparison OwnerStateSources = Compare(Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState));
	const FChannelComparison ObserverStateSources = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyDeltaSourceState), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState));
	Check(TEXT("TRN-04b.2"), OwnerSources.IsClean() && ObserverSources.IsClean() && OwnerStateSources.IsClean() && ObserverStateSources.IsClean()
			&& OwnerSources.NumFrames == InputSources.Num() && ObserverSources.NumFrames == InputSources.Num() && OwnerStateSources.NumFrames == StateSources.Num() && ObserverStateSources.NumFrames == StateSources.Num(),
		FString::Printf(TEXT("every client got every source: input sources on the owner: %s; on the observer: %s; state sources on the owner: %s; on the observer: %s; expected the server's %d and %d"),
			*DescribeComparison(OwnerSources), *DescribeComparison(ObserverSources), *DescribeComparison(OwnerStateSources), *DescribeComparison(ObserverStateSources), InputSources.Num(), StateSources.Num()));

	/** Across the sources nothing is lost or decoded against another one: the last frames are still on their way when the run ends. */
	const int32 Margin = 12;
	const FChannelComparison ObserverInputs = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs));
	const FChannelComparison ObserverStates = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates));
	const FChannelComparison OwnerStates = Compare(Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyStates), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates));
	const int32 MissingInputs = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs).CountMissingFrames(FromFrame + Margin, ToFrame - Margin);
	const int32 MissingObserverStates = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).CountMissingFrames(FromFrame + Margin, ToFrame - Margin);
	const int32 MissingOwnerStates = Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyStates).CountMissingFrames(FromFrame + Margin, ToFrame - Margin);
	const FNetPhysInputComparison Applied = CompareAppliedInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), FromFrame + Margin, ToFrame);
	Check(TEXT("TRN-04b.3"), ObserverInputs.IsClean() && ObserverStates.IsClean() && OwnerStates.IsClean() && MissingInputs == 0 && MissingObserverStates == 0 && MissingOwnerStates == 0 && Applied.NumEqual == Applied.NumServerFrames && Applied.NumServerFrames == ToFrame - FromFrame - Margin + 1,
		FString::Printf(TEXT("across the sources: the observer's remote inputs: %s, %d frames of the run missing; the observer's states: %s, %d missing; the owner's states: %s, %d missing; %s; expected nothing wrong and nothing missing"),
			*DescribeComparison(ObserverInputs), MissingInputs, *DescribeComparison(ObserverStates), MissingObserverStates, *DescribeComparison(OwnerStates), MissingOwnerStates, *DescribeInputs(Applied)));

	RecorderHash.Add(InputSources.Num());
	RecorderHash.Add(ShortestInterval);
	RecorderHash.Add(LongestInterval);
	TransportRows::AddToHash(RecorderHash, ObserverInputs);
	TransportRows::AddToHash(RecorderHash, ObserverStates);
	NpcRows::AddToHash(RecorderHash, Applied);
}

void FNetPhysFlowTransportMoreSpec::RunDeltaSourceLost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, bool bJudgeRecovery)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ FString(DeltaSourceSyncTimeCVar), TEXT("0.5") });
	if (!SetUpWorlds(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	/** Long enough for every slot of the ring of three to hold a source that was really sent. */
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 60, Log);

	/** The frame after the server syncs its next source the update is on its way: the observer loses everything it is sent for six frames. */
	const int32 IndexBefore = Host.GetPawnTransportStatus(Pawn, ServerWorld).DeltaSourceInputIndex;
	int32 FramesUntilSync = 0;
	while (FramesUntilSync < 30 && Host.GetPawnTransportStatus(Pawn, ServerWorld).DeltaSourceInputIndex == IndexBefore)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		++FramesUntilSync;
	}
	const int32 IndexLost = Host.GetPawnTransportStatus(Pawn, ServerWorld).DeltaSourceInputIndex;
	const int32 LostAtFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumLossFrames = 6;
	Fixture.SetDropIncomingPackets(ObserverWorld, true);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumLossFrames, Log);
	Fixture.SetDropIncomingPackets(ObserverWorld, false);

	/** How long the observer goes on without the source the server and the owner already use. */
	int32 FramesWithoutSource = 0;
	while (FramesWithoutSource < 60 && Host.GetPawnTransportStatus(Pawn, ObserverWorld).DeltaSourceInputIndex != IndexLost)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		++FramesWithoutSource;
	}
	const int32 RecoveredAtFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	LogValue(TEXT("FramesUntilSync"), FramesUntilSync);
	LogValue(TEXT("ObserverFramesWithoutSourceAfterLoss"), FramesWithoutSource);
	if (!Check(TEXT("Setup.Lost"), IndexLost != IndexBefore && FramesWithoutSource > 0 && FramesWithoutSource < 60,
		FString::Printf(TEXT("the server synced a source (ring index %d to %d) after %d frames, and the observer was without it for %d frames after its loss of %d frames ended; expected a sync, and the observer to get the source late but within 60 frames"),
			IndexBefore, IndexLost, FramesUntilSync, FramesWithoutSource, NumLossFrames)))
	{
		return;
	}

	FTransportLog RecoveredLog;
	if (bJudgeRecovery)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 10, Log);
		const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, RecoveredLog);
		const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
		const int32 Margin = 12;
		const int32 MissingInputs = RecoveredLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs).CountMissingFrames(FromFrame, ToFrame - Margin);
		const int32 MissingStates = RecoveredLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).CountMissingFrames(FromFrame, ToFrame - Margin);
		const int32 InputStepsBack = RecoveredLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs).NumStepsBack;
		const int32 StateStepsBack = RecoveredLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).NumStepsBack;
		const int32 ObserverAppliedInputs = Count(Host.GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame);
		CheckNumbered(CaseId, 1, MissingInputs == 0 && MissingStates == 0 && InputStepsBack == 0 && StateStepsBack == 0 && ObserverAppliedInputs > 0,
			FString::Printf(TEXT("from 10 frames after the observer had the source again: %d remote input frames and %d state frames of frames %d to %d never reached it, its newest remote input went back %d times and its newest state %d times, and it applied %d inputs; expected nothing missing, no step back and some inputs applied"),
				MissingInputs, MissingStates, FromFrame, ToFrame - Margin, InputStepsBack, StateStepsBack, ObserverAppliedInputs));
		RecorderHash.Add(MissingInputs);
		RecorderHash.Add(MissingStates);
		RecorderHash.Add(FramesWithoutSource);
		return;
	}

	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 20, Log);
	/** The intended behaviour: whatever the observer holds is what the server sent for that frame, or it holds nothing for it. */
	const FChannelLog& ObserverInputLog = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs);
	const FChannelLog& ObserverStateLog = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates);
	const FChannelComparison ObserverInputs = Compare(ObserverInputLog, Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs));
	const FChannelComparison ObserverStates = Compare(ObserverStateLog, Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates));
	LogValue(TEXT("ObserverInputsWithAnotherValue"), ObserverInputs.NumDifferent);
	LogValue(TEXT("ObserverInputsOfUnknownFrames"), ObserverInputs.NumUnknown);
	LogValue(TEXT("ObserverInputStepsBack"), ObserverInputLog.NumStepsBack);
	LogValue(TEXT("ObserverStateStepsBack"), ObserverStateLog.NumStepsBack);
	LogValue(TEXT("ObserverInputsRestamped"), ObserverInputLog.NumRestamped);
	CheckNumbered(CaseId, 1, ObserverInputs.IsClean() && ObserverStates.IsClean() && ObserverInputLog.NumStepsBack == 0 && ObserverStateLog.NumStepsBack == 0,
		FString::Printf(TEXT("the server synced a source at frame %d and the observer got it at frame %d: the observer's remote inputs: %s, its newest entry went back %d times; its states: %s, the newest went back %d times; expected nothing the server did not hold for the frame and no step back"),
			LostAtFrame, RecoveredAtFrame, *DescribeComparison(ObserverInputs), ObserverInputLog.NumStepsBack, *DescribeComparison(ObserverStates), ObserverStateLog.NumStepsBack));
	TransportRows::AddToHash(RecorderHash, ObserverInputs);
	TransportRows::AddToHash(RecorderHash, ObserverStates);
	RecorderHash.Add(ObserverInputLog.NumStepsBack);
	RecorderHash.Add(FramesWithoutSource);
}

int32 FNetPhysFlowTransportMoreSpec::CountImportantInputsApplied(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 FromFrame, int32 ToFrame, int32& OutNumImportantFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	IHost& Host = Fixture.GetHost();
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	TMap<int32, float> BuiltByFrame;
	for (int32 RowIndex = 0; RowIndex < OwnerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = OwnerRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim && (Row.Flags & ImportantFlag) != 0)
		{
			BuiltByFrame.Add(Row.ServerFrame, Row.Value);
		}
	}
	OutNumImportantFrames = 0;
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		OutNumImportantFrames += BuiltByFrame.Contains(Frame) ? 1 : 0;
	}
	int32 NumApplied = 0;
	for (int32 RowIndex = 0; RowIndex < ServerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = ServerRows[RowIndex];
		const float* Built = (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame) ? BuiltByFrame.Find(Row.ServerFrame) : nullptr;
		NumApplied += (Built != nullptr && *Built == Row.Value && Row.DataServerFrame == Row.ServerFrame && (Row.Flags & ReceivedFlag) != 0) ? 1 : 0;
	}
	return NumApplied;
}

void FNetPhysFlowTransportMoreSpec::RunReliableFlow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	/** Set before the pawn exists, so the game thread half and the physics thread half of every component agree. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ FString(ReliableFlowCVar), TEXT("1") });
	if (!SetUpWorlds(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	/** The owner flags every fourth input it builds, the server every fourth state. */
	Host.ApplyPawnOperation(Pawn, OwnerWorld, ENetPhysPawnOperation::FlagEveryFourthFrameImportant);
	Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::FlagEveryFourthFrameImportant);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 20, Log);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, Log);
	const int32 QuietToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;

	int32 NumImportantFrames = 0;
	const int32 NumImportantApplied = CountImportantInputsApplied(Pawn, FromFrame, QuietToFrame, NumImportantFrames);
	LogValue(TEXT("ImportantInputFramesWithoutLoss"), NumImportantFrames);
	LogValue(TEXT("ImportantInputsAppliedWithoutLoss"), NumImportantApplied);
	Check(TEXT("TRN-05.1"), NumImportantFrames >= 5 && NumImportantApplied == NumImportantFrames,
		FString::Printf(TEXT("without loss: the owner flagged the inputs of %d frames important and the server applied %d of them on their frame, as received; expected at least 5 frames and every one applied"), NumImportantFrames, NumImportantApplied));

	/** The unreliable channel must not carry the important entries while the reliable flow is on: they have their own, reliable calls. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	int32 NumImportantStatesBuilt = 0;
	int32 NumImportantStatesOnUnreliableChannel = 0;
	for (int32 RowIndex = 0; RowIndex < ServerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = ServerRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::BuildState && (Row.Flags & ImportantFlag) != 0 && Row.DataServerFrame >= FromFrame && Row.DataServerFrame <= QuietToFrame)
		{
			++NumImportantStatesBuilt;
			NumImportantStatesOnUnreliableChannel += Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).ValueByFrame.Contains(Row.DataServerFrame) ? 1 : 0;
		}
	}
	LogValue(TEXT("ImportantStatesBuilt"), NumImportantStatesBuilt);
	LogValue(TEXT("ImportantStatesOnUnreliableChannel"), NumImportantStatesOnUnreliableChannel);

	/** Loss: the server's packets are lost for six frames, so the reliable calls with the important states of those frames have to be sent again. */
	const int32 LossFromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Fixture.SetDropPackets(ServerWorld, true);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 6, Log);
	Fixture.SetDropPackets(ServerWorld, false);
	const int32 LossToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 14, Log);

	/** A client keeps no state of its own here, so a resimulation from an important frame of the loss applies that frame's state only when the reliable call brought it. */
	int32 ImportantStateFrame = INDEX_NONE;
	const TArray<FNetPhysPawnCallbackRow> ServerRowsAfterLoss = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	for (int32 RowIndex = 0; RowIndex < ServerRowsAfterLoss.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = ServerRowsAfterLoss[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::BuildState && (Row.Flags & ImportantFlag) != 0 && Row.DataServerFrame >= LossFromFrame + 1 && Row.DataServerFrame <= LossToFrame && ImportantStateFrame == INDEX_NONE)
		{
			ImportantStateFrame = Row.DataServerFrame;
		}
	}
	const int32 OwnerUpcomingFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 Depth = OwnerUpcomingFrame - ImportantStateFrame;
	const int32 Capacity = FNetPhysFixture::GetRewindCapacity(Fixture.GetClientWorld(OwnerClient));
	LogValue(TEXT("ImportantStateFrameInLoss"), ImportantStateFrame - LossFromFrame);
	LogValue(TEXT("ResimDepth"), Depth);
	LogValue(TEXT("RewindCapacity"), Capacity);
	if (!Check(TEXT("Setup.Important"), ImportantStateFrame != INDEX_NONE && Depth > 0 && Depth < Capacity,
		FString::Printf(TEXT("the server built an important state on frame %d of the loss (frames %d to %d), %d frames behind the owner, whose rewind history holds %d frames"), ImportantStateFrame, LossFromFrame, LossToFrame, Depth, Capacity)))
	{
		return;
	}
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, Depth);
	Fixture.TickPhysicsFrames(6);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	int32 NumStatesOfFrame = 0;
	int32 NumImportantStatesOfFrame = 0;
	int32 FirstAppliedStateFrame = INDEX_NONE;
	for (int32 RowIndex = 0; RowIndex < OwnerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = OwnerRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::ApplyState && Row.bIsResim && Row.ServerFrame >= ImportantStateFrame - 1 && Row.ServerFrame <= ImportantStateFrame + 1)
		{
			FirstAppliedStateFrame = FirstAppliedStateFrame == INDEX_NONE ? Row.DataServerFrame : FirstAppliedStateFrame;
			NumStatesOfFrame += Row.DataServerFrame == ImportantStateFrame ? 1 : 0;
			NumImportantStatesOfFrame += (Row.DataServerFrame == ImportantStateFrame && (Row.Flags & ImportantFlag) != 0 && (Row.Flags & ReceivedFlag) != 0) ? 1 : 0;
		}
	}
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("FirstAppliedStateFrameOffset"), FirstAppliedStateFrame == INDEX_NONE ? -1000 : FirstAppliedStateFrame - ImportantStateFrame);
	Check(TEXT("TRN-05.2"), NumResims >= 1 && NumImportantStatesOfFrame >= 1,
		FString::Printf(TEXT("under loss: the important state of frame %d, built while the server's packets were lost, reached the owner: its resimulation from that frame (%d ran) applied %d states stamped with the frame, %d of them flagged important and received (the state it applied first is stamped %d); expected the important state of the frame"),
			ImportantStateFrame, NumResims, NumStatesOfFrame, NumImportantStatesOfFrame, FirstAppliedStateFrame));

	RecorderHash.Add(NumImportantFrames);
	RecorderHash.Add(NumImportantApplied);
	RecorderHash.Add(NumImportantStatesBuilt);
	RecorderHash.Add(NumImportantStatesOnUnreliableChannel);
	RecorderHash.Add(NumImportantStatesOfFrame);
}

void FNetPhysFlowTransportMoreSpec::RunReliableFlowToObserver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ FString(ReliableFlowCVar), TEXT("1") });
	if (!SetUpWorlds(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	Host.ApplyPawnOperation(Pawn, OwnerWorld, ENetPhysPawnOperation::FlagEveryFourthFrameImportant);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 20, Log);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 60, Log);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 12;

	/** What the observer was given for the frames the owner flagged important, on any path: the remote input channel, or an applied input stamped with the frame. */
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	TSet<int32> FramesApplied;
	for (int32 RowIndex = 0; RowIndex < ObserverRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = ObserverRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && (Row.Flags & AlteredFlag) == 0)
		{
			FramesApplied.Add(Row.DataServerFrame);
		}
	}
	const FChannelLog& ObserverInputLog = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs);
	int32 NumImportantFrames = 0;
	int32 NumImportantOnChannel = 0;
	int32 NumImportantApplied = 0;
	int32 NumPlainFrames = 0;
	int32 NumPlainOnChannel = 0;
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		const bool bImportant = (Frame % ImportantPeriod) == 0;
		NumImportantFrames += bImportant ? 1 : 0;
		NumImportantOnChannel += (bImportant && ObserverInputLog.ValueByFrame.Contains(Frame)) ? 1 : 0;
		NumImportantApplied += (bImportant && FramesApplied.Contains(Frame)) ? 1 : 0;
		NumPlainFrames += bImportant ? 0 : 1;
		NumPlainOnChannel += (!bImportant && ObserverInputLog.ValueByFrame.Contains(Frame)) ? 1 : 0;
	}
	int32 NumServerImportantFrames = 0;
	const int32 NumServerImportantApplied = CountImportantInputsApplied(Pawn, FromFrame, ToFrame, NumServerImportantFrames);
	LogValue(TEXT("ImportantFrames"), NumImportantFrames);
	LogValue(TEXT("ImportantFramesOnObserverChannel"), NumImportantOnChannel);
	LogValue(TEXT("ImportantFramesAppliedByObserver"), NumImportantApplied);
	LogValue(TEXT("PlainFrames"), NumPlainFrames);
	LogValue(TEXT("PlainFramesOnObserverChannel"), NumPlainOnChannel);
	LogValue(TEXT("ImportantFramesAppliedByServer"), NumServerImportantApplied);
	if (!Check(TEXT("Setup.Important"), NumImportantFrames >= 10 && NumServerImportantApplied == NumServerImportantFrames && NumPlainOnChannel == NumPlainFrames,
		FString::Printf(TEXT("the owner flagged %d frames important and the server applied %d of %d; the observer's remote input channel held %d of the %d frames that are not important; expected at least 10 important frames, all applied by the server, and every other frame on the channel"),
			NumImportantFrames, NumServerImportantApplied, NumServerImportantFrames, NumPlainOnChannel, NumPlainFrames)))
	{
		return;
	}
	/** Characterization: the server relays no important input of a client's pawn; the observer gets the inputs of those frames on no path. */
	Check(TEXT("TRN-05b.1"), NumImportantOnChannel == 0 && NumImportantApplied == 0,
		FString::Printf(TEXT("of the %d frames whose input the owner flagged important the observer's remote input channel held %d and the observer applied an unaltered input stamped with the frame for %d; pinned: none on either"), NumImportantFrames, NumImportantOnChannel, NumImportantApplied));
	RecorderHash.Add(NumImportantFrames);
	RecorderHash.Add(NumImportantOnChannel);
	RecorderHash.Add(NumImportantApplied);
	RecorderHash.Add(NumPlainOnChannel);
}

void FNetPhysFlowTransportMoreSpec::RunReliableFlowFlipped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportMore;

	if (!SetUpWorlds(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	Host.ApplyPawnOperation(Pawn, OwnerWorld, ENetPhysPawnOperation::FlagEveryFourthFrameImportant);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 20, Log);
	const int32 OffFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 30, Log);
	const int32 OffToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	int32 NumOffFrames = 0;
	const int32 NumOffApplied = CountImportantInputsApplied(Pawn, OffFromFrame, OffToFrame, NumOffFrames);

	/** The game thread half of each component read the switch when it initialized; the physics thread half reads it on every send. */
	Fixture.GetSettings().SetInt(ReliableFlowCVar, 1);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 10, Log);
	const int32 OnFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, Log);
	const int32 OnToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	int32 NumOnFrames = 0;
	const int32 NumOnApplied = CountImportantInputsApplied(Pawn, OnFromFrame, OnToFrame, NumOnFrames);
	LogValue(TEXT("ImportantFramesBeforeFlip"), NumOffFrames);
	LogValue(TEXT("ImportantInputsAppliedBeforeFlip"), NumOffApplied);
	LogValue(TEXT("ImportantFramesAfterFlip"), NumOnFrames);
	LogValue(TEXT("ImportantInputsAppliedAfterFlip"), NumOnApplied);
	if (!Check(TEXT("Setup.Flip"), NumOffFrames >= 5 && NumOffApplied == NumOffFrames && NumOnFrames >= 5,
		FString::Printf(TEXT("before the switch the server applied %d of the %d inputs the owner flagged important; after it the owner flagged %d; expected every one applied before, and at least 5 frames on each side"), NumOffApplied, NumOffFrames, NumOnFrames)))
	{
		return;
	}
	/** Characterization: after the flip the physics thread keeps the important entries out of the unreliable call and the game thread never makes the reliable one. */
	Check(TEXT("TRN-05c.1"), NumOnApplied == 0,
		FString::Printf(TEXT("after the reliable flow was switched on at runtime the server applied %d of the %d inputs the owner flagged important; pinned: none, they are sent on no path"), NumOnApplied, NumOnFrames));
	RecorderHash.Add(NumOffFrames);
	RecorderHash.Add(NumOffApplied);
	RecorderHash.Add(NumOnFrames);
	RecorderHash.Add(NumOnApplied);
}

void FNetPhysFlowTransportMoreSpec::RunLowUpdateFrequency(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeClients)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	/** On the generic replication system: under Iris the fixture's server sends the pawn's movement on every frame whatever the frequency, so the frequency is not in force there. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.ReplicationSystem = EReplicationSystem::Generic;
	if (!SetUpWorlds(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bPayload = Model == ENetPhysPawnModel::Payload;
	const ENetPhysPawnChannel StateChannel = bPayload ? ENetPhysPawnChannel::StateCollection : ENetPhysPawnChannel::LegacyStates;
	const ENetPhysPawnChannel RemoteInputChannel = bPayload ? ENetPhysPawnChannel::RemoteInputCollection : ENetPhysPawnChannel::LegacyRemoteInputs;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.NetUpdateFrequency = 10.0f;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 20, Log);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumFrames = 90;
	TSet<int32> MovementFrames;
	FNetPhysReceivedMovement Movement;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		if (Host.GetReceivedMovement(Pawn, ObserverClient, Movement))
		{
			MovementFrames.Add(Movement.ServerFrame);
		}
	}
	const int32 Margin = 12;
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1 - Margin;
	const int32 NumJudgedFrames = ToFrame - FromFrame + 1;
	/** The low frequency has to be in force for the case to say anything: the pawn's replicated movement, which nothing marks changed, comes at it. */
	LogValue(TEXT("ObserverMovementUpdates"), MovementFrames.Num());
	if (!Check(TEXT("Setup.Frequency"), MovementFrames.Num() * 3 <= NumFrames * 2,
		FString::Printf(TEXT("the observer received the pawn's movement stamped with %d different server frames in %d frames; expected about a third of them at 10 updates a second, and at most two thirds"), MovementFrames.Num(), NumFrames)))
	{
		return;
	}

	/** The owner's calls to the server are not the server's updates of the pawn: every frame's input arrives. */
	const FNetPhysInputComparison Applied = CompareAppliedInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), FromFrame, ToFrame);
	if (!bJudgeClients)
	{
		CheckNumbered(CaseId, 1, Applied.NumServerFrames == NumJudgedFrames && Applied.NumEqual == NumJudgedFrames,
			FString::Printf(TEXT("owner to server at a pawn update frequency of 10 Hz: on %d frames %s; expected the owner's input on every frame"), NumJudgedFrames, *DescribeInputs(Applied)));
	}

	const FChannelComparison ObserverStates = Compare(Log.Get(ObserverWorld, StateChannel), Log.Get(ServerWorld, StateChannel));
	const FChannelComparison OwnerStates = Compare(Log.Get(OwnerWorld, StateChannel), Log.Get(ServerWorld, StateChannel));
	const FChannelComparison ObserverInputs = Compare(Log.Get(ObserverWorld, RemoteInputChannel), Log.Get(ServerWorld, RemoteInputChannel));
	const int32 MissingObserverStates = Log.Get(ObserverWorld, StateChannel).CountMissingFrames(FromFrame, ToFrame);
	const int32 MissingOwnerStates = Log.Get(OwnerWorld, StateChannel).CountMissingFrames(FromFrame, ToFrame);
	const int32 MissingObserverInputs = Log.Get(ObserverWorld, RemoteInputChannel).CountMissingFrames(FromFrame, ToFrame);
	LogValue(TEXT("JudgedFrames"), NumJudgedFrames);
	LogValue(TEXT("ObserverStateFramesMissing"), MissingObserverStates);
	LogValue(TEXT("OwnerStateFramesMissing"), MissingOwnerStates);
	LogValue(TEXT("ObserverRemoteInputFramesMissing"), MissingObserverInputs);
	LogValue(TEXT("ObserverStateUpdates"), Log.Get(ObserverWorld, StateChannel).NumUpdates);
	LogValue(TEXT("ObserverStateWidestStep"), Log.Get(ObserverWorld, StateChannel).WidestStep);
	if (bJudgeClients)
	{
		CheckNumbered(CaseId, 2, ObserverStates.IsClean() && OwnerStates.IsClean() && ObserverInputs.IsClean() && MissingObserverStates == 0 && MissingOwnerStates == 0 && MissingObserverInputs == 0,
			FString::Printf(TEXT("server to the clients at a pawn update frequency of 10 Hz, over %d frames: %d state frames never reached the observer and %d never reached the owner, %d remote input frames never reached the observer; what arrived: %s; %s; %s; expected every frame's state and remote input"),
				NumJudgedFrames, MissingObserverStates, MissingOwnerStates, MissingObserverInputs, *DescribeComparison(ObserverStates), *DescribeComparison(OwnerStates), *DescribeComparison(ObserverInputs)));
	}

	NpcRows::AddToHash(RecorderHash, Applied);
	RecorderHash.Add(MissingObserverStates);
	RecorderHash.Add(MissingOwnerStates);
	RecorderHash.Add(MissingObserverInputs);
}

void FNetPhysFlowTransportMoreSpec::RunServerSilent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, int32 NumSilentFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	if (!SetUpWorlds(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bPayload = Model == ENetPhysPawnModel::Payload;
	const ENetPhysPawnChannel StateChannel = bPayload ? ENetPhysPawnChannel::StateCollection : ENetPhysPawnChannel::LegacyStates;
	const ENetPhysPawnChannel RemoteInputChannel = bPayload ? ENetPhysPawnChannel::RemoteInputCollection : ENetPhysPawnChannel::LegacyRemoteInputs;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 30, Log);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** Stands in for a replication system that leaves the pawn out of its updates for some frames: what the pawn's properties held on those frames is never sent. */
	Fixture.SetDropPackets(ServerWorld, true);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumSilentFrames, Log);
	Fixture.SetDropPackets(ServerWorld, false);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, Log);
	const int32 Margin = 12;
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1 - Margin;

	const int32 RemoteInputsPerUpdate = Host.GetPawnChannelSize(Pawn, ServerWorld, RemoteInputChannel);
	const int32 StatesPerUpdate = Host.GetPawnChannelSize(Pawn, ServerWorld, StateChannel);
	const FChannelComparison ObserverInputs = Compare(Log.Get(ObserverWorld, RemoteInputChannel), Log.Get(ServerWorld, RemoteInputChannel));
	const int32 MissingInputs = Log.Get(ObserverWorld, RemoteInputChannel).CountMissingFrames(FromFrame - Margin, ToFrame);
	const int32 MissingStates = Log.Get(ObserverWorld, StateChannel).CountMissingFrames(FromFrame - Margin, ToFrame);
	const int32 ExpectedMissingInputs = FMath::Max(NumSilentFrames - (RemoteInputsPerUpdate - 1), 0);
	const int32 ExpectedMissingStates = FMath::Max(NumSilentFrames - (StatesPerUpdate - 1), 0);
	LogValue(TEXT("RemoteInputsPerUpdate"), RemoteInputsPerUpdate);
	LogValue(TEXT("StatesPerUpdate"), StatesPerUpdate);
	LogValue(TEXT("ObserverRemoteInputFramesMissing"), MissingInputs);
	LogValue(TEXT("ObserverStateFramesMissing"), MissingStates);
	CheckNumbered(CaseId, 1, RemoteInputsPerUpdate == 2 && ObserverInputs.IsClean() && MissingInputs == ExpectedMissingInputs,
		FString::Printf(TEXT("the pawn's updates miss %d frames, with %d remote inputs per update: %d remote input frames never reached the observer, expected %d (the frames past the redundant ones); what arrived: %s"),
			NumSilentFrames, RemoteInputsPerUpdate, MissingInputs, ExpectedMissingInputs, *DescribeComparison(ObserverInputs)));
	CheckNumbered(CaseId, 2, StatesPerUpdate == 1 && MissingStates == ExpectedMissingStates,
		FString::Printf(TEXT("with %d state per update: %d state frames never reached the observer, expected %d"), StatesPerUpdate, MissingStates, ExpectedMissingStates));

	/** Not judged here: what the observer's consumer is handed on the frames of the holes. */
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	LogValue(TEXT("ObserverFramesWithoutOneAppliedInput"), CountFramesWithoutExactlyOne(ObserverRows, ENetPhysPawnCallback::ApplyInput, FromFrame - Margin, ToFrame));
	TransportRows::AddToHash(RecorderHash, ObserverInputs);
	RecorderHash.Add(MissingInputs);
	RecorderHash.Add(MissingStates);
}

void FNetPhysFlowTransportMoreSpec::RunOwnerSilent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	if (!SetUpWorlds(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 30, Log);
	const int32 InputsPerCall = Host.GetPawnTransportStatus(Pawn, OwnerWorld).InputsToNetworkOwner;
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumSilentFrames = 2;
	Fixture.SetDropPackets(OwnerWorld, true);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumSilentFrames, Log);
	Fixture.SetDropPackets(OwnerWorld, false);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, Log);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;

	const FNetPhysInputComparison Applied = CompareAppliedInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), FromFrame, ToFrame);
	LogValue(TEXT("InputsPerCall"), InputsPerCall);
	CheckNumbered(CaseId, 1, InputsPerCall == 3 && Applied.NumServerFrames == ToFrame - FromFrame + 1 && Applied.NumEqual == Applied.NumServerFrames && Applied.NumNotReceived == 0,
		FString::Printf(TEXT("the owner's calls miss %d frames, with %d inputs per call: on the %d frames from the first missed call on %s; expected the owner's own input on every frame, as received"),
			NumSilentFrames, InputsPerCall, ToFrame - FromFrame + 1, *DescribeInputs(Applied)));
	NpcRows::AddToHash(RecorderHash, Applied);
	RecorderHash.Add(InputsPerCall);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
