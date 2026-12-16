// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Math/NumericLimits.h"
#include "Math/Quat.h"
#include "Math/Vector.h"
#include "Misc/AssertionMacros.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtr.h"
#include "GameFramework/Actor.h"
#include "Cadence/CadenceNetInput.h"
#include "Cadence/CadenceTickOffsetBuffer.h"
#include "Misc/Optional.h"
#include "CadenceClientManager.generated.h"

class UNetConnection;
class APlayerController;
class UInputAction;
class UWorld;

namespace UE::Cadence
{
	/** Wire protocol of the server config handshake and the input RPCs; a client engages only when the server announces the same value. */
	inline constexpr int32 ProtocolVersion = 7;
}

/** S->C: the server has processed SourcePlayerId's input up to ServerFrame, which dates how long a level a client holds for that player is known held. */
USTRUCT()
struct FCadenceInputHeartbeat
{
	GENERATED_BODY()

	UPROPERTY()
	int32 SourcePlayerId = INDEX_NONE;

	UPROPERTY()
	uint32 ServerFrame = 0;

	/** Forwarded owner input: the newest owner frame the server accepted for this source, 0 when none; a held level is known held through it, since a change would have been forwarded. */
	UPROPERTY()
	uint32 AcceptedFrame = 0;
};

/**
 * Whether another channel told the clients of ConnectionControllers' connection how far the server got within the last WithinSeconds.
 * Asked by that connection's server manager each time a publication of its progress is due.
 * True skips that publication.
 */
DECLARE_DELEGATE_RetVal_TwoParams(bool, FCadenceProgressCarried, TConstArrayView<APlayerController*> /*ConnectionControllers*/, double /*WithinSeconds*/);

/** Per-connection home for Cadence tick offset and dilation (moved from APlayerController because offset/dilation are per connection, not per controller); server-spawned, owner-scoped so split-screen dedups; only exists when cadence.Enable is set. */
UCLASS(MinimalAPI, NotPlaceable, Transient)
class ACadenceClientManager : public AActor
{
	GENERATED_BODY()

public:
	CADENCE_API ACadenceClientManager();

	/** Server-side: the parent UNetConnection this manager serves (used for relevancy + dedup). */
	CADENCE_API void SetOwningConnection(UNetConnection* InConnection);
	CADENCE_API UNetConnection* GetOwningConnection() const;

	//~ Begin AActor interface
	CADENCE_API virtual bool IsNetRelevantFor(const AActor* RealViewer, const AActor* ViewTarget, const FVector& SrcLocation) const override;
	CADENCE_API virtual void BeginPlay() override;
	CADENCE_API virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	CADENCE_API virtual void Tick(float DeltaSeconds) override;
	CADENCE_API virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	//~ End AActor interface

	/**
	 * The query (FCadenceProgressCarried) a module binds when it carries the server's progress to the clients itself.
	 * It holds one binding for the whole process.
	 * Game thread only.
	 */
	static CADENCE_API FCadenceProgressCarried& OnQueryProgressCarried();

	/** Per-connection tick-offset handshake: frames passed as ints (not FAsyncPhysicsTimestamp) to keep header light. */

	/** Client -> server: report the client's latest predicted server frame and its local frame. */
	UFUNCTION(Server, Unreliable, WithValidation)
	CADENCE_API void ServerCadenceSendLatestTimestamp(int32 ClientServerFrame, int32 ClientLocalFrame);

	/** Server -> client: deliver the corrected server frame for the client's local frame; client derives the offset. */
	UFUNCTION(Client, Reliable)
	CADENCE_API void ClientCadenceSetupTimestamp(int32 ServerFrame, int32 LocalFrame);

	/** Server -> client: deliver the time dilation that keeps the client's offset in sync. */
	UFUNCTION(Client, Unreliable)
	CADENCE_API void ClientCadenceAckTimeDilation(float TimeDilation, int32 ServerFrame);

	/** Server -> client: the server's Cadence config; a client world engages only after receiving it, sizes its history for HistoryDepthSeconds, stamps with StampFractionBits, runs sub-step input as bSubStepInput says, and a changed rate takes effect when the client's server frame reaches EffectiveServerFrame. */
	UFUNCTION(Client, Reliable)
	CADENCE_API void ClientCadenceConfig(int32 InProtocolVersion, double FixedDeltaTime, double HistoryDepthSeconds, int32 EffectiveServerFrame, int32 StampFractionBits, bool bSubStepInput);

	/** Server: per-connection offset (ClientLocalFrame + Offset == ServerFrame) derived from handshake; false until handshake completes; used by input-replication ingest to map client-tagged frames. */
	CADENCE_API bool GetServerFrameOffset(int32& OutOffset) const;

	/** Server: this connection's tick offset buffer in physics steps while cadence.TickOffset.DynamicBuffer sizes it, INDEX_NONE while the static cadence.TickOffset.BufferTime stands. */
	int32 GetTickOffsetBufferSteps() const
	{
		return TickOffsetBufferSteps;
	}

	/** Server: the milliseconds those steps are rounded up from, negative while the static buffer stands. */
	float GetTickOffsetBufferTimeMs() const
	{
		return TickOffsetBufferTimeMs.Get(-1.0f);
	}

	/** Server: the slack of this connection's input arrivals since ResetTickOffsetSlackStats, in physics steps (see UCadenceInputSubsystem::ConsumeServerInputSlack): how much earlier than needed the buffer makes input arrive, measured whether or not the buffer is sized. */
	struct FSlackStats
	{
		int64 Count = 0;
		int64 Sum = 0;
		int32 Min = 0;
		int32 Max = 0;
		int64 Late = 0;
	};
	const FSlackStats& GetTickOffsetSlackStats() const
	{
		return TickOffsetSlackStats;
	}
	void ResetTickOffsetSlackStats()
	{
		TickOffsetSlackStats = FSlackStats();
	}

	/** Server: whether a networked physics driver sizes the buffer of one of this connection's controllers, so Cadence follows it instead of sizing its own. */
	bool HasTickOffsetBufferDriver() const
	{
		return bTickOffsetBufferDriver;
	}

	/** Unreliable, self-healing batch C->S input for SourcePlayerId, every action's window in one RPC: frame-stamp bound-check rejects poisoned stamps before landing; SourcePlayerId on wire (not redundant: one manager serves whole connection, so split-screen must attribute per-player not per-controller); server validates against sending connection's own players. */
	UFUNCTION(Server, Unreliable, WithValidation)
	CADENCE_API void ServerReceiveCadenceInput(int32 SourcePlayerId, const FCadenceNetInputBatch& Batch);

	/** Resolves SourcePlayerId to PlayerController on this connection: walks owning controller then connection's child connections (deliberately connection not world, so claims for other connections are unreachable not rejected); an unassigned id resolves to owning controller. */
	CADENCE_API APlayerController* ResolveOwnedPlayerController(int32 SourcePlayerId) const;

	/** Unreliable S->C batch of the input the server APPLIED for SourcePlayerId (the owner's echo if own player): mirror of ServerReceiveCadenceInput, owner-scoped so server calls each connection's manager to fan input out. */
	UFUNCTION(Client, Unreliable)
	CADENCE_API void ClientReceiveCadenceInput(int32 SourcePlayerId, const FCadenceNetInputBatch& Batch);

	/** The actions the server applies, as replicated to this connection. */
	const FCadenceInputSubscriptionArray& GetInputSubscriptions() const
	{
		return InputSubscriptions;
	}

	/** Server: subscribe this connection to Action. */
	CADENCE_API void ServerAddInputSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask);

	/** Name every window's action by its subscription ID on this connection where it has one; call per connection before sending. Server: an item added after NotAddedAfterSeconds (world real time) keeps its object reference, as the client may not have it yet. */
	CADENCE_API void FillSubscriptionIds(FCadenceNetInputBatch& Batch, double NotAddedAfterSeconds = TNumericLimits<double>::Max()) const;

	/** The action a received window names, by subscription ID or object reference; null when neither resolves. */
	CADENCE_API const UInputAction* ResolveWindowAction(const FCadenceNetInputActionWindow& Window) const;

	/** Unreliable S->C per sub-tick: the newest processed server frame of every source that held something, which dates the levels an observer holds for it. */
	UFUNCTION(Client, Unreliable)
	CADENCE_API void ClientReceiveCadenceInputHeartbeat(const TArray<FCadenceInputHeartbeat>& Heartbeats);

private:
	void CadenceUpdateServerTickOffset();

	UPROPERTY(Replicated)
	FCadenceInputSubscriptionArray InputSubscriptions;

	/** Server: the newest step (variable frame) or frame (fixed tick) it had produced when it last published its progress, the full 64-bit count; the client's state cache dates silence by it when nothing else arrives. */
	UPROPERTY(ReplicatedUsing = OnRep_ServerProgressFrame)
	uint64 ServerProgressFrame = 0;
	float ServerProgressCountdown = 0.0f;

	UFUNCTION()
	void OnRep_ServerProgressFrame();

	/** Server: ServerProgressFrame every cadence.Progress.PublishIntervalTime, read before this frame's steps so it never claims a state not yet produced. */
	void ServerPublishProgress(float DeltaSeconds);

	/** Server: sizes the connection's tick offset buffer from the slack its input arrived with this frame, or follows a networked physics driver's; under the variable frame the result goes to every controller no driver sizes, whose stock handshake reads it. */
	void ServerUpdateTickOffsetBuffer(float DeltaSeconds);

	/** Server: the buffer the fixed tick's handshake adds, in milliseconds: the sized one, else cadence.TickOffset.BufferTime. */
	float GetServerTickOffsetBufferTimeMs() const;

	/** Server: every controller whose buffer this manager wrote gets back the one it held before, so the stock handshake does not keep a sized buffer nothing sizes any more. */
	void ServerRestoreControllerTickOffsetBuffer();

	/** Server: bound-check, sanitise and land one received action window. */
	void ServerReceiveInputWindow(APlayerController* PC, int32 SourcePlayerId, const UInputAction* Action, const TArray<FCadenceNetInputEntry>& Entries);

	/** Every player controller of this manager's connection, split-screen children included; on a client these are the local controllers. */
	void GetConnectionPlayerControllers(TArray<APlayerController*>& OutControllers) const;

	int32 GetCadenceLocalFrame() const;

	/** Parent connection this manager is relevant to. Server-authoritative bookkeeping (not replicated). */
	TWeakObjectPtr<UNetConnection> OwningConnection;

	/** Tick-offset handshake state, per connection. */
	int32 NetworkPhysicsTickOffset = 0;
	bool bNetworkPhysicsTickOffsetAssigned = false;
	double NetworkPhysicsTickOffsetLastAssignedTime = 0.0;
	float TickOffsetSyncCountdown = 0.0f;
	float NetworkPhysicsTickOffsetDesyncAccumulatedTime = 0.0f;

	/** Server: when the last snap correction was sent; rate-limits the RELIABLE Client RPC that the UNRELIABLE Server RPC could otherwise trigger on every call. */
	float LastTimestampSnapTime = 0.0f;
	bool bTimestampSnapSent = false;

	/** Server: per-connection frame offset for input replication (ClientLocalFrame + Offset == ServerFrame). */
	int32 ServerFrameOffset = 0;
	bool bServerFrameOffsetAssigned = false;

	/** Server, cadence.TickOffset.DynamicBuffer: the connection's buffer, its size in milliseconds (unset while not sized) and in the whole steps the handshake rounds them up to (INDEX_NONE while not sized), whether a networked physics driver sizes it, and the buffer each of the variable frame's controllers holds with no sizing: what it had before this manager wrote it, or what a driver left there since (empty until the first sized frame, and under the fixed tick, which writes no controller). */
	FCadenceTickOffsetBuffer TickOffsetBuffer;
	int32 TickOffsetBufferSteps = INDEX_NONE;
	TOptional<float> TickOffsetBufferTimeMs;
	bool bTickOffsetBufferDriver = false;
	TMap<TObjectKey<const APlayerController>, float> ControllerTickOffsetBufferBeforeSizing;
	FSlackStats TickOffsetSlackStats;
};
