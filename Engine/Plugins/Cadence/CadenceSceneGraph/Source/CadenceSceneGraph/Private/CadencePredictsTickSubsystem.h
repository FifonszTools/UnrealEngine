// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Engine/EngineBaseTypes.h"
#include "ExecutionManager.h"
#include "Subsystems/WorldSubsystem.h"

#include "CadencePredictsTickSubsystem.generated.h"

class UCadenceSubsystem;

/**
 * The object the state cache tracks a handler's object by, from whoever knows the object model.
 * SceneGraph maps a component to its entity's transform.
 * Without a resolver the object stands for itself.
 */
DECLARE_DELEGATE_RetVal_OneParam(UObject*, FCadencePredictedStateOwner, UObject* /*HandlerObject*/);

// Client: a phase's <predicts> handlers are about to run, in a forward frame, a resimulated frame or an alignment step. Not raised when no handler runs.
DECLARE_MULTICAST_DELEGATE_OneParam(FCadencePredictsPhaseHandlersBegin, ETickingGroup /*Phase*/);

// Client: the phase's handlers have run. Raised once after each FCadencePredictsPhaseHandlersBegin.
DECLARE_MULTICAST_DELEGATE_OneParam(FCadencePredictsPhaseHandlersEnd, ETickingGroup /*Phase*/);

/**
 * The one owner of predicted ticking for the TickEvents phases.
 * On the server the execution phases run the <predicts> subscriptions as they run any subscription.
 * A client holds no subscription for them: inside each phase's window this subsystem invokes the functions Predicts delivered,
 * and on Cadence's predicted step it invokes them again, the phases in the engine's order, as the replayed frame's pass.
 * A replay runs the functions Predicts holds at that time, so a registration or a cancel the server made applies to every
 * replayed frame once it has reached the client.
 * cadence.PredictsTick and cadence.Enable gate all of it: with either off a client runs none of them and tracks nothing for them.
 * A forward run sits inside Cadence's input-dispatch capture, so the forces it applies are corrected as input's are.
 * The objects the handlers are bound to are listed for whoever tracks their state (GetResimulatedHandlerObjects),
 * so what a replay re-runs is rewound first.
 * EndFrame is never predicted: it pushes data to rendering, so a <predicts> handler there stays a server node,
 * with no client node, replay or tracking.
 */
UCLASS()
class UCadencePredictsTickSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	//~ Begin UWorldSubsystem interface
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	//~ End UWorldSubsystem interface

	/** Drops the nodes when a world is purged without CleanupWorld, which skips Deinitialize. */
	virtual void BeginDestroy() override;

	/**
	 * The Verse objects of the phases' <predicts> handlers, each once,
	 * so the state they predict can be tracked and rewound first.
	 */
	void GetResimulatedHandlerObjects(TArray<UObject*>& OutObjects) const;

	/** Installs the mapping an alignment step filters by: it invokes only the handlers whose tracked object it restored. */
	void SetPredictedStateOwnerResolver(FCadencePredictedStateOwner Resolver);

	FCadencePredictsPhaseHandlersBegin& OnPhaseHandlersBegin()
	{
		return PhaseHandlersBegin;
	}

	FCadencePredictsPhaseHandlersEnd& OnPhaseHandlersEnd()
	{
		return PhaseHandlersEnd;
	}

private:
	/** The phases' keys: the engine's tick groups. */
	static constexpr int32 NumPhaseKeys = TG_MAX;

	/**
	 * Cadence's predicted step of a replayed frame or an alignment step:
	 * run every phase's delivered functions in the engine's order.
	 */
	void StepPhases(float DeltaTime);

	/**
	 * Invoke the functions Predicts delivered to this client for the phase, in Predicts' delivery order:
	 * on a forward frame from the phase's own window, on a replayed frame from StepPhases.
	 * An alignment step invokes only those whose tracked object it restored.
	 * Nothing while cadence.PredictsTick or cadence.Enable is off.
	 * Nothing on the server, whose handlers are subscriptions the phase runs itself.
	 */
	void RunDeliveredFunctions(float DeltaTime, ETickingGroup Group);

	/** The object the state cache tracks Object by, through the installed resolver; Object itself without one. */
	UObject* PredictedStateOwnerOf(UObject* Object) const;

	/** Unregisters every connected phase node. */
	void UnregisterPhaseNodes(FExecutionManager& Manager);

	/** One node per phase, in the phase's window, running the delivered functions on a forward frame. */
	FUpdateConnector PhaseNodes[NumPhaseKeys];

	/** How a handler's object maps to the object the state cache tracks it by, unbound until the object model installs one. */
	FCadencePredictedStateOwner PredictedStateOwnerResolver;

	FCadencePredictsPhaseHandlersBegin PhaseHandlersBegin;
	FCadencePredictsPhaseHandlersEnd PhaseHandlersEnd;
};
