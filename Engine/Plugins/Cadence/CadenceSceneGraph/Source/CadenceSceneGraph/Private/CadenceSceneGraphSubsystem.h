// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Delegates/IDelegateInstance.h"
#include "InputTriggers.h"
#include "Math/NumericLimits.h"
#include "Math/Vector.h"
#include "Subsystems/WorldSubsystem.h"
#include "Templates/Function.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtr.h"

#include "CadenceSceneGraphSubsystem.generated.h"

class APlayerController;
class APlayerState;
class UCadenceInputSubsystem;
class UCadenceSubsystem;
class UInputAction;
class UVerseReplicatedInputDataComponent;
enum class ECadenceResimInput : uint8;
struct FCadenceInputEntry;
struct FPredictsFuncRegistration;
struct FTickFunction;
namespace verse { class entity; }

namespace verse
{
	class possessable_component;
	class transform_component;
}

/** Tracking provider for every SceneGraph entity a player drives, through the <predicts> handlers it subscribes to the player's input_events or through possession, on the server (so its transform is frame-stamped) and on clients (so it is captured, compared and rewound), and on clients for every entity transform predicted Verse code reads or writes, with the transforms its global follows, parent or origin. Kinematic entities only: an entity whose body Chaos simulates is rewound by the physics resim. Polled, because a client learns of a subscription from a Predicts payload and of possession from the replicated possessable Agent. */
UCLASS()
class UCadenceSceneGraphSubsystem : public UTickableWorldSubsystem, public ICadenceTrackingProvider
{
	GENERATED_BODY()

public:
	//~ Begin UWorldSubsystem / FTickableGameObject interface
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	//~ End interface

	//~ Begin ICadenceTrackingProvider interface
	virtual void GatherTracked_GameThread(UWorld& World, TArray<FCadenceTrackedCandidate>& OutCandidates) override;
	virtual void TrackPredictedState_GameThread(UObject& Object) override;
	virtual bool ReadUntrackedState_GameThread(const UObject& Object, FCadenceBodyState& OutState) const override;
	/**
	 * Object is an entity's transform_component, tracked or not.
	 * Its global with the render offset of every tracked transform up the chain it follows, parent or origin, composed in, its own first.
	 */
	virtual bool GetRenderTransform_GameThread(const UObject& Object, FTransform& OutWorld) const override;
	//~ End interface

	/** Clients: the players whose input_events carry a <predicts> handler bound to DriverKey (see UE::CadenceSceneGraph::GetDriverKey), as of the last gather, appended to OutPlayers each once. */
	void GetSubscribedDrivers(const UObject* DriverKey, TArray<const APlayerState*>& OutPlayers) const;

#if WITH_CHAOS_VISUAL_DEBUGGER
	/**
	 * For the Cadence visual debugger's input records: visits the Verse inputs PC executed in LocalFrame, in the order they were executed,
	 * which is what ResimClientVerseInput re-raises when a resim replays that frame. Nothing for a frame the ring no longer holds.
	 */
	void ForEachRecordedVerseInputForVD(const APlayerController& PC, uint64 LocalFrame, TFunctionRef<void(const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)> Visit) const;
#endif

private:
	/** Hands the entity framework's PrePhysics phase to Cadence's after-local-input ordering: otherwise an input-driven move lands after that frame's transform-to-body push, one frame behind the server, which fires input before the world ticks. */
	void EnsurePrePhysicsOrderedAfterInput();

	/** Observer: another player's input that Cadence raises is signalled on that player's player_input copy, forward and in a resim. */
	void SignalRemoteVerseInput(const APlayerState& SourcePS, const UInputAction* Action, ETriggerEvent TriggerEvent, const FCadenceInputEntry& Entry, uint64 LocalFrame, bool bResim);

	/** Owning client without UCadencePlayerInput: the local player's executed Verse inputs are kept per frame for a resim to re-raise. */
	void RecordClientVerseInput(UVerseReplicatedInputDataComponent& Component, const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime);
	/** Owning client without UCadencePlayerInput: re-raises the Verse inputs recorded for FirstFrame..LastFrame, one frame exactly as it executed, a coalesced group's frames resolved once per action as the server resolves a frame over its span. */
	void ResimClientVerseInput(const APlayerController& PC, uint64 FirstFrame, uint64 LastFrame, ECadenceResimInput Mode);

	void HandlePossessableAddedToScene(verse::possessable_component& Possessable);
	void HandlePossessableRemovingFromScene(verse::possessable_component& Possessable);

	/** Owning client: the server accepted another level than the local player executed for Action near LocalFrame, or rejected it; the record with the server's event within a frame of it takes the accepted value, or is cancelled, so a replay re-raises it. */
	bool PatchClientVerseInput(const APlayerController& PC, uint64 LocalFrame, const UInputAction* Action, const FCadenceInputEntry& Accepted, bool bRejected, uint64& OutPatchedFrame);

	/** Clients: runs GatherSubscribedDrivers when a player came or went, a handler registration arrived, a player's events are not yet known to Predicts, or the refresh interval passed. */
	void RefreshSubscribedDrivers(UWorld& World);

	/** Clients: rebuilds SubscribedDrivers from the <predicts> handlers Predicts holds on every player's input_events in World, listening on each events context for the next registration. */
	void GatherSubscribedDrivers(UWorld& World);
	void ListenForDriverHandlers(const UObject* Context);
	void OnDriverHandlerRegistered(const FPredictsFuncRegistration& Registration);

	/** Clients: gives every subscribed handler object whose driver key offers no entity transform a var source, so the state cache tracks the object and names its players as its drivers. */
	void EnsureDriverSources(UWorld& World);

	/** Per driver key (see GetSubscribedDrivers), the players whose input_events a <predicts> handler on it subscribes to; rebuilt by a gather, empty on the server. */
	TMap<TObjectKey<UObject>, TArray<TWeakObjectPtr<const APlayerState>>> SubscribedDrivers;

	/** The Self objects of those handlers, as of the last gather: one whose driver key offers no entity transform is given a var source of its own (EnsureDriverSources). */
	TArray<TWeakObjectPtr<UObject>> SubscribedHandlerObjects;

	/** The players the last gather walked, the Predicts contexts it listens on, the frame it ran, whether a registration asked for another, and whether a player's events were not known to Predicts yet. */
	TSet<TWeakObjectPtr<const APlayerState>> GatheredPlayers;
	TMap<TWeakObjectPtr<const UObject>, FDelegateHandle> DriverRegistrationListeners;
	uint64 LastDriverGatherFrame = TNumericLimits<uint64>::Max();
	bool bSubscribedDriversDirty = true;
	bool bDriverContextsPending = false;

	/** The cache this provider is registered with. */
	TWeakObjectPtr<UCadenceStateCacheSubsystem> RegisteredWith;

	/** Possessables in this world's scene, kept by the scene notifications so the per-frame gather does not scan every object of the class. */
	TSet<TWeakObjectPtr<verse::possessable_component>> ScenePossessables;
	FDelegateHandle PossessableAddedHandle;
	FDelegateHandle PossessableRemovingHandle;

	/** This world's Cadence subsystem, its counters the Verse replay and the gather time into, and the memory footprint request this subsystem answers. */
	UE::Cadence::FCadencePerfCounters* PerfCounters = nullptr;
	TWeakObjectPtr<UCadenceSubsystem> CadenceSubsystem;
	FDelegateHandle MemoryFootprintHandle;
	FDelegateHandle EngagementChangedHandle;
	FDelegateHandle HistoryBudgetChangedHandle;
	FDelegateHandle ForwardFrameCompleteHandle;
	void AddMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const;
	/** The budget's frame records, copied when Cadence engages and when it latches its budget again, size the Verse input record rings. */
	int32 FrameRecordCapacity = UE::Cadence::HistoryFrames;
	void HandleEngagementChanged(bool bRunning);
	void HandleHistoryBudgetChanged();
	/** Client: a Verse action with a level in the frame before and none in this one released without a Completed, so this frame is a step boundary. */
	void HandleForwardFrameComplete();

	/**
	 * A transform component predicted Verse code read or wrote on this client,
	 * offered for tracking while the accesses keep coming.
	 * LastAccessFrame is the Cadence frame of the latest access, never lowered by a replayed one.
	 */
	struct FPredictedAccess
	{
		TWeakObjectPtr<verse::transform_component> Transform;
		uint64 LastAccessFrame = 0;
	};

	/**
	 * By component.
	 * An entry ages out once its accesses stop, and the next sync untracks it.
	 */
	TMap<TObjectKey<verse::transform_component>, FPredictedAccess> PredictedAccesses;

	/** The PrePhysics phase tick handed to Cadence's ordering, and the subsystem it was handed to. */
	FTickFunction* OrderedPrePhysicsTick = nullptr;
	TWeakObjectPtr<UCadenceSubsystem> OrderedWith;

	TWeakObjectPtr<UCadenceInputSubsystem> InputSubsystem;
	FDelegateHandle RemoteInputFiredHandle;
	FDelegateHandle ResimLocalInputHandle;
	FDelegateHandle ClientInputExecutedHandle;

	/** One executed Verse input of the local player. */
	struct FRecordedVerseInput
	{
		TWeakObjectPtr<const UInputAction> Action;
		FVector Value = FVector::ZeroVector;
		ETriggerEvent TriggerEvent = ETriggerEvent::None;
		float ElapsedTime = 0.0f;
	};

	/** The Verse inputs the local player executed in one frame; Frame is Max while the slot is empty. */
	struct FRecordedVerseInputFrame
	{
		uint64 Frame = TNumericLimits<uint64>::Max();
		TArray<FRecordedVerseInput, TInlineAllocator<4>> Inputs;
	};

	/** Per local controller without UCadencePlayerInput: a ring of FrameRecordCapacity frames, the budget's frame records, keyed Frame % capacity. */
	TMap<TWeakObjectPtr<const APlayerController>, TArray<FRecordedVerseInputFrame>> ClientVerseInputRecords;
};
