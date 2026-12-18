// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/PhysicsObject.h"
#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Components/ActorComponent.h"
#include "Containers/Array.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "Math/Vector.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestPawnVariants.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectPtr.h"

#include <atomic>

#include "NetPhysTestPawnActions.generated.h"

class FNetPhysTestActionAsync;
class FNetPhysTestActionContactAsync;
class FNetPhysTestActionHandler;

/**
 * Networked actions of the test pawn: the action structs, a handler that logs every apply and kicks the body, a component that
 * enqueues from the game thread or the physics thread and logs what came in from the network, and the actors that carry it.
 */

/** Which action struct an enqueue makes. */
enum class ENetPhysActionType : uint8
{
	/** FNetPhysTestAction. */
	Plain,
	/** FNetPhysTestDerivedAction: one more reflected field and one field that is not reflected. */
	Derived,
	/** FNetPhysTestBareAction: IsNearlyEqual is not overridden. */
	Bare,
	/** A struct the handler does not know. */
	Unknown,
	/** FNetPhysTestRespawnAction: the handler puts the body at a place with its velocities reset. */
	Respawn,
};

/** When an enqueued action is to run. */
enum class ENetPhysActionTiming : uint8
{
	Immediate,
	/** After DelaySeconds. */
	Delay,
	/** On the step of AtServerFrame, handed to the component as that machine's local frame. */
	AtFrame,
};

/** Where an enqueue is made from. */
enum class ENetPhysActionThread : uint8
{
	Game,
	/** The physics thread, in a sim callback's ProcessInputs_Internal: after the step applied its actions. */
	PhysicsProcessInputs,
	/** The physics thread, in a sim callback's OnPreSimulate_Internal. */
	PhysicsPreSimulate,
	/** The physics thread, in a contact modification callback. */
	PhysicsContactModification,
};

/** What an enqueue names as the source of the action. */
enum class ENetPhysActionSource : uint8
{
	/** The id of the request, through the source id overloads. */
	Id,
	/** The actor of a body, through the source object overloads. */
	Body,
	/** An object the level was saved with, the same on every machine. */
	LevelObject,
	/** An object that exists on that machine alone. */
	LocalObject,
};

/** Per-pawn switches of the networked actions; a pawn spawned with bEnabled carries the action component and handler on every machine. */
struct FNetPhysPawnActionParams
{
	bool bEnabled = false;
	/** How often the server considers the pawn for replication, per second. */
	float NetUpdateFrequency = 100.0f;
};

/** One enqueue of one action, or of Count actions in a row, on one machine. */
struct FNetPhysActionRequest
{
	ENetPhysActionType Type = ENetPhysActionType::Plain;
	FNetworkPhysicsActionPayload::EActionAuthorStyle Style = FNetworkPhysicsActionPayload::Authority;
	/** What IsNearlyEqual compares, within half a unit. */
	float Value = 0.0f;
	/** The change in velocity along X the handler gives the body, in cm/s. */
	float Kick = 0.0f;
	/** Names the enqueue in the rows; not compared. */
	int32 Tag = 0;
	/** True: the action asks to replay while unconfirmed. */
	bool bReplays = false;
	/** True: the handler kicks the other body the component was told of, not its own. */
	bool bKicksOtherBody = false;
	/** For a derived action. */
	float Extra = 0.0f;
	float Unreflected = 0.0f;
	/** For a respawn action: where the handler puts the body. */
	FVector RespawnLocation = FVector::ZeroVector;

	ENetPhysActionTiming Timing = ENetPhysActionTiming::Immediate;
	float DelaySeconds = 0.0f;
	int32 AtServerFrame = INDEX_NONE;

	ENetPhysActionThread Thread = ENetPhysActionThread::Game;
	/** For a physics thread enqueue: the step it is made on; INDEX_NONE the next forward step. */
	int32 OnServerFrame = INDEX_NONE;
	/** For a physics thread enqueue on a named step: made again on every resimulated pass through that step, as a simulation would. */
	bool bRepeatInResim = true;

	ENetPhysActionSource Source = ENetPhysActionSource::Id;
	uint32 SourceId = 1;
	/** For a body source: the body whose actor is the source; an invalid index names the pawn itself. */
	int32 SourceBodyIndex = INDEX_NONE;

	bool bReliable = false;
	/** That many actions in one go; action N carries Tag + N and Value + N * ValueStep. */
	int32 Count = 1;
	float ValueStep = 0.0f;
};

/** One action as the handler applied it, or as it came in from the network. */
struct FNetPhysActionRow
{
	/** The step the action was applied on; for a received action the step that machine simulates next. */
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	bool bIsResim = false;
	/** 0 for a forward step; the ordinal of the resimulation, from 1, for a resimulated step. */
	int32 Pass = 0;
	uint16 ActionId = 0;
	uint32 SourceId = 0;
	float Value = 0.0f;
	int32 Tag = 0;
	uint8 Style = 0;
	ENetPhysActionType Type = ENetPhysActionType::Plain;
	bool bReplays = false;
	/** The server frame the payload is stamped with. */
	int32 DataServerFrame = INDEX_NONE;
	float Extra = 0.0f;
	float Unreflected = 0.0f;

	/** True for an id the server made. */
	bool HasServerId() const
	{
		return (ActionId & 0x8000u) != 0;
	}
};

/** What the action component of one pawn in one world logged. */
struct FNetPhysPawnActionLog
{
	bool bExists = false;
	/** Every call of the handler, oldest first. */
	TArray<FNetPhysActionRow> Applied;
	/** Every action the network handed the component, oldest first: proposals on the server, confirmed actions on a client. */
	TArray<FNetPhysActionRow> Received;
	int32 NumAppliesAfterShutdown = 0;
	/** Resimulations that world ran since the pawn was there: the pass of the newest resimulated rows. */
	int32 NumResims = 0;
};

/** An enqueue the physics thread makes on a step. */
struct FNetPhysScheduledActionEnqueue
{
	TInstancedStruct<FNetworkPhysicsActionPayload> Action;
	FAsyncNetworkPhysicsComponent* PhysicsThreadHalf = nullptr;
	ENetPhysActionThread Thread = ENetPhysActionThread::PhysicsProcessInputs;
	ENetPhysActionTiming Timing = ENetPhysActionTiming::Immediate;
	float DelaySeconds = 0.0f;
	int32 AtServerFrame = INDEX_NONE;
	int32 OnServerFrame = INDEX_NONE;
	bool bRepeatInResim = true;
	uint32 SourceId = 0;
	bool bReliable = false;
	bool bDoneForward = false;
};

/** The action log of one pawn in one world, written by the physics thread and the game thread; outlives the component for whoever holds it. */
struct FNetPhysTestActionLog
{
	FCriticalSection Lock;
	TArray<FNetPhysActionRow> Applied;
	TArray<FNetPhysActionRow> Received;
	TArray<FNetPhysScheduledActionEnqueue> Scheduled;
	int32 NumAppliesAfterShutdown = 0;
	int32 NumResims = 0;
};

/** The test action: its author style, its compared value and its replay wish are fields, so one struct serves every case. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestAction : public FNetworkPhysicsActionPayload
{
	GENERATED_BODY()

	UPROPERTY()
	uint8 Style = 0;

	UPROPERTY()
	float Value = 0.0f;

	UPROPERTY()
	float Kick = 0.0f;

	UPROPERTY()
	int32 Tag = 0;

	UPROPERTY()
	bool bReplays = false;

	UPROPERTY()
	bool bKicksOtherBody = false;

	virtual const EActionAuthorStyle GetAuthorStyle() const override
	{
		return static_cast<EActionAuthorStyle>(Style);
	}

	virtual bool IsNearlyEqual(const FNetworkPhysicsActionPayload& Other) const override;

	virtual bool ShouldReplayUnconfirmedPrediction() const override
	{
		return bReplays;
	}

	static constexpr float ValueTolerance = 0.5f;
};

/** A derived action: Extra is reflected and travels, Unreflected is not. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestDerivedAction : public FNetPhysTestAction
{
	GENERATED_BODY()

	UPROPERTY()
	float Extra = 0.0f;

	float Unreflected = 0.0f;
};

/** A respawn: the handler teleports the body to Location and resets its velocities. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestRespawnAction : public FNetPhysTestAction
{
	GENERATED_BODY()

	UPROPERTY()
	FVector Location = FVector::ZeroVector;
};

/** An action that does not override IsNearlyEqual. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestBareAction : public FNetworkPhysicsActionPayload
{
	GENERATED_BODY()

	UPROPERTY()
	uint8 Style = 0;

	UPROPERTY()
	float Value = 0.0f;

	UPROPERTY()
	int32 Tag = 0;

	virtual const EActionAuthorStyle GetAuthorStyle() const override
	{
		return static_cast<EActionAuthorStyle>(Style);
	}
};

/** The game thread's input to the action sim callback: none, the requests go through the log. */
struct FNetPhysTestActionAsyncInput : public Chaos::FSimCallbackInput
{
	void Reset()
	{
	}
};

/** The physics thread half of the action component: counts resimulations, makes the scheduled enqueues and writes the rows of the handler. */
class FNetPhysTestActionAsync : public Chaos::TSimCallbackObject<FNetPhysTestActionAsyncInput, Chaos::FSimCallbackNoOutput, (Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>
{
public:
	FNetPhysTestActionAsync(const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe>& InLog, Chaos::FConstPhysicsObjectHandle InPhysicsObject);

	virtual FName GetFNameForStatId() const override;
	virtual void ProcessInputs_Internal(int32 PhysicsStep) override;
	virtual void FirstPreResimStep_Internal(int32 PhysicsStep) override;

	/** Logs one apply on the step the solver is on and kicks the body the action names. */
	void ApplyAction(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance);

	/** The body an action with bKicksOtherBody kicks. */
	std::atomic<Chaos::FConstPhysicsObjectHandle> OtherPhysicsObject{ nullptr };

private:
	virtual void OnPreSimulate_Internal() override;

	const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe> Log;
	Chaos::FConstPhysicsObjectHandle PhysicsObject;
};

/** Makes the scheduled enqueues of a contact modification callback; exists only once a case asked for one. */
class FNetPhysTestActionContactAsync : public Chaos::TSimCallbackObject<FNetPhysTestActionAsyncInput, Chaos::FSimCallbackNoOutput, Chaos::ESimCallbackOptions::ContactModification>
{
public:
	explicit FNetPhysTestActionContactAsync(const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe>& InLog);

	virtual FName GetFNameForStatId() const override;

private:
	virtual void OnPreSimulate_Internal() override;
	virtual void OnContactModification_Internal(Chaos::FCollisionContactModifier& Modifier) override;

	const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe> Log;
};

/** The action handler of the test pawn. The network physics component holds it by raw pointer, so it lives as long as the log does and counts a call after the component is gone. */
class FNetPhysTestActionHandler final : public INetworkPhysicsActionHandler_Internal
{
public:
	NETPHYSICSTESTKIT_API explicit FNetPhysTestActionHandler(const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe>& InLog);
	virtual ~FNetPhysTestActionHandler() = default;

	NETPHYSICSTESTKIT_API void SetAsync(FNetPhysTestActionAsync* InAsync);
	NETPHYSICSTESTKIT_API void Shutdown();

	virtual void ApplyAction_Internal(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance) override;

private:
	const TSharedRef<FNetPhysTestActionLog, ESPMode::ThreadSafe> Log;
	std::atomic<FNetPhysTestActionAsync*> Async;
	std::atomic<bool> bIsShutDown;
};

/** Gives the network physics component of its actor an action handler, enqueues actions for a case and logs what the network delivers. Not replicated: every machine's copy of the actor has its own. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API UNetPhysTestActionComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UNetPhysTestActionComponent(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	virtual void InitializeComponent() override;
	virtual void UninitializeComponent() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/** Makes the enqueue of Request on this machine; SourceObject is what a request with an object source names. */
	void Enqueue(const FNetPhysActionRequest& Request, const UObject* SourceObject);

	/** On a client: sends the server the action of Request with a made-up id and frame stamp, through the unreliable or reliable action call of the network physics component: what a client that does not keep to the rules can send. */
	void SendToServer(const FNetPhysActionRequest& Request, uint16 ActionId, int32 ServerFrame);

	/** Sets the handler on the network physics component, or takes it away. */
	void SetHandlerEnabled(bool bEnabled);

	/** The body an action with bKicksOtherBody kicks on this machine. */
	void SetOtherPhysicsObject(Chaos::FConstPhysicsObjectHandle InPhysicsObject);

	/** The network physics component of the owner: its drive's, else the first the owner has. */
	UNetworkPhysicsComponent* FindNetworkPhysicsComponent() const;

	TSharedPtr<FNetPhysTestActionLog, ESPMode::ThreadSafe> GetLog() const
	{
		return Log;
	}

	/** The handler the component gave the network physics component: what a handler that wraps it forwards to. */
	TSharedPtr<FNetPhysTestActionHandler, ESPMode::ThreadSafe> GetHandler() const
	{
		return Handler;
	}

	/** The action struct of a request; action Index of a request for several. */
	static TInstancedStruct<FNetworkPhysicsActionPayload> MakeAction(const FNetPhysActionRequest& Request, int32 Index);

	/** Reads an action struct into a row; false for a struct that is none of the test actions. */
	static bool ReadAction(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance, FNetPhysActionRow& OutRow);

private:
	void SampleReceivedActions();

	TSharedPtr<FNetPhysTestActionLog, ESPMode::ThreadSafe> Log;
	TSharedPtr<FNetPhysTestActionHandler, ESPMode::ThreadSafe> Handler;
	FNetPhysTestActionAsync* Async = nullptr;
	FNetPhysTestActionContactAsync* ContactAsync = nullptr;
	/** The producer input the received actions were last read from, and how many it held then. */
	const void* LastSampledInput = nullptr;
	int32 LastSampledTimestamp = INDEX_NONE;
	int32 NumSampled = 0;
};

/** The test pawn with networked actions, on the legacy data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestActionPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestActionPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

private:
	UPROPERTY()
	TObjectPtr<UNetPhysTestActionComponent> Actions;
};

/** The test pawn with networked actions, on the payload data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestActionPayloadPawn : public ANetPhysTestPayloadPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestActionPayloadPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

private:
	UPROPERTY()
	TObjectPtr<UNetPhysTestActionComponent> Actions;
};

/** A pawn whose network physics component has an action handler and no data types. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestActionOnlyPawn : public ANetPhysTestUnregisteredPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestActionOnlyPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

private:
	UPROPERTY()
	TObjectPtr<UNetPhysTestActionComponent> Actions;
};

/** An actor that is no pawn, with the pawn's drive and data and networked actions. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestActionActor : public ANetPhysTestDrivenActor
{
	GENERATED_BODY()

public:
	ANetPhysTestActionActor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

private:
	UPROPERTY()
	TObjectPtr<UNetPhysTestActionComponent> Actions;
};

/** An actor that is no pawn whose network physics component has an action handler and no data types. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestActionOnlyActor : public ANetPhysTestDrivenActor
{
	GENERATED_BODY()

public:
	ANetPhysTestActionOnlyActor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

private:
	UPROPERTY()
	TObjectPtr<UNetPhysTestActionComponent> Actions;
};
