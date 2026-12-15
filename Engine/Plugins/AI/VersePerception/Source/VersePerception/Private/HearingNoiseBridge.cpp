// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HearingNoiseBridge.h"

#include "ActorEntitySubsystem.h"
#include "AutoRTFM.h"
#include "Component.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityVerseEngineSubsystem.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "HearingPerceptionComponents.h"
#include "Misc/ScopeExit.h"
#include "Perception/AIPerceptionSpatialRegistry.h"
#include "Perception/AISense_Hearing.h"
#include "SimulationEntity.h"
#include "SpatialMath/Vector3.h"
#include "SpatialSenseProxy.h"
#include "Templates/NonNullPointer.h"
#include "TransformEntityComponent.h"
#include "Utils/ContentScopeRepository.h"
#include "VersePerception.Perception.gen.h"
#include "VersePerceptionTrace.h"
#include "VerseStm.h"
#include "VerseString.h"

DEFINE_LOG_CATEGORY_STATIC(LogHearingNoiseBridge, Log, All);

// The shared denominator: cycle time over this gives cost per noise on the same workload.
DECLARE_STATS_GROUP(TEXT("HearingNoiseBridge"), STATGROUP_HearingNoiseBridge, STATCAT_Advanced);
DECLARE_DWORD_COUNTER_STAT(TEXT("Noises observed"), STAT_HNB_NoisesObserved, STATGROUP_HearingNoiseBridge);
DECLARE_DWORD_COUNTER_STAT(TEXT("Noises reaching Verse"), STAT_HNB_NoisesReachingVerse, STATGROUP_HearingNoiseBridge);
DECLARE_DWORD_COUNTER_STAT(TEXT("Deliveries"), STAT_HNB_Deliveries, STATGROUP_HearingNoiseBridge);
DECLARE_CYCLE_STAT(TEXT("Noise bridge"), STAT_HNB_Bridge, STATGROUP_HearingNoiseBridge);

namespace
{
	/** Reach used when a noise declares no MaxRange. Exposed because the right value is content-dependent. */
	float GNoiseBridgeDefaultReach = 1500.f;
	FAutoConsoleVariableRef CVarNoiseBridgeDefaultReach(
		TEXT("VersePerception.Hearing.DefaultNoiseReach"),
		GNoiseBridgeDefaultReach,
		TEXT("Reach in cm applied to a noise that declares no MaxRange, when delivering it to Verse hearing detectors."),
		ECVF_Default);

	/** Anchor for reach-to-decibels: a noise reaching exactly this far reports at GNoiseBridgeReferenceDb. */
	float GNoiseBridgeReferenceReach = 1500.f;
	FAutoConsoleVariableRef CVarNoiseBridgeReferenceReach(
		TEXT("VersePerception.Hearing.ReferenceReach"),
		GNoiseBridgeReferenceReach,
		TEXT("Reach in cm that maps to VersePerception.Hearing.ReferenceDb when converting an engine noise to dB SPL."),
		ECVF_Default);

	float GNoiseBridgeReferenceDb = 60.f;
	FAutoConsoleVariableRef CVarNoiseBridgeReferenceDb(
		TEXT("VersePerception.Hearing.ReferenceDb"),
		GNoiseBridgeReferenceDb,
		TEXT("dB SPL reported for a noise whose reach equals VersePerception.Hearing.ReferenceReach."),
		ECVF_Default);

	/**
	 * Convert how far a noise carries into a level at the source, in dB SPL. Inverse-square, so twice
	 * the reach is +6.02 dB. Reversed: Reach = ReferenceReach * 10^((Db - ReferenceDb) / 20)
	 *
	 * @param Reach  Effective reach in cm. Must be > 0; the caller drops a noise that reaches nobody.
	 */
	float ReachToDecibels(float Reach)
	{
		// The reference is operator-set, so a zero would put +inf into every reported level.
		const float ReferenceReach = FMath::Max(1.f, GNoiseBridgeReferenceReach);
		return GNoiseBridgeReferenceDb + 20.f * FMath::LogX(10.f, Reach / ReferenceReach);
	}
}

/* static */ UHearingNoiseBridge* UHearingNoiseBridge::Get(verse::hearing_detector_component* Detector)
{
	const UWorld* World = Detector ? Detector->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UHearingNoiseBridge>() : nullptr;
}

void UHearingNoiseBridge::AddListener(TWeakObjectPtr<verse::hearing_detector_component> Detector)
{
	// A detector can enrol during teardown after this subsystem has gone; it must not bind again.
	if (bDeinitialized)
	{
		return;
	}

	Listeners.Add(Detector);
	PruneDeadListeners();
	RefreshNoiseBinding();
}

void UHearingNoiseBridge::RemoveListener(TWeakObjectPtr<verse::hearing_detector_component> Detector)
{
	if (bDeinitialized)
	{
		return;
	}

	Listeners.Remove(Detector);
	PruneDeadListeners();
	RefreshNoiseBinding();
}

void UHearingNoiseBridge::PruneDeadListeners()
{
	// A detector destroyed without leaving never calls RemoveListener; swept on membership changes, not per noise.
	for (auto It = Listeners.CreateIterator(); It; ++It)
	{
		if (!It->IsValid())
		{
			It.RemoveCurrent();
		}
	}
}

void UHearingNoiseBridge::RefreshNoiseBinding()
{
	const bool bWantBound = !Listeners.IsEmpty();
	if (bWantBound == NoiseEventHandle.IsValid())
	{
		return;
	}

	if (bWantBound)
	{
		NoiseEventHandle = UAISense_Hearing::OnNoiseEventRegistered().AddUObject(this, &UHearingNoiseBridge::HandleNoiseEvent);
	}
	else
	{
		UAISense_Hearing::OnNoiseEventRegistered().Remove(NoiseEventHandle);
		NoiseEventHandle.Reset();
	}
}

void UHearingNoiseBridge::Deinitialize()
{
	bDeinitialized = true;
	UAISense_Hearing::OnNoiseEventRegistered().Remove(NoiseEventHandle);
	NoiseEventHandle.Reset();
	Listeners.Empty();

	Super::Deinitialize();
}

bool UHearingNoiseBridge::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	// Matches the registry it queries; perception is a gameplay concern.
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UHearingNoiseBridge::HandleNoiseEvent(const FAINoiseEvent& Event, UWorld* NoiseWorld)
{
	SCOPE_CYCLE_COUNTER(STAT_HNB_Bridge);

	if (Listeners.IsEmpty())
	{
		return;
	}

	UWorld* World = GetWorld();

	// The broadcast is static. Filtered on the raising sense's world: an instigator may be absent or dead.
	if (!World || NoiseWorld != World)
	{
		return;
	}

	// Attribution is by entity, so a noise with no live instigator has no subject Verse could name.
	AActor* Instigator = Event.Instigator;
	if (!IsValid(Instigator))
	{
		return;
	}

	// After the world filter: stats are process-global, so every world's copy inflates the denominator.
	INC_DWORD_STAT(STAT_HNB_NoisesObserved);

	USpatialSenseProxyRegistry* Registry = World->GetSubsystem<USpatialSenseProxyRegistry>();
	UActorEntitySubsystem* ActorEntities = UActorEntitySubsystem::Get(World);
	if (!Registry || !ActorEntities)
	{
		return;
	}

	// Reach comes from the event alone; engine hearing also applies each listener's range, which this cannot.
	const float ClampedLoudness = FMath::Max(0.f, Event.Loudness);
	const float Reach = (Event.MaxRange > 0.f ? Event.MaxRange : GNoiseBridgeDefaultReach) * ClampedLoudness;
	if (Reach <= 0.f)
	{
		// Dropped before any lookup or creation, and keeps the reach-to-dB conversion clear of log10(0).
		return;
	}

	// Lookup only, so it builds no entity: an actor without one carries nothing a subscriber could act on.
	verse::entity* InstigatorEntity = ActorEntities->FindEntityForActor(Instigator, /*bAllowCreateEntity*/ false);
	if (!InstigatorEntity)
	{
		return;
	}

	// Before anything is built: this runs for every noise and nearly all of them reach nobody.
	TArray<TNonNullPtr<verse::component>> Detectors;
	Registry->QueryDetectorsInRadius(
		FVector3f(Event.NoiseLocation),
		Reach,
		verse::actor_hearing_emitter_component::StaticClass(),
		// Through the registry's own resolver: the rows matched against were scoped the same way.
		UAIPerceptionSpatialRegistry::ResolveScope(World, Instigator),
		Detectors);

	// Now, not at delivery: otherwise every actor near its own noise builds a component for nobody.
	Detectors.RemoveAll([InstigatorEntity](const TNonNullPtr<verse::component>& Candidate)
	{
		return Candidate->GetEntity() == InstigatorEntity;
	});

	const bool bTraceNoise = UE::VersePerception::Trace::IsRecordingHearing();
	UE::VersePerception::Trace::FEngineNoise TracedNoise;
	if (bTraceNoise)
	{
		TracedNoise.InstigatorEntity = InstigatorEntity;
		TracedNoise.Location = FVector(Event.NoiseLocation);
		TracedNoise.Reach = Reach;
		TracedNoise.Loudness = ReachToDecibels(Reach);
		TracedNoise.bDefaultReach = Event.MaxRange <= 0.f;
	}

	if (Detectors.IsEmpty())
	{
		if (bTraceNoise)
		{
			UE::VersePerception::Trace::OutputEngineNoise(TracedNoise);
		}
		return;
	}

	// All of them, not just the innermost: a chain A -> B -> A would overwrite A's stand-in mid-read.
	if (DeliveringFor.Contains(InstigatorEntity))
	{
		UE_LOGF(LogHearingNoiseBridge, Warning,
			"Noise from %ls raised while a noise from the same actor was mid-delivery; not carried to Verse, "
			"though AI still hears it. A hearing handler should not make that actor raise another noise.",
			*Instigator->GetName());
		return;
	}
	DeliveringFor.Add(InstigatorEntity);
	ON_SCOPE_EXIT{ DeliveringFor.Remove(InstigatorEntity); };

	// On the instigator's entity and get-or-create, so it costs once per actor. Transacted: it mutates composition.
	verse::actor_hearing_emitter_component* Emitter = nullptr;
	// The noise is raised from gameplay code with no content scope, so the instigator's own is set first.
	UContentScopeRepository* ScopeRepository = UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository();
	UContentScopeRepository::FScopeGuard AttributionScope(ScopeRepository, ASimulationEntity::GetEntityOwner(InstigatorEntity));
	// Converted in open code, so the name table is not read inside the transaction.
	const verse::string NoiseTag = Event.Tag.IsNone() ? verse::string() : FStringToVerseString(Event.Tag.ToString());
	const AutoRTFM::ETransactionResult AttributionResult = AutoRTFM::Transact([&]
	{
		Emitter = InstigatorEntity->GetOrCreateComponentByType<verse::actor_hearing_emitter_component>();
		if (Emitter)
		{
			// dB SPL at the source, so reach converts to a level. Owner is for init tracking, not ownership.
			Emitter->ActorLoudness.Set(static_cast<double>(ReachToDecibels(Reach)), Emitter);
			// The noise's own location, not the instigator's. FromFVector: Verse vector3 is wound oppositely.
			Emitter->ActorNoisePosition.Set(VerseSpatialMath::FromFVector(Event.NoiseLocation), Emitter);
			// New id, so the hearing data the first detector builds for this noise is reused by the other detectors.
			Emitter->ActorNoiseId.Set(Emitter->ActorNoiseId.Get() + 1, Emitter);
			Emitter->ActorNoiseTag.Set(NoiseTag, Emitter);
		}
	});

	if (AutoRTFM::HasAborted(AttributionResult) || !Emitter)
	{
		// Nothing to repair: with no attribution component there is no emitter to tell anyone about.
		UE_LOGF(LogHearingNoiseBridge, Verbose,
			"Noise from %ls: could not attribute it to a Verse emitter; not delivered.",
			*Instigator->GetName());
		return;
	}

	const verse::FExecutionContext& Context = verse::FExecutionContext::GetActiveContext();
	// As they happen, not from the candidate list, which still holds rejects and the self-pair.
	int32 Delivered = 0;
	for (TNonNullPtr<verse::component> DetectorComponent : Detectors)
	{
		verse::hearing_detector_component* Detector = Cast<verse::hearing_detector_component>(DetectorComponent.Get());
		if (!Detector)
		{
			// Expected: a generic spatial detector naming a hearing emitter has no hearing entry point.
			continue;
		}

		// A detector the registry has not yet pruned may have lost its entity, and has no scope to deliver under.
		verse::entity* DetectorEntity = Detector->GetEntity();
		if (!DetectorEntity)
		{
			continue;
		}

		// The detector's own scope, as the subscriber filter it runs belongs to its content.
		UContentScopeRepository::FScopeGuard DeliveryScope(ScopeRepository, ASimulationEntity::GetEntityOwner(DetectorEntity));
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			if (bTraceNoise)
			{
				const verse::transform_component* DetectorTransform = verse::transform_component::GetNearestTransformComponent(DetectorEntity);
				UE::VersePerception::Trace::FTransition Transition;
				Transition.Detector = Detector;
				Transition.Emitter = Emitter;
				Transition.DetectedEntity = InstigatorEntity;
				Transition.Sense = UE::VersePerception::Trace::ESense::Hearing;
				Transition.State = UE::VersePerception::Trace::EState::Instant;
				Transition.Position = FVector(Event.NoiseLocation);
				Transition.DetectorPosition = DetectorTransform != nullptr ? DetectorTransform->GetGlobalFTransformUntracked().GetLocation() : FVector::ZeroVector;
				Transition.Value = TracedNoise.Loudness;
				UE::VersePerception::Trace::OutputTransition(Transition);
				Detector->OnNoiseHeardTraced(Context, Emitter);
			}
			else
			{
				// Has no recording check in Verse, as engine noises are frequent.
				Detector->OnNoiseHeard(Context, Emitter);
			}
		});

		if (AutoRTFM::HasAborted(Result))
		{
			// A one-shot with no residency, so there is nothing to roll back and nothing to retry.
			if (Result == AutoRTFM::ETransactionResult::AbortedByLanguage)
			{
				// Permanent, so it loses every noise for the session. Keyed per handler: OnSpatialChange may be fine.
				if (Registry->ClaimLanguageAbortReport(Detector, ESpatialAbortHandler::NoiseDelivery))
				{
					UE_LOGF(LogHearingNoiseBridge, Error,
						"Hearing detector %ls: OnNoiseHeard cannot run transactionally, so no engine noise "
						"will ever reach it. This detector is deaf to them for the rest of the session.",
						*Detector->GetName());
				}
			}
			else
			{
				UE_LOGF(LogHearingNoiseBridge, Verbose,
					"Hearing detector %ls: OnNoiseHeard aborted; this noise is not delivered.",
					*Detector->GetName());
			}
			continue;
		}
		++Delivered;
	}

	// Increment the id again, so a later read, from content or another noise, builds fresh data instead of reusing this noise's.
	// The tag is emptied too, so a later Verse Emit on this emitter carries no stale tag.
	AutoRTFM::Transact([Emitter]
	{
		Emitter->ActorNoiseId.Set(Emitter->ActorNoiseId.Get() + 1, Emitter);
		Emitter->ActorNoiseTag.Set(verse::string(), Emitter);
	});

	if (bTraceNoise)
	{
		TracedNoise.Emitter = Emitter;
		TracedNoise.DetectorsReached = Delivered;
		UE::VersePerception::Trace::OutputEngineNoise(TracedNoise);
	}

	if (Delivered > 0)
	{
		// Against the observed count, gives the fraction of noise traffic that reaches Verse.
		INC_DWORD_STAT(STAT_HNB_NoisesReachingVerse);
		INC_DWORD_STAT_BY(STAT_HNB_Deliveries, Delivered);
	}
}

namespace verse
{
namespace Perception
{
	void ListenForEngineNoises(TNonNullPtr<hearing_detector_component> Detector)
	{
		// On commit: enrolment runs inside the Verse caller's transaction, and the broadcast the bridge may bind
		// is process-global, so an aborted enrolment must leave it untouched.
		::Verse::Stm::OnCommit([WeakBridge = TWeakObjectPtr<UHearingNoiseBridge>(UHearingNoiseBridge::Get(Detector)),
			WeakDetector = TWeakObjectPtr<hearing_detector_component>(Detector.Get())]()
		{
			if (UHearingNoiseBridge* Bridge = WeakBridge.Get())
			{
				Bridge->AddListener(WeakDetector);
			}
		});
	}

	void StopListeningForEngineNoises(TNonNullPtr<hearing_detector_component> Detector)
	{
		// Resolved now: by commit the detector may be gone, and it still has to leave the set.
		::Verse::Stm::OnCommit([WeakBridge = TWeakObjectPtr<UHearingNoiseBridge>(UHearingNoiseBridge::Get(Detector)),
			WeakDetector = TWeakObjectPtr<hearing_detector_component>(Detector.Get())]()
		{
			if (UHearingNoiseBridge* Bridge = WeakBridge.Get())
			{
				Bridge->RemoveListener(WeakDetector);
			}
		});
	}
}
}
