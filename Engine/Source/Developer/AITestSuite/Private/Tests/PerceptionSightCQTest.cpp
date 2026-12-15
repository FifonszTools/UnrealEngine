// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// End-to-end regression gate for sight perception: exercises the real UAIPerceptionSystem in a live,
// physics-backed Game world rather than the isolated AITestSuite mock-sense tests (which tick individual
// components in an inert world). CQTest's FActorTestSpawner stands up an EWorldType::Game world with a
// physics scene, BeginPlay runs, and real frames drive UAIPerceptionSystem::Tick -> UAISense_Sight through
// its query loop and line trace.
//
// Coverage:
//  - Positive value snapshot: an unobstructed, in-range, in-cone target is perceived, and the full stimulus
//    (sensed flag, strength, seen location, receiver location, sense channel) matches the values fixed by
//    the deterministic geometry.
//  - Negative decisions: a target behind the observer (out of cone), beyond the sight radius (out of range),
//    or behind a collision blocker (occluded LoS) is not perceived.
//  - Transition: a target that starts out of view and then moves into view begins to be perceived.
//  - Team change: AAIController::SetGenericTeamId regenerates its listener's sight queries under the new affiliation.

// AITestSuite is PrecompileForTargets.Any, so this file also builds into targets that have no CQTest.
#if WITH_AITESTSUITE_CQTEST

#include "CQTest.h"
#include "Components/ActorTestSpawner.h"

#include "AIController.h"
#include "AISystem.h"
#include "Algo/Count.h"
#include "Components/BoxComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Perception/AIPerceptionComponent.h"
#include "Perception/AIPerceptionSystem.h"
#include "Perception/AIPerceptionTypes.h"
#include "Perception/AISenseConfig_Sight.h"
#include "Perception/AISense_Sight.h"
#include "Perception/PerceptionSightTestTarget.h"
#include "UObject/StrongObjectPtr.h"

// WITH_AUTOMATION_TESTS is defined by Misc/AutomationTest.h, which CQTest.h pulls in, so this test cannot
// be hoisted above the includes.
#if WITH_AUTOMATION_TESTS

namespace
{
	/** RAII guard so an early ASSERT return still restores the global frame counter we bump while ticking. */
	struct FScopedFrameCounter
	{
		FScopedFrameCounter()
			: Cached(GFrameCounter)
		{
		}

		~FScopedFrameCounter()
		{
			GFrameCounter = Cached;
		}

		uint64 Cached;
	};

	/** RAII guard that turns on stale-target forgetting for a test. UAIPerceptionComponent::bForgetStaleActors is
	 *  a private bitfield, ctor-initialized from the UAISystem CDO, so we flip the CDO value before the component
	 *  is constructed (AddSightSense -> NewObject<UAIPerceptionComponent>) and restore it afterwards. */
	struct FScopedForgetStaleActors
	{
		FScopedForgetStaleActors() : Cached(GetMutableDefault<UAISystem>()->bForgetStaleActors)
		{
			GetMutableDefault<UAISystem>()->bForgetStaleActors = true;
		}

		~FScopedForgetStaleActors()
		{
			GetMutableDefault<UAISystem>()->bForgetStaleActors = Cached;
		}

		bool Cached;
	};

	/** Sight queries from ObserverId to TargetId across the in-range, out-of-range and pending lists. */
	int32 CountSightQueries(const UAISense_Sight& Sight, const FPerceptionListenerID ObserverId, const FAISightTarget::FTargetId TargetId)
	{
		int32 Count = 0;
		for (const TArray<FAISightQuery>* Queries : { &Sight.SightQueriesInRange, &Sight.SightQueriesOutOfRange, &Sight.SightQueriesPending })
		{
			Count += int32(Algo::CountIf(*Queries, [ObserverId, TargetId](const FAISightQuery& Query)
			{
				return Query.ObserverId == ObserverId && Query.TargetId == TargetId;
			}));
		}
		return Count;
	}
}

TEST_CLASS(FPerceptionSightCQTest, "System.AI.Perception.Sight")
{
	FActorTestSpawner Spawner;

	/** Tick the world one gameplay frame: advance the sim and bump GFrameCounter so FTickableGameObjects
	 *  (the perception system among them) actually tick. Mirrors FTestWorldWrapper::TickTestWorld. */
	static void TickOneFrame(UWorld& World, float DeltaTime)
	{
		World.Tick(LEVELTICK_All, DeltaTime);
		if (World.HasBegunPlay())
		{
			++GFrameCounter;
		}
	}

	/** Spawn an actor with a scene root at the given transform. A bare AActor has no RootComponent, so
	 *  SpawnActorAt / SetActorLocation are no-ops -- without a root the actor collapses to the origin. */
	AActor& SpawnPositionedActor(const FVector& Location, const FRotator& Rotation)
	{
		AActor& Actor = Spawner.SpawnActorAt<AActor>(FVector::ZeroVector, FRotator::ZeroRotator);
		USceneComponent* RootComponent = NewObject<USceneComponent>(&Actor, TEXT("Root"));
		Actor.SetRootComponent(RootComponent);
		RootComponent->RegisterComponent();
		Actor.SetActorLocationAndRotation(Location, Rotation);
		return Actor;
	}

	/** Spawn a query-only box that blocks the sight trace channel (ECC_Visibility), to occlude line of sight. */
	AActor& SpawnSightBlocker(const FVector& Location, const FVector& BoxExtent)
	{
		AActor& Blocker = Spawner.SpawnActorAt<AActor>(FVector::ZeroVector, FRotator::ZeroRotator);
		UBoxComponent* Box = NewObject<UBoxComponent>(&Blocker, TEXT("Blocker"));
		Blocker.SetRootComponent(Box);
		Box->SetBoxExtent(BoxExtent);
		Box->SetCollisionObjectType(ECC_WorldStatic);
		Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		Box->SetCollisionResponseToAllChannels(ECR_Block);
		Box->RegisterComponent();
		Blocker.SetActorLocation(Location);
		return Blocker;
	}

	/** Give the observer a sight sense that detects all affiliations: two stock actors are teamless (NoTeam),
	 *  which reads as Neutral -- the default enemies-only filter would never see them. */
	UAIPerceptionComponent& AddSightSense(AActor& Observer, float SightRadius, float PeripheralVisionDegrees, float MaxAge = 0.f)
	{
		UAIPerceptionComponent* Perception = NewObject<UAIPerceptionComponent>(&Observer);
		UAISenseConfig_Sight* SightConfig = NewObject<UAISenseConfig_Sight>(Perception);
		SightConfig->SightRadius = SightRadius;
		SightConfig->LoseSightRadius = SightRadius + 500.f;
		SightConfig->PeripheralVisionAngleDegrees = PeripheralVisionDegrees;
		SightConfig->DetectionByAffiliation = FAISenseAffiliationFilter(/*Enemies*/ true, /*Neutrals*/ true, /*Friendlies*/ true);
		// MaxAge==0 means "never expire" (UAISenseConfig::GetMaxAge folds 0 -> FAIStimulus::NeverHappenedAge), so leave
		// it unset for the steady-state tests. The stale-forget test supplies a small finite age so an occluded
		// stimulus ages past its ExpirationAge and drives the forget path.
		if (MaxAge > 0.f)
		{
			SightConfig->SetMaxAge(MaxAge);
		}
		Perception->ConfigureSense(*SightConfig);
		Perception->SetDominantSense(SightConfig->GetSenseImplementation());
		Perception->RegisterComponent();
		return *Perception;
	}

	/** The current successfully-sensed sight stimulus for Target, if any (copied out so it survives re-ticking). */
	static bool TryGetSuccessfulSightStimulus(UAIPerceptionComponent& Perception, AActor& Target, FAIStimulus& OutStimulus)
	{
		FActorPerceptionBlueprintInfo Info;
		if (!Perception.GetActorsPerception(&Target, Info))
		{
			return false;
		}
		for (const FAIStimulus& Stimulus : Info.LastSensedStimuli)
		{
			if (Stimulus.WasSuccessfullySensed())
			{
				OutStimulus = Stimulus;
				return true;
			}
		}
		return false;
	}

	/** Tick until the target is successfully sensed (source registration + query are deferred a tick or two). */
	static bool DriveUntilSensed(UWorld& World, UAIPerceptionComponent& Perception, AActor& Target, FAIStimulus& OutStimulus, int32 MaxFrames = 50, float FrameDelta = 0.1f)
	{
		for (int32 Frame = 0; Frame < MaxFrames && !TryGetSuccessfulSightStimulus(Perception, Target, OutStimulus); ++Frame)
		{
			TickOneFrame(World, FrameDelta);
		}
		return TryGetSuccessfulSightStimulus(Perception, Target, OutStimulus);
	}

	/** Tick a fixed number of frames, enough for the query pipeline to run and resolve to a decision. */
	static void DriveFrames(UWorld& World, int32 Count = 30, float FrameDelta = 0.1f)
	{
		for (int32 Frame = 0; Frame < Count; ++Frame)
		{
			TickOneFrame(World, FrameDelta);
		}
	}

	/** Create the AI system, start play, and register Target as a sight stimuli source. The AI system must
	 *  exist before the perception component registers, so callers add the sense before calling this. */
	UAIPerceptionSystem* BeginPlayAndRegisterSource(UWorld& World, AActor& Target)
	{
		World.BeginPlay();
		UAIPerceptionSystem* PerceptionSystem = UAIPerceptionSystem::GetCurrent(World);
		if (PerceptionSystem)
		{
			PerceptionSystem->RegisterSourceForSenseClass(UAISense_Sight::StaticClass(), Target);
		}
		return PerceptionSystem;
	}

	/** The current successfully-sensed sight stimulus for a perceivable target, if any. Reads PerceptualData keyed on
	 *  the target's stable perception id (GetPerceptionInfoForPerceivable) -- the actor path keys on GetUniqueID. */
	static bool TryGetSuccessfulNonActorSightStimulus(UAIPerceptionComponent& Perception, UPerceptionSightTestTarget& Target, FAIStimulus& OutStimulus)
	{
		const FPerceptionTargetInfo* Info = Perception.GetPerceptionInfoForPerceivable(Target);
		if (Info == nullptr)
		{
			return false;
		}
		for (const FAIStimulus& Stimulus : Info->LastSensedStimuli)
		{
			if (Stimulus.WasSuccessfullySensed())
			{
				OutStimulus = Stimulus;
				return true;
			}
		}
		return false;
	}

	/** Tick until the perceivable target is successfully sensed (registration + query are deferred a tick or two). */
	static bool DriveUntilNonActorSensed(UWorld& World, UAIPerceptionComponent& Perception, UPerceptionSightTestTarget& Target, FAIStimulus& OutStimulus, int32 MaxFrames = 50, float FrameDelta = 0.1f)
	{
		for (int32 Frame = 0; Frame < MaxFrames && !TryGetSuccessfulNonActorSightStimulus(Perception, Target, OutStimulus); ++Frame)
		{
			TickOneFrame(World, FrameDelta);
		}
		return TryGetSuccessfulNonActorSightStimulus(Perception, Target, OutStimulus);
	}

	/** Start play and register a plain UObject perceivable as a sight target. The deferred source pipeline is
	 *  actor-coupled, so a target with no actor registers directly on the sight sense instead.
	 *  RegisterSenseClass guarantees the sense is instantiated even if no listener has requested it. */
	UAIPerceptionSystem* BeginPlayAndRegisterNonActorTarget(UWorld& World, UPerceptionSightTestTarget& Target)
	{
		World.BeginPlay();
		UAIPerceptionSystem* PerceptionSystem = UAIPerceptionSystem::GetCurrent(World);
		if (PerceptionSystem)
		{
			PerceptionSystem->RegisterSenseClass(UAISense_Sight::StaticClass());
			if (UAISense_Sight* Sight = PerceptionSystem->GetSenseInstance<UAISense_Sight>())
			{
				Sight->RegisterTarget(&Target);
			}
		}
		return PerceptionSystem;
	}

	TEST_METHOD(ActorTarget_WithTargetInSight_PerceivesTarget)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();

		// FActorTestSpawner's bare Game world leaves the AI system off, so create it explicitly before the
		// perception component registers (registration wires its listener into the system, which must exist first).
		World.CreateAISystem();

		// Observer at the origin facing +X; target 500cm straight ahead, well inside the sight radius/cone.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& Target = SpawnPositionedActor(FVector(500.f, 0.f, 0.f), FRotator::ZeroRotator);

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterSource(World, Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus SightStimulus;
		const bool bSensed = DriveUntilSensed(World, Perception, Target, SightStimulus);

		// --- Detection happened ---
		ASSERT_THAT(IsTrue(bSensed));
		ASSERT_THAT(IsTrue(SightStimulus.WasSuccessfullySensed()));

		// --- Value snapshot (fixed by the deterministic geometry above) ---
		// Sense channel is sight.
		ASSERT_THAT(IsTrue(SightStimulus.Type == Perception.GetDominantSenseID()));
		// Full strength on a clean, unobstructed sight (DefaultStimulusStrength == 1.0).
		ASSERT_THAT(IsNear(1.0f, SightStimulus.Strength, UE_KINDA_SMALL_NUMBER));
		// Seen location is the target's location; the unobstructed default trace reports the target point.
		ASSERT_THAT(IsTrue(SightStimulus.StimulusLocation.Equals(FVector(500.f, 0.f, 0.f), 1.0f)));
		// Receiver location is the observer's eye viewpoint == its actor location at the origin (BaseEyeHeight 0).
		ASSERT_THAT(IsTrue(SightStimulus.ReceiverLocation.Equals(FVector::ZeroVector, 1.0f)));
	}

	TEST_METHOD(ActorTarget_WithTargetBehind_DoesNotPerceiveTarget)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Target 500cm directly behind the observer: in range, but ~180 degrees off the +X look direction,
		// so it fails the peripheral vision cone (90 degrees) and must not be perceived.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& Target = SpawnPositionedActor(FVector(-500.f, 0.f, 0.f), FRotator::ZeroRotator);

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterSource(World, Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		DriveFrames(World);

		FAIStimulus SightStimulus;
		ASSERT_THAT(IsFalse(TryGetSuccessfulSightStimulus(Perception, Target, SightStimulus)));
	}

	TEST_METHOD(ActorTarget_WithTargetOutOfRange_DoesNotPerceiveTarget)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Target straight ahead (in cone) but at 6000cm, beyond both SightRadius (5000) and LoseSightRadius
		// (5500), so the range gate rejects it and it must not be perceived.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& Target = SpawnPositionedActor(FVector(6000.f, 0.f, 0.f), FRotator::ZeroRotator);

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterSource(World, Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		DriveFrames(World);

		FAIStimulus SightStimulus;
		ASSERT_THAT(IsFalse(TryGetSuccessfulSightStimulus(Perception, Target, SightStimulus)));
	}

	TEST_METHOD(ActorTarget_WithTargetOccluded_DoesNotPerceiveTarget)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Target 500cm ahead (in range, in cone) but with a collision box straddling the line of sight at the
		// midpoint. The default sight trace hits the blocker instead of the target, so it must not be perceived.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& Target = SpawnPositionedActor(FVector(500.f, 0.f, 0.f), FRotator::ZeroRotator);
		SpawnSightBlocker(FVector(250.f, 0.f, 0.f), FVector(50.f, 200.f, 200.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterSource(World, Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		DriveFrames(World);

		FAIStimulus SightStimulus;
		ASSERT_THAT(IsFalse(TryGetSuccessfulSightStimulus(Perception, Target, SightStimulus)));
	}

	TEST_METHOD(ActorTarget_TargetMovingIntoView_BeginsPerceiving)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Target starts 500cm behind the observer (in range, out of cone): actively evaluated every tick but
		// never seen. It then moves to 500cm ahead (into the cone), and the observer must start perceiving it.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& Target = SpawnPositionedActor(FVector(-500.f, 0.f, 0.f), FRotator::ZeroRotator);

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterSource(World, Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		// Out of view first: no successful stimulus.
		DriveFrames(World);
		FAIStimulus SightStimulus;
		ASSERT_THAT(IsFalse(TryGetSuccessfulSightStimulus(Perception, Target, SightStimulus)));

		// Move into view: detection begins.
		Target.SetActorLocation(FVector(500.f, 0.f, 0.f));
		const bool bSensed = DriveUntilSensed(World, Perception, Target, SightStimulus);
		ASSERT_THAT(IsTrue(bSensed));
		ASSERT_THAT(IsTrue(SightStimulus.WasSuccessfullySensed()));
		ASSERT_THAT(IsTrue(SightStimulus.StimulusLocation.Equals(FVector(500.f, 0.f, 0.f), 1.0f)));
	}

	// --- Perceivable sight: a plain UObject target (no actor) perceived through the same UAIPerceptionSystem
	//     pipeline as the actor tests above. The target carries its own location and answers visibility with a
	//     location->location LoS trace (no mesh), keyed on a stable perceivable id. ---

	TEST_METHOD(NonActorTarget_WithTargetInSight_PerceivesTarget)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Observer at the origin facing +X; target 500cm straight ahead, well inside the sight radius/cone and
		// with a clear line of sight (no blocker), so the target's own CanBeSeenFrom trace hits nothing -> Visible.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> Target(NewObject<UPerceptionSightTestTarget>());
		Target->Init(&World, FVector(500.f, 0.f, 0.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus SightStimulus;
		const bool bSensed = DriveUntilNonActorSensed(World, Perception, *Target, SightStimulus);

		// --- Detection happened: a perceivable source now lands in PerceptualData and is reported as sensed ---
		ASSERT_THAT(IsTrue(bSensed));
		ASSERT_THAT(IsTrue(SightStimulus.WasSuccessfullySensed()));

		// Sense channel is sight.
		ASSERT_THAT(IsTrue(SightStimulus.Type == Perception.GetDominantSenseID()));
		// Full strength: the target's CanBeSeenFrom reports OutSightStrength = 1 on a clear trace.
		ASSERT_THAT(IsNear(1.0f, SightStimulus.Strength, UE_KINDA_SMALL_NUMBER));
		// Seen location is the target's own stored location (OutSeenLocation), not an actor's.
		ASSERT_THAT(IsTrue(SightStimulus.StimulusLocation.Equals(FVector(500.f, 0.f, 0.f), 1.0f)));
		// Receiver location is the observer's eye viewpoint == its actor location at the origin (BaseEyeHeight 0).
		ASSERT_THAT(IsTrue(SightStimulus.ReceiverLocation.Equals(FVector::ZeroVector, 1.0f)));
	}

	TEST_METHOD(NonActorTarget_WithTargetOccluded_DoesNotPerceiveTarget)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Target 500cm ahead (in range, in cone) but with a collision box straddling the line of sight at the
		// midpoint. The target's CanBeSeenFrom trace hits the blocker -> NotVisible, so it must not be perceived.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> Target(NewObject<UPerceptionSightTestTarget>());
		Target->Init(&World, FVector(500.f, 0.f, 0.f));
		SpawnSightBlocker(FVector(250.f, 0.f, 0.f), FVector(50.f, 200.f, 200.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		DriveFrames(World);

		FAIStimulus SightStimulus;
		ASSERT_THAT(IsFalse(TryGetSuccessfulNonActorSightStimulus(Perception, *Target, SightStimulus)));
	}

	TEST_METHOD(NonActorTarget_WithTargetOutOfRange_DoesNotPerceiveTarget)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Target straight ahead (in cone) but at 6000cm, beyond both SightRadius (5000) and LoseSightRadius
		// (5500), so the shared range gate in ComputeVisibility rejects it before CanBeSeenFrom is ever called.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> Target(NewObject<UPerceptionSightTestTarget>());
		Target->Init(&World, FVector(6000.f, 0.f, 0.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		DriveFrames(World);

		FAIStimulus SightStimulus;
		ASSERT_THAT(IsFalse(TryGetSuccessfulNonActorSightStimulus(Perception, *Target, SightStimulus)));
	}

	TEST_METHOD(NonActorTarget_MovingTarget_StimulusLocationTracksPerceptionLocation)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// A perceivable is sensed at its published location, then moved within the cone. The reported stimulus
		// location must equal the target's own GetPerceptionLocation() at both spots.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> Target(NewObject<UPerceptionSightTestTarget>());
		Target->Init(&World, FVector(500.f, 0.f, 0.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus FirstStimulus;
		ASSERT_THAT(IsTrue(DriveUntilNonActorSensed(World, Perception, *Target, FirstStimulus)));
		ASSERT_THAT(IsTrue(FirstStimulus.StimulusLocation.Equals(Target->GetPerceptionLocation(), 1.0f)));

		// Move the target (still in range and cone). The next successful stimulus must report the new published
		// location.
		Target->Location = FVector(500.f, 400.f, 0.f);
		FAIStimulus MovedStimulus;
		bool bTracksMovedLocation = false;
		for (int32 Frame = 0; Frame < 50 && !bTracksMovedLocation; ++Frame)
		{
			TickOneFrame(World, 0.1f);
			if (TryGetSuccessfulNonActorSightStimulus(Perception, *Target, MovedStimulus))
			{
				bTracksMovedLocation = MovedStimulus.StimulusLocation.Equals(Target->GetPerceptionLocation(), 1.0f);
			}
		}
		ASSERT_THAT(IsTrue(bTracksMovedLocation));
	}

	// --- Perceivable attitude: a perceivable publishes a team (GetPerceptionTeamId), and its perceived row must
	//     carry the matching hostile/friendly flags so the affiliation-facing queries don't silently exclude it.
	//     GetHostileActors resolves to AActor* only, so the flags are read straight off the perceivable row. ---

	TEST_METHOD(Entity_AttitudeFromTeam_PopulatesHostileAndFriendlyFlags)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// The observer is a teamless actor (NoTeam). Under the default attitude solver a perceivable on a different
		// team resolves Hostile and one on the same (No)Team resolves Friendly, so the two entities below must land
		// opposite row flags.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);

		TStrongObjectPtr<UPerceptionSightTestTarget> HostileTarget(NewObject<UPerceptionSightTestTarget>());
		HostileTarget->Init(&World, FVector(500.f, 0.f, 0.f));
		HostileTarget->TeamId = FGenericTeamId(1);

		TStrongObjectPtr<UPerceptionSightTestTarget> FriendlyTarget(NewObject<UPerceptionSightTestTarget>());
		FriendlyTarget->Init(&World, FVector(500.f, 300.f, 0.f));
		FriendlyTarget->TeamId = FGenericTeamId::NoTeam;

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		World.BeginPlay();
		UAIPerceptionSystem* PerceptionSystem = UAIPerceptionSystem::GetCurrent(World);
		ASSERT_THAT(IsNotNull(PerceptionSystem));
		PerceptionSystem->RegisterSenseClass(UAISense_Sight::StaticClass());
		UAISense_Sight* Sight = PerceptionSystem->GetSenseInstance<UAISense_Sight>();
		ASSERT_THAT(IsNotNull(Sight));
		Sight->RegisterTarget(HostileTarget.Get());
		Sight->RegisterTarget(FriendlyTarget.Get());

		FAIStimulus HostileStimulus;
		FAIStimulus FriendlyStimulus;
		ASSERT_THAT(IsTrue(DriveUntilNonActorSensed(World, Perception, *HostileTarget, HostileStimulus)));
		ASSERT_THAT(IsTrue(DriveUntilNonActorSensed(World, Perception, *FriendlyTarget, FriendlyStimulus)));

		const FPerceptionTargetInfo* HostileInfo = Perception.GetPerceptionInfoForPerceivable(*HostileTarget);
		ASSERT_THAT(IsNotNull(HostileInfo));
		ASSERT_THAT(IsTrue(HostileInfo->bIsHostile));
		ASSERT_THAT(IsFalse(HostileInfo->bIsFriendly));

		const FPerceptionTargetInfo* FriendlyInfo = Perception.GetPerceptionInfoForPerceivable(*FriendlyTarget);
		ASSERT_THAT(IsNotNull(FriendlyInfo));
		ASSERT_THAT(IsTrue(FriendlyInfo->bIsFriendly));
		ASSERT_THAT(IsFalse(FriendlyInfo->bIsHostile));
	}

	// --- Actor-agnostic perception delegates: OnPerceivedTargetInfoUpdated / OnPerceivedTargetForgotten fire for
	//     BOTH actor and perceivable rows, carrying the actor/perceivable union (FPerceivedTargetUpdateInfo /
	//     FPerceptionTarget), not a bare UObject. Dynamic multicast delegates bind only to a UFUNCTION on a
	//     UObject, so we route through UPerceptionDelegateListener and inspect its captured counts/payloads.
	//     Binding must happen before ticking (IsBound() is sampled at ProcessStimuli start). ---

	TEST_METHOD(Entity_WithTargetInSight_FiresAgnosticInfoDelegate)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Observer at origin facing +X; entity target 500cm straight ahead with a clear line of sight.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> Target(NewObject<UPerceptionSightTestTarget>());
		Target->Init(&World, FVector(500.f, 0.f, 0.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		// Bind the agnostic updated delegate BEFORE any ticking (IsBound is sampled at ProcessStimuli start).
		TStrongObjectPtr<UPerceptionDelegateListener> Listener(NewObject<UPerceptionDelegateListener>());
		Perception.OnPerceivedTargetInfoUpdated.AddDynamic(Listener.Get(), &UPerceptionDelegateListener::OnInfoUpdated);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus SightStimulus;
		const bool bSensed = DriveUntilNonActorSensed(World, Perception, *Target, SightStimulus);
		ASSERT_THAT(IsTrue(bSensed));

		// The agnostic delegate fired with an entity payload: valid perceivable, null actor, and a key equal to
		// the target's GetUniqueID() (a UObject-backed perceivable keys on it directly).
		ASSERT_THAT(IsTrue(Listener->InfoUpdateCount > 0));
		ASSERT_THAT(IsNotNull(Listener->LastUpdateInfo.GetPerceivable().GetObject()));
		ASSERT_THAT(IsNull(Listener->LastUpdateInfo.GetActor()));
		ASSERT_THAT(IsTrue(Listener->LastUpdateInfo.Target.GetId() == FPerceptionTargetId(Target->GetUniqueID())));
	}

	TEST_METHOD(Actor_WithTargetInSight_FiresAgnosticInfoDelegate)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Parity with the entity case: the same agnostic delegate must also fire for an actor row, and its payload
		// must identify the actor (valid actor, invalid perceivable).
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& Target = SpawnPositionedActor(FVector(500.f, 0.f, 0.f), FRotator::ZeroRotator);

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		TStrongObjectPtr<UPerceptionDelegateListener> Listener(NewObject<UPerceptionDelegateListener>());
		Perception.OnPerceivedTargetInfoUpdated.AddDynamic(Listener.Get(), &UPerceptionDelegateListener::OnInfoUpdated);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterSource(World, Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus SightStimulus;
		const bool bSensed = DriveUntilSensed(World, Perception, Target, SightStimulus);
		ASSERT_THAT(IsTrue(bSensed));

		ASSERT_THAT(IsTrue(Listener->InfoUpdateCount > 0));
		ASSERT_THAT(IsTrue(Listener->LastUpdateInfo.GetActor() == &Target));
		ASSERT_THAT(IsNull(Listener->LastUpdateInfo.GetPerceivable().GetObject()));
		// Actor rows key on AActor::GetUniqueID().
		ASSERT_THAT(IsTrue(Listener->LastUpdateInfo.Target.GetId() == FPerceptionTargetId(Target.GetUniqueID())));
	}

	TEST_METHOD(Entity_StaleStimulus_FiresAgnosticForgotten)
	{
		FScopedFrameCounter FrameCounterGuard;
		// Turn on stale forgetting before the perception component is constructed (its bForgetStaleActors is
		// captured from the UAISystem CDO at NewObject time inside AddSightSense).
		FScopedForgetStaleActors ForgetGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// Perceive the entity clear first (no blocker), then occlude it. Once the sight query reports a failed
		// stimulus, the row has no current successful stimulus, so the stale-forget path removes it and fires the
		// agnostic forgotten delegate with the entity's own UObject -- the forget semantics actors already have.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> Target(NewObject<UPerceptionSightTestTarget>());
		Target->Init(&World, FVector(500.f, 0.f, 0.f));

		// A small finite max age: the occluded stimulus must age past it (via the perception system's ~0.3s aging
		// tick) within the 50 x 0.1s window below for the stale-forget path to fire.
		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f, /*MaxAge*/ 1.f);

		TStrongObjectPtr<UPerceptionDelegateListener> Listener(NewObject<UPerceptionDelegateListener>());
		Perception.OnPerceivedTargetForgotten.AddDynamic(Listener.Get(), &UPerceptionDelegateListener::OnForgotten);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		// Clear line of sight: the entity is perceived and lands in PerceptualData.
		FAIStimulus SightStimulus;
		const bool bSensed = DriveUntilNonActorSensed(World, Perception, *Target, SightStimulus);
		ASSERT_THAT(IsTrue(bSensed));
		ASSERT_THAT(IsNotNull(Perception.GetPerceptionInfoForPerceivable(*Target)));

		// Occlude line of sight: the target's CanBeSeenFrom now traces into the blocker -> NotVisible. The sense
		// registers a failed stimulus, HasAnyCurrentStimulus() flips false, and the row is forgotten.
		SpawnSightBlocker(FVector(250.f, 0.f, 0.f), FVector(50.f, 200.f, 200.f));
		for (int32 Frame = 0; Frame < 50 && Perception.GetPerceptionInfoForPerceivable(*Target) != nullptr; ++Frame)
		{
			TickOneFrame(World, 0.1f);
		}

		ASSERT_THAT(IsTrue(Listener->ForgottenCount > 0));
		ASSERT_THAT(IsTrue(Listener->LastForgotten.GetObject() == Target.Get()));
		ASSERT_THAT(IsNull(Listener->LastForgotten.GetActor()));
		ASSERT_THAT(IsNull(Perception.GetPerceptionInfoForPerceivable(*Target)));
	}

	// --- Sense-agnostic read / query / forget surface (the FPerceptionTarget union): one observer perceives an
	//     actor AND a perceivable, and both come back through the union getters at parity, keyed by FPerceptionTarget
	//     (actor arm -> GetUniqueID, perceivable arm -> namespaced id). ---

	/** Register an actor source and a perceivable target for one sight observer under a single BeginPlay. The
	 *  actor goes through the deferred source pipeline; the perceivable registers directly on the sight sense,
	 *  that pipeline being actor-coupled. Returns the AI system so callers can assert it exists. */
	UAIPerceptionSystem* BeginPlayAndRegisterActorAndEntity(UWorld& World, AActor& ActorTarget, UPerceptionSightTestTarget& EntityTarget)
	{
		World.BeginPlay();
		UAIPerceptionSystem* PerceptionSystem = UAIPerceptionSystem::GetCurrent(World);
		if (PerceptionSystem)
		{
			PerceptionSystem->RegisterSourceForSenseClass(UAISense_Sight::StaticClass(), ActorTarget);
			PerceptionSystem->RegisterSenseClass(UAISense_Sight::StaticClass());
			if (UAISense_Sight* Sight = PerceptionSystem->GetSenseInstance<UAISense_Sight>())
			{
				Sight->RegisterTarget(&EntityTarget);
			}
		}
		return PerceptionSystem;
	}

	TEST_METHOD(PerceivedTargetLists_CollectBothActorAndEntityTargets)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// One observer perceiving BOTH a plain actor (straight ahead) and an entity (~31 deg off-axis), each with a
		// clear line of sight. The list getters must return a valid FPerceptionTarget for each.
		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& ActorTarget = SpawnPositionedActor(FVector(500.f, 0.f, 0.f), FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> EntityTarget(NewObject<UPerceptionSightTestTarget>());
		EntityTarget->Init(&World, FVector(500.f, 300.f, 0.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterActorAndEntity(World, ActorTarget, *EntityTarget);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus ActorStimulus;
		FAIStimulus EntityStimulus;
		ASSERT_THAT(IsTrue(DriveUntilSensed(World, Perception, ActorTarget, ActorStimulus)));
		ASSERT_THAT(IsTrue(DriveUntilNonActorSensed(World, Perception, *EntityTarget, EntityStimulus)));

		const FPerceptionTargetId ActorKey(ActorTarget.GetUniqueID());
		const FPerceptionTargetId EntityKey(EntityTarget->GetUniqueID());

		// A valid target for the expected object is present, and its resolved UObject and opaque id agree.
		auto ContainsTargetFor = [](const TArray<FPerceptionTarget>& Targets, const UObject* ExpectedObject, FPerceptionTargetId ExpectedKey) -> bool
		{
			for (const FPerceptionTarget& Target : Targets)
			{
				if (Target.GetObject() == ExpectedObject && Target.GetId() == ExpectedKey)
				{
					return true;
				}
			}
			return false;
		};

		// GetCurrentlyPerceivedTargets: both rows are currently perceived, so both targets come back.
		TArray<FPerceptionTarget> CurrentTargets;
		Perception.GetCurrentlyPerceivedTargets(UAISense_Sight::StaticClass(), CurrentTargets);
		ASSERT_THAT(IsTrue(ContainsTargetFor(CurrentTargets, &ActorTarget, ActorKey)));
		ASSERT_THAT(IsTrue(ContainsTargetFor(CurrentTargets, EntityTarget.Get(), EntityKey)));

		// GetKnownPerceivedTargets: both were ever perceived, so both targets come back.
		TArray<FPerceptionTarget> KnownTargets;
		Perception.GetKnownPerceivedTargets(UAISense_Sight::StaticClass(), KnownTargets);
		ASSERT_THAT(IsTrue(ContainsTargetFor(KnownTargets, &ActorTarget, ActorKey)));
		ASSERT_THAT(IsTrue(ContainsTargetFor(KnownTargets, EntityTarget.Get(), EntityKey)));

		// GetFilteredPerceivedTargets (accept-all): both targets come back, and no dead (both-handles-null) row exists.
		TArray<FPerceptionTarget> AllTargets;
		const bool bDeadDataFound = Perception.GetFilteredPerceivedTargets([](const FPerceptionInfo&) { return true; }, AllTargets);
		ASSERT_THAT(IsFalse(bDeadDataFound));
		ASSERT_THAT(IsTrue(ContainsTargetFor(AllTargets, &ActorTarget, ActorKey)));
		ASSERT_THAT(IsTrue(ContainsTargetFor(AllTargets, EntityTarget.Get(), EntityKey)));
	}

	TEST_METHOD(StimulusQueries_ReachParityForActorAndEntityTargets)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& ActorTarget = SpawnPositionedActor(FVector(500.f, 0.f, 0.f), FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> EntityTarget(NewObject<UPerceptionSightTestTarget>());
		EntityTarget->Init(&World, FVector(500.f, 300.f, 0.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterActorAndEntity(World, ActorTarget, *EntityTarget);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus ActorStimulus;
		FAIStimulus EntityStimulus;
		ASSERT_THAT(IsTrue(DriveUntilSensed(World, Perception, ActorTarget, ActorStimulus)));
		ASSERT_THAT(IsTrue(DriveUntilNonActorSensed(World, Perception, *EntityTarget, EntityStimulus)));

		const FAISenseID SightID = UAISense::GetSenseID(UAISense_Sight::StaticClass());
		const FPerceptionTarget ActorTargetHandle = FPerceptionTarget::Make(&ActorTarget);
		const FPerceptionTarget EntityTargetHandle = FPerceptionTarget::Make(EntityTarget.Get());

		// The four FPerceptionTarget stimulus queries resolve the same row the actor overloads do (GetPerceptionInfo
		// keys on the target), so a perceived entity reads active / current exactly like a perceived actor.
		ASSERT_THAT(IsTrue(Perception.HasAnyActiveStimulus(ActorTargetHandle)));
		ASSERT_THAT(IsTrue(Perception.HasAnyActiveStimulus(EntityTargetHandle)));

		ASSERT_THAT(IsTrue(Perception.HasAnyCurrentStimulus(ActorTargetHandle)));
		ASSERT_THAT(IsTrue(Perception.HasAnyCurrentStimulus(EntityTargetHandle)));

		ASSERT_THAT(IsTrue(Perception.HasActiveStimulus(ActorTargetHandle, SightID)));
		ASSERT_THAT(IsTrue(Perception.HasActiveStimulus(EntityTargetHandle, SightID)));

		// A youngest age below the never-happened sentinel means a real successful stimulus is on record for each.
		ASSERT_THAT(IsTrue(Perception.GetYoungestStimulusAge(ActorTargetHandle) < FAIStimulus::NeverHappenedAge));
		ASSERT_THAT(IsTrue(Perception.GetYoungestStimulusAge(EntityTargetHandle) < FAIStimulus::NeverHappenedAge));

		// A miss: a target for an entity that was never registered finds no row and returns the not-found sentinels,
		// same as the actor overloads do for an unknown actor.
		TStrongObjectPtr<UPerceptionSightTestTarget> UnknownEntity(NewObject<UPerceptionSightTestTarget>());
		UnknownEntity->Init(&World, FVector(500.f, -300.f, 0.f));
		const FPerceptionTarget UnknownTargetHandle = FPerceptionTarget::Make(UnknownEntity.Get());
		ASSERT_THAT(IsFalse(Perception.HasAnyActiveStimulus(UnknownTargetHandle)));
		ASSERT_THAT(IsFalse(Perception.HasAnyCurrentStimulus(UnknownTargetHandle)));
		ASSERT_THAT(IsFalse(Perception.HasActiveStimulus(UnknownTargetHandle, SightID)));
		ASSERT_THAT(IsTrue(Perception.GetYoungestStimulusAge(UnknownTargetHandle) == FAIStimulus::NeverHappenedAge));
	}

	TEST_METHOD(ForgetTarget_RemovesEntityRowAndFiresAgnosticForgotten)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		TStrongObjectPtr<UPerceptionSightTestTarget> EntityTarget(NewObject<UPerceptionSightTestTarget>());
		EntityTarget->Init(&World, FVector(500.f, 0.f, 0.f));

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		TStrongObjectPtr<UPerceptionDelegateListener> Listener(NewObject<UPerceptionDelegateListener>());
		Perception.OnPerceivedTargetForgotten.AddDynamic(Listener.Get(), &UPerceptionDelegateListener::OnForgotten);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *EntityTarget);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus SightStimulus;
		ASSERT_THAT(IsTrue(DriveUntilNonActorSensed(World, Perception, *EntityTarget, SightStimulus)));
		ASSERT_THAT(IsNotNull(Perception.GetPerceptionInfoForPerceivable(*EntityTarget)));

		// ForgetTarget on a perceivable target removes the row synchronously and fires the agnostic forgotten delegate
		// carrying the perceivable half of the union.
		Perception.ForgetTarget(FPerceptionTarget::Make(EntityTarget.Get()));

		ASSERT_THAT(IsNull(Perception.GetPerceptionInfoForPerceivable(*EntityTarget)));
		ASSERT_THAT(IsTrue(Listener->ForgottenCount > 0));
		ASSERT_THAT(IsTrue(Listener->LastForgotten.GetObject() == EntityTarget.Get()));
		ASSERT_THAT(IsNull(Listener->LastForgotten.GetActor()));
	}

	TEST_METHOD(ForgetTarget_ForActorTargetRoutesThroughForgetActor)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		AActor& Observer = SpawnPositionedActor(FVector::ZeroVector, FRotator::ZeroRotator);
		AActor& ActorTarget = SpawnPositionedActor(FVector(500.f, 0.f, 0.f), FRotator::ZeroRotator);

		UAIPerceptionComponent& Perception = AddSightSense(Observer, /*SightRadius*/ 5000.f, /*PeripheralVisionDegrees*/ 90.f);

		// Parity with the entity arm: ForgetTarget on an actor target delegates to ForgetActor, which fires the same
		// agnostic forgotten delegate (payload's actor half set).
		TStrongObjectPtr<UPerceptionDelegateListener> Listener(NewObject<UPerceptionDelegateListener>());
		Perception.OnPerceivedTargetForgotten.AddDynamic(Listener.Get(), &UPerceptionDelegateListener::OnForgotten);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterSource(World, ActorTarget);
		ASSERT_THAT(IsNotNull(PerceptionSystem));

		FAIStimulus SightStimulus;
		ASSERT_THAT(IsTrue(DriveUntilSensed(World, Perception, ActorTarget, SightStimulus)));

		FActorPerceptionBlueprintInfo InfoBefore;
		ASSERT_THAT(IsTrue(Perception.GetActorsPerception(&ActorTarget, InfoBefore)));

		Perception.ForgetTarget(FPerceptionTarget::Make(&ActorTarget));

		// Row gone (GetActorsPerception now misses) and the agnostic forgotten fired with the actor UObject.
		FActorPerceptionBlueprintInfo InfoAfter;
		ASSERT_THAT(IsFalse(Perception.GetActorsPerception(&ActorTarget, InfoAfter)));
		ASSERT_THAT(IsTrue(Listener->ForgottenCount > 0));
		ASSERT_THAT(IsTrue(Listener->LastForgotten.GetActor() == &ActorTarget));
		ASSERT_THAT(IsNull(Listener->LastForgotten.GetPerceivable()));
	}

	// --- Team change: the listener caches its team, and sight filters affiliation only when it generates a query,
	//     so AAIController::SetGenericTeamId must push a listener update for the new team to take effect. ---

	TEST_METHOD(AIController_TeamChange_RegeneratesListenerSightQueries)
	{
		FScopedFrameCounter FrameCounterGuard;

		UWorld& World = Spawner.GetWorld();
		World.CreateAISystem();

		// enemies-only sight on a team 1 controller: the team 4 target is hostile, so it gets a query
		AAIController& Controller = Spawner.SpawnActor<AAIController>();
		Controller.SetGenericTeamId(FGenericTeamId(1));
		UAIPerceptionComponent* Perception = NewObject<UAIPerceptionComponent>(&Controller);
		UAISenseConfig_Sight* SightConfig = NewObject<UAISenseConfig_Sight>(Perception);
		SightConfig->DetectionByAffiliation = FAISenseAffiliationFilter(/*Enemies*/ true, /*Neutrals*/ false, /*Friendlies*/ false);
		Perception->ConfigureSense(*SightConfig);
		Controller.SetPerceptionComponent(*Perception);
		Perception->RegisterComponent();

		TStrongObjectPtr<UPerceptionSightTestTarget> Target(NewObject<UPerceptionSightTestTarget>());
		Target->Init(&World, FVector(500.f, 0.f, 0.f));
		Target->TeamId = FGenericTeamId(4);

		UAIPerceptionSystem* PerceptionSystem = BeginPlayAndRegisterNonActorTarget(World, *Target);
		ASSERT_THAT(IsNotNull(PerceptionSystem));
		TickOneFrame(World, 0.1f);

		const UAISense_Sight* Sight = PerceptionSystem->GetSenseInstance<UAISense_Sight>();
		ASSERT_THAT(IsNotNull(Sight));
		const FPerceptionListenerID ListenerId = Perception->GetListenerId();
		ASSERT_THAT(IsTrue(ListenerId != FPerceptionListenerID::InvalidID()));
		const FAISightTarget::FTargetId TargetId = FPerceptionTargetId(Target->GetUniqueID());
		ASSERT_THAT(AreEqual(1, CountSightQueries(*Sight, ListenerId, TargetId)));

		// joining the target's team makes it friendly, which the enemies-only filter rejects
		Controller.SetGenericTeamId(FGenericTeamId(4));

		bool bListenerFound = false;
		int32 ListenerTeam = FGenericTeamId::NoTeam.GetId();
		{
			const FScopedListenerContainerAccess Listeners = PerceptionSystem->GetListenersScoped();
			if (const FPerceptionListener* Listener = Listeners.Get().Find(ListenerId))
			{
				bListenerFound = true;
				ListenerTeam = Listener->TeamIdentifier.GetId();
			}
		}
		ASSERT_THAT(IsTrue(bListenerFound));
		ASSERT_THAT(AreEqual(4, ListenerTeam));
		ASSERT_THAT(AreEqual(0, CountSightQueries(*Sight, ListenerId, TargetId)));

		Controller.SetGenericTeamId(FGenericTeamId(1));
		ASSERT_THAT(AreEqual(1, CountSightQueries(*Sight, ListenerId, TargetId)));
	}
};

#endif // WITH_AUTOMATION_TESTS
#endif // WITH_AITESTSUITE_CQTEST
