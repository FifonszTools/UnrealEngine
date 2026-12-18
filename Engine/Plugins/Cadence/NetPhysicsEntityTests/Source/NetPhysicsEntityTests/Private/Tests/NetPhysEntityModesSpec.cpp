// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private
{
	/** What a displaced body shows of the mode its target ran in: an entity body has no readable replication status. */
	enum class EEntityModeShown : uint8
	{
		/** Corrected by one resimulation. */
		Resimulation,
		/** Corrected with no resimulation. */
		PredictiveInterpolation,
		/** Resimulated again and again while its simulation is slowed down. */
		ResimulationWithDecay,
	};

	struct FEntityLodCase
	{
		const TCHAR* Id = TEXT("");
		/** p.ReplicationLOD.OverrideEnabled. */
		int32 OverrideEnabled = 0;
		/** True: one kinematic body at the origin is the owner's only focal particle, and the LOD distances are pinned. */
		bool bFocal = false;
		/** From the focal body's centre to the judged body's centre. */
		double BodyDistanceCm = 300.0;
		float TransitionExtrapFraction = 0.3f;
		int32 TransitionExtrapFrameMin = 3;
		EEntityModeShown Expected = EEntityModeShown::Resimulation;
	};
}

/** Entity: the mode of an entity body through the replication LOD, the unstamped first state, and the gather point of the replicated movement. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityModesSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunLodCase(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const UE::NetPhysics::Tests::Private::FEntityLodCase& LodCase);
	void RunFirstStateOfDynamicBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bAtPreTickFlush);
	void RunFirstStateAfterKinematicSpell(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 NumKinematicFrames, bool bExpectUnstamped);
	void RunGatherPoint(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bAtPreTickFlush, int32 ExpectedReceivedAge);

	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
	/** How far behind the server's an interpolated body drifting at 6 cm/s is at the same server frame: 2.74 cm in the first clean run, times 1.5. */
	static constexpr double InterpolationLagToleranceCm = 4.2;
	static constexpr int32 NumFramesToConverge = 90;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityModesSpec)

void FNetPhysEntityModesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-02a Replication LOD off.ByBehaviour"), [this, Context]()
		{
			FEntityLodCase LodCase;
			LodCase.Id = TEXT("ENT-02a");
			LodCase.OverrideEnabled = -1;
			LodCase.Expected = EEntityModeShown::Resimulation;
			RunLodCase(Context, LodCase);
		});

		Case(TEXT("ENT-02b Replication LOD on with no focal particle.ByBehaviour"), [this, Context]()
		{
			FEntityLodCase LodCase;
			LodCase.Id = TEXT("ENT-02b");
			LodCase.OverrideEnabled = 1;
			LodCase.Expected = EEntityModeShown::PredictiveInterpolation;
			RunLodCase(Context, LodCase);
		});

		Case(TEXT("ENT-02c Replication LOD with one focal particle, body in the inner zone.ByBehaviour"), [this, Context]()
		{
			FEntityLodCase LodCase;
			LodCase.Id = TEXT("ENT-02c");
			LodCase.OverrideEnabled = 1;
			LodCase.bFocal = true;
			LodCase.BodyDistanceCm = 300.0;
			LodCase.Expected = EEntityModeShown::Resimulation;
			RunLodCase(Context, LodCase);
		});

		Case(TEXT("ENT-02d Replication LOD with one focal particle, body in the outer zone.ByBehaviour"), [this, Context]()
		{
			FEntityLodCase LodCase;
			LodCase.Id = TEXT("ENT-02d");
			LodCase.OverrideEnabled = 1;
			LodCase.bFocal = true;
			LodCase.BodyDistanceCm = 3000.0;
			LodCase.Expected = EEntityModeShown::PredictiveInterpolation;
			RunLodCase(Context, LodCase);
		});

		Case(TEXT("ENT-02e Replication LOD with one focal particle, body between the zones, extrapolation pinned.ByBehaviour"), [this, Context]()
		{
			FEntityLodCase LodCase;
			LodCase.Id = TEXT("ENT-02e");
			LodCase.OverrideEnabled = 1;
			LodCase.bFocal = true;
			LodCase.BodyDistanceCm = 473.0;
			LodCase.TransitionExtrapFraction = 1.0f;
			LodCase.TransitionExtrapFrameMin = 1000;
			LodCase.Expected = EEntityModeShown::PredictiveInterpolation;
			RunLodCase(Context, LodCase);
		});

		Case(TEXT("ENT-02f Replication LOD with one focal particle, body between the zones, resimulation with decay pinned.ByBehaviour"), [this, Context]()
		{
			FEntityLodCase LodCase;
			LodCase.Id = TEXT("ENT-02f");
			LodCase.OverrideEnabled = 1;
			LodCase.bFocal = true;
			LodCase.BodyDistanceCm = 473.0;
			LodCase.TransitionExtrapFraction = 0.0f;
			LodCase.TransitionExtrapFrameMin = 0;
			LodCase.Expected = EEntityModeShown::ResimulationWithDecay;
			RunLodCase(Context, LodCase);
		});

		Case(TEXT("ENT-11a The first state of a body made dynamic.ByBehaviour"), [this, Context]()
		{
			RunFirstStateOfDynamicBody(Context, TEXT("ENT-11a"), /*bAtPreTickFlush*/ true);
		});

		Case(TEXT("ENT-11c The first state of a body made dynamic, movement gathered in the component tick.ByBehaviour"), [this, Context]()
		{
			RunFirstStateOfDynamicBody(Context, TEXT("ENT-11c"), /*bAtPreTickFlush*/ false);
		});

		Case(TEXT("ENT-11b The first state after more than a second kinematic.ByBehaviour"), [this, Context]()
		{
			RunFirstStateAfterKinematicSpell(Context, TEXT("ENT-11b"), /*NumKinematicFrames*/ 45, /*bExpectUnstamped*/ true);
		});

		Case(TEXT("ENT-11d The first state after a third of a second kinematic.ByBehaviour"), [this, Context]()
		{
			RunFirstStateAfterKinematicSpell(Context, TEXT("ENT-11d"), /*NumKinematicFrames*/ 10, /*bExpectUnstamped*/ false);
		});

		Case(TEXT("ENT-12a Movement gathered at the pre-tick flush"), [this, Context]()
		{
			RunGatherPoint(Context, TEXT("ENT-12a"), /*bAtPreTickFlush*/ true, /*ExpectedReceivedAge*/ 3);
		});

		Case(TEXT("ENT-12b Movement gathered in the component tick"), [this, Context]()
		{
			RunGatherPoint(Context, TEXT("ENT-12b"), /*bAtPreTickFlush*/ false, /*ExpectedReceivedAge*/ 4);
		});
	});
}

void FNetPhysEntityModesSpec::RunLodCase(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const UE::NetPhysics::Tests::Private::FEntityLodCase& LodCase)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.ReplicationLOD.OverrideEnabled"), FString::FromInt(LodCase.OverrideEnabled) });
	if (LodCase.bFocal)
	{
		/** Full prediction within 200 cm of the focal particle, then 1 ms behind the predicted timeline for every cm beyond it. */
		Options.CVars.Add({ TEXT("p.ReplicationLOD.MinimumBaseDistance"), TEXT("200") });
		Options.CVars.Add({ TEXT("p.ReplicationLOD.BaseDistanceRadiusMultiplier"), TEXT("0") });
		Options.CVars.Add({ TEXT("p.ReplicationLOD.BaseDistancesForFullPrediction"), TEXT("1") });
		Options.CVars.Add({ TEXT("p.ReplicationLOD.BaseDistancesForResimulationMode"), TEXT("1") });
		Options.CVars.Add({ TEXT("p.ReplicationLOD.TimeOverDistance"), TEXT("1") });
		Options.CVars.Add({ TEXT("p.ReplicationLOD.TransitionExtrapFraction"), FString::SanitizeFloat(LodCase.TransitionExtrapFraction) });
		Options.CVars.Add({ TEXT("p.ReplicationLOD.TransitionExtrapFrameMin"), FString::FromInt(LodCase.TransitionExtrapFrameMin) });
	}
	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** The judged body drifts across the line to the focal body, so its distance to it hardly changes. */
	const FNetPhysBodyId Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(LodCase.BodyDistanceCm, 0.0, 300.0), FVector(0.0, 6.0, 0.0)));
	FNetPhysBodyId Focal;
	if (LodCase.bFocal)
	{
		FNetPhysBodyParams FocalParams;
		FocalParams.Location = FVector(0.0, 0.0, 300.0);
		FocalParams.bSimulatePhysics = false;
		Focal = Host.SpawnBody(FocalParams);
	}
	if (!TickUntilReady(Fixture, 60))
	{
		return;
	}
	if (LodCase.bFocal)
	{
		GetEntityHost(Fixture).SetBodyIsFocal(Focal, OwnerClient, true);
		Fixture.TickPhysicsFrames(30);
	}

	/** The drift is written on the server alone and reaches a client with the correction that takes it over: the quiet span starts once the owner has it. */
	Fixture.TickUntil([this, Body]() { return UE::NetPhysics::Tests::EntityCases::MeasureVelocityErrorNow(Fixture, Body, UE::NetPhysics::Tests::EntityCases::OwnerWorld) <= 0.1; }, 240);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBeforeQuiet = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(30);
	const int32 NumQuietResims = Recorder.NumResims(OwnerWorld) - NumResimsBeforeQuiet;
	const double QuietErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("QuietResims"), NumQuietResims);
	LogValue(TEXT("QuietErrorCm"), QuietErrorCm);

	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(NumFramesToConverge);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);

	/** With the LOD on, a body that was interpolated before its zone was settled keeps the lag it had: it is inside the resimulation threshold. */
	const double QuietToleranceCm = LodCase.OverrideEnabled > 0 ? InterpolationLagToleranceCm : ToleranceCm;
	const FString QuietId = FString::Printf(TEXT("%s.1"), LodCase.Id);
	const FString ModeId = FString::Printf(TEXT("%s.2"), LodCase.Id);
	switch (LodCase.Expected)
	{
	case EEntityModeShown::Resimulation:
		Check(*QuietId, NumQuietResims == 0 && QuietErrorCm <= QuietToleranceCm, FString::Printf(TEXT("a drifting body the owner predicts caused %d resimulations in 30 frames (none expected) and is %.3f cm from the server's; tolerance %.1f cm"), NumQuietResims, QuietErrorCm, QuietToleranceCm));
		Check(*ModeId, NumResims == 1 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("a %.0f cm displacement on the owner was corrected with %d resimulations (one expected: the target runs in Resimulation) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, ToleranceCm));
		Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
		break;
	case EEntityModeShown::PredictiveInterpolation:
		Check(*QuietId, NumQuietResims == 0 && QuietErrorCm <= QuietToleranceCm, FString::Printf(TEXT("a drifting body the owner interpolates caused %d resimulations in 30 frames (none expected) and is %.3f cm from the server's; tolerance %.1f cm"), NumQuietResims, QuietErrorCm, QuietToleranceCm));
		Check(*ModeId, NumResims == 0 && ErrorCm <= InterpolationLagToleranceCm, FString::Printf(TEXT("a %.0f cm displacement on the owner was corrected with %d resimulations (none expected: the target runs in PredictiveInterpolation) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, InterpolationLagToleranceCm));
		RecorderHash.Add(NumResims);
		break;
	default:
		/** In the transition zone with extrapolation pinned off the body's target asks for a resimulation on every step, displaced or not. */
		Check(*QuietId, NumQuietResims >= 1, FString::Printf(TEXT("a drifting body between the zones caused %d resimulations in 30 frames with nothing displaced (at least one expected: Resimulation with decay asks for one on every step)"), NumQuietResims));
		Check(*ModeId, NumResims >= 1 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("a %.0f cm displacement on the owner was followed by %d resimulations (at least one expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, ToleranceCm));
		RecorderHash.Add(NumResims > 0 ? 1 : 0);
		break;
	}
}

void FNetPhysEntityModesSpec::RunFirstStateOfDynamicBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bAtPreTickFlush)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Verse.GatherPhysicsAtPreTickFlush"), bAtPreTickFlush ? TEXT("1") : TEXT("0") });
	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	if (!Fixture.TickUntilSynced())
	{
		return;
	}
	/** At rest with gravity off: no machine has a reason to move it, so nothing but a state from the server can make a client resimulate. */
	const FNetPhysBodyId Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector::ZeroVector));

	/** From the frame the server made the body dynamic: what it held after its frame, what the owner held, and the resimulations of the 12 frames after the owner's first state. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	int32 FirstHeldServerFrame = INDEX_NONE;
	int32 NumUnstampedStatesReceived = 0;
	int32 NumStampedStatesReceived = 0;
	int32 NumFramesAfterFirstState = 0;
	int32 NumResimsAtFirstState = 0;
	for (int32 Frame = 0; Frame < 300 && NumFramesAfterFirstState < 12; ++Frame)
	{
		Fixture.TickFrames(1);
		FNetPhysReceivedMovement Gathered;
		if (FirstHeldServerFrame == INDEX_NONE && GetEntityHost(Fixture).GetGatheredMovement(Body, Gathered))
		{
			FirstHeldServerFrame = Gathered.ServerFrame;
		}
		FNetPhysReceivedMovement Received;
		if (Host.GetReceivedMovement(Body, OwnerClient, Received))
		{
			if (NumFramesAfterFirstState == 0)
			{
				NumResimsAtFirstState = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
			}
			++NumFramesAfterFirstState;
			NumUnstampedStatesReceived += Received.ServerFrame <= 0 ? 1 : 0;
			NumStampedStatesReceived += Received.ServerFrame > 0 ? 1 : 0;
		}
	}
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsAtFirstState;
	LogValue(TEXT("FirstHeldServerFrame"), FirstHeldServerFrame);
	LogValue(TEXT("OwnerFramesHoldingUnstampedState"), NumUnstampedStatesReceived);
	LogValue(TEXT("OwnerFramesHoldingStampedState"), NumStampedStatesReceived);
	LogValue(TEXT("Resims"), NumResims);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumFramesAfterFirstState == 12 && NumResims == 0, FString::Printf(TEXT("in the %d frames after the owner held its first state of the body (unstamped on %d of them) the clients resimulated %d times; none expected: an unstamped state starts no resimulation"), NumFramesAfterFirstState, NumUnstampedStatesReceived, NumResims));
	/** Characterization: the unstamped state gathered as the body turns dynamic is replaced by a stamped one before the server sends, so no client ever holds it. */
	Check(*FString::Printf(TEXT("%s.2"), Id), FirstHeldServerFrame > 0 && NumUnstampedStatesReceived == 0, FString::Printf(TEXT("after the frame that made the body dynamic the server held a state of server frame %d, and the owner held an unstamped state on %d frames; a stamped state and none expected"), FirstHeldServerFrame, NumUnstampedStatesReceived));
	RecorderHash.Add(NumUnstampedStatesReceived);
	RecorderHash.Add(NumResims);
}

void FNetPhysEntityModesSpec::RunFirstStateAfterKinematicSpell(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 NumKinematicFrames, bool bExpectUnstamped)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 6.0, 0.0)));
	if (!TickUntilReady(Fixture, 60))
	{
		return;
	}

	/** The replication cache keeps an entry nobody asks for for one second. */
	Host.SetBodySimulatePhysics(Body, ServerWorld, false);
	Fixture.TickPhysicsFrames(NumKinematicFrames);
	const int32 DynamicServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Host.SetBodySimulatePhysics(Body, ServerWorld, true);
	FNetPhysReceivedMovement GatheredFirst;
	const bool bHasGathered = GetEntityHost(Fixture).GetGatheredMovement(Body, GatheredFirst);
	LogValue(TEXT("FirstGatheredServerFrame"), GatheredFirst.ServerFrame);
	Check(*FString::Printf(TEXT("%s.1"), Id), bHasGathered && (GatheredFirst.ServerFrame == 0) == bExpectUnstamped, FString::Printf(TEXT("the first state the server gathered after %d kinematic frames carries server frame %d; %s"), NumKinematicFrames, GatheredFirst.ServerFrame,
		bExpectUnstamped ? TEXT("0 expected: the replication cache dropped the body's entry") : TEXT("a frame expected: the replication cache still has the body's entry")));

	/** The body is at rest now on every machine, so in the next 12 frames only a state from the server could make a client resimulate. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	int32 NumUnstampedStatesReceived = 0;
	for (int32 Frame = 0; Frame < 12; ++Frame)
	{
		Fixture.TickFrames(1);
		FNetPhysReceivedMovement Received;
		/** What the component holds of the kinematic spell is no state of a simulated body, and no target comes of it. */
		NumUnstampedStatesReceived += (Host.GetReceivedMovement(Body, OwnerClient, Received) && Received.bRepPhysics && Received.ServerFrame <= 0) ? 1 : 0;
	}
	int32 NumResims = 0;
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		for (int32 ResimIndex = NumResimsBefore[ClientIndex]; ResimIndex < Recorder.NumResims(ClientWorld); ++ResimIndex)
		{
			const FNetPhysResimRow Resim = Recorder.GetResim(ClientWorld, ResimIndex);
			FNetPhysStateRow ClientRow;
			FNetPhysStateRow ServerRow;
			const bool bHasRows = Recorder.FindState(ClientWorld, Body.Index, Resim.StartServerFrame, ENetPhysPass::First, ClientRow) && Recorder.FindState(ServerWorld, Body.Index, Resim.StartServerFrame, ENetPhysPass::Last, ServerRow);
			UE_LOGF(LogNetPhysicsTests, Display, "Resim Path=%ls Client=%d FramesAfterDynamic=%d Steps=%d Rows=%d PositionErrorCm=%.4f ClientKinematic=%d ServerKinematic=%d ClientSleeping=%d ServerSleeping=%d", *GetTestFullName(), ClientIndex,
				Resim.StartServerFrame - DynamicServerFrame, Resim.NumSteps, bHasRows ? 1 : 0, FVector::Dist(ClientRow.Position, ServerRow.Position), ClientRow.bKinematic ? 1 : 0, ServerRow.bKinematic ? 1 : 0, ClientRow.bSleeping ? 1 : 0, ServerRow.bSleeping ? 1 : 0);
			++NumResims;
		}
	}
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("OwnerFramesHoldingUnstampedState"), NumUnstampedStatesReceived);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	/** Characterization: the unstamped state gathered as the body turns dynamic again is replaced by a stamped one before the server sends, so no client ever holds it. */
	Check(*FString::Printf(TEXT("%s.2"), Id), NumUnstampedStatesReceived == 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("in the 12 frames after the body was made dynamic again the owner held an unstamped state on %d of them (none expected) and its body is %.3f cm from the server's; tolerance %.1f cm"), NumUnstampedStatesReceived, ErrorCm, ToleranceCm));
	/** Nothing moved over the flip, so neither the flip nor the first state gives a client a reason to resimulate. */
	Check(*FString::Printf(TEXT("%s.3"), Id), NumResims == 0, FString::Printf(TEXT("in the 12 frames after the body was made dynamic again the two clients resimulated %d times; none expected: nothing moved, and the body has one sleep policy on every machine"), NumResims));
	RecorderHash.Add(GatheredFirst.ServerFrame > 0 ? 1 : 0);
	RecorderHash.Add(NumResims);
}

void FNetPhysEntityModesSpec::RunGatherPoint(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bAtPreTickFlush, int32 ExpectedReceivedAge)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Verse.GatherPhysicsAtPreTickFlush"), bAtPreTickFlush ? TEXT("1") : TEXT("0") });
	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(30.0, 0.0, 0.0)));
	if (!TickUntilReady(Fixture, 60))
	{
		return;
	}

	/** After each frame: how many frames behind the server's next step the state it holds for sending is, and whether a client's state is the server's body of the frame it is stamped with. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	int32 MinGatheredAge = MAX_int32;
	int32 MaxGatheredAge = MIN_int32;
	int32 MinReceivedAge = MAX_int32;
	int32 MaxReceivedAge = MIN_int32;
	int32 NumStampsCompared = 0;
	double MaxStampErrorCm = 0.0;
	for (int32 Frame = 0; Frame < 30; ++Frame)
	{
		Fixture.TickFrames(1);
		const int32 UpcomingServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
		FNetPhysReceivedMovement Gathered;
		if (GetEntityHost(Fixture).GetGatheredMovement(Body, Gathered))
		{
			MinGatheredAge = FMath::Min(MinGatheredAge, UpcomingServerFrame - Gathered.ServerFrame);
			MaxGatheredAge = FMath::Max(MaxGatheredAge, UpcomingServerFrame - Gathered.ServerFrame);
		}
		FNetPhysReceivedMovement Received;
		FNetPhysStateRow ServerRow;
		if (Host.GetReceivedMovement(Body, OwnerClient, Received))
		{
			MinReceivedAge = FMath::Min(MinReceivedAge, UpcomingServerFrame - Received.ServerFrame);
			MaxReceivedAge = FMath::Max(MaxReceivedAge, UpcomingServerFrame - Received.ServerFrame);
			if (Recorder.FindState(ServerWorld, Body.Index, Received.ServerFrame, ENetPhysPass::Last, ServerRow))
			{
				++NumStampsCompared;
				MaxStampErrorCm = FMath::Max(MaxStampErrorCm, FVector::Dist(ServerRow.Position, Received.Location));
			}
		}
	}
	LogValue(TEXT("MinGatheredAgeFrames"), MinGatheredAge);
	LogValue(TEXT("MaxGatheredAgeFrames"), MaxGatheredAge);
	LogValue(TEXT("MinReceivedAgeFrames"), MinReceivedAge);
	LogValue(TEXT("MaxReceivedAgeFrames"), MaxReceivedAge);
	LogValue(TEXT("StampsCompared"), NumStampsCompared);
	LogValue(TEXT("MaxStampErrorCm"), MaxStampErrorCm);
	/** The wire grid is 1/128 cm per axis; the body moves 1 cm a frame, so a stamp one frame off shows as 1 cm. */
	Check(*FString::Printf(TEXT("%s.1"), Id), NumStampsCompared >= 20 && MaxStampErrorCm <= 0.05, FString::Printf(TEXT("the state the owner holds is at most %.4f cm from the server's body at the start of the frame it is stamped with, over %d frames (0.05 cm allowed for the wire grid)"), MaxStampErrorCm, NumStampsCompared));
	/** Characterization: how old the state a client holds is at 3 frames of lag; gathered in the component tick it is sent one server frame later. */
	Check(*FString::Printf(TEXT("%s.2"), Id), MinReceivedAge == ExpectedReceivedAge && MaxReceivedAge == ExpectedReceivedAge, FString::Printf(TEXT("the state the owner holds is %d to %d frames behind the server's next step; %d expected"), MinReceivedAge, MaxReceivedAge, ExpectedReceivedAge));

	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(0.0, DisplacementCm, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(*FString::Printf(TEXT("%s.3"), Id), NumResims == 1 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("a %.0f cm displacement on the owner was corrected with %d resimulations (one expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
