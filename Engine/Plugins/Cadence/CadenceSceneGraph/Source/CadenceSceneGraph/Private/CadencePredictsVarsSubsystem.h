// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "PlaybackPresentation.h"
#include "Subsystems/WorldSubsystem.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtr.h"

#include "CadencePredictsVarsSubsystem.generated.h"

class FCadencePredictsVarStateSource;
class UCadenceSubsystem;
class FProperty;
struct FPredictsReceivedField;

/**
 * Client tracking provider for every object Predicts has replicated to this client with <predicts> vars, so the state cache captures them each frame and a rewind restores them, and for the object of a <predicts> input handler that has none (SyncDriverSources).
 * Also implements IPlaybackPrediction so sound_component and particle_system_component can query Cadence without Component depending on Cadence.
 */
UCLASS()
class UCadencePredictsVarsSubsystem : public UWorldSubsystem, public ICadenceTrackingProvider, public UE::SceneGraphPlayback::IPlaybackPrediction
{
	GENERATED_BODY()

public:
	//~ Begin UWorldSubsystem interface
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	//~ End UWorldSubsystem interface

	//~ Begin ICadenceTrackingProvider interface
	virtual void GatherTracked_GameThread(UWorld& World, TArray<FCadenceTrackedCandidate>& OutCandidates) override;
	//~ End ICadenceTrackingProvider interface

	//~ Begin UE::SceneGraphPlayback::IPlaybackPrediction interface
	virtual bool IsServerRunning() const override;
	virtual bool IsRunning() const override;
	virtual bool IsAligningServerState() const override;
	virtual uint64 GetFrame() const override;
	virtual uint64 GetOldestHistoryFrame() const override;
	virtual bool MapServerFrameToLocal(uint64 ServerFrame, uint64& OutLocalFrame) const override;
	virtual TOptional<double> GetServerSimulationTimeSeconds() const override;
	virtual TOptional<double> DecodeServerFrameTimeSeconds(uint64 ServerFrame) const override;
	virtual void ReviseCapturedPlaybackState(const UObject& Component, uint64 CallFrame) override;
	//~ End UE::SceneGraphPlayback::IPlaybackPrediction interface

	/** Client: Objects are the <predicts> input handler objects tracked for their drivers alone. One whose class has no <predicts> var to cache gets a source that caches none and names its players; such a source of an object no longer listed is dropped. */
	void SyncDriverSources(TConstArrayView<UObject*> Objects);

private:
	/**
	 * Client: finds new objects, and a tracked object's received vars go into the cache at the frame they belong to, instead of over the live values.
	 * Their server frame moves the payload stream on for the state cache and is the server's progress (NoteServerProgress).
	 */
	void OnPredictsFieldsReceived(const UObject* WorldContext, UObject& Object, TArrayView<FPredictsReceivedField> Fields, uint64 ServerFrame);

	/** Client: the server frame of a payload moves the payload stream on for the state cache and is the server's progress (NoteServerProgress). */
	void OnPredictsPayloadReceived(const UObject* WorldContext, uint64 ServerFrame);

	/**
	 * Client: ServerFrame, a payload's or its fields', is how far the server is known to have run while Cadence runs in World.
	 * Nothing for a ServerFrame of 0.
	 */
	void NoteServerProgress(const UWorld& World, uint64 ServerFrame) const;

	/** Whether an object whose class has no <predicts> var still gets a source. A class with <predicts> vars none of which can be cached never does: a source that names its players would have their input replayed onto state no rewind restored. */
	enum class ESourceWithoutVars : uint8
	{
		Skip,
		Add,
	};

	TSharedPtr<FCadencePredictsVarStateSource> FindOrAddSource(UObject& Object, ESourceWithoutVars SourceWithoutVars = ESourceWithoutVars::Skip);

	void HandleFrameSettled() const;
	/** Settles predicted playback on frames Cadence did not drive while the server still runs Cadence. */
	void HandleWorldPostActorTick(UWorld* World, ELevelTick TickType, float DeltaSeconds);

	TWeakObjectPtr<UCadenceStateCacheSubsystem> RegisteredWith;

	/** Retains received server values before the state cache registers the source. */
	using FSourcesByObject = TMap<TObjectKey<UObject>, TSharedRef<FCadencePredictsVarStateSource>>;
	FSourcesByObject SourcesByObject;
	int32 NextPruneSize = 0;

	/** The objects whose sources cache no var and stand for their drivers alone, as of the last SyncDriverSources. */
	TSet<TObjectKey<UObject>> DriverOnlyObjects;

	FDelegateHandle FieldsReceivedHandle;
	FDelegateHandle PayloadReceivedHandle;

	TWeakObjectPtr<UCadenceSubsystem> Cadence;
	FDelegateHandle FrameSettledHandle;
	FDelegateHandle WorldPostActorTickHandle;
};
