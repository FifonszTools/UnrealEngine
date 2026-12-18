// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/IDelegateInstance.h"
#include "Mass/ObserverProcessor.h"
#include "Mass/ProcessingTypes.h"
#include "MassSignalProcessorBase.h"
#include "AI/MassEngineNavigationFragments.h"

#include "MassEngineNavigationProcessors.generated.h"

struct FMassEntityManager;
struct FMassExecutionContext;

/**
 * Processor responsible for registering new NavigationElement representing Mass entities that are relevant to the AI navigation system
 * and adding the FMassNavigationRelevantFragment fragment to the entities.
 * In the editor, an entity whose mesh is compiling is skipped until the compilation is done.
 * Runs in the Apply stage of the Mass end-of-frame pass (UMassEndOfFrameSubsystem), so a paused or TimeOnly world registers its new entities too.
 */
UCLASS()
class UMassNavigationElementProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UMassNavigationElementProcessor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	/** No work without a navigation system to register the elements with, whatever the query matches. */
	virtual bool HasPendingWork(const FMassEntityManager& EntityManager) override;

protected:
	virtual EProcessorExecutionFlags GetExecutionFlagsInternal(TNotNull<const UObject*> Owner) const override;
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	FMassEntityQuery NewRelevantEntityQuery;
};

/**
 * Processor responsible for updating NavigationElement representing Mass entities that are relevant to the AI navigation system
 * when one of its core property gets modified (e.g., transform, mesh, navigation bounds, etc.)
 * This processor subscribes to the following signals to perform an update:
 * - UE::Mass::Signals::TransformChanged
 * - UE::Mass::Signals::MeshChanged
 * - UE::Mass::Signals::CollisionSettingsChanged
 * In the editor it also signals itself the evaluated entities whose mesh finished an asynchronous build, which changes no fragment.
 * On a mesh, collision settings or mesh build signal it also evaluates tagged non-relevant entities and registers the ones that became relevant.
 * To avoid rebuilding navigation every frame for a moving entity, the element is removed from the navmesh while the
 * entity moves and only (re)added once it has settled (see the mass.navigation.ThrottleDirtyUpdates cvar). Settling is
 * detected by scheduling a delayed internal signal on the entity whenever it moves.
 * Runs in the Apply stage of the Mass end-of-frame pass (UMassEndOfFrameSubsystem), after the Setup stage published the frame's transforms.
 * A paused or TimeOnly world drains these signals too.
 * A game world delivers no settle signal while paused, so an element released for motion stays out of the navmesh until the world is unpaused.
 * A settled ISM group registers again at any change of its transform past the jitter floors, not only one past the thresholds.
 * The throttle applies in game worlds only.
 * In any other world, an editor world included, every change registers or updates the element, or releases it once the entity is irrelevant.
 */
UCLASS()
class UMassDirtyNavigationRelevantUpdateProcessor : public UMassSignalProcessorBase
{
	GENERATED_BODY()

public:
	UMassDirtyNavigationRelevantUpdateProcessor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

protected:
	virtual EProcessorExecutionFlags GetExecutionFlagsInternal(TNotNull<const UObject*> Owner) const override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void SignalEntities(FMassEntityManager& EntityManager, FMassExecutionContext& Context, FMassSignalNameLookup& EntitySignals) override;
#if WITH_EDITOR
	virtual void BeginDestroy() override;
#endif // WITH_EDITOR

	FMassEntityQuery EvaluatedEntityQuery;

	/** Whether the dirty-update throttle applies, decided when the stage builds this processor. */
	bool bThrottleDirtyUpdates = false;

#if WITH_EDITOR
	FDelegateHandle AssetPostCompileHandle;
#endif // WITH_EDITOR
};

/**
 * Observer releasing the navigation element when FMassNavigationRelevantFragment leaves an entity (removal or destruction).
 * @todo A removal or destruction issued under an observer lock or a creation context is buffered or dropped by
 *       FMassObserverManager and leaks the element; removals routed through FMassCommandBuffer::Flush always reach this observer.
 */
UCLASS()
class UMassNavigationElementReleaser : public UMassObserverProcessor
{
	GENERATED_BODY()

public:
	UMassNavigationElementReleaser();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	FMassEntityQuery EntityQuery;
};

/**
 * Observer clearing the navigation evaluation (FMassNavigationEvaluatedTag and, when present, FMassNavigationRelevantFragment)
 * from entities that lost their collision settings, static mesh, transform or FMassNavigationRelevantParameters fragment.
 * UMassNavigationElementProcessor evaluates the entity again once it holds the first three again, with the defaults when it has no parameters.
 * A writer replacing collision settings on a live entity must swap with EMassSharedFragmentSwapNotification::Silent and signal,
 * so the registered element updates in place instead of being torn down and re-evaluated.
 * A writer replacing FMassNavigationRelevantParameters on a registered element must use NotifyObservers (Silent leaves old values exported).
 * Redirecting FMassStaticMeshFragment to a new asset uses NotifyObservers so UMassNavigationElementProcessor re-evaluates on the new mesh.
 */
UCLASS()
class UMassNavigationRelevanceLostObserver : public UMassObserverProcessor
{
	GENERATED_BODY()

public:
	UMassNavigationRelevanceLostObserver();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	FMassEntityQuery EntityQuery;
};
