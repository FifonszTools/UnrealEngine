// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysPerfStats.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Perf, transport: what one pawn costs each connection in bits per second on each transport of the network physics component, and how many frames lie between an input and the pawn moving on the observer. Reported, never judged. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysPerfTransportSpec, "Perf", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
	struct FTransport
	{
		ENetPhysPawnModel Model = ENetPhysPawnModel::Legacy;
		bool bSnapshot = false;
		bool bInputRelay = false;
		/** The snapshot carries the pawn's movement in place of the actor's own movement property. */
		bool bSnapshotMovement = false;
	};

	enum class EBandwidthScene : uint8
	{
		/** The floor alone: what the connections carry without a pawn. */
		NoPawn,
		/** The pawn possessed and at rest, its owner feeding no move. */
		Idle,
		/** The owner feeds a move that changes every frame and the pawn travels back and forth. */
		Driven,
	};

	struct FBandwidthRun
	{
		/** Bytes sent over the measured frames: everything a connection carries, packet headers included. Index: owner to server, server to owner, observer to server, server to observer. */
		int64 SentBytes[4] = { 0, 0, 0, 0 };
		double Seconds = 0.0;
		/** The farthest the pawn got from where it was when the measured frames began, in each world's newest row. */
		double ServerTravelCm = 0.0;
		double ObserverTravelCm = 0.0;
		int32 NumInputsAppliedAsBuilt = 0;
		bool bIsInSnapshot = false;
		/** Measured frames on which the server held another ping for a client than on the frame before: the ping is real time, and the server replicates it to the clients. Index: owner, observer. */
		int32 NumPingChanges[2] = { 0, 0 };
		int32 ConnectionRate = 0;

		double GetBitsPerSecond(int32 Direction) const
		{
			return Seconds > 0.0 ? 8.0 * static_cast<double>(SentBytes[Direction]) / Seconds : 0.0;
		}
	};

	/** What one press of the owner's input measured. Engine frames count from the press; frames are server frames. */
	struct FPress
	{
		/** The engine frame whose step first moved the pawn in a world's first simulation. */
		int32 ServerEngineFrames = INDEX_NONE;
		int32 OwnerEngineFrames = INDEX_NONE;
		int32 ObserverEngineFrames = INDEX_NONE;
		/** The engine frame after which the observer's game thread first showed the pawn moved. */
		int32 ObserverDrawnEngineFrames = INDEX_NONE;
		/** The server frame the owner simulated next when it pressed, and the frame of the first input it built with the move. */
		int32 PressFrame = INDEX_NONE;
		int32 InputEdgeFrame = INDEX_NONE;
		/** The first server frame a world's first simulation began with the pawn moving. */
		int32 ServerMovingFrame = INDEX_NONE;
		int32 OwnerMovingFrame = INDEX_NONE;
		int32 ObserverMovingFrame = INDEX_NONE;
		/** How many server frames each client was ahead of the server when the owner pressed. */
		int32 OwnerLeadFrames = 0;
		int32 ObserverLeadFrames = 0;
		bool bAtRestBefore = false;
	};

	/** Logs a number that repeats from run to run and feeds it into the hash. */
	void LogCount(const TCHAR* Measure, const FString& Variant, double Value);
	/** Logs bits per second of one direction: what a client sends repeats and is hashed; what the server sends carries the real-time ping and is only reported. */
	void LogBits(const TCHAR* Measure, int32 Direction, const FString& Variant, double BitsPerSecond);
	void ReadSentBytes(int64 OutBytes[4]) const;
	bool SetUpTransport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FTransport& Transport, bool bStatefulDelta);
	/** Spawns the pawn of a transport at rest on the floor and waits until its owner controls it; an invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SpawnOwnedPawn(const FTransport& Transport);
	bool RunBandwidthScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FTransport& Transport, bool bStatefulDelta, EBandwidthScene Scene, FBandwidthRun& OutRun);
	void RunBandwidth(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FTransport& Transport);
	bool RunPresses(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FTransport& Transport, TArray<FPress>& OutPresses);
	void RunInputToMotion(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** True when the newest forward row one world has of the body is faster than MovingSpeed along the drive. */
	bool IsNewestForwardRowMoving(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body) const;
	/** True when none of the ten newest forward rows one world has of the body is faster than MovingSpeed along the drive. */
	bool IsAtRest(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body) const;
	/** The first server frame of the range whose forward row of the body in one world is faster than MovingSpeed along the drive; INDEX_NONE without one. */
	int32 FindFirstMovingFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame) const;

	/** A move that changes every engine frame, hard enough to beat the floor's friction, and turns around every second so the pawn stays on the floor: five sizes in a row, then again. */
	static float GetDrivingMove(int32 EngineFrame)
	{
		const float Size = 0.45f + 0.02f * static_cast<float>(EngineFrame % 5);
		return ((EngineFrame / 30) % 2) == 0 ? Size : -Size;
	}

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 ServerWorld = 0;
	static constexpr int32 OwnerWorld = 1;
	static constexpr int32 ObserverWorld = 2;
	static constexpr int32 NumDirections = 4;
	static constexpr int32 NumWarmUpFrames = 60;
	/** Five seconds at 30 frames a second: one period of the stateful delta source. */
	static constexpr int32 NumMeasuredFrames = 150;
	static constexpr int32 NumPresses = 3;
	static constexpr int32 NumPressFrames = 20;
	static constexpr int32 NumReleaseFrames = 90;
	static constexpr int32 MaxSettleFrames = 240;
	/** In cm/s along the drive: a body faster than this at the start of a step was moved by the step before. */
	static constexpr double MovingSpeed = 1.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysPerfTransportSpec)

namespace UE::NetPhysics::Tests::Private::PerfTransport
{
	static const TCHAR* const DirectionNames[] = { TEXT("OwnerToServer"), TEXT("ServerToOwner"), TEXT("ObserverToServer"), TEXT("ServerToObserver") };

	static bool IsSentByServer(int32 Direction)
	{
		return (Direction % 2) == 1;
	}
}

void FNetPhysPerfTransportSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("PRF-04a Bits per second of a pawn, legacy model, stateful delta on and off"), [this, Context]()
		{
			RunBandwidth(Context, TEXT("PRF-04a"), FTransport());
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("PRF-04b Bits per second of a pawn, payload model, stateful delta on and off"), [this, Context]()
		{
			FTransport Transport;
			Transport.Model = ENetPhysPawnModel::Payload;
			RunBandwidth(Context, TEXT("PRF-04b"), Transport);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("PRF-04c Bits per second of a pawn, snapshot, stateful delta on and off"), [this, Context]()
		{
			FTransport Transport;
			Transport.bSnapshot = true;
			RunBandwidth(Context, TEXT("PRF-04c"), Transport);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("PRF-04d Bits per second of a pawn, snapshot with the input relay, stateful delta on and off"), [this, Context]()
		{
			FTransport Transport;
			Transport.bSnapshot = true;
			Transport.bInputRelay = true;
			RunBandwidth(Context, TEXT("PRF-04d"), Transport);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("PRF-04e Bits per second of a pawn, snapshot that carries the movement, stateful delta on and off"), [this, Context]()
		{
			FTransport Transport;
			Transport.bSnapshot = true;
			Transport.bSnapshotMovement = true;
			RunBandwidth(Context, TEXT("PRF-04e"), Transport);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("PRF-07 Frames from an input to the pawn moving on the observer, with and without the input relay"), [this, Context]()
		{
			RunInputToMotion(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysPerfTransportSpec::LogCount(const TCHAR* Measure, const FString& Variant, double Value)
{
	LogValue(*UE::NetPhysics::Tests::PerfStats::MakeCountKey(Measure, Variant), Value);
	RecorderHash.Add(Value);
}

void FNetPhysPerfTransportSpec::LogBits(const TCHAR* Measure, int32 Direction, const FString& Variant, double BitsPerSecond)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::PerfTransport;

	const FString DirectionVariant = FString::Printf(TEXT("%s_%s"), DirectionNames[Direction], *Variant);
	if (IsSentByServer(Direction))
	{
		LogValue(*PerfStats::MakeNetKey(Measure, DirectionVariant), BitsPerSecond);
	}
	else
	{
		LogCount(Measure, DirectionVariant, BitsPerSecond);
	}
}

void FNetPhysPerfTransportSpec::ReadSentBytes(int64 OutBytes[4]) const
{
	using namespace UE::NetPhysics::Tests;

	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		OutBytes[2 * ClientIndex] = PerfStats::GetClientSentBytes(Fixture, ClientIndex);
		OutBytes[2 * ClientIndex + 1] = PerfStats::GetServerSentBytes(Fixture, ClientIndex);
	}
}

bool FNetPhysPerfTransportSpec::SetUpTransport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FTransport& Transport, bool bStatefulDelta)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.StatefulDeltaSerialization.Enable"), bStatefulDelta ? TEXT("1") : TEXT("0") });
	Options.CVars.Add({ TEXT("np2.Snapshot.Enable"), Transport.bSnapshot ? TEXT("1") : TEXT("0") });
	Options.CVars.Add({ TEXT("np2.Snapshot.InputRelay"), Transport.bInputRelay ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilSynced())
	{
		return false;
	}
	if (Transport.bSnapshot)
	{
		Fixture.GetHost().SetPawnSnapshotTypeRegistered(true, Transport.bSnapshotMovement);
	}
	Fixture.GetHost().SpawnFloor(0.0f);
	return true;
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysPerfTransportSpec::SpawnOwnedPawn(const FTransport& Transport)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.Model = Transport.Model;
	Params.OwnerClient = OwnerClient;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilBodiesReplicated())
	{
		return FNetPhysBodyId();
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	return Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")) ? Pawn : FNetPhysBodyId();
}

bool FNetPhysPerfTransportSpec::RunBandwidthScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FTransport& Transport, bool bStatefulDelta, EBandwidthScene Scene, FBandwidthRun& OutRun)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpTransport(Context, Transport, bStatefulDelta))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyId Pawn;
	if (Scene != EBandwidthScene::NoPawn)
	{
		Pawn = SpawnOwnedPawn(Transport);
		if (!Pawn.IsValid())
		{
			return false;
		}
	}
	Fixture.TickPhysicsFrames(30);
	OutRun.ConnectionRate = PerfStats::GetConnectionRate(Fixture, ObserverClient);

	/** The scene runs as it will be measured for two seconds first, so the measured frames hold no spawn, no possession and no first delta source. */
	int64 SentBefore[4] = { 0, 0, 0, 0 };
	uint8 LastPings[2] = { 0, 0 };
	FNetPhysStateRow ServerRowBefore;
	FNetPhysStateRow ObserverRowBefore;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	for (int32 FrameIndex = 0; FrameIndex < NumWarmUpFrames + NumMeasuredFrames; ++FrameIndex)
	{
		if (FrameIndex == NumWarmUpFrames)
		{
			ReadSentBytes(SentBefore);
			if (Pawn.IsValid())
			{
				Recorder.FindState(ServerWorld, Pawn.Index, Recorder.GetLatestServerFrame(ServerWorld, Pawn.Index), ENetPhysPass::Last, ServerRowBefore);
				Recorder.FindState(ObserverWorld, Pawn.Index, Recorder.GetLatestServerFrame(ObserverWorld, Pawn.Index), ENetPhysPass::Last, ObserverRowBefore);
			}
		}
		if (Scene == EBandwidthScene::Driven)
		{
			Host.SetPawnMoveInput(Pawn, FVector2D(GetDrivingMove(Fixture.GetEngineFrame()), 0.0));
		}
		Fixture.TickFrames(1);

		for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
		{
			const APlayerController* ServerController = Fixture.GetServerPlayerController(ClientIndex);
			const APlayerState* PlayerState = ServerController ? ServerController->PlayerState.Get() : nullptr;
			const uint8 Ping = PlayerState ? PlayerState->GetCompressedPing() : 0;
			OutRun.NumPingChanges[ClientIndex] += (FrameIndex >= NumWarmUpFrames && Ping != LastPings[ClientIndex]) ? 1 : 0;
			LastPings[ClientIndex] = Ping;
		}
		if (Pawn.IsValid() && FrameIndex >= NumWarmUpFrames)
		{
			FNetPhysStateRow ServerRow;
			FNetPhysStateRow ObserverRow;
			if (Recorder.FindState(ServerWorld, Pawn.Index, Recorder.GetLatestServerFrame(ServerWorld, Pawn.Index), ENetPhysPass::Last, ServerRow))
			{
				OutRun.ServerTravelCm = FMath::Max(OutRun.ServerTravelCm, FVector::Dist2D(ServerRow.Position, ServerRowBefore.Position));
			}
			if (Recorder.FindState(ObserverWorld, Pawn.Index, Recorder.GetLatestServerFrame(ObserverWorld, Pawn.Index), ENetPhysPass::Last, ObserverRow))
			{
				OutRun.ObserverTravelCm = FMath::Max(OutRun.ObserverTravelCm, FVector::Dist2D(ObserverRow.Position, ObserverRowBefore.Position));
			}
		}
	}
	int64 SentAfter[4] = { 0, 0, 0, 0 };
	ReadSentBytes(SentAfter);
	for (int32 Direction = 0; Direction < NumDirections; ++Direction)
	{
		OutRun.SentBytes[Direction] = SentAfter[Direction] - SentBefore[Direction];
	}
	OutRun.Seconds = static_cast<double>(NumMeasuredFrames) / PerfStats::GetFramesPerSecond(Fixture);

	if (Pawn.IsValid())
	{
		const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
		OutRun.NumInputsAppliedAsBuilt = CompareAppliedInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), ToFrame - 19, ToFrame).NumEqual;
		OutRun.bIsInSnapshot = Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot;
	}
	return true;
}

void FNetPhysPerfTransportSpec::RunBandwidth(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FTransport& Transport)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::PerfTransport;

	/** The connections without a pawn, then the pawn at rest and driven, each with the stateful delta on and off. */
	FBandwidthRun NoPawn;
	const bool bRanNoPawn = RunBandwidthScene(Context, Transport, /*bStatefulDelta*/ true, EBandwidthScene::NoPawn, NoPawn);
	Fixture.TearDown();
	if (!bRanNoPawn)
	{
		return;
	}
	bool bMeasured = true;
	LogCount(TEXT("ConnectionRateBytesPerSecond"), TEXT("Fixture"), NoPawn.ConnectionRate);
	for (int32 Direction = 0; Direction < NumDirections; ++Direction)
	{
		LogBits(TEXT("BitsPerSecond"), Direction, TEXT("NoPawn"), NoPawn.GetBitsPerSecond(Direction));
		bMeasured &= NoPawn.SentBytes[Direction] > 0;
	}
	LogValue(*PerfStats::MakeNetKey(TEXT("ServerPingChanges"), TEXT("Owner_NoPawn")), NoPawn.NumPingChanges[OwnerClient]);
	LogValue(*PerfStats::MakeNetKey(TEXT("ServerPingChanges"), TEXT("Observer_NoPawn")), NoPawn.NumPingChanges[ObserverClient]);

	static const EBandwidthScene Scenes[] = { EBandwidthScene::Idle, EBandwidthScene::Driven };
	static const TCHAR* const SceneNames[] = { TEXT("Idle"), TEXT("Driven") };
	static const TCHAR* const DeltaNames[] = { TEXT("DeltaOn"), TEXT("DeltaOff") };
	/** Indexed by scene, then by delta setting. */
	FBandwidthRun Runs[2][2];
	bool bScript = true;
	FString ScriptText;
	for (int32 SceneIndex = 0; SceneIndex < 2; ++SceneIndex)
	{
		for (int32 DeltaIndex = 0; DeltaIndex < 2; ++DeltaIndex)
		{
			FBandwidthRun& Run = Runs[SceneIndex][DeltaIndex];
			const bool bRan = RunBandwidthScene(Context, Transport, /*bStatefulDelta*/ DeltaIndex == 0, Scenes[SceneIndex], Run);
			Fixture.TearDown();
			if (!bRan)
			{
				return;
			}
			const bool bDriven = Scenes[SceneIndex] == EBandwidthScene::Driven;
			const bool bMoved = bDriven ? (Run.ServerTravelCm > 100.0 && Run.ObserverTravelCm > 100.0) : (Run.ServerTravelCm < 1.0 && Run.ObserverTravelCm < 1.0);
			bScript &= bMoved && Run.NumInputsAppliedAsBuilt == 20 && Run.bIsInSnapshot == Transport.bSnapshot;
			ScriptText += FString::Printf(TEXT(" %s %s: server %.1f cm, observer %.1f cm, %d of the server's last 20 inputs as the owner built them, in the snapshot %d;"),
				SceneNames[SceneIndex], DeltaNames[DeltaIndex], Run.ServerTravelCm, Run.ObserverTravelCm, Run.NumInputsAppliedAsBuilt, Run.bIsInSnapshot ? 1 : 0);
			const FString Variant = FString::Printf(TEXT("%s_%s"), SceneNames[SceneIndex], DeltaNames[DeltaIndex]);
			LogCount(TEXT("ServerTravelCm"), Variant, Run.ServerTravelCm);
			for (int32 Direction = 0; Direction < NumDirections; ++Direction)
			{
				/** The whole connection, and the pawn's share: the same frames of the same fixture without the pawn taken off. */
				LogBits(TEXT("BitsPerSecond"), Direction, Variant, Run.GetBitsPerSecond(Direction));
				LogBits(TEXT("PawnBitsPerSecond"), Direction, Variant, Run.GetBitsPerSecond(Direction) - NoPawn.GetBitsPerSecond(Direction));
				bMeasured &= Run.SentBytes[Direction] > 0;
			}
			LogValue(*PerfStats::MakeNetKey(TEXT("ServerPingChanges"), FString::Printf(TEXT("Owner_%s"), *Variant)), Run.NumPingChanges[OwnerClient]);
			LogValue(*PerfStats::MakeNetKey(TEXT("ServerPingChanges"), FString::Printf(TEXT("Observer_%s"), *Variant)), Run.NumPingChanges[ObserverClient]);
		}
		for (int32 Direction = 0; Direction < NumDirections; ++Direction)
		{
			LogBits(TEXT("StatefulDeltaSavedBitsPerSecond"), Direction, SceneNames[SceneIndex], Runs[SceneIndex][1].GetBitsPerSecond(Direction) - Runs[SceneIndex][0].GetBitsPerSecond(Direction));
		}
	}

	Check(*FString::Printf(TEXT("%s.Script"), CaseId), bScript,
		FString::Printf(TEXT("over the %d measured frames, the farthest the pawn got from where it was:%s expected the idle pawn within 1 cm and the driven one more than 100 cm away, on server and observer, the owner's inputs applied on the server as built on each of its last 20 frames, and the component in the snapshot exactly when the case turns the snapshot on (%d)"),
			NumMeasuredFrames, *ScriptText, Transport.bSnapshot ? 1 : 0));
	Check(*FString::Printf(TEXT("%s.Measured"), CaseId), bMeasured, TEXT("every connection sent bytes in both directions in every run"));
}

bool FNetPhysPerfTransportSpec::IsNewestForwardRowMoving(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysStateRow Row;
	return Recorder.FindStateInPass(WorldIndex, Body.Index, Recorder.GetLatestServerFrame(WorldIndex, Body.Index), 0, Row) && FMath::Abs(Row.LinearVelocity.X) > MovingSpeed;
}

bool FNetPhysPerfTransportSpec::IsAtRest(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
	for (int32 ServerFrame = LatestFrame - 9; ServerFrame <= LatestFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (!Recorder.FindStateInPass(WorldIndex, Body.Index, ServerFrame, 0, Row) || FMath::Abs(Row.LinearVelocity.X) > MovingSpeed)
		{
			return false;
		}
	}
	return true;
}

int32 FNetPhysPerfTransportSpec::FindFirstMovingFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	for (int32 ServerFrame = FromFrame; ServerFrame <= ToFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindStateInPass(WorldIndex, Body.Index, ServerFrame, 0, Row) && FMath::Abs(Row.LinearVelocity.X) > MovingSpeed)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

bool FNetPhysPerfTransportSpec::RunPresses(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FTransport& Transport, TArray<FPress>& OutPresses)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpTransport(Context, Transport, /*bStatefulDelta*/ true))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = SpawnOwnedPawn(Transport);
	if (!Pawn.IsValid())
	{
		return false;
	}
	Fixture.TickPhysicsFrames(60);

	for (int32 PressIndex = 0; PressIndex < NumPresses; ++PressIndex)
	{
		/** A pawn that stopped rocks for a while; every world has to have had it still for ten frames before the next press. */
		FPress Press;
		Press.bAtRestBefore = Fixture.TickUntil([this, Pawn]() { return IsAtRest(ServerWorld, Pawn) && IsAtRest(OwnerWorld, Pawn) && IsAtRest(ObserverWorld, Pawn); }, MaxSettleFrames);
		FNetPhysRenderedPose RestPose;
		const bool bHasRestPose = Host.GetRenderedPose(Pawn, ObserverWorld, RestPose);
		Press.PressFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
		Press.OwnerLeadFrames = Press.PressFrame - Fixture.GetUpcomingServerFrame(ServerWorld);
		Press.ObserverLeadFrames = Fixture.GetUpcomingServerFrame(ObserverWorld) - Fixture.GetUpcomingServerFrame(ServerWorld);

		/** The owner holds the move from this frame on. A row is the body at the start of a step, so a world whose newest row moves after a frame was moved by the step of the frame before. */
		Host.SetPawnMoveInput(Pawn, FVector2D(1.0, 0.0));
		for (int32 FrameIndex = 1; FrameIndex <= NumPressFrames + NumReleaseFrames; ++FrameIndex)
		{
			if (FrameIndex == NumPressFrames + 1)
			{
				Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
			}
			Fixture.TickFrames(1);
			if (Press.ServerEngineFrames == INDEX_NONE && IsNewestForwardRowMoving(ServerWorld, Pawn))
			{
				Press.ServerEngineFrames = FrameIndex - 1;
			}
			if (Press.OwnerEngineFrames == INDEX_NONE && IsNewestForwardRowMoving(OwnerWorld, Pawn))
			{
				Press.OwnerEngineFrames = FrameIndex - 1;
			}
			if (Press.ObserverEngineFrames == INDEX_NONE && IsNewestForwardRowMoving(ObserverWorld, Pawn))
			{
				Press.ObserverEngineFrames = FrameIndex - 1;
			}
			FNetPhysRenderedPose Pose;
			if (Press.ObserverDrawnEngineFrames == INDEX_NONE && bHasRestPose && Host.GetRenderedPose(Pawn, ObserverWorld, Pose) && FVector::Dist2D(Pose.Position, RestPose.Position) > 0.5)
			{
				Press.ObserverDrawnEngineFrames = FrameIndex;
			}
		}

		const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
		for (int32 RowIndex = 0; RowIndex < OwnerRows.Num(); ++RowIndex)
		{
			const FNetPhysPawnCallbackRow& Row = OwnerRows[RowIndex];
			if (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim && Row.ServerFrame >= Press.PressFrame && Row.Value != 0.0f)
			{
				Press.InputEdgeFrame = Row.ServerFrame;
				break;
			}
		}
		const int32 ToFrame = Press.PressFrame + NumPressFrames + NumReleaseFrames;
		Press.ServerMovingFrame = FindFirstMovingFrame(ServerWorld, Pawn, Press.PressFrame, ToFrame);
		Press.OwnerMovingFrame = FindFirstMovingFrame(OwnerWorld, Pawn, Press.PressFrame, ToFrame);
		Press.ObserverMovingFrame = FindFirstMovingFrame(ObserverWorld, Pawn, Press.PressFrame, ToFrame);
		OutPresses.Add(Press);
	}
	return true;
}

void FNetPhysPerfTransportSpec::RunInputToMotion(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	static const TCHAR* const TransportNames[] = { TEXT("Legacy"), TEXT("Payload"), TEXT("Snapshot"), TEXT("SnapshotRelay") };
	FTransport Transports[4];
	Transports[1].Model = ENetPhysPawnModel::Payload;
	Transports[2].bSnapshot = true;
	Transports[3].bSnapshot = true;
	Transports[3].bInputRelay = true;

	bool bScript = true;
	FString ScriptText;
	int32 MaxObserverEngineFrames[4] = { 0, 0, 0, 0 };
	for (int32 TransportIndex = 0; TransportIndex < 4; ++TransportIndex)
	{
		TArray<FPress> Presses;
		const bool bRan = RunPresses(Context, Transports[TransportIndex], Presses);
		Fixture.TearDown();
		if (!bRan)
		{
			return;
		}
		int32 MaxObserver = 0;
		for (int32 PressIndex = 0; PressIndex < Presses.Num(); ++PressIndex)
		{
			const FPress& Press = Presses[PressIndex];
			const bool bFound = Press.ServerEngineFrames != INDEX_NONE && Press.OwnerEngineFrames != INDEX_NONE && Press.ObserverEngineFrames != INDEX_NONE && Press.ObserverDrawnEngineFrames != INDEX_NONE
				&& Press.InputEdgeFrame != INDEX_NONE && Press.ServerMovingFrame != INDEX_NONE && Press.OwnerMovingFrame != INDEX_NONE && Press.ObserverMovingFrame != INDEX_NONE;
			bScript &= bFound && Press.bAtRestBefore;
			ScriptText += FString::Printf(TEXT(" %s press %d: at rest before %d, engine frame of the first moving step on the server %d, the owner %d, the observer %d (drawn after frame %d), input edge at frame %d, moving from frame %d on the server, %d on the owner, %d on the observer;"),
				TransportNames[TransportIndex], PressIndex + 1, Press.bAtRestBefore ? 1 : 0, Press.ServerEngineFrames, Press.OwnerEngineFrames, Press.ObserverEngineFrames, Press.ObserverDrawnEngineFrames,
				Press.InputEdgeFrame, Press.ServerMovingFrame, Press.OwnerMovingFrame, Press.ObserverMovingFrame);
			if (!bFound)
			{
				continue;
			}
			MaxObserver = FMath::Max(MaxObserver, Press.ObserverEngineFrames);
			const FString Variant = FString::Printf(TEXT("%s_Press%d"), TransportNames[TransportIndex], PressIndex + 1);
			LogCount(TEXT("OwnerLeadFrames"), Variant, Press.OwnerLeadFrames);
			LogCount(TEXT("ObserverLeadFrames"), Variant, Press.ObserverLeadFrames);
			LogCount(TEXT("InputEdgeFramesAfterPress"), Variant, Press.InputEdgeFrame - Press.PressFrame);
			/** Engine frames: the press is before frame 1, and the number is the frame whose step first moved the pawn in the world's first simulation. One frame is one physics step of every world. */
			LogCount(TEXT("EngineFrameOfFirstMovingStepOnServer"), Variant, Press.ServerEngineFrames);
			LogCount(TEXT("EngineFrameOfFirstMovingStepOnOwner"), Variant, Press.OwnerEngineFrames);
			LogCount(TEXT("EngineFrameOfFirstMovingStepOnObserver"), Variant, Press.ObserverEngineFrames);
			LogCount(TEXT("EngineFrameOfFirstDrawnMotionOnObserver"), Variant, Press.ObserverDrawnEngineFrames);
			/** Server frames: the first frame a world's first simulation begins with the pawn moving, counted from the frame of the input edge; a resimulation fills the frames an observer is late by. */
			LogCount(TEXT("ServerMovingFramesAfterInputEdge"), Variant, Press.ServerMovingFrame - Press.InputEdgeFrame);
			LogCount(TEXT("OwnerMovingFramesAfterInputEdge"), Variant, Press.OwnerMovingFrame - Press.InputEdgeFrame);
			LogCount(TEXT("ObserverMovingFramesAfterInputEdge"), Variant, Press.ObserverMovingFrame - Press.InputEdgeFrame);
		}
		MaxObserverEngineFrames[TransportIndex] = MaxObserver;
	}
	LogCount(TEXT("InputRelayGainEngineFrames"), TEXT("Snapshot"), MaxObserverEngineFrames[2] - MaxObserverEngineFrames[3]);

	Check(TEXT("PRF-07.Script"), bScript,
		FString::Printf(TEXT("%d presses of %d frames per transport:%s expected every world at rest before each press and the pawn moving in the first simulation of server, owner and observer, and in what the observer draws, after it"), NumPresses, NumPressFrames, *ScriptText));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
