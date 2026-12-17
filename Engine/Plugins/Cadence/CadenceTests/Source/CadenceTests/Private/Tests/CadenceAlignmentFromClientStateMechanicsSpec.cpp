// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// The FromClientState alignment (a variable-frame resim takes each server state at its own instant) on objects whose path is known exactly:
// a server state handed to the client at an instant between two captures, on the path or off it, and where the object stands afterwards.

#include "CadenceTestWorlds.h"

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Components/SceneComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec
{
	/** A tracked source that keeps a velocity beside its actor's pose and takes it back with the pose, as a body does. */
	class FVelocitySource : public ICadenceStateSource
	{
	public:
		explicit FVelocitySource(AActor* InActor)
			: Actor(InActor)
		{
		}

		FVector Velocity = FVector::ZeroVector;

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			if (!Actor.IsValid())
			{
				return false;
			}
			OutState.X = Actor->GetActorLocation();
			OutState.R = Actor->GetActorQuat();
			OutState.V = Velocity;
			return true;
		}
		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			if (!Actor.IsValid() || !Actor->SetActorLocationAndRotation(State.X, State.R))
			{
				return false;
			}
			Velocity = State.V;
			return true;
		}
		virtual bool IsValid_GameThread() const override
		{
			return Actor.IsValid();
		}

	private:
		TWeakObjectPtr<AActor> Actor;
	};

	/** A predicted tick that moves Target at a constant velocity; forward from the tick manager, replayed from OnPredictedStep. It is Owner's handler: an alignment step runs it only for Owner, as it runs an entity's handler. */
	struct FMoveTick : public FTickFunction
	{
		TWeakObjectPtr<AActor> Owner;
		TWeakObjectPtr<AActor> Target;
		TWeakObjectPtr<UCadenceSubsystem> Cadence;
		FVector Velocity = FVector::ZeroVector;
		/** Set: the tick adds Acceleration to this source's velocity and moves Target by it, in place of the constant velocity. */
		TSharedPtr<FVelocitySource> Accelerated;
		FVector Acceleration = FVector::ZeroVector;
		/** Not zero: the tick moves Target by this much every time it runs, whatever time the run is given. */
		FVector PerRunStep = FVector::ZeroVector;
		FDelegateHandle ResimHandle;
		/** Runs made while a frame was resimulated or an alignment step ran. */
		int32 NumResimulatedRuns = 0;
		/** What the last forward frame stepped by, s. */
		double LastForwardSeconds = 0.0;

		void Step(float DeltaTime)
		{
			AActor* Moved = Target.Get();
			const UCadenceSubsystem* Driver = Cadence.Get();
			if (Moved == nullptr || Driver == nullptr || (Driver->IsAlignmentStepActive() && !Driver->GetAlignmentStepObjects().Contains(Owner.Get())))
			{
				return;
			}
			if (UCadenceSubsystem::IsResimulatingFrame(Moved->GetWorld()))
			{
				++NumResimulatedRuns;
			}
			if (!PerRunStep.IsZero())
			{
				Moved->AddActorWorldOffset(PerRunStep);
				return;
			}
			if (FVelocitySource* Source = Accelerated.Get())
			{
				Source->Velocity += Acceleration * DeltaTime;
				Moved->AddActorWorldOffset(Source->Velocity * DeltaTime);
				return;
			}
			Moved->AddActorWorldOffset(Velocity * DeltaTime);
		}
		virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override
		{
			/** The forward frame steps by what the physics clock advances, as a predicted handler does. */
			const UCadenceSubsystem* Driver = Cadence.Get();
			const float ForwardSeconds = (Driver != nullptr && Driver->HasForwardFrameDelta()) ? Driver->GetForwardFrameDeltaSeconds() : DeltaTime;
			LastForwardSeconds = static_cast<double>(ForwardSeconds);
			Step(ForwardSeconds);
		}
		virtual FString DiagnosticMessage() override
		{
			return TEXT("AlignmentFromClientStateMechanicsSpec::FMoveTick");
		}
	};

	/** The unit's own drift, and what the manager, or the unit itself without one, moves it by. */
	static const FVector DriftVelocity(0.0, 150.0, 0.0);
	static const FVector DriveVelocity(600.0, 0.0, 0.0);

	/** What one server state did to the unit. */
	struct FOutcome
	{
		/** How far the unit stands, after the next frame, from where its path and the state's offset put it, cm. */
		double ErrorCm = 0.0;
		int32 NumResimulatedRuns = 0;
		uint64 NumFromClientStateResims = 0;
		uint64 NumFrameParts = 0;
		uint64 NumSkipped = 0;
		uint64 NumResimulatedFrames = 0;
		uint64 NumAborted = 0;
		/** FromClientState resims that started at the landing capture for want of a capture before it that held every object. */
		uint64 NumWithoutCaptureBefore = 0;
	};

	/** One server state for the unit. */
	struct FCase
	{
		/** Whether a manager that never moves drives the unit along X, or the unit's own second tick does. */
		bool bManager = false;
		/** The state stands FractionBack of the way from the capture SlotsBack behind the newest to the one before it. */
		int32 SlotsBack = 5;
		double FractionBack = 0.5;
		/** The state's offset from the unit's path along X: cm, and this many times what drives the unit moves it over the gap from the state's instant to its capture. */
		double OffsetCm = 0.0;
		double OffsetGapMoves = 0.0;
		/** Another tracked actor is spawned so that the state's capture is its first. */
		bool bLateObject = false;
		/** Input that arrived late: from the capture before the state's on the server drove the unit this many times as fast, which the client learns only as the state arrives. */
		double LateDriveScale = 1.0;
	};

	static FCase WithOffsetCm(FCase Case, double OffsetCm)
	{
		Case.OffsetCm = OffsetCm;
		return Case;
	}
}

/** A unit that drifts by its own tick and is driven along X by its own tick or by a manager's, corrected by one server state between two captures. */
BEGIN_DEFINE_SPEC(FCadenceAlignmentFromClientStateMechanicsSpec, "Cadence.Tests.VariableFrame.Alignment.FromClientStateMechanics", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FMoveTick DriftTick;
	UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FMoveTick DriveTick;
	TWeakObjectPtr<UCadenceSubsystem> ClientCadence;

	AActor* SpawnTracked(UWorld* World, UCadenceStateCacheSubsystem& StateCache);
	void StartTick(UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FMoveTick& Tick, AActor* Owner, AActor* Target, const FVector& Velocity);
	void StopTick(UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FMoveTick& Tick);
	void TearDownRun();
	/** Runs the unit for 30 frames, hands the client Case's server state for it, ticks once and measures. False, with an error, when the worlds or the state could not be made. */
	bool RunState(const UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FCase& Case, UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FOutcome& OutOutcome);
	/** A unit on its path gets a payload copy, then a replicated transform no payload carries, OffsetCm above its path, which lands in the capture of another object's later payload; ticks once and measures how far the unit ends from its path plus the offset. bLate: the transform arrives after that payload, not before it. */
	bool RunOlderTransform(bool bLate, double OffsetCm, double& OutErrorCm);
END_DEFINE_SPEC(FCadenceAlignmentFromClientStateMechanicsSpec)

AActor* FCadenceAlignmentFromClientStateMechanicsSpec::SpawnTracked(UWorld* World, UCadenceStateCacheSubsystem& StateCache)
{
	AActor* Actor = World->SpawnActor<AActor>();
	USceneComponent* Root = Actor ? NewObject<USceneComponent>(Actor, TEXT("Root")) : nullptr;
	if (Root == nullptr)
	{
		return nullptr;
	}
	Actor->SetRootComponent(Root);
	Root->RegisterComponent();
	return (StateCache.RegisterActorSource(Actor) != INDEX_NONE) ? Actor : nullptr;
}

void FCadenceAlignmentFromClientStateMechanicsSpec::StartTick(UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FMoveTick& Tick, AActor* Owner, AActor* Target, const FVector& Velocity)
{
	using namespace UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec;
	Tick.Owner = Owner;
	Tick.Target = Target;
	Tick.Velocity = Velocity;
	Tick.NumResimulatedRuns = 0;
	Tick.Cadence = ClientCadence;
	Tick.bCanEverTick = true;
	Tick.bStartWithTickEnabled = true;
	Tick.RegisterTickFunction(Target->GetLevel());
	Tick.ResimHandle = ClientCadence->OnPredictedStep().AddRaw(&Tick, &FMoveTick::Step);
}

void FCadenceAlignmentFromClientStateMechanicsSpec::StopTick(UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FMoveTick& Tick)
{
	if (UCadenceSubsystem* Cadence = ClientCadence.Get())
	{
		Cadence->OnPredictedStep().Remove(Tick.ResimHandle);
	}
	if (Tick.IsTickFunctionRegistered())
	{
		Tick.UnRegisterTickFunction();
	}
	Tick.Owner.Reset();
	Tick.Target.Reset();
	Tick.Cadence.Reset();
	Tick.Accelerated.Reset();
	Tick.PerRunStep = FVector::ZeroVector;
}

void FCadenceAlignmentFromClientStateMechanicsSpec::TearDownRun()
{
	StopTick(DriftTick);
	StopTick(DriveTick);
	ClientCadence.Reset();
	Fixture.TearDown();
	Fixture.FrameTimes = UE::Cadence::Tests::FFrameTimes();
}

bool FCadenceAlignmentFromClientStateMechanicsSpec::RunState(const UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FCase& Case, UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec::FOutcome& OutOutcome)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec;

	OutOutcome = FOutcome();
	ON_SCOPE_EXIT{ TearDownRun(); };
	Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
	if (!Fixture.SetUp(*this, FFixtureOptions()))
	{
		return false;
	}
	/** The unit's path below is laid along the physics clock, which the ticks then step by. */
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 1);
	/** The tolerances the skips below are judged by, whatever a fixture pass set. */
	Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("5.0"));
	Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinMovedFraction"), TEXT("0.3"));
	Fixture.CVars.SetString(TEXT("cadence.Resim.SkipSettledWithinCm"), TEXT("0.5"));

	UWorld* ClientWorld = Fixture.ClientContext.World;
	const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
	{
		return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
	}, 300);
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
	ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
	if (!bEngaged || StateCache == nullptr || !ClientCadence.IsValid())
	{
		AddError(TEXT("Cadence didn't engage on the client within 300 ticks"));
		return false;
	}

	/** Client only: the unit, which its own tick drifts, and what drives it along X: its own second tick, or the tick of a manager that never moves. */
	AActor* Unit = SpawnTracked(ClientWorld, *StateCache);
	AActor* Manager = Case.bManager ? SpawnTracked(ClientWorld, *StateCache) : Unit;
	if (Unit == nullptr || Manager == nullptr)
	{
		AddError(TEXT("Couldn't spawn and track the actors on the client"));
		return false;
	}
	StartTick(DriftTick, Unit, Unit, DriftVelocity);
	StartTick(DriveTick, Manager, Unit, DriveVelocity);
	const FVector Velocity = DriftVelocity + DriveVelocity;

	/** Slot N + 1 holds the state frame N ended with. */
	TMap<uint64, FVector> SlotLocations;
	/** A tracked actor is first captured as the frame it is spawned before ends: this one in the capture the state will land in. */
	const int32 LateObjectTick = 30 - Case.SlotsBack - 1;
	for (int32 Index = 0; Index < 30; ++Index)
	{
		if (Case.bLateObject && Index == LateObjectTick && SpawnTracked(ClientWorld, *StateCache) == nullptr)
		{
			AddError(TEXT("Couldn't spawn and track the late actor on the client"));
			return false;
		}
		Fixture.Tick(1);
		SlotLocations.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Unit->GetActorLocation());
	}

	/** The server's state: where the unit's path has it at its instant, moved by the case's offset along X. */
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
	const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1 - static_cast<uint64>(Case.SlotsBack);
	const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Slot);
	const FCadenceFrameMeta* Previous = StateCache->FindFrameMeta(Slot - 1);
	const FVector* SlotLocation = SlotLocations.Find(Slot);
	const FVector* PreviousLocation = SlotLocations.Find(Slot - 1);
	if (StepSeconds <= 0.0 || Meta == nullptr || Previous == nullptr || SlotLocation == nullptr || PreviousLocation == nullptr || Meta->ServerStamp == INDEX_NONE || Previous->ServerStamp == INDEX_NONE)
	{
		AddError(FString::Printf(TEXT("No stamped client slots at %llu and the one before"), static_cast<unsigned long long>(Slot)));
		return false;
	}
	const double PreviousInstant = static_cast<double>(Previous->ServerStamp) + Previous->CarrySeconds / StepSeconds;
	const double SlotInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
	const double Instant = SlotInstant - Case.FractionBack * (SlotInstant - PreviousInstant);
	const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Instant), Instant - FMath::FloorToDouble(Instant));
	int64 ServerStep = 0;
	double ServerFraction = 0.0;
	UCadenceSubsystem::DecodeStamp(Encoded, ServerStep, ServerFraction);
	uint64 Mapped = 0;
	if (!StateCache->MapServerFrameToLocal(Encoded, Mapped) || Mapped != Slot)
	{
		AddError(FString::Printf(TEXT("Server frame %lld maps to slot %llu, not %llu"), Encoded, static_cast<unsigned long long>(Mapped), static_cast<unsigned long long>(Slot)));
		return false;
	}
	const double LeadSeconds = (SlotInstant - (static_cast<double>(ServerStep) + ServerFraction)) * StepSeconds;
	const FVector Offset = FVector(Case.OffsetCm, 0.0, 0.0) + DriveVelocity * (Case.OffsetGapMoves * LeadSeconds);
	/** With input that arrived late the server's unit has been driven faster since the capture before the state's. */
	const double SecondsSincePrevious = (SlotInstant - PreviousInstant) * StepSeconds - LeadSeconds;
	const FVector ServerLocation = *SlotLocation - Velocity * LeadSeconds + Offset + DriveVelocity * ((Case.LateDriveScale - 1.0) * SecondsSincePrevious);

	const UCadenceSubsystem::FCadenceDriverStats StatsBefore = ClientCadence->GetDriverStats();
	const FVector Before = Unit->GetActorLocation();
	DriftTick.NumResimulatedRuns = 0;
	DriveTick.NumResimulatedRuns = 0;
	/** The late input is known from here on: a resim and the next frame run on it. */
	DriveTick.Velocity = DriveVelocity * Case.LateDriveScale;
	if (!StateCache->TryConsumeAuthoritativeState(Unit, static_cast<int32>(Encoded), ServerLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr))
	{
		AddError(TEXT("The client's state cache did not take the server state"));
		return false;
	}
	Fixture.Tick(1);

	const UCadenceSubsystem::FCadenceDriverStats StatsAfter = ClientCadence->GetDriverStats();
	/** The frame's own move is what its forward tick stepped by. With input that arrived late the unit belongs where the server's drive since the capture before the state's has it. */
	const double SecondsToHead = FVector::Dist(Before, *PreviousLocation) / Velocity.Size();
	const FVector Expected = (Case.LateDriveScale != 1.0)
		? *PreviousLocation + (DriftVelocity + DriveVelocity * Case.LateDriveScale) * (SecondsToHead + DriftTick.LastForwardSeconds) + Offset
		: Before + Velocity * DriftTick.LastForwardSeconds + Offset;
	OutOutcome.ErrorCm = FVector::Dist(Unit->GetActorLocation(), Expected);
	OutOutcome.NumResimulatedRuns = DriftTick.NumResimulatedRuns + DriveTick.NumResimulatedRuns;
	OutOutcome.NumFromClientStateResims = StatsAfter.TotalFromClientStateResims - StatsBefore.TotalFromClientStateResims;
	OutOutcome.NumFrameParts = StatsAfter.TotalFromClientStateParts - StatsBefore.TotalFromClientStateParts;
	OutOutcome.NumSkipped = StatsAfter.TotalSkippedGameThreadResims - StatsBefore.TotalSkippedGameThreadResims;
	OutOutcome.NumResimulatedFrames = StatsAfter.TotalGTResimFrames - StatsBefore.TotalGTResimFrames;
	OutOutcome.NumAborted = StatsAfter.TotalAbortedGameThreadResims - StatsBefore.TotalAbortedGameThreadResims;
	OutOutcome.NumWithoutCaptureBefore = StatsAfter.TotalFromClientStateResimsWithoutCaptureBefore - StatsBefore.TotalFromClientStateResimsWithoutCaptureBefore;
	AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|manager=%d|slotsBack=%d|fractionBack=%.2f|offset=%.1f|lateDrive=%.1f|lateObject=%d|noCaptureBefore=%llu|error=%.3f|replayedRuns=%d|fromClientStateResims=%llu|parts=%llu|skipped=%llu|replayedFrames=%llu|aborted=%llu|gapMs=%.2f"),
		Case.bManager ? 1 : 0, Case.SlotsBack, Case.FractionBack, Offset.X, Case.LateDriveScale, Case.bLateObject ? 1 : 0, static_cast<unsigned long long>(OutOutcome.NumWithoutCaptureBefore), OutOutcome.ErrorCm, OutOutcome.NumResimulatedRuns,
		static_cast<unsigned long long>(OutOutcome.NumFromClientStateResims), static_cast<unsigned long long>(OutOutcome.NumFrameParts), static_cast<unsigned long long>(OutOutcome.NumSkipped), static_cast<unsigned long long>(OutOutcome.NumResimulatedFrames),
		static_cast<unsigned long long>(OutOutcome.NumAborted), LeadSeconds * 1000.0));
	return true;
}

bool FCadenceAlignmentFromClientStateMechanicsSpec::RunOlderTransform(bool bLate, double OffsetCm, double& OutErrorCm)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec;

	OutErrorCm = 0.0;
	ON_SCOPE_EXIT{ TearDownRun(); };
	Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
	if (!Fixture.SetUp(*this, FFixtureOptions()))
	{
		return false;
	}
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 1);
	Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("5.0"));
	Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinMovedFraction"), TEXT("0.3"));
	Fixture.CVars.SetString(TEXT("cadence.Resim.SkipSettledWithinCm"), TEXT("0.5"));

	UWorld* ClientWorld = Fixture.ClientContext.World;
	const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
	{
		return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
	}, 300);
	UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
	ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
	if (!bEngaged || StateCache == nullptr || !ClientCadence.IsValid())
	{
		AddError(TEXT("Cadence didn't engage on the client within 300 ticks"));
		return false;
	}
	AActor* Unit = SpawnTracked(ClientWorld, *StateCache);
	AActor* Other = SpawnTracked(ClientWorld, *StateCache);
	if (Unit == nullptr || Other == nullptr)
	{
		AddError(TEXT("Couldn't spawn and track the actors on the client"));
		return false;
	}
	StartTick(DriftTick, Unit, Unit, DriftVelocity);
	StartTick(DriveTick, Unit, Unit, DriveVelocity);
	const FVector Velocity = DriftVelocity + DriveVelocity;
	TMap<uint64, FVector> SlotLocations;
	for (int32 Index = 0; Index < 30; ++Index)
	{
		Fixture.Tick(1);
		SlotLocations.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Unit->GetActorLocation());
	}

	/** Where the unit's path has it halfway into the frame that ends in the capture SlotsBack behind the newest, and the stamp of that instant. */
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
	const uint64 HeadSlot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1;
	auto StateAt = [StateCache, &SlotLocations, &Velocity, StepSeconds, HeadSlot](int32 SlotsBack, uint64& OutSlot, int32& OutServerFrame, FVector& OutLocation)
	{
		OutSlot = HeadSlot - static_cast<uint64>(SlotsBack);
		const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(OutSlot);
		const FCadenceFrameMeta* Previous = StateCache->FindFrameMeta(OutSlot - 1);
		const FVector* SlotLocation = SlotLocations.Find(OutSlot);
		if (StepSeconds <= 0.0 || Meta == nullptr || Previous == nullptr || SlotLocation == nullptr || Meta->ServerStamp == INDEX_NONE || Previous->ServerStamp == INDEX_NONE)
		{
			return false;
		}
		const double PreviousInstant = static_cast<double>(Previous->ServerStamp) + Previous->CarrySeconds / StepSeconds;
		const double SlotInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
		const double Instant = SlotInstant - 0.5 * (SlotInstant - PreviousInstant);
		const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Instant), Instant - FMath::FloorToDouble(Instant));
		int64 ServerStep = 0;
		double ServerFraction = 0.0;
		UCadenceSubsystem::DecodeStamp(Encoded, ServerStep, ServerFraction);
		OutServerFrame = static_cast<int32>(Encoded);
		OutLocation = *SlotLocation - Velocity * ((SlotInstant - (static_cast<double>(ServerStep) + ServerFraction)) * StepSeconds);
		uint64 Mapped = 0;
		return StateCache->MapServerFrameToLocal(Encoded, Mapped) && Mapped == OutSlot;
	};
	uint64 PayloadSlot = 0;
	uint64 TransformSlot = 0;
	uint64 LaterSlot = 0;
	int32 PayloadServer = 0;
	int32 TransformServer = 0;
	int32 LaterServer = 0;
	FVector PayloadLocation;
	FVector TransformLocation;
	FVector LaterLocation;
	if (!StateAt(8, PayloadSlot, PayloadServer, PayloadLocation) || !StateAt(6, TransformSlot, TransformServer, TransformLocation) || !StateAt(3, LaterSlot, LaterServer, LaterLocation))
	{
		AddError(TEXT("No stamped client captures eight, six and three frames back"));
		return false;
	}

	/** A payload copy on the unit's path: its state arrives along the payload from here, and the stream stands at that frame. Its own resim is left out. */
	StateCache->TryConsumeAuthoritativeState(Unit, PayloadServer, PayloadLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
	TArray<FCadenceGTResimTarget> LeftOut;
	StateCache->TakePendingGTResims(LeftOut);
	/** The replicated transform two frames on, which no payload carries, and another object's payload three frames past it: whichever comes first, the transform lands in that payload's capture under its own stamp. */
	const FVector Offset(0.0, 0.0, OffsetCm);
	bool bTaken = true;
	if (bLate)
	{
		StateCache->TryConsumeAuthoritativeState(Other, LaterServer, Other->GetActorLocation(), FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
	}
	bTaken = StateCache->TryConsumeAuthoritativeState(Unit, TransformServer, TransformLocation + Offset, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
	if (!bLate)
	{
		StateCache->TryConsumeAuthoritativeState(Other, LaterServer, Other->GetActorLocation(), FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
	}
	if (!bTaken)
	{
		AddError(TEXT("The client's state cache did not take the replicated transform"));
		return false;
	}

	const UCadenceSubsystem::FCadenceDriverStats StatsBefore = ClientCadence->GetDriverStats();
	const FVector Before = Unit->GetActorLocation();
	Fixture.Tick(1);
	const UCadenceSubsystem::FCadenceDriverStats StatsAfter = ClientCadence->GetDriverStats();
	FCadenceAuthoritativeSlot LandedSlot;
	if (!StateCache->ReadAuthoritativeSlot(Unit, LaterSlot, LandedSlot) || !LandedSlot.bSummaryAuthoritative || LandedSlot.AuthoritativeStamp != static_cast<int64>(TransformServer))
	{
		AddError(FString::Printf(TEXT("The transform did not land in the later payload's capture %llu under its own stamp %d"), static_cast<unsigned long long>(LaterSlot), TransformServer));
		return false;
	}
	OutErrorCm = FVector::Dist(Unit->GetActorLocation(), Before + Velocity * DriftTick.LastForwardSeconds + Offset);
	AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|older transform in a payload's capture|late=%d|offset=%.1f|error=%.3f|fromClientStateResims=%llu|noCaptureBefore=%llu|skipped=%llu|replayedFrames=%llu|capturesBefore=%llu"),
		bLate ? 1 : 0, OffsetCm, OutErrorCm,
		static_cast<unsigned long long>(StatsAfter.TotalFromClientStateResims - StatsBefore.TotalFromClientStateResims),
		static_cast<unsigned long long>(StatsAfter.TotalFromClientStateResimsWithoutCaptureBefore - StatsBefore.TotalFromClientStateResimsWithoutCaptureBefore),
		static_cast<unsigned long long>(StatsAfter.TotalSkippedGameThreadResims - StatsBefore.TotalSkippedGameThreadResims),
		static_cast<unsigned long long>(StatsAfter.TotalGTResimFrames - StatsBefore.TotalGTResimFrames),
		static_cast<unsigned long long>(LaterSlot - TransformSlot)));
	return true;
}

void FCadenceAlignmentFromClientStateMechanicsSpec::Define()
{
	using namespace UE::Cadence::Tests::Private::AlignmentFromClientStateMechanicsSpec;

	AfterEach([this]()
	{
		TearDownRun();
	});

	/** One frame's motion at these speeds is 7 to 15 cm: half a centimetre tells a state taken at its own instant from one taken a part of a frame off. */
	static constexpr double OnPathCm = 0.5;

	/** A unit that moves itself, its state halfway between two captures the client is a few frames past; and one a manager moves, its state near the earlier of the two, so the gap to its capture is most of a frame. */
	const FCase SelfMoved;
	FCase Managed;
	Managed.bManager = true;
	Managed.FractionBack = 0.9;

	It("a state on the client's path is skipped with nothing rewound and no handler run", [this, SelfMoved]()
	{
		FOutcome FromClientState;
		if (!RunState(SelfMoved, FromClientState))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("The unit stays on its path under the FromClientState alignment (%.3f cm off)"), FromClientState.ErrorCm), FromClientState.ErrorCm < OnPathCm);
		TestEqual(TEXT("Resims skipped under the FromClientState alignment"), FromClientState.NumSkipped, static_cast<uint64>(1));
		TestEqual(TEXT("Handler runs under the FromClientState alignment beyond the forward frame's"), FromClientState.NumResimulatedRuns, 0);
		TestEqual(TEXT("Frames resimulated under the FromClientState alignment"), FromClientState.NumResimulatedFrames, static_cast<uint64>(0));
	});

	It("a state off the client's path takes its place at the server's instant and the unit goes on from it", [this, SelfMoved]()
	{
		FOutcome FromClientState;
		if (!RunState(WithOffsetCm(SelfMoved, 20.0), FromClientState))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("Under the FromClientState alignment the unit ends the state's offset from its path (%.3f cm off that)"), FromClientState.ErrorCm), FromClientState.ErrorCm < OnPathCm);
		TestEqual(TEXT("FromClientState resims"), FromClientState.NumFromClientStateResims, static_cast<uint64>(1));
		TestEqual(TEXT("Parts the frame the state was received in ran beyond its first"), FromClientState.NumFrameParts, static_cast<uint64>(1));
	});

	It("a state on the path of a unit a manager moves is left alone", [this, Managed]()
	{
		FOutcome FromClientState;
		if (!RunState(Managed, FromClientState))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("The unit stays on its path under the FromClientState alignment (%.3f cm off)"), FromClientState.ErrorCm), FromClientState.ErrorCm < OnPathCm);
		TestEqual(TEXT("Resims skipped under the FromClientState alignment"), FromClientState.NumSkipped, static_cast<uint64>(1));
		TestEqual(TEXT("Handler runs under the FromClientState alignment beyond the forward frame's"), FromClientState.NumResimulatedRuns, 0);
	});

	It("a state off the path of a unit a manager moves takes its place with the manager's move in it", [this, Managed]()
	{
		FOutcome FromClientState;
		if (!RunState(WithOffsetCm(Managed, 20.0), FromClientState))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("Under the FromClientState alignment the unit ends the state's offset from its path (%.3f cm off that)"), FromClientState.ErrorCm), FromClientState.ErrorCm < OnPathCm);
		TestEqual(TEXT("FromClientState resims"), FromClientState.NumFromClientStateResims, static_cast<uint64>(1));
	});

	It("a managed unit behind the server by its manager's move over the gap is corrected by the resim's own judge", [this, Managed]()
	{
		/** A state aligned by the unit's handler alone is short by the manager's move over the gap, so a unit behind by exactly that looks as predicted there: the resim's own parts run the manager too. */
		FCase Behind = Managed;
		Behind.OffsetGapMoves = 1.0;
		FOutcome Outcome;
		if (!RunState(Behind, Outcome))
		{
			return;
		}
		TestEqual(TEXT("FromClientState resims"), Outcome.NumFromClientStateResims, static_cast<uint64>(1));
		TestTrue(FString::Printf(TEXT("The resim puts the unit where the server has it (%.3f cm off)"), Outcome.ErrorCm), Outcome.ErrorCm < OnPathCm);
	});

	It("input that arrived after the frames first ran is resimulated", [this, SelfMoved]()
	{
		/** The server drove the unit three times as fast from the capture before the state's on. Re-run with that input the frame meets the server's state at its instant, while the frames since still stand as first run. */
		FCase LateInput = SelfMoved;
		LateInput.FractionBack = 0.1;
		LateInput.LateDriveScale = 3.0;
		FOutcome Outcome;
		if (!RunState(LateInput, Outcome))
		{
			return;
		}
		TestEqual(TEXT("Resims skipped"), Outcome.NumSkipped, static_cast<uint64>(0));
		TestTrue(FString::Printf(TEXT("The resim puts the unit where the server's drive has it (%.3f cm off)"), Outcome.ErrorCm), Outcome.ErrorCm < OnPathCm);
	});

	It("a state without a velocity leaves the velocity the resim has at the server's instant", [this]()
	{
		/** A body that accelerates gets a position-only state between two captures: the step run in parts applies the position at the server's instant and must leave the velocity as the resim has it there, not as the capture after it predicted it. */
		using namespace UE::Cadence::Tests;
		ON_SCOPE_EXIT{ TearDownRun(); };
		Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
		if (!Fixture.SetUp(*this, FFixtureOptions()))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 1);
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("5.0"));
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
		}, 300);
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
		if (!TestTrue(TEXT("Cadence engaged on the client within 300 ticks"), bEngaged && StateCache != nullptr && ClientCadence.IsValid()) || StateCache == nullptr)
		{
			return;
		}
		AActor* Unit = ClientWorld->SpawnActor<AActor>();
		USceneComponent* Root = (Unit != nullptr) ? NewObject<USceneComponent>(Unit, TEXT("Root")) : nullptr;
		if (!TestNotNull(TEXT("An actor on the client"), Root) || Unit == nullptr || Root == nullptr)
		{
			return;
		}
		Unit->SetRootComponent(Root);
		Root->RegisterComponent();
		const TSharedRef<FVelocitySource> Source = MakeShared<FVelocitySource>(Unit);
		if (!TestTrue(TEXT("The actor is tracked through a source that holds its velocity"), StateCache->RegisterSource(Source, Unit) != INDEX_NONE))
		{
			return;
		}
		DriftTick.Accelerated = Source;
		DriftTick.Acceleration = FVector(600.0, 0.0, 0.0);
		StartTick(DriftTick, Unit, Unit, FVector::ZeroVector);
		TMap<uint64, FVector> UnitAtSlot;
		for (int32 Index = 0; Index < 30; ++Index)
		{
			Fixture.Tick(1);
			UnitAtSlot.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Unit->GetActorLocation());
		}
		/** The server's state: the unit's position halfway between two captures, 50 cm off its path, and no velocity. */
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1 - 5;
		const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Slot);
		const FCadenceFrameMeta* Previous = StateCache->FindFrameMeta(Slot - 1);
		if (!TestTrue(TEXT("Stamped client captures five and six frames back"), StepSeconds > 0.0 && Meta != nullptr && Previous != nullptr && Meta->ServerStamp != INDEX_NONE && Previous->ServerStamp != INDEX_NONE && UnitAtSlot.Contains(Slot) && UnitAtSlot.Contains(Slot - 1)) || Meta == nullptr || Previous == nullptr)
		{
			return;
		}
		const double PreviousInstant = static_cast<double>(Previous->ServerStamp) + Previous->CarrySeconds / StepSeconds;
		const double SlotInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
		const double Instant = SlotInstant - 0.5 * (SlotInstant - PreviousInstant);
		const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Instant), Instant - FMath::FloorToDouble(Instant));
		uint64 Mapped = 0;
		if (!TestTrue(TEXT("The server's instant maps onto the later of the two captures"), StateCache->MapServerFrameToLocal(Encoded, Mapped) && Mapped == Slot))
		{
			return;
		}
		const double GapSeconds = 0.5 * (SlotInstant - PreviousInstant) * StepSeconds;
		const FVector ServerLocation = (UnitAtSlot[Slot - 1] + UnitAtSlot[Slot]) * 0.5 + FVector(0.0, 50.0, 0.0);
		const UCadenceSubsystem::FCadenceDriverStats StatsBefore = ClientCadence->GetDriverStats();
		const FVector VelocityBefore = Source->Velocity;
		if (!TestTrue(TEXT("The state cache takes the position-only state"), StateCache->TryConsumeAuthoritativeState(Unit, static_cast<int32>(Encoded), ServerLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr)))
		{
			return;
		}
		Fixture.Tick(1);
		const uint64 NumFromClientStateResims = ClientCadence->GetDriverStats().TotalFromClientStateResims - StatsBefore.TotalFromClientStateResims;
		const double VelocityErrorCmPerS = FVector::Dist(Source->Velocity, VelocityBefore + DriftTick.Acceleration * DriftTick.LastForwardSeconds);
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|velocity not sent|fromClientStateResims=%llu|velocityError=%.3f|gapMs=%.2f|captureVelocityAhead=%.3f"), static_cast<unsigned long long>(NumFromClientStateResims), VelocityErrorCmPerS, GapSeconds * 1000.0, DriftTick.Acceleration.Size() * GapSeconds));
		TestTrue(TEXT("A FromClientState resim ran for the state"), NumFromClientStateResims > 0);
		TestTrue(TEXT("The state lay inside a frame: the resim ran a later part"), ClientCadence->GetDriverStats().TotalFromClientStateParts > StatsBefore.TotalFromClientStateParts);
		TestTrue(FString::Printf(TEXT("The velocity the server did not send is the resim's own at the head (%.3f cm/s off; the capture's velocity applied at the server's instant is %.3f ahead)"), VelocityErrorCmPerS, DriftTick.Acceleration.Size() * GapSeconds), VelocityErrorCmPerS < 0.5);
	});

	It("a state without a velocity after one with a velocity in the same capture leaves the server's velocity", [this]()
	{
		/** A body that accelerates gets a position-only state between two captures: the step run in parts applies the position at the server's instant and must leave the velocity as the resim has it there, not as the capture after it predicted it. */
		using namespace UE::Cadence::Tests;
		ON_SCOPE_EXIT{ TearDownRun(); };
		Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
		if (!Fixture.SetUp(*this, FFixtureOptions()))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 1);
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("5.0"));
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
		}, 300);
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
		if (!TestTrue(TEXT("Cadence engaged on the client within 300 ticks"), bEngaged && StateCache != nullptr && ClientCadence.IsValid()) || StateCache == nullptr)
		{
			return;
		}
		AActor* Unit = ClientWorld->SpawnActor<AActor>();
		USceneComponent* Root = (Unit != nullptr) ? NewObject<USceneComponent>(Unit, TEXT("Root")) : nullptr;
		if (!TestNotNull(TEXT("An actor on the client"), Root) || Unit == nullptr || Root == nullptr)
		{
			return;
		}
		Unit->SetRootComponent(Root);
		Root->RegisterComponent();
		const TSharedRef<FVelocitySource> Source = MakeShared<FVelocitySource>(Unit);
		if (!TestTrue(TEXT("The actor is tracked through a source that holds its velocity"), StateCache->RegisterSource(Source, Unit) != INDEX_NONE))
		{
			return;
		}
		DriftTick.Accelerated = Source;
		DriftTick.Acceleration = FVector(600.0, 0.0, 0.0);
		StartTick(DriftTick, Unit, Unit, FVector::ZeroVector);
		TMap<uint64, FVector> UnitAtSlot;
		for (int32 Index = 0; Index < 30; ++Index)
		{
			Fixture.Tick(1);
			UnitAtSlot.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Unit->GetActorLocation());
		}
		/** The server's state: the unit's position halfway between two captures, 50 cm off its path, and no velocity. */
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1 - 5;
		const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Slot);
		const FCadenceFrameMeta* Previous = StateCache->FindFrameMeta(Slot - 1);
		if (!TestTrue(TEXT("Stamped client captures five and six frames back"), StepSeconds > 0.0 && Meta != nullptr && Previous != nullptr && Meta->ServerStamp != INDEX_NONE && Previous->ServerStamp != INDEX_NONE && UnitAtSlot.Contains(Slot) && UnitAtSlot.Contains(Slot - 1)) || Meta == nullptr || Previous == nullptr)
		{
			return;
		}
		const double PreviousInstant = static_cast<double>(Previous->ServerStamp) + Previous->CarrySeconds / StepSeconds;
		const double SlotInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
		const double Instant = SlotInstant - 0.5 * (SlotInstant - PreviousInstant);
		const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Instant), Instant - FMath::FloorToDouble(Instant));
		uint64 Mapped = 0;
		if (!TestTrue(TEXT("The server's instant maps onto the later of the two captures"), StateCache->MapServerFrameToLocal(Encoded, Mapped) && Mapped == Slot))
		{
			return;
		}
		const double GapSeconds = 0.5 * (SlotInstant - PreviousInstant) * StepSeconds;
		const FVector ServerLocation = (UnitAtSlot[Slot - 1] + UnitAtSlot[Slot]) * 0.5 + FVector(0.0, 50.0, 0.0);
		const UCadenceSubsystem::FCadenceDriverStats StatsBefore = ClientCadence->GetDriverStats();
		/** First a state that carries a velocity far from the unit's own, a quarter into the frame; the position-only state after it lands in the same capture. */
		const FVector ServerVelocity(5000.0, 0.0, 0.0);
		const double EarlierInstant = SlotInstant - 0.75 * (SlotInstant - PreviousInstant);
		const int64 EarlierEncoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(EarlierInstant), EarlierInstant - FMath::FloorToDouble(EarlierInstant));
		uint64 EarlierMapped = 0;
		if (!TestTrue(TEXT("The state cache takes a state with a velocity in the same capture"), StateCache->MapServerFrameToLocal(EarlierEncoded, EarlierMapped) && EarlierMapped == Slot
			&& StateCache->TryConsumeAuthoritativeState(Unit, static_cast<int32>(EarlierEncoded), ServerLocation, FQuat::Identity, nullptr, &ServerVelocity, nullptr, nullptr)))
		{
			return;
		}
		if (!TestTrue(TEXT("The state cache takes the position-only state"), StateCache->TryConsumeAuthoritativeState(Unit, static_cast<int32>(Encoded), ServerLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr)))
		{
			return;
		}
		Fixture.Tick(1);
		const uint64 NumFromClientStateResims = ClientCadence->GetDriverStats().TotalFromClientStateResims - StatsBefore.TotalFromClientStateResims;
		const double VelocityErrorCmPerS = FVector::Dist(Source->Velocity, ServerVelocity);
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|velocity sent by the earlier state|fromClientStateResims=%llu|velocityError=%.3f|gapMs=%.2f|captureVelocityAhead=%.3f"), static_cast<unsigned long long>(NumFromClientStateResims), VelocityErrorCmPerS, GapSeconds * 1000.0, DriftTick.Acceleration.Size() * GapSeconds));
		TestTrue(TEXT("A FromClientState resim ran for the state"), NumFromClientStateResims > 0);
		TestTrue(TEXT("The state lay inside a frame: the resim ran a later part"), ClientCadence->GetDriverStats().TotalFromClientStateParts > StatsBefore.TotalFromClientStateParts);
		TestTrue(FString::Printf(TEXT("The unit goes on from the velocity the earlier state brought (%.3f cm/s from it at the head, the acceleration since included)"), VelocityErrorCmPerS), VelocityErrorCmPerS < 400.0);
	});

	It("a state without a velocity that lands in a stale capture after one with a velocity leaves the velocity to the resim", [this]()
	{
		/** A state merged into a stale capture is written over the fresh capture before it, which never held the earlier state's velocity: the velocity is then not one the server carried, and the step run in parts leaves it as the resim has it. */
		using namespace UE::Cadence::Tests;
		ON_SCOPE_EXIT{ TearDownRun(); };
		Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
		if (!Fixture.SetUp(*this, FFixtureOptions()))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 1);
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("5.0"));
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
		}, 300);
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
		if (!TestTrue(TEXT("Cadence engaged on the client within 300 ticks"), bEngaged && StateCache != nullptr && ClientCadence.IsValid()) || StateCache == nullptr)
		{
			return;
		}
		AActor* Unit = ClientWorld->SpawnActor<AActor>();
		USceneComponent* Root = (Unit != nullptr) ? NewObject<USceneComponent>(Unit, TEXT("Root")) : nullptr;
		if (!TestNotNull(TEXT("An actor on the client"), Root) || Unit == nullptr || Root == nullptr)
		{
			return;
		}
		Unit->SetRootComponent(Root);
		Root->RegisterComponent();
		const TSharedRef<FVelocitySource> Source = MakeShared<FVelocitySource>(Unit);
		if (!TestTrue(TEXT("The actor is tracked through a source that holds its velocity"), StateCache->RegisterSource(Source, Unit) != INDEX_NONE))
		{
			return;
		}
		DriftTick.Accelerated = Source;
		DriftTick.Acceleration = FVector(60000.0, 0.0, 0.0);
		StartTick(DriftTick, Unit, Unit, FVector::ZeroVector);
		TMap<uint64, FVector> UnitAtSlot;
		for (int32 Index = 0; Index < 30; ++Index)
		{
			Fixture.Tick(1);
			UnitAtSlot.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Unit->GetActorLocation());
		}
		/** The server's state: the unit's position halfway between two captures, 50 cm off its path, and no velocity. */
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1 - 5;
		const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Slot);
		const FCadenceFrameMeta* Previous = StateCache->FindFrameMeta(Slot - 1);
		if (!TestTrue(TEXT("Stamped client captures five and six frames back"), StepSeconds > 0.0 && Meta != nullptr && Previous != nullptr && Meta->ServerStamp != INDEX_NONE && Previous->ServerStamp != INDEX_NONE && UnitAtSlot.Contains(Slot) && UnitAtSlot.Contains(Slot - 1)) || Meta == nullptr || Previous == nullptr)
		{
			return;
		}
		const double PreviousInstant = static_cast<double>(Previous->ServerStamp) + Previous->CarrySeconds / StepSeconds;
		const double SlotInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
		const double Instant = SlotInstant - 0.5 * (SlotInstant - PreviousInstant);
		const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Instant), Instant - FMath::FloorToDouble(Instant));
		uint64 Mapped = 0;
		if (!TestTrue(TEXT("The server's instant maps onto the later of the two captures"), StateCache->MapServerFrameToLocal(Encoded, Mapped) && Mapped == Slot))
		{
			return;
		}
		const double GapSeconds = 0.5 * (SlotInstant - PreviousInstant) * StepSeconds;
		const FVector ServerLocation = (UnitAtSlot[Slot - 1] + UnitAtSlot[Slot]) * 0.5 + FVector(0.0, 50.0, 0.0);
		const UCadenceSubsystem::FCadenceDriverStats StatsBefore = ClientCadence->GetDriverStats();
		/** First a state that carries a velocity far from the unit's own, a quarter into the frame; the position-only state after it lands in the same capture. */
		const FVector ServerVelocity(5000.0, 0.0, 0.0);
		const double EarlierInstant = SlotInstant - 0.75 * (SlotInstant - PreviousInstant);
		const int64 EarlierEncoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(EarlierInstant), EarlierInstant - FMath::FloorToDouble(EarlierInstant));
		uint64 EarlierMapped = 0;
		if (!TestTrue(TEXT("The state cache takes a state with a velocity in the same capture"), StateCache->MapServerFrameToLocal(EarlierEncoded, EarlierMapped) && EarlierMapped == Slot
			&& StateCache->TryConsumeAuthoritativeState(Unit, static_cast<int32>(EarlierEncoded), ServerLocation, FQuat::Identity, nullptr, &ServerVelocity, nullptr, nullptr)))
		{
			return;
		}
		/** A coalesced resim that stepped over the capture leaves it stale. */
		StateCache->MarkCapturesStale(Slot, Slot);
		if (!TestTrue(TEXT("The state cache takes the position-only state"), StateCache->TryConsumeAuthoritativeState(Unit, static_cast<int32>(Encoded), ServerLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr)))
		{
			return;
		}
		const FVector VelocityBefore = Source->Velocity;
		Fixture.Tick(1);
		const uint64 NumFromClientStateResims = ClientCadence->GetDriverStats().TotalFromClientStateResims - StatsBefore.TotalFromClientStateResims;
		/** The resim reproduces the unit's own velocity: one frame's acceleration on from before the state, not the capture before's velocity taken for the server's. */
		const FVector Gained = Source->Velocity - VelocityBefore;
		const FVector Expected = DriftTick.Acceleration * static_cast<double>(ClientWorld->GetDeltaSeconds());
		const double VelocityErrorCmPerS = FVector::Dist(Gained, Expected);
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|velocity of a state merged into a stale capture|fromClientStateResims=%llu|velocityError=%.3f|frameGain=%.3f"), static_cast<unsigned long long>(NumFromClientStateResims), VelocityErrorCmPerS, Expected.Size()));
		TestTrue(TEXT("A FromClientState resim ran for the state"), NumFromClientStateResims > 0);
		TestTrue(FString::Printf(TEXT("The unit keeps the velocity the resim gave it (%.3f cm/s from one frame's acceleration)"), VelocityErrorCmPerS), VelocityErrorCmPerS < 50.0);
	});

	It("the steps of one capture take a received state once whatever each of them knows of its span", [this]()
	{
		/** Captures a step apart hold more than one frame: the steps of a resim through such a capture are asked for its states one by one, the first of them without a span (a frame recorded before the tick offset was known). */
		using namespace UE::Cadence::Tests;
		ON_SCOPE_EXIT{ TearDownRun(); };
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.CacheFractionsPerFixedStep"), 1);
		Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableFast);
		if (!Fixture.SetUp(*this, FFixtureOptions()))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 1);
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
		}, 300);
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
		if (!TestTrue(TEXT("Cadence engaged on the client within 300 ticks"), bEngaged && StateCache != nullptr && ClientCadence.IsValid()) || StateCache == nullptr)
		{
			return;
		}
		AActor* Unit = SpawnTracked(ClientWorld, *StateCache);
		AActor* Other = SpawnTracked(ClientWorld, *StateCache);
		if (!TestTrue(TEXT("Two tracked actors on the client"), Unit != nullptr && Other != nullptr) || Unit == nullptr || Other == nullptr)
		{
			return;
		}
		StartTick(DriftTick, Unit, Unit, DriftVelocity);
		StartTick(DriveTick, Other, Other, DriveVelocity);
		Fixture.Tick(30);
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		const auto InstantOf = [StateCache, StepSeconds](uint64 Frame, double& OutInstant)
		{
			const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Frame);
			if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || StepSeconds <= 0.0)
			{
				return false;
			}
			OutInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
			return true;
		};
		const auto EncodeInstant = [](double Instant)
		{
			return UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(Instant), Instant - FMath::FloorToDouble(Instant));
		};
		/** The other actor's state, received inside a frame well back: the capture that holds it and the capture a resim for it starts from. */
		const uint64 LiveSlot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1;
		const auto MidInstantOf = [&InstantOf](uint64 Frame, double& OutInstant)
		{
			double Start = 0.0;
			double End = 0.0;
			if (!InstantOf(Frame, Start) || !InstantOf(Frame + 1, End) || End <= Start)
			{
				return false;
			}
			OutInstant = Start + 0.5 * (End - Start);
			return true;
		};
		double OtherInstant = 0.0;
		uint64 OtherMapped = 0;
		if (!TestTrue(TEXT("The state cache takes the other actor's state 30 frames back"), MidInstantOf(LiveSlot - 30, OtherInstant) && StateCache->MapServerFrameToLocal(EncodeInstant(OtherInstant), OtherMapped)
			&& StateCache->TryConsumeAuthoritativeState(Other, static_cast<int32>(EncodeInstant(OtherInstant)), Other->GetActorLocation(), FQuat::Identity, nullptr, nullptr, nullptr, nullptr)))
		{
			return;
		}
		/** The steps of the capture, one frame each, asked as a resim asks, the first of them with or without its span; the capture is the one the first state handed out names, and the capture before it is where a resim for it starts. */
		uint64 CaptureFrame = TNumericLimits<uint64>::Max();
		const auto CountTaken = [StateCache, &InstantOf, &CaptureFrame, LiveSlot](const AActor* Actor, uint64 FirstFrame, bool bFirstSpanKnown, int32& OutTaken, double& OutAlpha)
		{
			OutTaken = 0;
			TArray<FCadenceLandedState> Landed;
			for (uint64 Frame = FirstFrame; Frame < FMath::Min(CaptureFrame, LiveSlot - 1); ++Frame)
			{
				double Start = 0.0;
				double End = 0.0;
				if (!InstantOf(Frame, Start) || !InstantOf(Frame + 1, End))
				{
					return false;
				}
				const bool bSpanKnown = bFirstSpanKnown || Frame != FirstFrame;
				StateCache->GetLandedStatesForStep(Frame, Frame, bSpanKnown, bSpanKnown ? Start : 0.0, bSpanKnown ? End : 0.0, bSpanKnown ? 4.0 : 0.0, Landed);
				for (const FCadenceLandedState& State : Landed)
				{
					CaptureFrame = FMath::Min(CaptureFrame, State.CaptureFrame);
					if (State.Object.Get() == Actor)
					{
						++OutTaken;
						OutAlpha = State.Alpha;
					}
				}
			}
			return true;
		};
		int32 KnownTaken = 0;
		double KnownAlpha = -1.0;
		const bool bCounted = CountTaken(Other, OtherMapped - 1, true, KnownTaken, KnownAlpha);
		bool bNoCaptureBefore = false;
		const uint64 BeforeFrame = (CaptureFrame != TNumericLimits<uint64>::Max()) ? StateCache->FindFromClientStateResimStartFrame(CaptureFrame, StateCache->GetOldestRestorableFrame(LiveSlot - 1), bNoCaptureBefore) : CaptureFrame;
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|capture found|live=%llu|mapped=%llu|before=%llu|capture=%llu|counted=%d|taken=%d"), static_cast<unsigned long long>(LiveSlot), static_cast<unsigned long long>(OtherMapped), static_cast<unsigned long long>(BeforeFrame), static_cast<unsigned long long>(CaptureFrame), bCounted ? 1 : 0, KnownTaken));
		if (!TestTrue(TEXT("A capture before the state's, more than a frame from it, with stamped frames between"), bCounted && CaptureFrame != TNumericLimits<uint64>::Max() && !bNoCaptureBefore && CaptureFrame >= BeforeFrame + 2))
		{
			return;
		}
		/** The unit's state, received inside the capture's first frame: the step that has no span. */
		double UnitInstant = 0.0;
		int32 UnknownTaken = 0;
		double UnknownAlpha = -1.0;
		if (!TestTrue(TEXT("The state cache takes the unit's state in the capture's first frame"), MidInstantOf(BeforeFrame, UnitInstant)
			&& StateCache->TryConsumeAuthoritativeState(Unit, static_cast<int32>(EncodeInstant(UnitInstant)), Unit->GetActorLocation(), FQuat::Identity, nullptr, nullptr, nullptr, nullptr) && CountTaken(Unit, BeforeFrame, false, UnknownTaken, UnknownAlpha)))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|placed once|framesInCapture=%llu|spansKnown taken=%d alpha=%.3f|firstSpanUnknown taken=%d alpha=%.3f"), static_cast<unsigned long long>(CaptureFrame - BeforeFrame), KnownTaken, KnownAlpha, UnknownTaken, UnknownAlpha));
		TestTrue(FString::Printf(TEXT("With every span known the state is taken once, inside its own step (taken %d, at %.3f of its step)"), KnownTaken, KnownAlpha), KnownTaken == 1 && KnownAlpha > 0.0 && KnownAlpha < 1.0);
		TestTrue(FString::Printf(TEXT("With the first step's span unknown the state is taken once, at the capture's end (taken %d, at %.3f of its step)"), UnknownTaken, UnknownAlpha), UnknownTaken == 1 && UnknownAlpha == 1.0);
	});

	It("a handler that moves a fixed amount per run moves once more in a frame resimulated in parts for another object's state", [this]()
	{
		/** The price of running every handler in each part of a frame run in parts, for a handler that does not integrate the time it is given: the unit gets no state of its own, the other actor gets one inside a frame, and the unit's fixed step per run is counted at the head. */
		using namespace UE::Cadence::Tests;
		static const FVector StepPerRun(0.0, 3.0, 0.0);
		ON_SCOPE_EXIT{ TearDownRun(); };
		Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
		if (!Fixture.SetUp(*this, FFixtureOptions()))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 1);
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("5.0"));
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const bool bEngaged = Fixture.TickUntil([this, ClientWorld]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
		}, 300);
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		ClientCadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
		if (!TestTrue(TEXT("Cadence engaged on the client within 300 ticks"), bEngaged && StateCache != nullptr && ClientCadence.IsValid()) || StateCache == nullptr)
		{
			return;
		}
		AActor* Unit = SpawnTracked(ClientWorld, *StateCache);
		AActor* Other = SpawnTracked(ClientWorld, *StateCache);
		if (!TestTrue(TEXT("Two tracked actors on the client"), Unit != nullptr && Other != nullptr) || Unit == nullptr || Other == nullptr)
		{
			return;
		}
		DriftTick.PerRunStep = StepPerRun;
		StartTick(DriftTick, Unit, Unit, FVector::ZeroVector);
		StartTick(DriveTick, Other, Other, DriveVelocity);
		TMap<uint64, FVector> OtherAtSlot;
		for (int32 Index = 0; Index < 30; ++Index)
		{
			Fixture.Tick(1);
			OtherAtSlot.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Other->GetActorLocation());
		}
		/** The other actor's state, 50 cm off its path, halfway into a frame five back. */
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1 - 5;
		const FCadenceFrameMeta* MetaAt = StateCache->FindFrameMeta(Slot);
		const FCadenceFrameMeta* MetaBefore = StateCache->FindFrameMeta(Slot - 1);
		if (!TestTrue(TEXT("Two stamped captures five and six frames back"), StepSeconds > 0.0 && MetaAt != nullptr && MetaBefore != nullptr && MetaAt->ServerStamp != INDEX_NONE && MetaBefore->ServerStamp != INDEX_NONE && OtherAtSlot.Contains(Slot) && OtherAtSlot.Contains(Slot - 1)) || MetaAt == nullptr || MetaBefore == nullptr)
		{
			return;
		}
		const double InstantAt = static_cast<double>(MetaAt->ServerStamp) + MetaAt->CarrySeconds / StepSeconds;
		const double InstantBefore = static_cast<double>(MetaBefore->ServerStamp) + MetaBefore->CarrySeconds / StepSeconds;
		const double InstantInside = InstantBefore + 0.5 * (InstantAt - InstantBefore);
		const int64 Encoded = UCadenceSubsystem::EncodeStamp(FMath::FloorToInt64(InstantInside), InstantInside - FMath::FloorToDouble(InstantInside));
		uint64 Mapped = 0;
		const FVector OtherServerLocation = (OtherAtSlot[Slot - 1] + OtherAtSlot[Slot]) * 0.5 + FVector(0.0, 0.0, 50.0);
		const UCadenceSubsystem::FCadenceDriverStats StatsBefore = ClientCadence->GetDriverStats();
		const FVector UnitBefore = Unit->GetActorLocation();
		if (!TestTrue(TEXT("The state cache takes the other actor's state inside the frame"), StateCache->MapServerFrameToLocal(Encoded, Mapped) && Mapped == Slot
			&& StateCache->TryConsumeAuthoritativeState(Other, static_cast<int32>(Encoded), OtherServerLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr)))
		{
			return;
		}
		Fixture.Tick(1);
		const UCadenceSubsystem::FCadenceDriverStats StatsAfter = ClientCadence->GetDriverStats();
		/** One forward run in the tick: anything past one step is what the resim's runs added. */
		const double RunAheadCm = (Unit->GetActorLocation() - UnitBefore - StepPerRun).Y;
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEMECH|fixed amount per run|resims=%llu|fromClientStateResims=%llu|laterParts=%llu|runAheadCm=%.3f|stepPerRunCm=%.1f"),
			static_cast<unsigned long long>(StatsAfter.TotalGameThreadResims - StatsBefore.TotalGameThreadResims), static_cast<unsigned long long>(StatsAfter.TotalFromClientStateResims - StatsBefore.TotalFromClientStateResims),
			static_cast<unsigned long long>(StatsAfter.TotalFromClientStateParts - StatsBefore.TotalFromClientStateParts), RunAheadCm, StepPerRun.Y));
		TestTrue(TEXT("A resim ran for the other actor's state"), StatsAfter.TotalGameThreadResims > StatsBefore.TotalGameThreadResims);
		TestTrue(FString::Printf(TEXT("With the FromClientState alignment it ran once more, in the frame's second part (%.3f cm ahead of %.1f per run)"), RunAheadCm, StepPerRun.Y), FMath::Abs(RunAheadCm - StepPerRun.Y) < 0.01);
	});

	It("a state received in the capture another object was first captured in is taken from that capture on", [this, SelfMoved]()
	{
		FCase LateObject = WithOffsetCm(SelfMoved, 20.0);
		LateObject.bLateObject = true;
		FOutcome FromClientState;
		if (!RunState(LateObject, FromClientState))
		{
			return;
		}
		/** The capture before holds nothing of the late actor, so a rewind to it would leave that actor out: the resim starts at the landing capture, after the alignment step, and runs in parts from there. */
		TestEqual(TEXT("FromClientState resims that started at the landing capture"), FromClientState.NumWithoutCaptureBefore, static_cast<uint64>(1));
		TestEqual(TEXT("FromClientState resims"), FromClientState.NumFromClientStateResims, static_cast<uint64>(1));
		TestEqual(TEXT("Resims dropped"), FromClientState.NumAborted, static_cast<uint64>(0));
		TestTrue(FString::Printf(TEXT("The unit ends the state's offset from its path (%.3f cm off that)"), FromClientState.ErrorCm), FromClientState.ErrorCm < OnPathCm);
	});

	It("a replicated transform older than the payload capture it lands in is stepped from its own instant", [this]()
	{
		/** The unit's own state three captures back lands in the capture of a later payload: on the path it leaves the unit where it is, off it the unit ends that far off, and never the frames between the two behind. */
		for (const bool bLate : { false, true })
		{
			for (const double OffsetCm : { 0.0, 30.0 })
			{
				double FromClientStateErrorCm = 0.0;
				if (!RunOlderTransform(bLate, OffsetCm, FromClientStateErrorCm))
				{
					return;
				}
				const TCHAR* Arrival = bLate ? TEXT("after the payload") : TEXT("kept for the payload");
				TestTrue(FString::Printf(TEXT("%s, %.0f cm off the path, FromClientState: the unit ends on its path plus the offset (%.3f cm off that)"), Arrival, OffsetCm, FromClientStateErrorCm), FromClientStateErrorCm < 2.0);
			}
		}
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
