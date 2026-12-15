// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TakeRecorderRelevantSource.h"

#include "Algo/AnyOf.h"
#include "Algo/Transform.h"
#include "Containers/ArrayView.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "LevelSequence.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CoreDelegates.h"
#include "Relevancy/TakeRecorderRelevancyEvaluator.h"
#include "Relevancy/TakeRecorderRelevancyMonitor.h"
#include "Relevancy/TakeRecorderRelevancyRuleSet.h"
#include "Relevancy/TakeRecorderRelevancyRuleSetActor.h"
#include "TakeRecorderSourcesUtils.h"
#include "TakesCoreLog.h"
#include "TakesUtils.h"
#include "Templates/Casts.h"
#include "Trace/TakeSourcesTracing.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#include "Editor.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(TakeRecorderRelevantSource)

#define LOCTEXT_NAMESPACE "UTakeRecorderRelevantSource"

namespace UE::TakeRecorderRelevantSource::Private
{

/**
 * @param InSharedRuleSet	Reference to a rule set actor.
 * @param InWorld			World the rule set will be used in. A reference to an editor world actor is mapped to its counterpart
 *							when this is a play-in-editor world.
 * @return The actor in InWorld, or null if it cannot be found.
 */
static const ATakeRecorderRelevancyRuleSetActor* ResolveRuleSetActor(const TSoftObjectPtr<ATakeRecorderRelevancyRuleSetActor>& InSharedRuleSet, UWorld* InWorld)
{
	ATakeRecorderRelevancyRuleSetActor* Actor = InSharedRuleSet.Get();
	if (!::IsValid(Actor))
	{
		return nullptr;
	}

#if WITH_EDITOR
	if (InWorld && InWorld->IsPlayInEditor() && Actor->GetWorld() != InWorld)
	{
		// GetSimWorldCounterpartActor resolves through GEditor->PlayWorld, which has no way to target a specific PIE world, so
		// this can return an actor from a different simulation when more than one is running. Left as-is rather than rejecting
		// it: GEditor->PlayWorld changes with tick order, so a world check here would pass or fail unpredictably for the same
		// configuration rather than fixing it.
		return Cast<ATakeRecorderRelevancyRuleSetActor>(EditorUtilities::GetSimWorldCounterpartActor(Actor));
	}
#endif // WITH_EDITOR

	return Actor;
}

/** @return The world rule set actors are counted and checked in outside a take: the first play-in-editor world, otherwise the first game or editor world. */
static UWorld* FindRuleSetActorWorld()
{
	if (UWorld* PIEWorld = TakesUtils::GetFirstPIEWorld())
	{
		return PIEWorld;
	}

	if (GEngine)
	{
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			if (Context.WorldType == EWorldType::Game || Context.WorldType == EWorldType::Editor)
			{
				return Context.World();
			}
		}
	}

	return nullptr;
}

} // namespace UE::TakeRecorderRelevantSource::Private

void UTakeRecorderRelevantSource::BeginDestroy()
{
	UnbindEndFrame();
	ResetRelevancyMonitor();

	SourceSet.Reset();

	Super::BeginDestroy();
}

#if WITH_EDITOR
void UTakeRecorderRelevantSource::PostEditChangeProperty(FPropertyChangedEvent& InPropertyChangedEvent)
{
	Super::PostEditChangeProperty(InPropertyChangedEvent);
	++PreviewRevision;
}

FName UTakeRecorderRelevantSource::GetNextLocalRuleSetName() const
{
	return TakeRecorderSourcesUtils::MakeUniqueRuleSetName(LocalRuleSets);
}
#endif // WITH_EDITOR

FTakeRecorderRelevancyRuleSet& UTakeRecorderRelevantSource::AddOrFindRuleSet(FName InName)
{
	return LocalRuleSets.FindOrAdd(InName);
}

const FTakeRecorderRelevancyRuleSet* UTakeRecorderRelevantSource::FindRuleSet(FName InName) const
{
	return LocalRuleSets.Find(InName);
}

void UTakeRecorderRelevantSource::ForEachActiveEvaluator(TSubclassOf<UTakeRecorderRelevancyEvaluator> InType, UE::TakesCore::ITakeRecorderRelevancyMonitor::FEvaluatorVisitorFuncRef InFunc)
{
	// If the monitor is not currently active, we cannot visit anything.
	if (RelevancyMonitor.IsValid())
	{
		RelevancyMonitor->VisitEvaluators(InType, InFunc);
	}
}

void UTakeRecorderRelevantSource::Initialize()
{
	Super::Initialize();

	if (const UTakeRecorderRelevantSourceDefaults* Defaults = GetSourceDefaults())
	{
		for (const TPair<FName, FTakeRecorderRelevancyRuleSetDefinition>& Entry : Defaults->DefaultRuleSets)
		{
			const FTakeRecorderRelevancyRuleSetDefinition& RuleSetDefinition = Entry.Value;
			FTakeRecorderRelevancyRuleSet& RuleSet = AddOrFindRuleSet(Entry.Key);

			for (const FTakeRecorderRelevancyEvaluatorDefinition& EvaluatorDefinition : RuleSetDefinition.Evaluators)
			{
				if (UTakeRecorderRelevancyEvaluator* Evaluator = EvaluatorDefinition.CreateEvaluator(this))
				{
					RuleSet.Evaluators.Add(Evaluator);
				}
			}
		}

		bUseAllRuleSetActors = Defaults->bUseAllRuleSetActors;
		bRelevantWhenNoEvaluators = Defaults->bRelevantWhenNoEvaluators;
		RelevancyMode = Defaults->RelevancyMode;
	}

	UnbindEndFrame();
	ResetRelevancyMonitor();
}

void UTakeRecorderRelevantSource::PreRemove()
{
	UnbindEndFrame();
	ResetRelevancyMonitor();

	Super::PreRemove();
}

TArray<UTakeRecorderSource*> UTakeRecorderRelevantSource::PreRecording(ULevelSequence* InSequence, FMovieSceneSequenceID InSequenceID, ULevelSequence* InRootSequence, FManifestSerializer* InManifestSerializer)
{
	UE_SCOPED_TAKESOURCES_TRACE(UTakeRecorderRelevantSource::PreRecording);
	SourceSet.Reset();

	UnbindEndFrame();
	ResetRelevancyMonitor();

	OwningRecordWorld = TakeRecorderSourcesUtils::GetSourceWorld(InSequence);

	MonitorUpdatePhase = GetMonitorUpdatePhase();

	TArray<UTakeRecorderSource*> Sources = Super::PreRecording(InSequence, InSequenceID, InRootSequence, InManifestSerializer);

	TakeRuleSets = GatherRuleSets(GetOwningRecordWorld());
	RelevancyMonitor = MakeMonitor();

	return Sources;
}

void UTakeRecorderRelevantSource::StartRecording(const FTimecode& InSectionStartTimecode, const FFrameNumber& InSectionFirstFrame, ULevelSequence* InSequence)
{
	Super::StartRecording(InSectionStartTimecode, InSectionFirstFrame, InSequence);

	ensureMsgf(!EndFrameHandle.IsValid(), TEXT("StartRecording called on %s while already recording."), *GetPathName());
	UnbindEndFrame();

	EndFrameHandle = FCoreDelegates::OnEndFrame.AddUObject(this, &ThisClass::HandleEndFrame);
}

void UTakeRecorderRelevantSource::TickRecording(const FQualifiedFrameTime& CurrentSequenceTime)
{
	UE_SCOPED_TAKESOURCES_TRACE(UTakeRecorderRelevantSource::TickRecording);

	if (MonitorUpdatePhase == EMonitorUpdatePhase::TickRecording)
	{
		UpdateMonitor();
	}
}

void UTakeRecorderRelevantSource::StopRecording(ULevelSequence* InSequence)
{
	UnbindEndFrame();
	ResetRelevancyMonitor();
	Super::StopRecording(InSequence);
}

TArray<UTakeRecorderSource*> UTakeRecorderRelevantSource::PostRecording(ULevelSequence* InSequence, ULevelSequence* InRootSequence, const bool bCancelled)
{
	UnbindEndFrame();
	ResetRelevancyMonitor();

	OwningRecordWorld.Reset();

	TArray<UTakeRecorderSource*> SourcesToRemove = Super::PostRecording(InSequence, InRootSequence, bCancelled);
	SourcesToRemove.Append(SourceSet.GetValidSources());
	SourceSet.Reset();
	return SourcesToRemove;
}

void UTakeRecorderRelevantSource::ResetRelevancyMonitor()
{
	RelevancyMonitor.Reset();
	TakeRuleSets.Reset();
}

void UTakeRecorderRelevantSource::GetRelevancyCandidateClasses(TArray<const UClass*>& OutClasses) const
{
	OutClasses.Add(UObject::StaticClass());
}

UE::TakesCore::FTakeRecorderRelevancyMonitorSettings UTakeRecorderRelevantSource::MakeMonitorSettings() const
{
	UE::TakesCore::FTakeRecorderRelevancyMonitorSettings Settings{ .Mode = RelevancyMode, .bRelevantWhenNoEvaluators = bRelevantWhenNoEvaluators };
	GetRelevancyCandidateClasses(Settings.CandidateClasses);
	return Settings;
}

bool UTakeRecorderRelevantSource::HasAnyEvaluator() const
{
	auto ContainsValidEvaluator = [](TConstArrayView<TObjectPtr<UTakeRecorderRelevancyEvaluator>> InEvaluators)
	{
		return Algo::AnyOf(InEvaluators, [](const TObjectPtr<UTakeRecorderRelevancyEvaluator>& InEvaluator) { return ::IsValid(InEvaluator); });
	};

	for (const TPair<FName, FTakeRecorderRelevancyRuleSet>& Entry : LocalRuleSets)
	{
		if (ContainsValidEvaluator(Entry.Value.Evaluators))
		{
			return true;
		}
	}

	if (bUseAllRuleSetActors)
	{
		if (UWorld* World = UE::TakeRecorderRelevantSource::Private::FindRuleSetActorWorld())
		{
			for (TActorIterator<ATakeRecorderRelevancyRuleSetActor> It(World); It; ++It)
			{
				if (ContainsValidEvaluator(It->GetEvaluators()))
				{
					return true;
				}
			}
		}

		return false;
	}

	for (const TSoftObjectPtr<ATakeRecorderRelevancyRuleSetActor>& RuleSetActor : RuleSetActors)
	{
		// An empty entry was never pointed at an actor, so it is not a configured evaluator.
		if (RuleSetActor.IsNull())
		{
			continue;
		}

		const ATakeRecorderRelevancyRuleSetActor* Actor = UE::TakeRecorderRelevantSource::Private::ResolveRuleSetActor(RuleSetActor, UE::TakeRecorderRelevantSource::Private::FindRuleSetActorWorld());
		if (!Actor || ContainsValidEvaluator(Actor->GetEvaluators()))
		{
			return true;
		}
	}

	return false;
}

int32 UTakeRecorderRelevantSource::GetNumRuleSets() const
{
	if (!bUseAllRuleSetActors)
	{
		int32 NumSetRuleSetActors = 0;
		for (const TSoftObjectPtr<ATakeRecorderRelevancyRuleSetActor>& RuleSetActor : RuleSetActors)
		{
			NumSetRuleSetActors += RuleSetActor.IsNull() ? 0 : 1;
		}

		return LocalRuleSets.Num() + NumSetRuleSetActors;
	}

	int32 NumRuleSetActors = 0;
	if (UWorld* World = UE::TakeRecorderRelevantSource::Private::FindRuleSetActorWorld())
	{
		for (TActorIterator<ATakeRecorderRelevancyRuleSetActor> It(World); It; ++It)
		{
			++NumRuleSetActors;
		}
	}

	return LocalRuleSets.Num() + NumRuleSetActors;
}

TArray<FTakeRecorderRelevancyRuleSet> UTakeRecorderRelevantSource::GatherRuleSets(UWorld* InWorld) const
{
	TArray<FTakeRecorderRelevancyRuleSet> Gathered;
	Algo::Transform(LocalRuleSets, Gathered, [](const TPair<FName, FTakeRecorderRelevancyRuleSet>& InEntry) { return InEntry.Value; });

	if (bUseAllRuleSetActors)
	{
		if (InWorld)
		{
			for (TActorIterator<ATakeRecorderRelevancyRuleSetActor> It(InWorld); It; ++It)
			{
				Gathered.Add(It->ToRuleSet());
			}
		}

		return Gathered;
	}

	for (const TSoftObjectPtr<ATakeRecorderRelevancyRuleSetActor>& RuleSetActor : RuleSetActors)
	{
		// An empty entry was never pointed at an actor, so there is nothing to resolve or warn about.
		if (RuleSetActor.IsNull())
		{
			continue;
		}

		if (const ATakeRecorderRelevancyRuleSetActor* Actor = UE::TakeRecorderRelevantSource::Private::ResolveRuleSetActor(RuleSetActor, InWorld))
		{
			Gathered.Add(Actor->ToRuleSet());
		}
		else
		{
			UE_LOGF(LogTakesCore, Warning, "%ls: rule set actor '%ls' was not found, so it accepts nothing.", *GetPathName(), *RuleSetActor.ToString());
			FTakeRecorderRelevancyRuleSet& Unresolved = Gathered.AddDefaulted_GetRef();
			Unresolved.bUnresolved = true;
		}
	}

	return Gathered;
}

TArray<FText> UTakeRecorderRelevantSource::GatherRuleSetWarnings() const
{
	TArray<FText> Warnings;

	TArray<const UClass*> CandidateClasses;
	GetRelevancyCandidateClasses(CandidateClasses);

	auto WarnAboutSkippedEvaluators = [&Warnings, &CandidateClasses](TConstArrayView<TObjectPtr<UTakeRecorderRelevancyEvaluator>> InEvaluators, const FText& InRuleSetName)
	{
		for (const UTakeRecorderRelevancyEvaluator* Evaluator : InEvaluators)
		{
			if (::IsValid(Evaluator) && !Evaluator->CanEvaluateAnyOf(CandidateClasses))
			{
			#if WITH_EDITORONLY_DATA
				const FText DisplayNameText = Evaluator->GetClass()->GetDisplayNameText();
			#else // WITH_EDITORONLY_DATA
				const FText DisplayNameText = FText::FromString(Evaluator->GetClass()->GetName());
			#endif // WITH_EDITORONLY_DATA
				Warnings.Add(FText::Format(LOCTEXT("SkippedEvaluator", "{0} in rule set '{1}' cannot judge what this source records, so it is skipped."), DisplayNameText, InRuleSetName));
			}
		}
	};

	for (const TPair<FName, FTakeRecorderRelevancyRuleSet>& Entry : LocalRuleSets)
	{
		const FText RuleSetName = FText::FromName(Entry.Key);
		WarnAboutSkippedEvaluators(Entry.Value.Evaluators, RuleSetName);

		for (const UTakeRecorderRelevancyEvaluator* Evaluator : Entry.Value.Evaluators)
		{
			if (::IsValid(Evaluator) && Evaluator->UsesOwningActor())
			{
			#if WITH_EDITORONLY_DATA
				const FText DisplayNameText = Evaluator->GetClass()->GetDisplayNameText();
			#else // WITH_EDITORONLY_DATA
				const FText DisplayNameText = FText::FromString(Evaluator->GetClass()->GetName());
			#endif // WITH_EDITORONLY_DATA
				Warnings.Add(FText::Format(LOCTEXT("SelfInLocalRuleSet", "{0} in rule set '{1}' measures from Self, which means nothing here, so it measures from the world origin."), DisplayNameText, RuleSetName));
			}
		}
	}

	if (bUseAllRuleSetActors)
	{
		bool bFoundRuleSetActor = false;
		if (UWorld* World = UE::TakeRecorderRelevantSource::Private::FindRuleSetActorWorld())
		{
			for (TActorIterator<ATakeRecorderRelevancyRuleSetActor> It(World); It; ++It)
			{
				bFoundRuleSetActor = true;
				WarnAboutSkippedEvaluators(It->GetEvaluators(), FText::FromString(It->GetActorNameOrLabel()));
			}
		}

		if (!bFoundRuleSetActor)
		{
			Warnings.Add(LOCTEXT("NoRuleSetActorsInWorld", "Uses all rule set actors, but the world has none."));
		}

		return Warnings;
	}

	UWorld* RuleSetActorWorld = UE::TakeRecorderRelevantSource::Private::FindRuleSetActorWorld();
	for (const TSoftObjectPtr<ATakeRecorderRelevancyRuleSetActor>& RuleSetActor : RuleSetActors)
	{
		// An empty entry was never pointed at an actor, so there is nothing to resolve or warn about.
		if (RuleSetActor.IsNull())
		{
			continue;
		}

		if (const ATakeRecorderRelevancyRuleSetActor* Actor = UE::TakeRecorderRelevantSource::Private::ResolveRuleSetActor(RuleSetActor, RuleSetActorWorld))
		{
			WarnAboutSkippedEvaluators(Actor->GetEvaluators(), FText::FromString(Actor->GetActorNameOrLabel()));
		}
		else
		{
			Warnings.Add(FText::Format(LOCTEXT("RuleSetActorNotFound", "Rule set actor '{0}' was not found, so it accepts nothing."), FText::FromString(RuleSetActor.GetAssetName())));
		}
	}

	return Warnings;
}

void UTakeRecorderRelevantSource::HandleEndFrame()
{
	UE_SCOPED_TAKESOURCES_TRACE(UTakeRecorderRelevantSource::HandleEndFrame);

	if (MonitorUpdatePhase == EMonitorUpdatePhase::EndFrame)
	{
		UpdateMonitor();
	}
}

void UTakeRecorderRelevantSource::UpdateMonitor()
{
	if (RelevancyMonitor.IsValid())
	{
		RelevancyMonitor->Update();
	}
}

void UTakeRecorderRelevantSource::UnbindEndFrame()
{
	if (EndFrameHandle.IsValid())
	{
		FCoreDelegates::OnEndFrame.Remove(EndFrameHandle);
		EndFrameHandle.Reset();
	}
}

#undef LOCTEXT_NAMESPACE // "UTakeRecorderRelevantSource"
