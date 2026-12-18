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

/** Cadence: who decides that a client resimulates, the physics replication's compare or the state cache's, and what each driver then steps. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceDecideSpec, "Cadence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What the owner's world ran up to one point of a case. */
	struct FCounts
	{
		int32 PhysicsResims = 0;
		int64 DrivenPhysicsResims = 0;
		int64 GameThreadResims = 0;
		int64 CoalescedFrames = 0;
		int64 ResimSlices = 0;
		int32 ReplayedCodeRuns = 0;
	};

	enum class EDivergence : uint8
	{
		Physics,
		GameThread,
		Both,
	};

	/** What a case changes of the scene: console variables, how deep the divergences lie, and how long before them the tracked actor appears. */
	struct FVariant
	{
		TArray<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars;
		int32 GameThreadFramesBack = 8;
		int32 PhysicsFramesBack = 3;
		/** Engine frames between the tracking of the actor and the divergences; fewer than the depth leaves the rewind without a capture of it. */
		int32 TrackedForFrames = 60;
	};

	/** The scene as far as the divergences: a body at rest and a tracked actor on the owner. False when a set-up check failed. */
	bool SetUpScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FVariant& Variant, UE::NetPhysics::Tests::FNetPhysPredictedCode& OwnerCode);
	/** Plants the divergences, ticks NumFramesAfter frames and reads what the owner ran. False when the game-thread divergence could not be planted. */
	bool RunDivergences(const TCHAR* CaseId, EDivergence Divergence, const FVariant& Variant, int32 NumFramesAfter, UE::NetPhysics::Tests::FNetPhysPredictedCode& OwnerCode);
	void RunDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EDivergence Divergence, const FVariant& Variant);
	void RunStartRefused(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunReplayDeclined(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunCoalescedAndSpread(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	FCounts ReadCounts() const;
	void LogResults();

	/** How often the owner's predicted code ran on a replayed frame. */
	int32 NumReplayedCodeRuns = 0;
	UE::NetPhysics::Tests::FNetPhysBodyId Body;
	TWeakObjectPtr<AActor> TrackedActor;
	FCounts Before;
	/** What the divergences gave, read by the checks of a case. */
	int32 NumPhysicsResims = 0;
	int64 NumDrivenResims = 0;
	int64 NumGameThreadResims = 0;
	int32 NumReplayedRuns = 0;
	UE::NetPhysics::Tests::FNetPhysResimRow FirstResim;
	int32 BaseFrame = 0;
	int32 DivergedServerFrame = 0;
	double ActorErrorCm = 0.0;
	/** Engine frames after the divergences in which the owner's solver did not run exactly one step. */
	int32 NumFramesWithoutOneStep = 0;

	static constexpr double ServerOffsetCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceDecideSpec)

void FNetPhysCadenceDecideSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> CadenceDrivers = CadenceCases::GetCadenceDrivers();
	ForEachHostAndDriverOf(CadenceDrivers, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-03a A divergence of a simulated body alone"), [this, Context]()
		{
			RunDivergence(Context, TEXT("CAD-03a"), EDivergence::Physics, FVariant());
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-03b A divergence of a tracked game-thread object alone"), [this, Context]()
		{
			RunDivergence(Context, TEXT("CAD-03b"), EDivergence::GameThread, FVariant());
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-03c Both divergences in one frame, the game-thread one the older"), [this, Context]()
		{
			RunDivergence(Context, TEXT("CAD-03c"), EDivergence::Both, FVariant());
		}, ENetPhysHostCapability::Body);
	});

	const TArray<FName> FixedDriver = CadenceCases::GetFixedDriver();
	ForEachHostAndDriverOf(FixedDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-03d A game-thread divergence alone with the physics coupling off"), [this, Context]()
		{
			FVariant Variant;
			Variant.CVars.Add({ TEXT("cadence.CoupledPhysics"), TEXT("0") });
			RunDivergence(Context, TEXT("CAD-03d"), EDivergence::GameThread, Variant);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-28a A game-thread divergence older than the solver can rewind to"), [this, Context]()
		{
			RunStartRefused(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-28b A resimulation from before the tracked object had a cached state"), [this, Context]()
		{
			RunReplayDeclined(Context);
		}, ENetPhysHostCapability::Body);
	});

	const TArray<FName> VariableDriver = { GetCadenceVariableDriverName() };
	ForEachHostAndDriverOf(VariableDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-11 Both divergences in one frame with only divergences past the thresholds resimulated"), [this, Context]()
		{
			FVariant Variant;
			Variant.CVars.Add({ TEXT("cadence.VariableFrame.ResimAlways"), TEXT("0") });
			RunDivergence(Context, TEXT("CAD-11"), EDivergence::Both, Variant);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-12 A coalesced game-thread resimulation in slices beside a simulated body"), [this, Context]()
		{
			RunCoalescedAndSpread(Context);
		}, ENetPhysHostCapability::Body);
	});
}

FNetPhysCadenceDecideSpec::FCounts FNetPhysCadenceDecideSpec::ReadCounts() const
{
	using namespace UE::NetPhysics::Tests;

	FCounts Counts;
	Counts.PhysicsResims = Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld);
	if (const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(Fixture.GetWorld(CadenceCases::OwnerWorld)))
	{
		const UCadenceSubsystem::FCadenceDriverStats& Stats = Cadence->GetDriverStats();
		Counts.DrivenPhysicsResims = static_cast<int64>(Stats.TotalPhysicsResims);
		Counts.GameThreadResims = static_cast<int64>(Stats.TotalGameThreadResims + Stats.TotalHeadGameThreadResims);
		Counts.CoalescedFrames = static_cast<int64>(Stats.TotalCoalescedFrames);
		Counts.ResimSlices = static_cast<int64>(Stats.TotalResimSlices);
	}
	Counts.ReplayedCodeRuns = NumReplayedCodeRuns;
	return Counts;
}

bool FNetPhysCadenceDecideSpec::SetUpScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FVariant& Variant, UE::NetPhysics::Tests::FNetPhysPredictedCode& OwnerCode)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	NumReplayedCodeRuns = 0;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Append(Variant.CVars);
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Check(TEXT("Setup.Engaged"), TickUntilEngaged(Fixture), TEXT("Cadence runs in the server world and in every client world within 300 engine frames")))
	{
		return false;
	}
	Fixture.TickPhysicsFrames(60);
	UWorld* OwnerWorldPtr = Fixture.GetWorld(OwnerWorld);
	TrackedActor = SpawnTrackedActor(OwnerWorldPtr, FVector(0.0, 500.0, 50.0));
	if (!Check(TEXT("Setup.Tracked"), TrackedActor.IsValid(), TEXT("the owner's Cadence state cache tracks a local actor")))
	{
		return false;
	}
	OwnerCode.Start(OwnerWorldPtr, [this](int32 ServerFrame, bool bReplayed)
	{
		NumReplayedCodeRuns += bReplayed ? 1 : 0;
	});
	Fixture.TickFrames(Variant.TrackedForFrames);
	return true;
}

bool FNetPhysCadenceDecideSpec::RunDivergences(const TCHAR* CaseId, EDivergence Divergence, const FVariant& Variant, int32 NumFramesAfter, UE::NetPhysics::Tests::FNetPhysPredictedCode& OwnerCode)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	UWorld* OwnerWorldPtr = Fixture.GetWorld(OwnerWorld);
	AActor* Actor = TrackedActor.Get();
	const FVector ActorLocation = Actor ? Actor->GetActorLocation() : FVector::ZeroVector;
	Before = ReadCounts();
	BaseFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	DivergedServerFrame = BaseFrame;
	if (Divergence != EDivergence::Physics)
	{
		/** A server state for the tracked actor lands some frames back, 50 cm from where the owner had it. */
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(OwnerWorldPtr);
		uint64 DivergedLocalFrame = 0;
		int32 Stamp = 0;
		const bool bHasFrame = Actor != nullptr && StateCache != nullptr && FindStampedFrame(OwnerWorldPtr, Variant.GameThreadFramesBack, DivergedLocalFrame, Stamp, DivergedServerFrame);
		if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bHasFrame, FString::Printf(TEXT("the owner's state cache names a frame %d back that a server state can land on"), Variant.GameThreadFramesBack)))
		{
			return false;
		}
		FNetPhysScopedGWorld OwnerScope(OwnerWorldPtr);
		StateCache->TryConsumeAuthoritativeState(Actor, Stamp, ActorLocation + FVector(ServerOffsetCm, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
	}
	if (Divergence == EDivergence::Physics)
	{
		Fixture.DisplaceOnClient(Body, OwnerClient, FVector(ServerOffsetCm, 0.0, 0.0));
	}
	else if (Divergence == EDivergence::Both)
	{
		/** In the same frame the physics side is asked for a resimulation from a newer frame. */
		Fixture.RequestResim(Body, OwnerClient, Variant.PhysicsFramesBack);
	}
	NumFramesWithoutOneStep = 0;
	for (int32 Index = 0; Index < NumFramesAfter; ++Index)
	{
		const int32 SolverFrameBefore = FNetPhysFixture::GetSolverFrame(OwnerWorldPtr);
		Fixture.TickFrames(1);
		NumFramesWithoutOneStep += FNetPhysFixture::GetSolverFrame(OwnerWorldPtr) - SolverFrameBefore != 1 ? 1 : 0;
	}
	OwnerCode.Stop();

	const FCounts After = ReadCounts();
	NumPhysicsResims = After.PhysicsResims - Before.PhysicsResims;
	NumDrivenResims = After.DrivenPhysicsResims - Before.DrivenPhysicsResims;
	NumGameThreadResims = After.GameThreadResims - Before.GameThreadResims;
	NumReplayedRuns = After.ReplayedCodeRuns - Before.ReplayedCodeRuns;
	FirstResim = Fixture.GetRecorder().GetResim(OwnerWorld, Before.PhysicsResims);
	ActorErrorCm = Actor ? FVector::Dist(Actor->GetActorLocation(), ActorLocation + FVector(ServerOffsetCm, 0.0, 0.0)) : -1.0;
	LogResults();
	return true;
}

void FNetPhysCadenceDecideSpec::LogResults()
{
	LogValue(TEXT("PhysicsResims"), NumPhysicsResims);
	LogValue(TEXT("DrivenPhysicsResims"), static_cast<double>(NumDrivenResims));
	LogValue(TEXT("GameThreadResims"), static_cast<double>(NumGameThreadResims));
	LogValue(TEXT("ReplayedCodeRuns"), NumReplayedRuns);
	LogValue(TEXT("ResimSteps"), NumPhysicsResims > 0 ? FirstResim.NumSteps : 0);
	LogValue(TEXT("ResimStartFromBase"), NumPhysicsResims > 0 ? FirstResim.StartServerFrame - BaseFrame : 0);
	LogValue(TEXT("GameThreadDivergenceFromBase"), DivergedServerFrame - BaseFrame);
	LogValue(TEXT("TrackedActorErrorCm"), ActorErrorCm);
	RecorderHash.Add(NumPhysicsResims);
	RecorderHash.Add(static_cast<int32>(NumDrivenResims));
	RecorderHash.Add(static_cast<int32>(NumGameThreadResims));
	RecorderHash.Add(NumReplayedRuns);
	RecorderHash.Add(NumPhysicsResims > 0 ? FirstResim.NumSteps : 0);
}

void FNetPhysCadenceDecideSpec::RunDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EDivergence Divergence, const FVariant& Variant)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FNetPhysPredictedCode OwnerCode;
	if (!SetUpScene(Context, Variant, OwnerCode))
	{
		return;
	}
	const bool bCoupled = !Variant.CVars.ContainsByPredicate([](const FNetPhysCVarOverride& CVar) { return CVar.Name == TEXT("cadence.CoupledPhysics") && CVar.Value == TEXT("0"); });
	const bool bDriven = bCoupled && Fixture.GetDriverCapabilities().bPhysicsResimDriven;
	if (!RunDivergences(CaseId, Divergence, Variant, Divergence == EDivergence::Physics ? 60 : 10, OwnerCode))
	{
		return;
	}

	if (Divergence == EDivergence::Physics)
	{
		const int32 LatestServerFrame = Fixture.GetRecorder().GetLatestServerFrame(ServerWorld, Body.Index);
		int32 NumFramesCompared = 0;
		const double BodyErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, LatestServerFrame - 10, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
		LogValue(TEXT("BodyErrorCm"), BodyErrorCm);
		Check(*FString::Printf(TEXT("%s.1"), CaseId), NumPhysicsResims == 1 && NumDrivenResims == (bDriven ? 1 : 0) && NumGameThreadResims == 0,
			FString::Printf(TEXT("the body's divergence gave %d physics resimulations (%lld of them stepped by Cadence) and %lld game-thread resimulations of their own; one physics resimulation, %d stepped by Cadence, and none of the game thread alone expected"),
				NumPhysicsResims, NumDrivenResims, NumGameThreadResims, bDriven ? 1 : 0));
		Check(*FString::Printf(TEXT("%s.2"), CaseId), NumFramesCompared > 0 && BodyErrorCm <= ToleranceCm, FString::Printf(TEXT("two seconds on the owner has the body %.3f cm from the server; at most %.1f cm expected"), BodyErrorCm, ToleranceCm));
		return;
	}
	if (bDriven)
	{
		/** One resimulation serves every pending correction: it starts at the older frame and the game thread replays each of its steps. */
		Check(*FString::Printf(TEXT("%s.1"), CaseId), NumPhysicsResims == 1 && NumDrivenResims == 1 && FirstResim.StartServerFrame <= DivergedServerFrame,
			FString::Printf(TEXT("the owner ran %d physics resimulations (%lld stepped by Cadence), the first from frame %+d; one, stepped by Cadence, from the game-thread divergence's frame %+d or before expected"),
				NumPhysicsResims, NumDrivenResims, FirstResim.StartServerFrame - BaseFrame, DivergedServerFrame - BaseFrame));
		Check(*FString::Printf(TEXT("%s.2"), CaseId), NumReplayedRuns == FirstResim.NumSteps && NumGameThreadResims == 0,
			FString::Printf(TEXT("the game thread's predicted code ran on %d replayed frames for %d resimulated steps, and %lld game-thread resimulations ran on their own; the same steps and none on their own expected"), NumReplayedRuns, FirstResim.NumSteps, NumGameThreadResims));
	}
	else
	{
		/** Where the solver steps its own resimulation a game-thread divergence replays the game thread alone. */
		const int32 ExpectedPhysicsResims = Divergence == EDivergence::Both ? 1 : 0;
		Check(*FString::Printf(TEXT("%s.1"), CaseId), NumPhysicsResims == ExpectedPhysicsResims && NumDrivenResims == 0 && NumGameThreadResims >= 1,
			FString::Printf(TEXT("the owner ran %d physics resimulations (%lld stepped by Cadence) and %lld game-thread resimulations; %d physics resimulations, none stepped by Cadence, and a game-thread resimulation expected"),
				NumPhysicsResims, NumDrivenResims, NumGameThreadResims, ExpectedPhysicsResims));
	}
	Check(*FString::Printf(TEXT("%s.3"), CaseId), ActorErrorCm >= 0.0 && ActorErrorCm <= 0.01, FString::Printf(TEXT("after the resimulation the tracked actor is %.4f cm from where the server has it; the server's place expected: the correction is not lost"), ActorErrorCm));
}

void FNetPhysCadenceDecideSpec::RunStartRefused(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	/** The solver rewinds five frames at most: the game-thread divergence eight back is out of its reach, the physics request three back is not. */
	FVariant Variant;
	Variant.CVars.Add({ TEXT("p.Resim.ClampedFramesOverride"), TEXT("5") });
	/** What Cadence says when it starts a replay later than a queued correction and queues that correction again. */
	AddExpectedMessagePlain(TEXT("queued correction(s) target an earlier frame"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	FNetPhysPredictedCode OwnerCode;
	if (!SetUpScene(Context, Variant, OwnerCode) || !RunDivergences(TEXT("CAD-28a"), EDivergence::Both, Variant, 10, OwnerCode))
	{
		return;
	}
	Check(TEXT("CAD-28a.1"), NumPhysicsResims == 1 && NumDrivenResims == 1 && FirstResim.StartServerFrame > DivergedServerFrame && FirstResim.StartServerFrame <= BaseFrame - Variant.PhysicsFramesBack,
		FString::Printf(TEXT("the owner ran %d physics resimulations (%lld stepped by Cadence), the first from frame %+d; one from the physics request's frame %+d, later than the game-thread divergence's frame %+d, expected"),
			NumPhysicsResims, NumDrivenResims, FirstResim.StartServerFrame - BaseFrame, -Variant.PhysicsFramesBack, DivergedServerFrame - BaseFrame));
	Check(TEXT("CAD-28a.2"), NumGameThreadResims >= 1, FString::Printf(TEXT("%lld game-thread resimulations ran on their own for the divergence the physics resimulation could not reach; one expected"), NumGameThreadResims));
	Check(TEXT("CAD-28a.3"), ActorErrorCm >= 0.0 && ActorErrorCm <= 0.01, FString::Printf(TEXT("afterwards the tracked actor is %.4f cm from where the server has it; the server's place expected: the correction is not lost"), ActorErrorCm));
}

void FNetPhysCadenceDecideSpec::RunReplayDeclined(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	/** The actor is tracked for two frames when the physics side resimulates from eight frames back: the state cache has no capture of it there. */
	FVariant Variant;
	Variant.TrackedForFrames = 2;
	Variant.PhysicsFramesBack = 8;
	AddExpectedMessagePlain(TEXT("GT replay DECLINED"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	FNetPhysPredictedCode OwnerCode;
	if (!SetUpScene(Context, Variant, OwnerCode))
	{
		return;
	}
	AActor* Actor = TrackedActor.Get();
	const FVector ActorLocation = Actor ? Actor->GetActorLocation() : FVector::ZeroVector;
	Before = ReadCounts();
	BaseFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	DivergedServerFrame = BaseFrame;
	Fixture.RequestResim(Body, OwnerClient, Variant.PhysicsFramesBack);
	Fixture.TickFrames(10);
	OwnerCode.Stop();
	const FCounts After = ReadCounts();
	NumPhysicsResims = After.PhysicsResims - Before.PhysicsResims;
	NumDrivenResims = After.DrivenPhysicsResims - Before.DrivenPhysicsResims;
	NumGameThreadResims = After.GameThreadResims - Before.GameThreadResims;
	NumReplayedRuns = After.ReplayedCodeRuns - Before.ReplayedCodeRuns;
	FirstResim = Fixture.GetRecorder().GetResim(OwnerWorld, Before.PhysicsResims);
	ActorErrorCm = Actor ? FVector::Dist(Actor->GetActorLocation(), ActorLocation) : -1.0;
	LogResults();

	Check(TEXT("CAD-28b.1"), NumPhysicsResims == 1 && NumDrivenResims == 1 && FirstResim.NumSteps >= Variant.PhysicsFramesBack,
		FString::Printf(TEXT("the owner ran %d physics resimulations (%lld stepped by Cadence) of %d steps; one of at least %d steps expected: the physics resimulation proceeds alone"), NumPhysicsResims, NumDrivenResims, FirstResim.NumSteps, Variant.PhysicsFramesBack));
	Check(TEXT("CAD-28b.2"), NumReplayedRuns == 0 && NumGameThreadResims == 0, FString::Printf(TEXT("the game thread's predicted code ran on %d replayed frames and %lld game-thread resimulations ran; none of either expected: the replay is declined"), NumReplayedRuns, NumGameThreadResims));
	Check(TEXT("CAD-28b.3"), ActorErrorCm >= 0.0 && ActorErrorCm <= 0.01, FString::Printf(TEXT("the tracked actor moved %.4f cm; it is expected where it was"), ActorErrorCm));
}

void FNetPhysCadenceDecideSpec::RunCoalescedAndSpread(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	/** Every game-thread resimulation folds three recorded frames into a step and runs in two slices, one per engine frame. */
	FVariant Variant;
	Variant.CVars.Add({ TEXT("cadence.Resim.Coalescing.Enable"), TEXT("1") });
	Variant.CVars.Add({ TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), TEXT("3") });
	Variant.CVars.Add({ TEXT("cadence.Resim.ResimSpread.Enable"), TEXT("1") });
	Variant.CVars.Add({ TEXT("cadence.Resim.ResimSpread.ForceSlices"), TEXT("2") });
	Variant.GameThreadFramesBack = 12;
	FNetPhysPredictedCode OwnerCode;
	if (!SetUpScene(Context, Variant, OwnerCode))
	{
		return;
	}
	const FCounts CountsBefore = ReadCounts();
	if (!RunDivergences(TEXT("CAD-12"), EDivergence::Both, Variant, 20, OwnerCode))
	{
		return;
	}
	const FCounts CountsAfter = ReadCounts();
	const int64 NumCoalescedFrames = CountsAfter.CoalescedFrames - CountsBefore.CoalescedFrames;
	const int64 NumSlices = CountsAfter.ResimSlices - CountsBefore.ResimSlices;
	LogValue(TEXT("CoalescedFrames"), static_cast<double>(NumCoalescedFrames));
	LogValue(TEXT("ResimSlices"), static_cast<double>(NumSlices));
	LogValue(TEXT("FramesWithoutOneStep"), NumFramesWithoutOneStep);
	if (!Check(TEXT("CAD-12.Script"), NumGameThreadResims >= 1 && NumCoalescedFrames > 0 && NumSlices >= 2,
		FString::Printf(TEXT("the game-thread divergence gave %lld game-thread resimulations that folded %lld frames and ran in %lld slices; a resimulation with folded frames in two slices expected"), NumGameThreadResims, NumCoalescedFrames, NumSlices)))
	{
		return;
	}
	Check(TEXT("CAD-12.1"), NumFramesWithoutOneStep == 0 && NumPhysicsResims == 1,
		FString::Printf(TEXT("in %d of the 20 frames from the divergences on the owner's solver did not run exactly one step, and it ran %d resimulations; a step every frame and the one resimulation asked for expected"), NumFramesWithoutOneStep, NumPhysicsResims));
	const int32 LatestServerFrame = Fixture.GetRecorder().GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumFramesCompared = 0;
	const double BodyErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, LatestServerFrame - 5, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("BodyErrorCm"), BodyErrorCm);
	Check(TEXT("CAD-12.2"), NumFramesCompared > 0 && BodyErrorCm <= ToleranceCm && ActorErrorCm >= 0.0 && ActorErrorCm <= 0.01,
		FString::Printf(TEXT("at the end the owner has the body %.3f cm from the server and the tracked actor %.4f cm from where the server has it; at most %.1f cm and the server's place expected"), BodyErrorCm, ActorErrorCm, ToleranceCm));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
