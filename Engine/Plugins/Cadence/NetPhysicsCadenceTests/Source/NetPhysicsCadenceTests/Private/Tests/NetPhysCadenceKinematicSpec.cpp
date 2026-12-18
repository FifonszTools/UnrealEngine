// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "NetPhysCadenceCases.h"
#include "NetPhysCadencePredictedCode.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Cadence: predicted game-thread code that sets the pose of a body on every frame: a simulated body beside physics replication, and a kinematic platform with a pawn riding it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceKinematicSpec, "Cadence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunKeyframedDynamicBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** CAD-09 without a forced resimulation, CAD-26 with one. */
	void RunPlatformWithRider(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bForcedResim);
	/** CAD-27a: Cadence goes off while the platform is declared. CAD-27b: the owner loses the platform's actor on a replayed frame. */
	void RunDeclarationLifecycle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bDestroyedInReplay);
	/** The scene of the platform cases as far as the keyframing: a kinematic slab every machine's state cache tracks under Cadence, and a pawn at rest on it. False when a set-up check failed. */
	bool SetUpPlatformWithRider(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysBodyId& OutPlatform, UE::NetPhysics::Tests::FNetPhysBodyId& OutRider);
	/** Asks the owner for a resimulation Depth frames deep on behalf of Rider, ticks 6 frames and returns the resimulation type its second step found Platform with; -1 when none ran. */
	int32 ReadResimTypeInOwnerResim(UE::NetPhysics::Tests::FNetPhysBodyId Platform, UE::NetPhysics::Tests::FNetPhysBodyId Rider, int32 Depth, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim);

	/** Where the keyframed body of a case is on the step of a server frame. */
	FVector GetKeyframedLocation(int32 ServerFrame) const;
	/** Has the predicted code of every world put Body where GetKeyframedLocation says on every frame, forward and replayed. */
	void StartKeyframing(UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysPredictedCode* Code);
	/** The largest distance between the first and the last row the owner recorded of a body over a frame range; negative without a frame. */
	double MeasurePassDifference(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame) const;
	/** The largest distance from the keyframed location of a frame of the row a world last recorded RowFrameOffset frames later; negative without a frame. A step moves a kinematic body to its pose, so its row shows it one frame later. */
	double MeasureKeyframeError(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame, int32 RowFrameOffset) const;

	FVector KeyframeStart = FVector::ZeroVector;
	FVector KeyframeTravel = FVector::ZeroVector;
	int32 KeyframeFirstFrame = 0;
	int32 KeyframePeriodFrames = 120;
	int32 NumOwnerReplayedRuns = 0;
	/** The frame on which the owner's replayed code destroys the actor below; INDEX_NONE for none. */
	int32 DestroyOnReplayedFrame = INDEX_NONE;
	TWeakObjectPtr<AActor> ActorToDestroy;
	int32 NumActorsDestroyedInReplay = 0;

	static constexpr double ToleranceCm = 2.0;
	static constexpr double SamePoseCm = 0.01;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceKinematicSpec)

void FNetPhysCadenceKinematicSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> EveryDriver = CadenceCases::GetEveryDriver();
	ForEachHostAndDriverOf(EveryDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-25 Predicted code sets the pose of a simulated body on every frame"), [this, Context]()
		{
			RunKeyframedDynamicBody(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-09 A pawn rides a kinematic platform that predicted code moves"), [this, Context]()
		{
			RunPlatformWithRider(Context, TEXT("CAD-09"), /*bForcedResim*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-26 A resimulation while a pawn rides a kinematic platform that predicted code moves"), [this, Context]()
		{
			RunPlatformWithRider(Context, TEXT("CAD-26"), /*bForcedResim*/ true);
		}, ENetPhysHostCapability::Pawn);
	});

	const TArray<FName> FixedDriver = CadenceCases::GetFixedDriver();
	ForEachHostAndDriverOf(FixedDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-27a Cadence goes off while a tracked platform is declared to the solver"), [this, Context]()
		{
			RunDeclarationLifecycle(Context, TEXT("CAD-27a"), /*bDestroyedInReplay*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-27b The owner loses a declared platform on a replayed frame"), [this, Context]()
		{
			RunDeclarationLifecycle(Context, TEXT("CAD-27b"), /*bDestroyedInReplay*/ true);
		}, ENetPhysHostCapability::Pawn);
	});
}

FVector FNetPhysCadenceKinematicSpec::GetKeyframedLocation(int32 ServerFrame) const
{
	/** There and back once per period, at rest at both ends. */
	const double Phase = static_cast<double>(FMath::Max(ServerFrame - KeyframeFirstFrame, 0)) / static_cast<double>(KeyframePeriodFrames);
	return KeyframeStart + KeyframeTravel * (0.5 * (1.0 - FMath::Cos(2.0 * UE_DOUBLE_PI * Phase)));
}

void FNetPhysCadenceKinematicSpec::StartKeyframing(UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysPredictedCode* Code)
{
	using namespace UE::NetPhysics::Tests;

	NumOwnerReplayedRuns = 0;
	NumActorsDestroyedInReplay = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds() && WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Start(Fixture.GetWorld(WorldIndex), [this, Body, WorldIndex](int32 ServerFrame, bool bReplayed)
		{
			const bool bOwnerReplay = bReplayed && WorldIndex == CadenceCases::OwnerWorld;
			NumOwnerReplayedRuns += bOwnerReplay ? 1 : 0;
			AActor* Actor = ActorToDestroy.Get();
			if (bOwnerReplay && ServerFrame == DestroyOnReplayedFrame && Actor != nullptr)
			{
				Actor->Destroy(/*bNetForce*/ true);
				++NumActorsDestroyedInReplay;
				return;
			}
			if (WorldIndex != CadenceCases::OwnerWorld || NumActorsDestroyedInReplay == 0)
			{
				Fixture.GetHost().SetBodyPose(Body, WorldIndex, GetKeyframedLocation(ServerFrame), FQuat::Identity);
			}
		});
	}
}

double FNetPhysCadenceKinematicSpec::MeasurePassDifference(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame) const
{
	using namespace UE::NetPhysics::Tests;

	double MaxDistance = -1.0;
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		FNetPhysStateRow FirstRow;
		FNetPhysStateRow LastRow;
		if (Fixture.GetRecorder().FindState(CadenceCases::OwnerWorld, Body.Index, Frame, ENetPhysPass::First, FirstRow) && Fixture.GetRecorder().FindState(CadenceCases::OwnerWorld, Body.Index, Frame, ENetPhysPass::Last, LastRow))
		{
			MaxDistance = FMath::Max(MaxDistance, FVector::Dist(FirstRow.Position, LastRow.Position));
		}
	}
	return MaxDistance;
}

double FNetPhysCadenceKinematicSpec::MeasureKeyframeError(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame, int32 RowFrameOffset) const
{
	using namespace UE::NetPhysics::Tests;

	double MaxDistance = -1.0;
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		FNetPhysStateRow Row;
		if (Fixture.GetRecorder().FindState(WorldIndex, Body.Index, Frame + RowFrameOffset, ENetPhysPass::Last, Row))
		{
			MaxDistance = FMath::Max(MaxDistance, FVector::Dist(Row.Position, GetKeyframedLocation(Frame)));
		}
	}
	return MaxDistance;
}

void FNetPhysCadenceKinematicSpec::RunKeyframedDynamicBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	if (IsCadenceDriver(Context.Driver) && !Check(TEXT("Setup.Engaged"), TickUntilEngaged(Fixture), TEXT("Cadence runs in the server world and in every client world within 300 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	/** From a frame every machine has still to simulate the code of every machine moves the body 100 cm along X and back over two seconds. */
	KeyframeStart = BodyParams.Location;
	KeyframeTravel = FVector(100.0, 0.0, 0.0);
	KeyframePeriodFrames = 60;
	KeyframeFirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld);
	FNetPhysPredictedCode Code[3];
	StartKeyframing(Body, Code);
	Fixture.TickPhysicsFrames(40);

	const int32 JudgedFrom = KeyframeFirstFrame + 2;
	const int32 JudgedTo = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, JudgedFrom, JudgedTo, ENetPhysPass::First, NumOwnerFrames);
	const double ObserverErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(ObserverWorld, ServerWorld, Body.Index, JudgedFrom, JudgedTo, ENetPhysPass::First, NumObserverFrames);
	const double ServerKeyframeErrorCm = MeasureKeyframeError(ServerWorld, Body, JudgedFrom, JudgedTo, 0);
	const int32 NumResimsForward = Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld) - NumResimsBefore;
	LogValue(TEXT("OwnerFirstBeliefErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverFirstBeliefErrorCm"), ObserverErrorCm);
	LogValue(TEXT("ServerKeyframeErrorCm"), ServerKeyframeErrorCm);
	LogValue(TEXT("ResimsWhileKeyframed"), NumResimsForward);
	if (!Check(TEXT("CAD-25.Script"), ServerKeyframeErrorCm >= 0.0 && ServerKeyframeErrorCm <= ToleranceCm, FString::Printf(TEXT("on the server the body is at most %.3f cm from where the code puts it on each frame"), ServerKeyframeErrorCm)))
	{
		return;
	}
	Check(TEXT("CAD-25.1"), NumOwnerFrames > 20 && NumObserverFrames > 20 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm && NumResimsForward == 0,
		FString::Printf(TEXT("while the code moves the body the owner first believes it %.3f cm and the observer %.3f cm from the server's at most, with %d resimulations; at most %.1f cm and none expected: the code is the one corrector"),
			OwnerErrorCm, ObserverErrorCm, NumResimsForward, ToleranceCm));

	/** A resimulation across frames the code wrote: each frame's pose is written once more, by the replay or from the record, never both and never neither. */
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 ResimFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 10;
	Fixture.GetRecorder().RequestResim(OwnerWorld, Body.Index, ResimFromFrame);
	Fixture.TickFrames(6);
	const int32 NumOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const FNetPhysResimRow Resim = Fixture.GetRecorder().GetResim(OwnerWorld, NumOwnerResimsBefore);
	const double PassDifferenceCm = MeasurePassDifference(Body, Resim.StartServerFrame, Resim.StartServerFrame + Resim.NumSteps - 1);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ReplayedCodeRuns"), NumOwnerReplayedRuns);
	LogValue(TEXT("PassDifferenceCm"), PassDifferenceCm);
	Check(TEXT("CAD-25.2"), NumOwnerResims == 1 && PassDifferenceCm >= 0.0 && PassDifferenceCm <= SamePoseCm,
		FString::Printf(TEXT("the owner ran %d resimulations of %d steps, and over them its body is at most %.4f cm from where it first had it (the code ran on %d replayed frames); one resimulation and the same poses expected"),
			NumOwnerResims, Resim.NumSteps, PassDifferenceCm, NumOwnerReplayedRuns));

	Fixture.TickPhysicsFrames(30);
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Stop();
	}
	const int32 LatestFrame = Fixture.GetRecorder().GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumEndFrames = 0;
	const double EndErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, LatestFrame - 10, LatestFrame, ENetPhysPass::Last, NumEndFrames);
	LogValue(TEXT("EndErrorCm"), EndErrorCm);
	Check(TEXT("CAD-25.3"), NumEndFrames > 0 && EndErrorCm <= ToleranceCm, FString::Printf(TEXT("a second later the owner has the body %.3f cm from the server's; at most %.1f cm expected"), EndErrorCm, ToleranceCm));

	RecorderHash.Add(NumResimsForward);
	RecorderHash.Add(NumOwnerResims);
	RecorderHash.Add(NumOwnerReplayedRuns);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, KeyframeFirstFrame);
}

bool FNetPhysCadenceKinematicSpec::SetUpPlatformWithRider(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysBodyId& OutPlatform, UE::NetPhysics::Tests::FNetPhysBodyId& OutRider)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	DestroyOnReplayedFrame = INDEX_NONE;
	ActorToDestroy.Reset();
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	/** A kinematic slab five metres square with its top at 50 cm, and a pawn at rest on it. */
	FNetPhysBodyParams PlatformParams;
	PlatformParams.Location = FVector(0.0, 0.0, 25.0);
	PlatformParams.HalfExtent = FVector(250.0, 250.0, 25.0);
	PlatformParams.bSimulatePhysics = false;
	const FNetPhysBodyId Platform = Host.SpawnBody(PlatformParams);
	OutPlatform = Platform;
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(0.0, 0.0, 50.0 + Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Rider = Host.SpawnPawn(PawnParams);
	OutRider = Rider;
	if (!Check(TEXT("Setup.Spawn"), Platform.IsValid() && Rider.IsValid(), TEXT("the host spawned the platform and the pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const bool bCadence = IsCadenceDriver(Context.Driver);
	if (bCadence && !Check(TEXT("Setup.Engaged"), TickUntilEngaged(Fixture), TEXT("Cadence runs in the server world and in every client world within 300 engine frames")))
	{
		return false;
	}
	const bool bControlled = Host.IsPawnControlledByOwner(Rider) || Fixture.TickUntil([this, Rider]() { return Fixture.GetHost().IsPawnControlledByOwner(Rider); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return false;
	}
	/** Under Cadence every machine's state cache tracks the object that carries the platform, as a game does for a kinematic object its predicted code moves: the server stamps its movement with the frame and a client holds it against its own. */
	int32 NumTracked = 0;
	for (int32 WorldIndex = 0; bCadence && WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.GetWorld(WorldIndex));
		AActor* PlatformActor = Cast<AActor>(Host.GetBodyObject(Platform, WorldIndex));
		FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(WorldIndex));
		NumTracked += (StateCache != nullptr && PlatformActor != nullptr && StateCache->RegisterActorSource(PlatformActor) != INDEX_NONE) ? 1 : 0;
	}
	if (bCadence && !Check(TEXT("Setup.Tracked"), NumTracked == Fixture.NumWorlds(), FString::Printf(TEXT("%d of %d worlds track the platform in their Cadence state cache"), NumTracked, Fixture.NumWorlds())))
	{
		return false;
	}
	if (!bCadence)
	{
		/** Without Cadence nothing holds a replicated pose of a kinematic body against the frame it is of, so the platform's movement does not replicate: every machine's code alone places it. */
		Host.SetBodyReplicatesMovement(Platform, false);
	}
	Fixture.TickPhysicsFrames(60);
	KeyframeStart = PlatformParams.Location;
	return true;
}

int32 FNetPhysCadenceKinematicSpec::ReadResimTypeInOwnerResim(UE::NetPhysics::Tests::FNetPhysBodyId Platform, UE::NetPhysics::Tests::FNetPhysBodyId Rider, int32 Depth, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim)
{
	using namespace UE::NetPhysics::Tests;

	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld);
	Fixture.GetRecorder().RequestResim(CadenceCases::OwnerWorld, Rider.Index, Fixture.GetUpcomingServerFrame(CadenceCases::OwnerWorld) - Depth);
	Fixture.TickFrames(6);
	if (Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld) == NumResimsBefore)
	{
		return -1;
	}
	OutResim = Fixture.GetRecorder().GetResim(CadenceCases::OwnerWorld, NumResimsBefore);
	FNetPhysStateRow Row;
	return Fixture.GetRecorder().FindStateInPass(CadenceCases::OwnerWorld, Platform.Index, OutResim.StartServerFrame + 1, NumResimsBefore + 1, Row) ? static_cast<int32>(Row.ResimType) : -1;
}

void FNetPhysCadenceKinematicSpec::RunDeclarationLifecycle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bDestroyedInReplay)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FNetPhysBodyId Platform;
	FNetPhysBodyId Rider;
	if (!SetUpPlatformWithRider(Context, Platform, Rider))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	KeyframeTravel = FVector(200.0, 0.0, 0.0);
	KeyframePeriodFrames = 120;
	KeyframeFirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	FNetPhysPredictedCode Code[3];
	StartKeyframing(Platform, Code);
	Fixture.TickPhysicsFrames(30);
	/** A resimulation Cadence steps finds the platform declared: resimulated in full, moved by the replayed code. */
	FNetPhysResimRow DeclaredResim;
	const int32 TypeWhileDeclared = ReadResimTypeInOwnerResim(Platform, Rider, 6, DeclaredResim);
	LogValue(TEXT("ResimTypeWhileDeclared"), TypeWhileDeclared);
	if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), TypeWhileDeclared == 0, FString::Printf(TEXT("in a resimulation Cadence steps while its state cache tracks the platform the owner's solver has it with resimulation type %d; 0, resimulated in full, expected"), TypeWhileDeclared)))
	{
		return;
	}
	Fixture.TickPhysicsFrames(10);

	if (bDestroyedInReplay)
	{
		/** On the third replayed frame of a resimulation eight frames deep the owner loses the platform's actor, as a client does whose server stops replicating it. */
		const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
		const int32 ResimFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 8;
		ActorToDestroy = Cast<AActor>(Host.GetBodyObject(Platform, OwnerWorld));
		DestroyOnReplayedFrame = ResimFromFrame + 2;
		Fixture.GetRecorder().RequestResim(OwnerWorld, Rider.Index, ResimFromFrame);
		Fixture.TickFrames(6);
		const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
		LogValue(TEXT("Resims"), NumResims);
		LogValue(TEXT("ActorsDestroyedInReplay"), NumActorsDestroyedInReplay);
		if (!Check(*FString::Printf(TEXT("%s.Destroyed"), CaseId), NumResims >= 1 && NumActorsDestroyedInReplay == 1 && !ActorToDestroy.IsValid(), FString::Printf(TEXT("the owner ran %d resimulations and its replayed code destroyed the platform's actor %d times"), NumResims, NumActorsDestroyedInReplay)))
		{
			return;
		}
		/** The owner goes on, and a later resimulation with nothing declared runs as any other. */
		Fixture.TickPhysicsFrames(20);
		const int32 NumResimsBeforeSecond = Fixture.GetRecorder().NumResims(OwnerWorld);
		Fixture.GetRecorder().RequestResim(OwnerWorld, Rider.Index, Fixture.GetUpcomingServerFrame(OwnerWorld) - 6);
		Fixture.TickFrames(6);
		const int32 NumSecondResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBeforeSecond;
		const FNetPhysResimRow SecondResim = Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBeforeSecond);
		LogValue(TEXT("SecondResims"), NumSecondResims);
		LogValue(TEXT("SecondResimSteps"), SecondResim.NumSteps);
		/** The pawn has lost what it stood on in the owner's world alone, so the server's corrections of it may add resimulations to the one asked for. */
		Check(*FString::Printf(TEXT("%s.1"), CaseId), NumSecondResims >= 1 && SecondResim.NumSteps >= 6,
			FString::Printf(TEXT("after the platform's actor was destroyed on a replayed frame a request six frames deep gave %d resimulations, the first of %d steps; a resimulation of at least six steps expected"), NumSecondResims, SecondResim.NumSteps));
		RecorderHash.Add(NumResims);
		RecorderHash.Add(SecondResim.NumSteps);
	}
	else
	{
		/** Cadence goes off in every world while the platform is declared; the code keeps moving the platform. */
		ExpectEnableMismatch(*this);
		Fixture.GetSettings().SetInt(TEXT("cadence.Enable"), 0);
		Fixture.TickPhysicsFrames(30);
		bool bStoppedEverywhere = true;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			bStoppedEverywhere &= !UCadenceSubsystem::IsRunning(Fixture.GetWorld(WorldIndex));
		}
		/** What the solver makes of the platform in a resimulation of its own from here on. */
		FNetPhysResimRow OwnResim;
		const int32 TypeInOwnResim = ReadResimTypeInOwnerResim(Platform, Rider, 6, OwnResim);
		LogValue(TEXT("ResimTypeInOwnResim"), TypeInOwnResim);
		Check(*FString::Printf(TEXT("%s.1"), CaseId), bStoppedEverywhere && TypeInOwnResim == 1,
			FString::Printf(TEXT("a second after Cadence went off it runs in no world (%d), and in a resimulation the solver then steps itself the platform's resimulation type is %d; 1, a follower on its recorded path, expected: no declaration is left"), bStoppedEverywhere ? 1 : 0, TypeInOwnResim));
		RecorderHash.Add(TypeInOwnResim);
	}
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Stop();
	}
	RecorderHash.Add(TypeWhileDeclared);
}

void FNetPhysCadenceKinematicSpec::RunPlatformWithRider(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bForcedResim)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FNetPhysBodyId Platform;
	FNetPhysBodyId Rider;
	if (!SetUpPlatformWithRider(Context, Platform, Rider))
	{
		return;
	}

	/** From a frame every machine has still to simulate the code of every machine swings the platform 200 cm along X and back over four seconds. */
	KeyframeTravel = FVector(200.0, 0.0, 0.0);
	KeyframePeriodFrames = 120;
	KeyframeFirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Fixture.GetRecorder().NumResims(ObserverWorld);
	FNetPhysPredictedCode Code[3];
	StartKeyframing(Platform, Code);
	Fixture.TickPhysicsFrames(45);

	FNetPhysResimRow Resim;
	int32 ResimPass = 0;
	if (bForcedResim)
	{
		const int32 NumBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
		Fixture.GetRecorder().RequestResim(OwnerWorld, Rider.Index, Fixture.GetUpcomingServerFrame(OwnerWorld) - 8);
		const bool bRan = Fixture.TickUntil([this, NumBefore]() { return Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld) > NumBefore; }, 6);
		Resim = Fixture.GetRecorder().GetResim(OwnerWorld, NumBefore);
		ResimPass = NumBefore + 1;
		if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bRan && Resim.NumSteps >= 8, FString::Printf(TEXT("the owner resimulated %d steps for a request eight frames deep"), Resim.NumSteps)))
		{
			return;
		}
	}
	Fixture.TickPhysicsFrames(75);
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Stop();
	}

	const int32 JudgedFrom = KeyframeFirstFrame + 2;
	const int32 JudgedTo = Fixture.GetUpcomingServerFrame(ServerWorld) - 2;
	const double ServerPlatformErrorCm = MeasureKeyframeError(ServerWorld, Platform, JudgedFrom, JudgedTo, 1);
	const double OwnerPlatformErrorCm = MeasureKeyframeError(OwnerWorld, Platform, JudgedFrom, JudgedTo, 1);
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerRiderErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Rider.Index, JudgedFrom, JudgedTo, ENetPhysPass::Last, NumOwnerFrames);
	const double ObserverRiderErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(ObserverWorld, ServerWorld, Rider.Index, JudgedFrom, JudgedTo, ENetPhysPass::Last, NumObserverFrames);
	const int32 NumOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Fixture.GetRecorder().NumResims(ObserverWorld) - NumObserverResimsBefore;
	FNetPhysStateRow ServerRiderRow;
	const bool bRiderCarried = Fixture.GetRecorder().FindState(ServerWorld, Rider.Index, KeyframeFirstFrame + 60, ENetPhysPass::Last, ServerRiderRow) && ServerRiderRow.Position.X > 100.0;
	LogValue(TEXT("ServerPlatformErrorCm"), ServerPlatformErrorCm);
	LogValue(TEXT("OwnerPlatformErrorCm"), OwnerPlatformErrorCm);
	LogValue(TEXT("OwnerRiderErrorCm"), OwnerRiderErrorCm);
	LogValue(TEXT("ObserverRiderErrorCm"), ObserverRiderErrorCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("ReplayedCodeRuns"), NumOwnerReplayedRuns);
	if (!Check(*FString::Printf(TEXT("%s.Scene"), CaseId), bRiderCarried && ServerPlatformErrorCm >= 0.0 && ServerPlatformErrorCm <= ToleranceCm,
		FString::Printf(TEXT("on the server the platform is at most %.3f cm from where the code puts it and carried the pawn to x %.1f at the far end (more than 100 expected)"), ServerPlatformErrorCm, ServerRiderRow.Position.X)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), CaseId), OwnerPlatformErrorCm >= 0.0 && OwnerPlatformErrorCm <= ToleranceCm,
		FString::Printf(TEXT("on the owner the platform is at most %.3f cm from where the code puts it on each frame, resimulated frames included; at most %.1f cm expected"), OwnerPlatformErrorCm, ToleranceCm));
	Check(*FString::Printf(TEXT("%s.2"), CaseId), NumOwnerFrames > 60 && NumObserverFrames > 60 && OwnerRiderErrorCm <= ToleranceCm && ObserverRiderErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the pawn on the platform is at most %.3f cm from the server's on the owner and %.3f cm on the observer (%d and %d resimulations); at most %.1f cm expected"), OwnerRiderErrorCm, ObserverRiderErrorCm, NumOwnerResims, NumObserverResims, ToleranceCm));

	if (bForcedResim)
	{
		/** In the resimulation the platform is the replay's to move under a driver that replays the game thread with each step, and follows its recorded path otherwise. */
		FNetPhysStateRow PlatformRow;
		const bool bHasRow = Fixture.GetRecorder().FindStateInPass(OwnerWorld, Platform.Index, Resim.StartServerFrame + 2, ResimPass, PlatformRow);
		const bool bDriven = Fixture.GetDriverCapabilities().bPhysicsResimDriven;
		const int32 ExpectedResimType = bDriven ? 0 : 1;
		const double PassDifferenceCm = MeasurePassDifference(Platform, Resim.StartServerFrame, Resim.StartServerFrame + Resim.NumSteps - 1);
		LogValue(TEXT("PlatformResimType"), bHasRow ? PlatformRow.ResimType : -1);
		LogValue(TEXT("PlatformPassDifferenceCm"), PassDifferenceCm);
		Check(*FString::Printf(TEXT("%s.3"), CaseId), bHasRow && static_cast<int32>(PlatformRow.ResimType) == ExpectedResimType,
			FString::Printf(TEXT("in the resimulation the platform's resimulation type is %d; %d expected (0 resimulated in full, 1 follows its record) with the code run on %d replayed frames"), bHasRow ? static_cast<int32>(PlatformRow.ResimType) : -1, ExpectedResimType, NumOwnerReplayedRuns));
		Check(*FString::Printf(TEXT("%s.4"), CaseId), PassDifferenceCm >= 0.0 && PassDifferenceCm <= SamePoseCm,
			FString::Printf(TEXT("over the resimulated frames the owner has the platform at most %.4f cm from where it first had it; the same poses expected"), PassDifferenceCm));
	}

	RecorderHash.Add(NumOwnerResims);
	RecorderHash.Add(NumObserverResims);
	RecorderHash.Add(NumOwnerReplayedRuns);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, KeyframeFirstFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
