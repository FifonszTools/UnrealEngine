// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/EngineTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysPerfStats.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "Physics/NetworkPhysicsComponent.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Perf, network physics component: what the component adds to a frame by pawn count, against the same pawns without one, and how much history it keeps by latency setting and step rate. Reported, never judged. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysPerfNpcSpec, "Perf", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
	/** What the runs of one pawn scene measured over their timed frames. */
	struct FPawnSceneRun
	{
		/** Milliseconds per engine frame, one sample per block of frames: a frame is one physics step in each of the three worlds. */
		UE::NetPhysics::Tests::PerfStats::FWallSamples FrameMs;
		int32 NumFrames = 0;
		/** Callbacks the component made with a data struct, summed over the pawns, per world. */
		int32 NumDataCallbacks[3] = { 0, 0, 0 };
		/** The fewest data callbacks one pawn got in one world in one run. */
		int32 MinDataCallbacksOfOnePawn = MAX_int32;
		int32 NumSimulateCallbacks[3] = { 0, 0, 0 };
		int32 NumOwnerResims = 0;
		int32 NumObserverResims = 0;
		/** The farthest one resimulation of the owner moved a pawn at the owner's newest frame, and which pawn. */
		double LargestOwnerCorrectionCm = 0.0;
		int32 LargestOwnerCorrectionPawn = INDEX_NONE;
		/** The farthest a pawn was from where it stood when the timed frames began, on the server at their end. */
		double LargestServerTravelCm = 0.0;
		/** What the server sent the observer over the timed frames, and the data rate its connection is limited to. */
		int64 ServerToObserverBytes = 0;
		double Seconds = 0.0;
		int32 ConnectionRate = 0;
		bool bEveryPawnHasComponent = true;
		bool bNoPawnHasComponent = true;
	};

	void LogCount(const TCHAR* Measure, const FString& Variant, double Value);
	void LogWall(const TCHAR* Measure, const FString& Variant, const UE::NetPhysics::Tests::PerfStats::FWallSamples& Samples);
	/** NumPawns pawns at rest in a row on a new fixture: the first possessed by the owner, the others driven by the server; ticked for two seconds as the scene is ticked afterwards. False when the fixture could not run it. */
	bool SetUpPawnScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 NumPawns, bool bWithComponent, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutPawns);
	/** Runs the pawn scene over the timed frames and adds its samples and counts to OutRun. False when the fixture could not run it. */
	bool RunPawnScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 NumPawns, bool bWithComponent, FPawnSceneRun& OutRun);
	/** Ticks the pawn scene: with a component the owner and the server each write the move of every frame; without one nothing is fed, or the owner would move a pawn the server never hears of. */
	void TickPawnScene(const TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& Pawns, bool bWithComponent, int32 NumEngineFrames);
	/** Logs the counts and the frame time of the runs of one scene under Label. */
	void LogPawnScene(const FPawnSceneRun& Run, const FString& Label);
	void RunComponentCost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunHistoryMemory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** A move that is another value on every frame and too small to beat the floor's friction: the component carries a changing input and the pawn stays at rest, as the pawns without a component do. */
	static float GetSmallMove(int32 EngineFrame)
	{
		return 0.25f * FMath::Sin(2.0f * UE_PI * static_cast<float>(EngineFrame % 60) / 60.0f);
	}

	static bool IsDataCallback(ENetPhysPawnCallback Kind)
	{
		return Kind != ENetPhysPawnCallback::ProcessInputs && Kind != ENetPhysPawnCallback::Simulate;
	}

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 ServerWorld = 0;
	static constexpr int32 OwnerWorld = 1;
	static constexpr int32 ObserverWorld = 2;
	static constexpr int32 NumWorlds = 3;
	static constexpr int32 NumRounds = 2;
	static constexpr int32 NumBlocks = 6;
	static constexpr int32 NumBlockFrames = 60;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysPerfNpcSpec)

namespace UE::NetPhysics::Tests::Private::PerfNpc
{
	static const TCHAR* const WorldNames[] = { TEXT("Server"), TEXT("Owner"), TEXT("Observer") };
}

void FNetPhysPerfNpcSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("PRF-05a Cost of the network physics component per step, 1, 4 and 8 pawns"), [this, Context]()
		{
			RunComponentCost(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("PRF-05b History the network physics component keeps, by latency setting and step rate"), [this, Context]()
		{
			RunHistoryMemory(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysPerfNpcSpec::LogCount(const TCHAR* Measure, const FString& Variant, double Value)
{
	LogValue(*UE::NetPhysics::Tests::PerfStats::MakeCountKey(Measure, Variant), Value);
	RecorderHash.Add(Value);
}

void FNetPhysPerfNpcSpec::LogWall(const TCHAR* Measure, const FString& Variant, const UE::NetPhysics::Tests::PerfStats::FWallSamples& Samples)
{
	using namespace UE::NetPhysics::Tests;

	LogValue(*PerfStats::MakeWallKey(Measure, TEXT("Median"), Variant), Samples.GetMedian());
	LogValue(*PerfStats::MakeWallKey(Measure, TEXT("Min"), Variant), Samples.GetMin());
}

void FNetPhysPerfNpcSpec::TickPawnScene(const TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& Pawns, bool bWithComponent, int32 NumEngineFrames)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	for (int32 FrameIndex = 0; FrameIndex < NumEngineFrames; ++FrameIndex)
	{
		if (bWithComponent)
		{
			const int32 EngineFrame = Fixture.GetEngineFrame();
			Host.SetPawnMoveInput(Pawns[0], FVector2D(GetSmallMove(EngineFrame), 0.0));
			for (int32 PawnIndex = 1; PawnIndex < Pawns.Num(); ++PawnIndex)
			{
				Host.SetPawnMoveInputInWorld(Pawns[PawnIndex], ServerWorld, FVector2D(GetSmallMove(EngineFrame + 7 * PawnIndex), 0.0));
			}
		}
		Fixture.TickFrames(1);
	}
}

bool FNetPhysPerfNpcSpec::SetUpPawnScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 NumPawns, bool bWithComponent, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutPawns)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	bool bAllSpawned = true;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		/** Nobody possesses the pawns after the first: with a component it relays the moves the server writes, as a pawn the server controls does. */
		FNetPhysPawnParams Params;
		Params.Location = FVector(300.0 * static_cast<double>(PawnIndex) - 150.0 * static_cast<double>(NumPawns - 1), 0.0, Host.GetBodyHalfHeight() + 1.0);
		Params.OwnerClient = PawnIndex == 0 ? OwnerClient : INDEX_NONE;
		Params.Component = bWithComponent ? ENetPhysPawnComponent::DefaultSubobject : ENetPhysPawnComponent::None;
		Params.bServerRelaysLocalInputs = bWithComponent && PawnIndex > 0;
		const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
		bAllSpawned &= Pawn.IsValid();
		OutPawns.Add(Pawn);
	}
	if (!Check(TEXT("Setup.Spawn"), bAllSpawned, TEXT("the host spawned every pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated(240))
	{
		return false;
	}
	const FNetPhysBodyId OwnedPawn = OutPawns[0];
	const bool bOwned = Fixture.TickUntil([this, OwnedPawn]() { return Fixture.GetHost().GetPawnStatus(OwnedPawn, OwnerWorld).LocalRole == ROLE_AutonomousProxy; }, 120);
	if (!Check(TEXT("Setup.Pawn"), bOwned, TEXT("the owner holds the first pawn as its autonomous proxy within 120 engine frames")))
	{
		return false;
	}
	TickPawnScene(OutPawns, bWithComponent, 60);
	return true;
}

bool FNetPhysPerfNpcSpec::RunPawnScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 NumPawns, bool bWithComponent, FPawnSceneRun& OutRun)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysBodyId> Pawns;
	if (!SetUpPawnScene(Context, NumPawns, bWithComponent, Pawns))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	OutRun.ConnectionRate = PerfStats::GetConnectionRate(Fixture, ObserverClient);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const int32 OwnerHeadsBefore = Recorder.NumResimHeads(OwnerWorld);
	const int64 SentBefore = PerfStats::GetServerSentBytes(Fixture, ObserverClient);
	TArray<FVector> ServerPositionsBefore;
	TArray<int32> NumRowsBefore;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		FNetPhysStateRow ServerRow;
		Recorder.FindState(ServerWorld, Pawns[PawnIndex].Index, Recorder.GetLatestServerFrame(ServerWorld, Pawns[PawnIndex].Index), ENetPhysPass::Last, ServerRow);
		ServerPositionsBefore.Add(ServerRow.Position);
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			NumRowsBefore.Add(Host.GetPawnCallbackRows(Pawns[PawnIndex], WorldIndex).Num());
			const bool bHasComponent = Host.GetPawnStatus(Pawns[PawnIndex], WorldIndex).bHasComponent;
			OutRun.bEveryPawnHasComponent &= bHasComponent;
			OutRun.bNoPawnHasComponent &= !bHasComponent;
		}
	}

	for (int32 BlockIndex = 0; BlockIndex < NumBlocks; ++BlockIndex)
	{
		const double StartMs = PerfStats::GetNowMs();
		TickPawnScene(Pawns, bWithComponent, NumBlockFrames);
		OutRun.FrameMs.Add((PerfStats::GetNowMs() - StartMs) / static_cast<double>(NumBlockFrames));
	}
	OutRun.NumFrames += NumBlocks * NumBlockFrames;
	OutRun.Seconds += static_cast<double>(NumBlocks * NumBlockFrames) / PerfStats::GetFramesPerSecond(Fixture);
	OutRun.NumOwnerResims += Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	OutRun.NumObserverResims += Recorder.NumResims(ObserverWorld) - ObserverResimsBefore;
	OutRun.ServerToObserverBytes += PerfStats::GetServerSentBytes(Fixture, ObserverClient) - SentBefore;
	for (int32 HeadIndex = OwnerHeadsBefore; HeadIndex < Recorder.NumResimHeads(OwnerWorld); ++HeadIndex)
	{
		const FNetPhysResimHeadRow Head = Recorder.GetResimHead(OwnerWorld, HeadIndex);
		const double CorrectionCm = FVector::Dist(Head.PositionBefore, Head.PositionAfter);
		if (CorrectionCm > OutRun.LargestOwnerCorrectionCm)
		{
			OutRun.LargestOwnerCorrectionCm = CorrectionCm;
			OutRun.LargestOwnerCorrectionPawn = Pawns.IndexOfByPredicate([&Head](const FNetPhysBodyId& Pawn) { return Pawn.Index == Head.BodyIndex; });
		}
	}
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		FNetPhysStateRow ServerRow;
		if (Recorder.FindState(ServerWorld, Pawns[PawnIndex].Index, Recorder.GetLatestServerFrame(ServerWorld, Pawns[PawnIndex].Index), ENetPhysPass::Last, ServerRow))
		{
			OutRun.LargestServerTravelCm = FMath::Max(OutRun.LargestServerTravelCm, FVector::Dist(ServerRow.Position, ServerPositionsBefore[PawnIndex]));
		}
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawns[PawnIndex], WorldIndex);
			int32 NumDataRows = 0;
			for (int32 RowIndex = NumRowsBefore[PawnIndex * NumWorlds + WorldIndex]; RowIndex < Rows.Num(); ++RowIndex)
			{
				NumDataRows += IsDataCallback(Rows[RowIndex].Kind) ? 1 : 0;
				OutRun.NumSimulateCallbacks[WorldIndex] += Rows[RowIndex].Kind == ENetPhysPawnCallback::Simulate ? 1 : 0;
			}
			OutRun.NumDataCallbacks[WorldIndex] += NumDataRows;
			OutRun.MinDataCallbacksOfOnePawn = FMath::Min(OutRun.MinDataCallbacksOfOnePawn, NumDataRows);
		}
	}
	return true;
}

void FNetPhysPerfNpcSpec::LogPawnScene(const FPawnSceneRun& Run, const FString& Label)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::PerfNpc;

	/** Deterministic: the callbacks into the pawn's drive per frame, resimulated steps included, and what the clients resimulated over the timed frames. */
	const double NumFrames = static_cast<double>(FMath::Max(Run.NumFrames, 1));
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		LogCount(TEXT("DataCallbacksPerFrame"), FString::Printf(TEXT("%s_%s"), WorldNames[WorldIndex], *Label), static_cast<double>(Run.NumDataCallbacks[WorldIndex]) / NumFrames);
		LogCount(TEXT("SimulateCallbacksPerFrame"), FString::Printf(TEXT("%s_%s"), WorldNames[WorldIndex], *Label), static_cast<double>(Run.NumSimulateCallbacks[WorldIndex]) / NumFrames);
	}
	LogCount(TEXT("ConnectionRateBytesPerSecond"), Label, Run.ConnectionRate);
	LogCount(TEXT("OwnerResims"), Label, Run.NumOwnerResims);
	LogCount(TEXT("ObserverResims"), Label, Run.NumObserverResims);
	LogCount(TEXT("OwnerLargestResimCorrectionCm"), Label, Run.LargestOwnerCorrectionCm);
	LogCount(TEXT("OwnerLargestResimCorrectionPawn"), Label, Run.LargestOwnerCorrectionPawn);
	LogCount(TEXT("ServerLargestTravelCm"), Label, Run.LargestServerTravelCm);
	LogValue(*PerfStats::MakeNetKey(TEXT("BitsPerSecond"), FString::Printf(TEXT("ServerToObserver_%s"), *Label)), Run.Seconds > 0.0 ? 8.0 * static_cast<double>(Run.ServerToObserverBytes) / Run.Seconds : 0.0);
	LogWall(TEXT("FrameMs"), Label, Run.FrameMs);
}

void FNetPhysPerfNpcSpec::RunComponentCost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const int32 PawnCounts[] = { 1, 4, 8 };
	const int32 NumPawnCounts = UE_ARRAY_COUNT(PawnCounts);
	bool bScript = true;
	bool bMeasured = true;
	FString ScriptText;
	for (int32 CountIndex = 0; CountIndex < NumPawnCounts; ++CountIndex)
	{
		/** Index 0 the pawns without a component, 1 with: the two scenes take turns, so a change of the machine's load falls on both. */
		const int32 NumPawns = PawnCounts[CountIndex];
		FPawnSceneRun Runs[2];
		for (int32 RoundIndex = 0; RoundIndex < NumRounds; ++RoundIndex)
		{
			for (int32 KindIndex = 0; KindIndex < 2; ++KindIndex)
			{
				const bool bRan = RunPawnScene(Context, NumPawns, /*bWithComponent*/ KindIndex == 1, Runs[KindIndex]);
				Fixture.TearDown();
				if (!bRan)
				{
					return;
				}
			}
		}
		const FPawnSceneRun& Bare = Runs[0];
		const FPawnSceneRun& WithComponent = Runs[1];
		const FString PawnsLabel = FString::Printf(TEXT("Pawns%d"), NumPawns);
		LogPawnScene(WithComponent, PawnsLabel + TEXT("_Component"));
		LogPawnScene(Bare, PawnsLabel + TEXT("_NoComponent"));

		/** Real time: the difference of a frame of the three worlds with and without the components, per pawn and step. */
		const double PawnSteps = static_cast<double>(NumPawns * NumWorlds);
		LogValue(*PerfStats::MakeWallKey(TEXT("ComponentUsPerPawnStep"), TEXT("FromMedians"), PawnsLabel), 1000.0 * (WithComponent.FrameMs.GetMedian() - Bare.FrameMs.GetMedian()) / PawnSteps);
		LogValue(*PerfStats::MakeWallKey(TEXT("ComponentUsPerPawnStep"), TEXT("FromMins"), PawnsLabel), 1000.0 * (WithComponent.FrameMs.GetMin() - Bare.FrameMs.GetMin()) / PawnSteps);

		/** Hard: with a component every pawn got at least one data callback per frame in every world; without one no pawn has a component and none got a data callback. */
		const int32 BareDataCallbacks = Bare.NumDataCallbacks[ServerWorld] + Bare.NumDataCallbacks[OwnerWorld] + Bare.NumDataCallbacks[ObserverWorld];
		bScript &= WithComponent.bEveryPawnHasComponent && WithComponent.MinDataCallbacksOfOnePawn >= NumBlocks * NumBlockFrames && Bare.bNoPawnHasComponent && BareDataCallbacks == 0;
		bMeasured &= WithComponent.FrameMs.GetMin() > 0.0 && Bare.FrameMs.GetMin() > 0.0;
		ScriptText += FString::Printf(TEXT(" %d pawns: with a component in every world %d, the fewest data callbacks one pawn got in one world over %d frames %d; without one no component anywhere %d, data callbacks %d;"),
			NumPawns, WithComponent.bEveryPawnHasComponent ? 1 : 0, NumBlocks * NumBlockFrames, WithComponent.MinDataCallbacksOfOnePawn, Bare.bNoPawnHasComponent ? 1 : 0, BareDataCallbacks);
	}

	Check(TEXT("PRF-05a.Script"), bScript, FString::Printf(TEXT("%s expected a component on every pawn of the first scene with at least one data callback per pawn, world and frame, and no component and no data callback in the second"), *ScriptText));
	Check(TEXT("PRF-05a.Measured"), bMeasured, TEXT("every block of frames of every scene has a real time"));
}

void FNetPhysPerfNpcSpec::RunHistoryMemory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::PerfNpc;

	/** By arithmetic: a legacy history is one array of the registered struct with an entry per frame it holds, so its size is entries times the struct. The struct sizes are the test pawn's. */
	const double InputEntryBytes = static_cast<double>(sizeof(FNetPhysTestPawnInput));
	const double StateEntryBytes = static_cast<double>(sizeof(FNetPhysTestPawnState));
	LogCount(TEXT("BytesPerEntry"), TEXT("TestPawnInput"), InputEntryBytes);
	LogCount(TEXT("BytesPerEntry"), TEXT("TestPawnState"), StateEntryBytes);
	LogCount(TEXT("BytesPerEntry"), TEXT("EngineBaseStruct"), static_cast<double>(sizeof(FNetworkPhysicsData)));

	const float LatenciesMs[] = { 500.0f, 1000.0f };
	const float StepRates[] = { 30.0f, 60.0f, 120.0f };
	bool bScript = true;
	FString ScriptText;
	for (const float LatencyMs : LatenciesMs)
	{
		for (const float StepRate : StepRates)
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / StepRate;
			Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction = LatencyMs;
			if (!Fixture.SetUp(*this, Options))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			Host.SpawnFloor(0.0f);
			FNetPhysPawnParams Params;
			Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
			Params.OwnerClient = OwnerClient;
			const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
			if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
			{
				return;
			}
			const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
			if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
			{
				return;
			}
			Fixture.TickPhysicsFrames(30);

			const FString Variant = FString::Printf(TEXT("Latency%04dms_Hz%03d"), FMath::RoundToInt32(LatencyMs), FMath::RoundToInt32(StepRate));
			LogCount(TEXT("LatencySettingInSteps"), Variant, FMath::CeilToInt32(LatencyMs * 0.001f * StepRate));
			for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
			{
				const FNetPhysPawnFlowStatus Status = Host.GetPawnFlowStatus(Pawn, WorldIndex);
				const int32 RewindFrames = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(WorldIndex));
				const FString WorldVariant = FString::Printf(TEXT("%s_%s"), WorldNames[WorldIndex], *Variant);
				LogCount(TEXT("RewindFrames"), WorldVariant, RewindFrames);
				LogCount(TEXT("InputHistoryEntries"), WorldVariant, Status.InputHistorySize);
				LogCount(TEXT("StateHistoryEntries"), WorldVariant, Status.StateHistorySize);
				LogCount(TEXT("HistoryBytesPerPawn"), WorldVariant, static_cast<double>(Status.InputHistorySize) * InputEntryBytes + static_cast<double>(Status.StateHistorySize) * StateEntryBytes);
				bScript &= Status.InputHistorySize > 0 && Status.StateHistorySize > 0;
				ScriptText += FString::Printf(TEXT(" %s: %d inputs, %d states, %d rewind frames;"), *WorldVariant, Status.InputHistorySize, Status.StateHistorySize, RewindFrames);
			}
			Fixture.TearDown();
		}
	}
	Check(TEXT("PRF-05b.Script"), bScript, FString::Printf(TEXT("the pawn's component holds an input and a state history in every world of every set-up:%s"), *ScriptText));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
