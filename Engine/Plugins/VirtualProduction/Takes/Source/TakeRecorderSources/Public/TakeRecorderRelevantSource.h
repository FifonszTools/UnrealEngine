// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "Relevancy/ITakeRecorderRelevancyMonitor.h"
#include "Relevancy/TakeRecorderRelevancyRuleSetActor.h"
#include "Relevancy/TakeRecorderRelevancyRuleSet.h"
#include "Relevancy/TakeRecorderRelevancySourceSet.h"
#include "TakeRecorderRelevantSourceDefaults.h"
#include "TakeRecorderSource.h"
#include "Templates/SubclassOf.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPtr.h"

#include "TakeRecorderRelevantSource.generated.h"

class ULevelSequence;
class UTakeRecorderRelevancyEvaluator;
class UWorld;

namespace UE::TakesCore
{
struct FTakeRecorderRelevancyMonitorSettings;
} // namespace UE::TakesCore

#define UE_API TAKERECORDERSOURCES_API

UCLASS(Abstract, MinimalAPI, Experimental)
class UE_EXPERIMENTAL(6.0, "Take Recorder Relevancy is experimental and may change in a future release.") UTakeRecorderRelevantSource : public UTakeRecorderSource
{
	GENERATED_BODY()

public:
	//~ Begin UObject
	UE_API virtual void BeginDestroy() override;

#if WITH_EDITOR
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& InPropertyChangedEvent) override;
#endif // WITH_EDITOR
	//~ End UObject

	/**
	 * Finds the rule set named InName, adding one that has no evaluators when there is none.
	 *
	 * @param InName	Name of the rule set.
	 * @return Reference to the rule set. This reference is only valid until the next modification to the rule set map.
	 */
	UE_API FTakeRecorderRelevancyRuleSet& AddOrFindRuleSet(FName InName);

	/**
	 * Finds the rule set with the given name.
	 *
	 * @param InName	Name of the rule set.
	 * @return The pointer to the rule set if found or nullptr if it was not found. This pointer is only valid until the next modification to the rule set map.
	 */
	UE_API const FTakeRecorderRelevancyRuleSet* FindRuleSet(FName InName) const;

	/** Iterate every evaluator of the specified type within any active rule set in the active monitor. This does not iterate the configured rule sets. */
	template <typename TEvaluator>
	void ForEachActiveEvaluator(UE::TakesCore::ITakeRecorderRelevancyMonitor::FEvaluatorVisitorFuncRef InFunc)
	{
		ForEachActiveEvaluator(TEvaluator::StaticClass(), InFunc);
	}

	/** Iterate every evaluator of the specified type within any active rule set in the active monitor. This does not iterate the configured rule sets. */
	UE_API void ForEachActiveEvaluator(TSubclassOf<UTakeRecorderRelevancyEvaluator> InType, UE::TakesCore::ITakeRecorderRelevancyMonitor::FEvaluatorVisitorFuncRef InFunc);

	/** Sets whether every considered actor is relevant when there are no evaluators. Applies from the next take; previewed immediately. */
	void SetRelevantWhenNoEvaluators(bool bInRelevantWhenNoEvaluators)
	{
		bRelevantWhenNoEvaluators = bInRelevantWhenNoEvaluators;
		MarkPreviewOutOfDate();
	}

	/** Sets whether every rule set actor in the world is used instead of RuleSetActors. Applies from the next take; previewed immediately. */
	void SetUseAllRuleSetActors(bool bInUseAllRuleSetActors)
	{
		bUseAllRuleSetActors = bInUseAllRuleSetActors;
		MarkPreviewOutOfDate();
	}

	/** @return This source's own rule sets, keyed by name. */
	const TMap<FName, FTakeRecorderRelevancyRuleSet>& GetLocalRuleSets() const
	{
		return LocalRuleSets;
	}

	/** @return Name of the show flag under which this source's relevancy is previewed outside a take, or NAME_None if it has no preview. */
	virtual FName GetPreviewShowFlagName() const
	{
		return NAME_None;
	}

	/** Sets how an actor is recorded once relevant. Applies from the next take; previewed immediately. */
	void SetRelevancyMode(ETakeRecorderRelevancyMode InMode)
	{
		RelevancyMode = InMode;
		MarkPreviewOutOfDate();
	}

	/**
	 * Creates a monitor that previews this source's relevancy outside a take. It reports no transitions, so no sources are created.
	 *
	 * @param InWorld	World to preview in.
	 * @return The started monitor, or null if this source has no preview.
	 */
	virtual TUniquePtr<UE::TakesCore::ITakeRecorderRelevancyMonitor> MakePreviewMonitor(UWorld& InWorld)
	{
		return nullptr;
	}

	/** @return A number that changes whenever this source's configuration is edited, so a preview can tell it is out of date. */
	int32 GetPreviewRevision() const
	{
		return PreviewRevision;
	}

protected:
	/** Marks this source's configuration as changed, so a preview comparing GetPreviewRevision can tell it is out of date. */
	void MarkPreviewOutOfDate()
	{
		++PreviewRevision;
	}

	/** When during the frame the monitor is updated while recording. */
	enum class EMonitorUpdatePhase
	{
		/** Updated from TickRecording, so relevancy is evaluated at the frame time this take is recording into. */
		TickRecording,

		/** Updated from FCoreDelegates::OnEndFrame, so relevancy is evaluated after world ticking and level streaming. */
		EndFrame
	};

	//~ Begin UTakeRecorderSource
	UE_API virtual void Initialize() override;
	UE_API virtual void PreRemove() override;
	UE_API virtual TArray<UTakeRecorderSource*> PreRecording(ULevelSequence* InSequence, FMovieSceneSequenceID InSequenceID, ULevelSequence* InRootSequence, FManifestSerializer* InManifestSerializer) override;
	UE_API virtual void StartRecording(const FTimecode& InSectionStartTimecode, const FFrameNumber& InSectionFirstFrame, ULevelSequence* InSequence) override;
	UE_API virtual void TickRecording(const FQualifiedFrameTime& CurrentSequenceTime) override;
	UE_API virtual void StopRecording(ULevelSequence* InSequence) override;
	UE_API virtual TArray<UTakeRecorderSource*> PostRecording(ULevelSequence* InSequence, ULevelSequence* InRootSequence, const bool bCancelled) override;
	//~ End UTakeRecorderSource

	/** @return The world this source is recording, or null outside a take. */
	UWorld* GetOwningRecordWorld() const
	{
		return OwningRecordWorld.Get();
	}

	/** @return True while a monitor exists, which is from PreRecording until StopRecording. */
	bool IsMonitorValid() const
	{
		return RelevancyMonitor.IsValid();
	}

	/**
	 * Gets the active monitor. A caller that needs the concrete type casts this itself, and is responsible for knowing what
	 * its own MakeMonitor created.
	 *
	 * @return The monitor, or null when there is none.
	 */
	UE::TakesCore::ITakeRecorderRelevancyMonitor* GetRelevancyMonitor() const
	{
		return RelevancyMonitor.Get();
	}

	/** @return A monitor that reports this source's candidates, or null when the source monitors nothing. */
	virtual TUniquePtr<UE::TakesCore::ITakeRecorderRelevancyMonitor> MakeMonitor()
	{
		return nullptr;
	}

	/** @return When during the frame the monitor is updated. Read once per take, in PreRecording. */
	virtual EMonitorUpdatePhase GetMonitorUpdatePhase() const
	{
		return EMonitorUpdatePhase::EndFrame;
	}

	/** Destroys the monitor, then releases the evaluators it used. Safe to call when there is no monitor. */
	void ResetRelevancyMonitor();

	/** @return The project-wide defaults a new source of this type starts from. */
	virtual const UTakeRecorderRelevantSourceDefaults* GetSourceDefaults() const PURE_VIRTUAL(UTakeRecorderRelevantSource::GetSourceDefaults, return nullptr; );

	/** Rule sets of this take that RelevancyMonitor runs, kept alive for as long as it exists. Rule sets and evaluators added or removed during a take apply from the next take. */
	UPROPERTY(Transient)
	TArray<FTakeRecorderRelevancyRuleSet> TakeRuleSets;

	/**
	 * Independent groups of evaluators. An actor is relevant if any rule set accepts it, and a rule set accepts it only if every
	 * evaluator in it does. No evaluators in any rule set means actor relevancy is decided by the value of bRelevantWhenNoEvaluators.
	 * Rule sets and evaluators added or removed during a take apply from the next take.
	 * A rule set added in the editor is named RuleSet_1, RuleSet_2 and so on, using the first name not already in use.
	 */
	UPROPERTY(EditAnywhere, Category = "Relevancy", meta = (GetNextKey = "GetNextLocalRuleSetName"))
	TMap<FName, FTakeRecorderRelevancyRuleSet> LocalRuleSets;

	/** When true, every rule set actor in the recorded world is used for relevancy and RuleSetActors is ignored. Applies from the next take. */
	UPROPERTY(EditAnywhere, Category = "Relevancy")
	bool bUseAllRuleSetActors = false;

	/**
	 * Rule set actors used together with LocalRuleSets. Their evaluators are shared with every source using them, and settings changed
	 * on the actor apply to takes in progress. An actor that is set but cannot be found accepts nothing; an empty entry is ignored.
	 * Ignored entirely when bUseAllRuleSetActors is true.
	 */
	UPROPERTY(EditAnywhere, Category = "Relevancy", meta = (EditCondition = "!bUseAllRuleSetActors"))
	TArray<TSoftObjectPtr<ATakeRecorderRelevancyRuleSetActor>> RuleSetActors;

	/**
	 * If true and there are no evaluators, every considered actor is relevant, so only the class and candidate settings decide
	 * what is recorded. With no included classes, that is every actor in the world. A set entry of RuleSetActors that cannot be
	 * found counts as an evaluator, so this does not apply while one is set; an empty entry does not count. With
	 * bUseAllRuleSetActors, only the evaluators of the rule set actors in the world count. Applies from the next take.
	 */
	UPROPERTY(EditAnywhere, Category = "Relevancy")
	bool bRelevantWhenNoEvaluators = false;

	/**
	 * How an actor is recorded once relevant. FirstChange records it until the end of the take. EveryChange also suspends
	 * its recording while it is irrelevant and resumes it when it becomes relevant again. Applies from the next take.
	 */
	UPROPERTY(EditAnywhere, Category = "Relevancy")
	ETakeRecorderRelevancyMode RelevancyMode = ETakeRecorderRelevancyMode::EveryChange;

	/** Actor sources created by this source, keyed by the actor each records. Only these are suspended or resumed. Removed at the end of recording. */
	UE::TakesCore::FTakeRecorderRelevancySourceSet SourceSet;

	/**
	 * Gets the classes every object this source records is one of. Evaluators that can judge none of them are skipped.
	 *
	 * @param OutClasses	Receives the classes. Defaults to UObject.
	 */
	UE_API virtual void GetRelevancyCandidateClasses(TArray<const UClass*>& OutClasses) const;

	/** @return Monitor settings from this source's configuration. */
	UE_API UE::TakesCore::FTakeRecorderRelevancyMonitorSettings MakeMonitorSettings() const;

	/**
	 * @return True if any rule set has an evaluator. A set entry of RuleSetActors that cannot be found counts, because it was
	 *		   configured; an empty entry does not. Outside a take this looks in the world given by FindRuleSetActorWorld.
	 */
	UE_API bool HasAnyEvaluator() const;

	/**
	 * @return The number of local rule sets and set rule set actors. With bUseAllRuleSetActors, counts the rule set actors in
	 *		   the world given by FindRuleSetActorWorld: the first play-in-editor world, otherwise the first game or editor world.
	 */
	UE_API int32 GetNumRuleSets() const;

	/**
	 * Gets the local rule sets followed by one rule set per rule set actor: every one in InWorld with bUseAllRuleSetActors,
	 * otherwise those in RuleSetActors. A set entry of RuleSetActors that cannot be found is added as unresolved, so it accepts
	 * nothing, and a warning is logged. An empty entry is skipped.
	 *
	 * @param InWorld	World the rule sets will be used in. A rule set actor in the editor world is mapped to its counterpart when
	 *					InWorld is a play-in-editor world.
	 * @return The rule sets. Their evaluators are shared, not copied.
	 */
	UE_API TArray<FTakeRecorderRelevancyRuleSet> GatherRuleSets(UWorld* InWorld) const;

	/** @return One line for each configuration problem: rule set actors that cannot be found, skipped evaluators and Self references in local rule sets. */
	UE_API TArray<FText> GatherRuleSetWarnings() const;

private:
#if WITH_EDITOR
	/** @return The first unused name of the form RuleSet_N. Called by the details panel to name an entry added to LocalRuleSets. */
	UFUNCTION()
	FName GetNextLocalRuleSetName() const;
#endif // WITH_EDITOR

	/**
	 * Evaluates relevancy for this frame. Bound to FCoreDelegates::OnEndFrame while recording, so it runs after world ticking
	 * and the level streaming update: actors spawned, streamed in or moved before that point are detected this frame, and
	 * changes made later in the frame are detected the next frame. New actor sources start at the frame time set by this
	 * frame's TickRecording.
	 */
	void HandleEndFrame();

	/** Removes the end-frame binding if present. Safe to call when not bound. */
	void UnbindEndFrame();

	/** If RelevancyMonitor is valid, call Update on it. */
	void UpdateMonitor();

	TWeakObjectPtr<UWorld> OwningRecordWorld;

	EMonitorUpdatePhase MonitorUpdatePhase = EMonitorUpdatePhase::EndFrame;

	/** Handle for the FCoreDelegates::OnEndFrame binding, valid between StartRecording and StopRecording. */
	FDelegateHandle EndFrameHandle;

	/** Tracks candidate objects and reports those that become relevant. Exists from PreRecording until StopRecording. */
	TUniquePtr<UE::TakesCore::ITakeRecorderRelevancyMonitor> RelevancyMonitor;

	/** See GetPreviewRevision. */
	int32 PreviewRevision = 0;
};

#undef UE_API
