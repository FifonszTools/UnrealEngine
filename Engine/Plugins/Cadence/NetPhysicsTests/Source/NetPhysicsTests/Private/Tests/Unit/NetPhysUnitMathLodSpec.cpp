// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObject.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "HAL/CriticalSection.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsReplicationLOD.h"
#include "PhysicsReplicationLODInterface.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathLod
{
	static const TCHAR* const OverrideEnabledName = TEXT("p.ReplicationLOD.OverrideEnabled");
	static const TCHAR* const MinimumBaseDistanceName = TEXT("p.ReplicationLOD.MinimumBaseDistance");
	static const TCHAR* const RadiusMultiplierName = TEXT("p.ReplicationLOD.BaseDistanceRadiusMultiplier");
	static const TCHAR* const ResimulationModeName = TEXT("p.ReplicationLOD.BaseDistancesForResimulationMode");
	static const TCHAR* const FullPredictionName = TEXT("p.ReplicationLOD.BaseDistancesForFullPrediction");
	static const TCHAR* const TimeOverDistanceName = TEXT("p.ReplicationLOD.TimeOverDistance");

	/** Seconds a measured aligned time may differ from its formula. */
	static constexpr double TimeTolerance = 1.e-4;

	/** The distances of the LOD, as the console variables or the project settings give them. */
	struct FLodParameters
	{
		double MinimumBaseDistance = 400.0;
		double RadiusMultiplier = 1.0;
		double ResimulationMode = 0.25;
		double FullPrediction = 0.5;
		/** Milliseconds behind the predicted timeline per centimetre beyond the full prediction distance. */
		double TimeOverDistance = 0.5;
	};

	enum class ECubeKind : uint8
	{
		/** Simulated, without gravity: stays where it is spawned. */
		Floating,
		/** Simulated, with gravity. */
		Falling,
		/** Movable and not simulated. */
		Kinematic,
	};

	static AStaticMeshActor* SpawnCube(UWorld& World, const FVector& Location, ECubeKind Kind)
	{
		AStaticMeshActor* Actor = World.SpawnActor<AStaticMeshActor>();
		UStaticMeshComponent* Mesh = Actor->GetStaticMeshComponent();
		Mesh->SetMobility(EComponentMobility::Movable);
		Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
		Actor->SetActorLocation(Location);
		if (Kind != ECubeKind::Kinematic)
		{
			Mesh->SetEnableGravity(Kind == ECubeKind::Falling);
			Mesh->SetSimulatePhysics(true);
		}
		return Actor;
	}

	struct FLodQuestion
	{
		Chaos::FConstPhysicsObjectHandle Object = nullptr;
		uint32 Flags = EPhysicsReplicationLODFlags::LODFlag_All;
	};

	static FLodQuestion AskAbout(const AStaticMeshActor* Actor, uint32 Flags = EPhysicsReplicationLODFlags::LODFlag_All)
	{
		FLodQuestion Question;
		Question.Object = Actor->GetStaticMeshComponent()->GetPhysicsObjectByName(NAME_None);
		Question.Flags = Flags;
		return Question;
	}

	/** The LOD's answer for one body, with the body's centre and bounds radius as the physics thread holds them. */
	struct FLodAnswer
	{
		bool bHasParticle = false;
		FVector Position = FVector::ZeroVector;
		double Radius = 0.0;
		bool bHasData = false;
		bool bDataAssigned = false;
		double AlignedTime = 0.0;
		int32 AlignedFrame = 0;
	};

	/** What one solver command read on the physics thread. */
	struct FLodRead
	{
		TArray<FLodQuestion> Questions;
		TArray<FLodAnswer> Answers;
		int32 CurrentFrame = INDEX_NONE;
		double Dt = 0.0;
		bool bRan = false;
		bool bHasLod = false;
		bool bEnabled = false;
	};

	struct FLodReadState
	{
		FCriticalSection Lock;
		FLodRead Read;
	};

	static bool IsComplete(const FLodRead& Read, int32 NumQuestions)
	{
		bool bComplete = Read.bRan && Read.bHasLod && Read.Dt > 0.0 && Read.Answers.Num() == NumQuestions;
		for (int32 Index = 0; bComplete && Index < NumQuestions; ++Index)
		{
			bComplete = Read.Answers[Index].bHasParticle;
		}
		return bComplete;
	}

	/** Seconds behind the predicted timeline one focal particle puts a body at, by the distance between the two bounds spheres. */
	static double TimeBehind(const FLodParameters& Parameters, const FLodAnswer& Focal, const FLodAnswer& Body)
	{
		const double BaseDistance = Parameters.MinimumBaseDistance + Focal.Radius * Parameters.RadiusMultiplier;
		const double Distance = FMath::Max(FVector::Dist(Focal.Position, Body.Position) - Focal.Radius - Body.Radius, 0.0);
		return FMath::Max(Distance - BaseDistance * Parameters.FullPrediction, 0.0) * Parameters.TimeOverDistance * 0.001;
	}

	static bool IsWithinResimulationDistance(const FLodParameters& Parameters, const FLodAnswer& Focal, const FLodAnswer& Body)
	{
		const double BaseDistance = Parameters.MinimumBaseDistance + Focal.Radius * Parameters.RadiusMultiplier;
		const double Distance = FMath::Max(FVector::Dist(Focal.Position, Body.Position) - Focal.Radius - Body.Radius, 0.0);
		return Distance <= BaseDistance * Parameters.ResimulationMode;
	}

	/** The frame a body that is Seconds behind is aligned to. */
	static int32 FrameBehind(const FLodRead& Read, double Seconds)
	{
		return FMath::Max(0, Read.CurrentFrame - FMath::FloorToInt32(Seconds / Read.Dt));
	}

	static bool IsAligned(const FLodAnswer& Answer, double Seconds, int32 Frame)
	{
		return Answer.bHasData && Answer.bDataAssigned && FMath::IsNearlyEqual(Answer.AlignedTime, Seconds, TimeTolerance) && Answer.AlignedFrame == Frame;
	}

	static FString ToText(const FLodAnswer& Answer)
	{
		return Answer.bHasData ? FString::Printf(TEXT("(assigned %d, time %.5f s, frame %d)"), Answer.bDataAssigned, Answer.AlignedTime, Answer.AlignedFrame) : FString(TEXT("(no data)"));
	}
}

/** Unit.Math: what the replication LOD answers for a body by its distance to the focal particles and by the island it shares with one. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathLodSpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up without a host, forces the LOD on with Parameters and returns the owner's world; null after a failed set-up. */
	UWorld* SetUpLodWorld(const TCHAR* CheckId, const UE::NetPhysics::Tests::Private::UnitMathLod::FLodParameters& Parameters);
	/** Has the physics thread of World put Questions to the LOD on its next step and returns what it read. */
	UE::NetPhysics::Tests::Private::UnitMathLod::FLodRead Ask(UWorld* World, TConstArrayView<UE::NetPhysics::Tests::Private::UnitMathLod::FLodQuestion> Questions);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathLodSpec)

void FNetPhysUnitMathLodSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathLod;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-MAT-07 No focal particle and the enable override"), [this]()
	{
		UWorld* World = SetUpLodWorld(TEXT("U-MAT-07.1"), FLodParameters());
		if (World == nullptr)
		{
			return;
		}
		FScopedNetPhysicsSettings& CVars = Fixture.GetSettings();
		IPhysicsReplicationLOD* GameThreadLod = World->GetPhysicsScene()->GetPhysicsReplicationLOD();
		const AStaticMeshActor* Body = SpawnCube(*World, FVector(0.0, 0.0, 1000.0), ECubeKind::Floating);
		Fixture.TickFrames(3);
		const FLodQuestion Questions[] = { AskAbout(Body) };

		const FLodRead ForcedOn = Ask(World, Questions);
		if (!Check(TEXT("U-MAT-07.2"), GameThreadLod != nullptr && IsComplete(ForcedOn, 1), TEXT("the owner's world has no replication LOD or its physics thread did not answer for the body")))
		{
			return;
		}
		CA_ASSUME(GameThreadLod != nullptr);
		Check(TEXT("U-MAT-07.3"), GameThreadLod->IsEnabled() && ForcedOn.bEnabled && IsAligned(ForcedOn.Answers[0], 0.0, 0),
			FString::Printf(TEXT("forced on and no focal particle: enabled on the game thread %d and the physics thread %d, the body gets %s; expected assigned data with time 0 and frame 0"), GameThreadLod->IsEnabled(), ForcedOn.bEnabled, *ToText(ForcedOn.Answers[0])));

		/** Override 0: the project setting, which the fixture leaves off, or what SetEnabled gave. */
		const bool bProjectEnabled = UPhysicsSettings::Get()->PhysicsPrediction.PhysicsReplicationLODSettings.bEnablePhysicsReplicationLOD;
		const bool bOverrideCleared = CVars.SetInt(OverrideEnabledName, 0);
		const bool bGameThreadByProject = GameThreadLod->IsEnabled();
		const FLodRead ByProject = Ask(World, Questions);
		Check(TEXT("U-MAT-07.4"), bOverrideCleared && !bProjectEnabled && !bGameThreadByProject && IsComplete(ByProject, 1) && !ByProject.bEnabled && !ByProject.Answers[0].bHasData,
			FString::Printf(TEXT("override 0 with the project setting %d: enabled on the game thread %d and the physics thread %d, the body gets %s; expected off and no data"), bProjectEnabled, bGameThreadByProject, ByProject.bEnabled, ByProject.Answers.Num() == 1 ? *ToText(ByProject.Answers[0]) : TEXT("no answer")));

		GameThreadLod->SetEnabled(true);
		Fixture.TickFrames(3);
		const bool bGameThreadBySetEnabled = GameThreadLod->IsEnabled();
		const FLodRead BySetEnabled = Ask(World, Questions);
		Check(TEXT("U-MAT-07.5"), bGameThreadBySetEnabled && IsComplete(BySetEnabled, 1) && BySetEnabled.bEnabled && IsAligned(BySetEnabled.Answers[0], 0.0, 0),
			FString::Printf(TEXT("override 0 after SetEnabled(true): enabled on the game thread %d and the physics thread %d, the body gets %s; expected on and assigned data with time 0 and frame 0"), bGameThreadBySetEnabled, BySetEnabled.bEnabled, BySetEnabled.Answers.Num() == 1 ? *ToText(BySetEnabled.Answers[0]) : TEXT("no answer")));

		const bool bForcedOff = CVars.SetInt(OverrideEnabledName, -1);
		const bool bGameThreadForcedOff = GameThreadLod->IsEnabled();
		const FLodRead ForcedOff = Ask(World, Questions);
		Check(TEXT("U-MAT-07.6"), bForcedOff && !bGameThreadForcedOff && IsComplete(ForcedOff, 1) && !ForcedOff.bEnabled && !ForcedOff.Answers[0].bHasData,
			FString::Printf(TEXT("override -1 after SetEnabled(true): enabled on the game thread %d and the physics thread %d, the body gets %s; expected off and no data"), bGameThreadForcedOff, ForcedOff.bEnabled, ForcedOff.Answers.Num() == 1 ? *ToText(ForcedOff.Answers[0]) : TEXT("no answer")));
	});

	Case(TEXT("U-MAT-07 Distance bands around one focal particle"), [this]()
	{
		const FLodParameters Parameters = FLodParameters();
		UWorld* World = SetUpLodWorld(TEXT("U-MAT-07.7"), Parameters);
		if (World == nullptr)
		{
			return;
		}
		AStaticMeshActor* Focal = SpawnCube(*World, FVector(0.0, 0.0, 1000.0), ECubeKind::Floating);
		const AStaticMeshActor* Near = SpawnCube(*World, FVector(200.0, 0.0, 1000.0), ECubeKind::Floating);
		const AStaticMeshActor* Mid = SpawnCube(*World, FVector(0.0, 300.0, 1000.0), ECubeKind::Floating);
		const AStaticMeshActor* Transition = SpawnCube(*World, FVector(0.0, -600.0, 1000.0), ECubeKind::Floating);
		const AStaticMeshActor* Outer = SpawnCube(*World, FVector(0.0, 0.0, 4000.0), ECubeKind::Floating);
		Fixture.TickFrames(3);
		Focal->RegisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);

		const int32 FocalIndex = 0;
		const int32 NearIndex = 1;
		const int32 MidIndex = 2;
		const int32 TransitionIndex = 3;
		const int32 OuterIndex = 4;
		const FLodQuestion Questions[] = { AskAbout(Focal), AskAbout(Near), AskAbout(Mid), AskAbout(Transition), AskAbout(Outer) };
		const FLodRead Read = Ask(World, Questions);
		if (!Check(TEXT("U-MAT-07.8"), IsComplete(Read, 5) && Read.bEnabled, TEXT("the physics thread did not answer for the five bodies with the LOD on")))
		{
			return;
		}
		const FLodAnswer& FocalAnswer = Read.Answers[FocalIndex];
		LogValue(TEXT("BoundsRadius"), FocalAnswer.Radius);
		LogValue(TEXT("CurrentFrame"), Read.CurrentFrame);
		Check(TEXT("U-MAT-07.9"), !FocalAnswer.bHasData, FString::Printf(TEXT("the focal particle itself gets %s, expected no data"), *ToText(FocalAnswer)));

		/** Inside the full prediction distance: on the predicted timeline, with or without the resimulation distance around it. */
		const double NearTime = TimeBehind(Parameters, FocalAnswer, Read.Answers[NearIndex]);
		const double MidTime = TimeBehind(Parameters, FocalAnswer, Read.Answers[MidIndex]);
		const bool bNearInResimulationDistance = IsWithinResimulationDistance(Parameters, FocalAnswer, Read.Answers[NearIndex]);
		const bool bMidInResimulationDistance = IsWithinResimulationDistance(Parameters, FocalAnswer, Read.Answers[MidIndex]);
		Check(TEXT("U-MAT-07.10"), NearTime == 0.0 && bNearInResimulationDistance && IsAligned(Read.Answers[NearIndex], 0.0, Read.CurrentFrame),
			FString::Printf(TEXT("a body inside the resimulation distance (%d, formula time %g s) gets %s; expected time 0 and the current frame %d"), bNearInResimulationDistance, NearTime, *ToText(Read.Answers[NearIndex]), Read.CurrentFrame));
		Check(TEXT("U-MAT-07.11"), MidTime == 0.0 && !bMidInResimulationDistance && IsAligned(Read.Answers[MidIndex], 0.0, Read.CurrentFrame),
			FString::Printf(TEXT("a body between the resimulation and the full prediction distance (inside resimulation %d, formula time %g s) gets %s; expected time 0 and the current frame %d"), bMidInResimulationDistance, MidTime, *ToText(Read.Answers[MidIndex]), Read.CurrentFrame));

		/** Beyond it: behind by the distance beyond times the time per distance; six frames of prediction would make the first a transition body and the second an outer one. */
		const double TransitionTime = TimeBehind(Parameters, FocalAnswer, Read.Answers[TransitionIndex]);
		const double OuterTime = TimeBehind(Parameters, FocalAnswer, Read.Answers[OuterIndex]);
		LogValue(TEXT("TransitionAlignedTime"), Read.Answers[TransitionIndex].AlignedTime);
		LogValue(TEXT("OuterAlignedTime"), Read.Answers[OuterIndex].AlignedTime);
		Check(TEXT("U-MAT-07.12"), TransitionTime > 0.0 && TransitionTime < 6.0 * Read.Dt && IsAligned(Read.Answers[TransitionIndex], TransitionTime, FrameBehind(Read, TransitionTime)),
			FString::Printf(TEXT("a body %g cm from the focal particle gets %s; expected time %.5f s and frame %d"), FVector::Dist(FocalAnswer.Position, Read.Answers[TransitionIndex].Position), *ToText(Read.Answers[TransitionIndex]), TransitionTime, FrameBehind(Read, TransitionTime)));
		Check(TEXT("U-MAT-07.13"), OuterTime > 6.0 * Read.Dt && IsAligned(Read.Answers[OuterIndex], OuterTime, FrameBehind(Read, OuterTime)),
			FString::Printf(TEXT("a body %g cm from the focal particle gets %s; expected time %.5f s and frame %d"), FVector::Dist(FocalAnswer.Position, Read.Answers[OuterIndex].Position), *ToText(Read.Answers[OuterIndex]), OuterTime, FrameBehind(Read, OuterTime)));

		/** The frame is the current one less the whole ticks behind and never below 0, where the far body is in the first frames of a solver. */
		const int32 OuterTicksBehind = FMath::FloorToInt32(OuterTime / Read.Dt);
		Fixture.TickFrames(FMath::Max(0, OuterTicksBehind - Read.CurrentFrame) + 10);
		const FLodRead Later = Ask(World, Questions);
		LogValue(TEXT("OuterAlignedFrameEarly"), Read.Answers[OuterIndex].AlignedFrame);
		Check(TEXT("U-MAT-07.26"), IsComplete(Later, 5) && Later.CurrentFrame > OuterTicksBehind && IsAligned(Later.Answers[OuterIndex], OuterTime, Later.CurrentFrame - OuterTicksBehind),
			FString::Printf(TEXT("at frame %d the far body, %d ticks behind, gets %s; expected time %.5f s and frame %d"), Later.CurrentFrame, OuterTicksBehind, Later.Answers.Num() == 5 ? *ToText(Later.Answers[OuterIndex]) : TEXT("no answer"), OuterTime, Later.CurrentFrame - OuterTicksBehind));

		/** With the console variables at -1 the project settings give the distances. */
		const FPhysicsReplicationLODSettings& ProjectSettings = UPhysicsSettings::Get()->PhysicsPrediction.PhysicsReplicationLODSettings;
		FLodParameters ProjectParameters;
		ProjectParameters.MinimumBaseDistance = ProjectSettings.MinimumBaseDistance;
		ProjectParameters.RadiusMultiplier = ProjectSettings.BaseDistanceRadiusMultiplier;
		ProjectParameters.ResimulationMode = ProjectSettings.BaseDistancesForResimulationMode;
		ProjectParameters.FullPrediction = ProjectSettings.BaseDistancesForFullPrediction;
		ProjectParameters.TimeOverDistance = ProjectSettings.TimeOverDistance;
		FScopedNetPhysicsSettings& CVars = Fixture.GetSettings();
		const bool bCVarsCleared = CVars.SetFloat(MinimumBaseDistanceName, -1.0f) && CVars.SetFloat(RadiusMultiplierName, -1.0f) && CVars.SetFloat(ResimulationModeName, -1.0f)
			&& CVars.SetFloat(FullPredictionName, -1.0f) && CVars.SetFloat(TimeOverDistanceName, -1.0f);
		const FLodRead ByProject = Ask(World, Questions);
		if (Check(TEXT("U-MAT-07.14"), bCVarsCleared && IsComplete(ByProject, 5), TEXT("the distance console variables could not be cleared or the physics thread did not answer")))
		{
			const double ProjectOuterTime = TimeBehind(ProjectParameters, ByProject.Answers[FocalIndex], ByProject.Answers[OuterIndex]);
			LogValue(TEXT("OuterAlignedTimeByProjectSettings"), ByProject.Answers[OuterIndex].AlignedTime);
			Check(TEXT("U-MAT-07.15"), ProjectOuterTime > 0.0 && !FMath::IsNearlyEqual(ProjectOuterTime, OuterTime, 0.1) && IsAligned(ByProject.Answers[OuterIndex], ProjectOuterTime, FrameBehind(ByProject, ProjectOuterTime)),
				FString::Printf(TEXT("with the project settings (base %g cm, radius multiplier %g, full prediction %g, %g ms/cm) the far body gets %s; expected time %.5f s and frame %d"),
					ProjectParameters.MinimumBaseDistance, ProjectParameters.RadiusMultiplier, ProjectParameters.FullPrediction, ProjectParameters.TimeOverDistance, *ToText(ByProject.Answers[OuterIndex]), ProjectOuterTime, FrameBehind(ByProject, ProjectOuterTime)));
		}

		/** Unregistered, the body is no focal particle any more and gets the answer for no focal particle like every other. */
		Focal->UnregisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);
		const FLodRead Unregistered = Ask(World, Questions);
		Check(TEXT("U-MAT-07.16"), IsComplete(Unregistered, 5) && IsAligned(Unregistered.Answers[FocalIndex], 0.0, 0) && IsAligned(Unregistered.Answers[OuterIndex], 0.0, 0),
			FString::Printf(TEXT("after the focal particle was unregistered it gets %s and the far body %s; expected assigned data with time 0 and frame 0 for both"),
				Unregistered.Answers.Num() == 5 ? *ToText(Unregistered.Answers[FocalIndex]) : TEXT("no answer"), Unregistered.Answers.Num() == 5 ? *ToText(Unregistered.Answers[OuterIndex]) : TEXT("no answer")));
	});

	Case(TEXT("U-MAT-07 Island rule"), [this]()
	{
		/** No distance but the bounds themselves is inside the full prediction distance, so only the island can put a body on the predicted timeline. */
		FLodParameters Parameters;
		Parameters.MinimumBaseDistance = 0.0;
		Parameters.RadiusMultiplier = 0.0;
		UWorld* World = SetUpLodWorld(TEXT("U-MAT-07.17"), Parameters);
		if (World == nullptr)
		{
			return;
		}
		/** A stack: the focal cube rests on a kinematic one and carries a third. */
		SpawnCube(*World, FVector(0.0, 0.0, 1000.0), ECubeKind::Kinematic);
		const AStaticMeshActor* Focal = SpawnCube(*World, FVector(0.0, 0.0, 1100.0), ECubeKind::Falling);
		const AStaticMeshActor* Carried = SpawnCube(*World, FVector(0.0, 0.0, 1200.0), ECubeKind::Falling);
		const AStaticMeshActor* Apart = SpawnCube(*World, FVector(0.0, 3000.0, 1000.0), ECubeKind::Floating);
		Fixture.TickFrames(3);
		Focal->GetStaticMeshComponent()->RegisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(5);

		const FLodQuestion Questions[] = {
			AskAbout(Focal),
			AskAbout(Carried, EPhysicsReplicationLODFlags::LODFlag_IslandCheck),
			AskAbout(Apart, EPhysicsReplicationLODFlags::LODFlag_IslandCheck),
			AskAbout(Apart),
		};
		const FLodRead Read = Ask(World, Questions);
		if (!Check(TEXT("U-MAT-07.18"), IsComplete(Read, 4) && Read.bEnabled, TEXT("the physics thread did not answer for the four bodies with the LOD on")))
		{
			return;
		}
		const double CarriedGap = FVector::Dist(Read.Answers[0].Position, Read.Answers[1].Position);
		LogValue(TEXT("CarriedCentreDistance"), CarriedGap);
		Check(TEXT("U-MAT-07.19"), !Read.Answers[0].bHasData && IsAligned(Read.Answers[1], 0.0, Read.CurrentFrame),
			FString::Printf(TEXT("a body resting on the focal particle (centres %g cm apart) gets %s from the island check and the focal particle %s; expected time 0 and the current frame %d, and no data for the focal particle"), CarriedGap, *ToText(Read.Answers[1]), *ToText(Read.Answers[0]), Read.CurrentFrame));
		Check(TEXT("U-MAT-07.20"), !Read.Answers[2].bHasData && Read.Answers[3].bHasData && Read.Answers[3].bDataAssigned && Read.Answers[3].AlignedTime > 0.0,
			FString::Printf(TEXT("a body touching nothing gets %s from the island check and %s from all checks; expected no data and then the distance answer, behind the predicted timeline"), *ToText(Read.Answers[2]), *ToText(Read.Answers[3])));
	});

	Case(TEXT("U-MAT-07.Order Two focal particles in both orders"), [this]()
	{
		const FLodParameters Parameters = FLodParameters();
		UWorld* World = SetUpLodWorld(TEXT("U-MAT-07.21"), Parameters);
		if (World == nullptr)
		{
			return;
		}
		AStaticMeshActor* NearFocal = SpawnCube(*World, FVector(0.0, 0.0, 1000.0), ECubeKind::Floating);
		AStaticMeshActor* FarFocal = SpawnCube(*World, FVector(-2000.0, 0.0, 1000.0), ECubeKind::Floating);
		const AStaticMeshActor* Body = SpawnCube(*World, FVector(200.0, 0.0, 1000.0), ECubeKind::Floating);
		Fixture.TickFrames(3);
		const FLodQuestion Questions[] = { AskAbout(NearFocal), AskAbout(FarFocal), AskAbout(Body) };

		NearFocal->RegisterAsFocalPointInPhysicsReplicationLOD();
		FarFocal->GetStaticMeshComponent()->RegisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);
		const FLodRead NearFirst = Ask(World, Questions);

		NearFocal->UnregisterAsFocalPointInPhysicsReplicationLOD();
		FarFocal->GetStaticMeshComponent()->UnregisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);
		FarFocal->GetStaticMeshComponent()->RegisterAsFocalPointInPhysicsReplicationLOD();
		NearFocal->RegisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);
		const FLodRead FarFirst = Ask(World, Questions);

		if (!Check(TEXT("U-MAT-07.22"), IsComplete(NearFirst, 3) && IsComplete(FarFirst, 3) && NearFirst.bEnabled && FarFirst.bEnabled, TEXT("the physics thread did not answer for the three bodies with the LOD on")))
		{
			return;
		}
		const bool bInResimulationDistance = IsWithinResimulationDistance(Parameters, NearFirst.Answers[0], NearFirst.Answers[2]);
		const double FarTime = TimeBehind(Parameters, FarFirst.Answers[1], FarFirst.Answers[2]);
		Check(TEXT("U-MAT-07.23"), !NearFirst.Answers[0].bHasData && !NearFirst.Answers[1].bHasData && bInResimulationDistance && FarTime > 0.0,
			FString::Printf(TEXT("set-up: the focal particles get %s and %s, the body is inside the resimulation distance of the near one (%d) and %g s behind by the far one; expected no data for both, inside, and behind"),
				*ToText(NearFirst.Answers[0]), *ToText(NearFirst.Answers[1]), bInResimulationDistance, FarTime));

		/** The search stops at the first focal particle that has the body inside its resimulation distance. */
		Check(TEXT("U-MAT-07.24"), IsAligned(NearFirst.Answers[2], 0.0, NearFirst.CurrentFrame),
			FString::Printf(TEXT("near focal particle registered first: the body gets %s; expected time 0 and the current frame %d"), *ToText(NearFirst.Answers[2]), NearFirst.CurrentFrame));
		/** Registered the other way round the near focal particle decides as well: the smallest aligned time is kept. */
		LogValue(TEXT("AlignedTimeFarFocalFirst"), FarFirst.Answers[2].AlignedTime);
		Check(TEXT("U-MAT-07.25"), IsAligned(FarFirst.Answers[2], 0.0, FarFirst.CurrentFrame),
			FString::Printf(TEXT("far focal particle registered first: the body gets %s; expected time 0 and the current frame %d, not the far one's time %.5f s"), *ToText(FarFirst.Answers[2]), FarFirst.CurrentFrame, FarTime));
	});

	Case(TEXT("U-MAT-07b The nearer of two focal particles decides"), [this]()
	{
		const FLodParameters Parameters = FLodParameters();
		UWorld* World = SetUpLodWorld(TEXT("U-MAT-07b.1"), Parameters);
		if (World == nullptr)
		{
			return;
		}
		AStaticMeshActor* NearFocal = SpawnCube(*World, FVector(0.0, 0.0, 1000.0), ECubeKind::Floating);
		AStaticMeshActor* FarFocal = SpawnCube(*World, FVector(-2000.0, 0.0, 1000.0), ECubeKind::Floating);
		const AStaticMeshActor* Body = SpawnCube(*World, FVector(0.0, 300.0, 1000.0), ECubeKind::Floating);
		Fixture.TickFrames(3);
		const FLodQuestion Questions[] = { AskAbout(NearFocal), AskAbout(FarFocal), AskAbout(Body) };

		NearFocal->RegisterAsFocalPointInPhysicsReplicationLOD();
		FarFocal->RegisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);
		const FLodRead NearFirst = Ask(World, Questions);

		NearFocal->UnregisterAsFocalPointInPhysicsReplicationLOD();
		FarFocal->UnregisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);
		FarFocal->RegisterAsFocalPointInPhysicsReplicationLOD();
		NearFocal->RegisterAsFocalPointInPhysicsReplicationLOD();
		Fixture.TickFrames(3);
		const FLodRead FarFirst = Ask(World, Questions);

		if (!Check(TEXT("U-MAT-07b.2"), IsComplete(NearFirst, 3) && IsComplete(FarFirst, 3) && NearFirst.bEnabled && FarFirst.bEnabled, TEXT("the physics thread did not answer for the three bodies with the LOD on")))
		{
			return;
		}
		const double NearTime = TimeBehind(Parameters, NearFirst.Answers[0], NearFirst.Answers[2]);
		const double FarTime = TimeBehind(Parameters, NearFirst.Answers[1], NearFirst.Answers[2]);
		const bool bInResimulationDistance = IsWithinResimulationDistance(Parameters, NearFirst.Answers[0], NearFirst.Answers[2]);
		Check(TEXT("U-MAT-07b.3"), NearTime == 0.0 && !bInResimulationDistance && FarTime > 0.0,
			FString::Printf(TEXT("set-up: the body is %g s behind by the near focal particle, inside its resimulation distance %d, and %g s behind by the far one; expected 0, outside, and behind"), NearTime, bInResimulationDistance, FarTime));

		/** A body inside the full prediction distance of one focal particle is on the predicted timeline, wherever the other focal particles are. */
		LogValue(TEXT("AlignedTimeNearFocalFirst"), NearFirst.Answers[2].AlignedTime);
		LogValue(TEXT("AlignedTimeFarFocalFirst"), FarFirst.Answers[2].AlignedTime);
		Check(TEXT("U-MAT-07b.4"), IsAligned(NearFirst.Answers[2], 0.0, NearFirst.CurrentFrame),
			FString::Printf(TEXT("near focal particle registered first: the body gets %s; expected the near one's time 0 and the current frame %d, not the far one's %.5f s"), *ToText(NearFirst.Answers[2]), NearFirst.CurrentFrame, FarTime));
		Check(TEXT("U-MAT-07b.5"), IsAligned(FarFirst.Answers[2], 0.0, FarFirst.CurrentFrame),
			FString::Printf(TEXT("far focal particle registered first: the body gets %s; expected the near one's time 0 and the current frame %d, not the far one's %.5f s"), *ToText(FarFirst.Answers[2]), FarFirst.CurrentFrame, FarTime));
	});
}

UWorld* FNetPhysUnitMathLodSpec::SetUpLodWorld(const TCHAR* CheckId, const UE::NetPhysics::Tests::Private::UnitMathLod::FLodParameters& Parameters)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathLod;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(FNetPhysCaseContext())))
	{
		return nullptr;
	}
	FScopedNetPhysicsSettings& CVars = Fixture.GetSettings();
	const bool bCVarsSet = CVars.SetInt(OverrideEnabledName, 1)
		&& CVars.SetFloat(MinimumBaseDistanceName, static_cast<float>(Parameters.MinimumBaseDistance))
		&& CVars.SetFloat(RadiusMultiplierName, static_cast<float>(Parameters.RadiusMultiplier))
		&& CVars.SetFloat(ResimulationModeName, static_cast<float>(Parameters.ResimulationMode))
		&& CVars.SetFloat(FullPredictionName, static_cast<float>(Parameters.FullPrediction))
		&& CVars.SetFloat(TimeOverDistanceName, static_cast<float>(Parameters.TimeOverDistance));
	UWorld* World = Fixture.GetClientWorld(0);
	const bool bHasScene = World != nullptr && World->GetPhysicsScene() != nullptr && World->GetPhysicsScene()->GetSolver() != nullptr;
	LogValue(TEXT("CustomReplicationFactory"), FPhysScene::PhysicsReplicationFactory.IsValid() ? 1.0 : 0.0);
	return Check(CheckId, bCVarsSet && bHasScene, TEXT("the replication LOD console variables could not be set or the owner's world has no physics solver")) ? World : nullptr;
}

UE::NetPhysics::Tests::Private::UnitMathLod::FLodRead FNetPhysUnitMathLodSpec::Ask(UWorld* World, TConstArrayView<UE::NetPhysics::Tests::Private::UnitMathLod::FLodQuestion> Questions)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMathLod;

	Chaos::FPhysicsSolver* Solver = World->GetPhysicsScene()->GetSolver();
	const TSharedRef<FLodReadState, ESPMode::ThreadSafe> State = MakeShared<FLodReadState, ESPMode::ThreadSafe>();
	State->Read.Questions = TArray<FLodQuestion>(Questions);
	Solver->EnqueueCommandImmediate([State, Solver]()
	{
		FScopeLock ScopeLock(&State->Lock);
		FLodRead& Read = State->Read;
		IPhysicsReplicationLODAsync* Lod = Solver->GetPhysicsReplicationLOD_Internal();
		Read.bHasLod = Lod != nullptr;
		Read.bEnabled = Lod != nullptr && Lod->IsEnabled();
		Read.CurrentFrame = Solver->GetCurrentFrame();
		Read.Dt = Solver->GetAsyncDeltaTime();
		Chaos::FReadPhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetRead();
		for (int32 Index = 0; Index < Read.Questions.Num(); ++Index)
		{
			const FLodQuestion& Question = Read.Questions[Index];
			FLodAnswer Answer;
			if (const Chaos::FGeometryParticleHandle* Particle = Question.Object ? Interface.GetParticle(Question.Object) : nullptr)
			{
				Answer.bHasParticle = true;
				Answer.Position = Particle->GetX();
				Answer.Radius = Particle->LocalBounds().CenterRadius();
			}
			/** The LOD answers into one object of its own, so the answer is copied before the next question. */
			if (const FPhysicsRepLodData* Data = (Lod != nullptr && Question.Object) ? Lod->GetLODData_Internal(Question.Object, Question.Flags) : nullptr)
			{
				Answer.bHasData = true;
				Answer.bDataAssigned = Data->DataAssigned;
				Answer.AlignedTime = Data->AlignedTime;
				Answer.AlignedFrame = Data->AlignedFrame;
			}
			Read.Answers.Add(Answer);
		}
		Read.bRan = true;
	});
	Fixture.TickFrames(1);

	FScopeLock ScopeLock(&State->Lock);
	return State->Read;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
