// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StaticArray.h"
#include "Mass/EntityQuery.h"
#include "Mass/ObserverProcessor.h"
#include "Mass/Processor.h"
#include "MassSignalProcessorBase.h"

#include "MassEngineRenderStateProcessors.generated.h"

struct FMassEntityManager;
struct FMassExecutionContext;

namespace UE::MassEngine::RenderState
{
	/**
	 * Capacity of the per-binding query arrays below.
	 * Mass requires a processor's queries to be its own member variables,
	 * so they cannot follow the binding table's size at runtime.
	 * The processors check the table fits.
	 */
	inline constexpr int32 MaxBindings = 4;
}

/**
 * The render-state pipeline,
 * generic over every kind of render state MassEngine presents (static meshes, lights, editor sprites).
 *
 * Setup builds a kind's derived render-state fragment from the fragments an entity authors.
 * From then on the create, dirty and destroy passes work through the FMassRenderStateHelper that fragment holds
 * and never learn which kind they drive.
 * Strip removes the derived fragments once the authored ones leave the entity.
 * Every pass runs one query per entry of the binding table (UE::MassEngine::RenderState::GetBindings),
 * so a new kind is a fragment type, a helper and a binding.
 */

/**
 * Builds the derived render state of every kind from the fragments an entity authors.
 * One query per binding: its authored requirements, a transform, and none of the binding's derived fragments,
 * so each entity is set up exactly once per kind.
 * Runs in the SetupRenderState group ahead of the create pass.
 */
UCLASS()
class UMassSetupRenderStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UMassSetupRenderStateProcessor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext) override;

	/**
	 * One per binding, in GetBindings order.
	 * The entries past the table's size stay unregistered.
	 */
	TStaticArray<FMassEntityQuery, UE::MassEngine::RenderState::MaxBindings> BindingQueries;
};

/**
 * Adds the scene proxy of every render state not yet carrying its kind's created tag,
 * one batch per proxy kind (see FMassCreateRenderStateContext).
 * An entity leaves the query tagged as soon as its helper has nothing left to do,
 * and comes back when the dirty pass clears the tag for a rebuild.
 */
UCLASS()
class UMassCreateRenderStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UMassCreateRenderStateProcessor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	/** No work without a scene to create the proxies in, whatever the queries match. */
	virtual bool HasPendingWork(const FMassEntityManager& EntityManager) override;

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext) override;

	/** One per binding, in GetBindings order, on the binding's render-state fragment. */
	TStaticArray<FMassEntityQuery, UE::MassEngine::RenderState::MaxBindings> BindingQueries;

	/** Dedicated ISM group query without mandatory FTransformFragment so synthetic ISM groups do not need one. */
	FMassEntityQuery ISMGroupQuery;
};

/**
 * Hands the signalled changes of an entity to its render-state helpers,
 * which update the live proxy in place or ask for a rebuild.
 * Subscribes once to every render-state signal (see UE::MassEngine::RenderState::GetSubscribedSignals).
 * Each helper gets only the bits it handles; RenderStateDirty is a bit every primitive kind handles.
 * A rebuild destroys the proxy here and clears the kind's created tag,
 * so the create pass rebuilds it from the refreshed state.
 */
UCLASS()
class UMassRenderStateDirtyUpdateProcessor : public UMassSignalProcessorBase
{
	GENERATED_BODY()

public:
	UMassRenderStateDirtyUpdateProcessor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

protected:
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void SignalEntities(FMassEntityManager& EntityManager, FMassExecutionContext& Context, FMassSignalNameLookup& EntitySignals) override;

	/**
	 * The query of one binding, in GetBindings order.
	 * UMassSignalProcessorBase owns and registers the first query (EntityQuery),
	 * and an unconfigured query would match every archetype, so the base one serves the first binding.
	 */
	FMassEntityQuery& GetBindingQuery(int32 BindingIndex);

	/**
	 * The queries of the bindings past the first.
	 * The entries past the table's size stay unregistered.
	 */
	TStaticArray<FMassEntityQuery, UE::MassEngine::RenderState::MaxBindings - 1> ExtraBindingQueries;

	/** Dedicated ISM group query without mandatory FTransformFragment so synthetic ISM groups do not need one. */
	FMassEntityQuery ISMGroupQuery;
};

/**
 * Releases the scene proxy when a render-state fragment goes away,
 * whether through explicit removal or entity destruction.
 * Observes every binding's render-state fragment type and handles only those in the operation,
 * since an entity can carry several kinds.
 */
UCLASS()
class UMassDestroyRenderStateProcessor : public UMassObserverProcessor
{
	GENERATED_BODY()

public:
	UMassDestroyRenderStateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext) override;

	/** One per binding, in GetBindings order, on the binding's render-state fragment. */
	TStaticArray<FMassEntityQuery, UE::MassEngine::RenderState::MaxBindings> BindingQueries;
};

/**
 * Strips a kind's derived render state once one of the fragments it was built from leaves the entity,
 * so an entity that stops authoring a kind stops presenting it.
 * Observes the union of every binding's strip triggers and strips only the kinds whose triggers are in the operation.
 * Releasing the proxy itself is UMassDestroyRenderStateProcessor's job,
 * dispatched by the render-state fragment removal this queues.
 */
UCLASS()
class UMassStripRenderStateProcessor : public UMassObserverProcessor
{
	GENERATED_BODY()

public:
	UMassStripRenderStateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext) override;

	/**
	 * One per binding, in GetBindings order, requiring the binding's derived fragments.
	 * The entries past the table's size stay unregistered.
	 */
	TStaticArray<FMassEntityQuery, UE::MassEngine::RenderState::MaxBindings> BindingQueries;
};
