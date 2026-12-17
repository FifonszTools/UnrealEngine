// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineBaseTypes.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/Pawn.h"
#include "UObject/WeakObjectPtr.h"
#include "CadenceTestPawn.generated.h"

class UCadenceSubsystem;
class UEnhancedInputComponent;
class UInputAction;
struct FInputActionInstance;

/** How ACadenceTestPawn turns the stick it holds into motion. */
enum class ECadenceTestPawnModel : uint8
{
	/** Velocity is the stick times MaxSpeed: the position integrates exactly however the time is cut into frames. */
	Linear,
	/** Throttle accelerates against drag and the stick steers, as the Verse vehicle does: the result depends on the frame cuts. */
	Vehicle,
};

/** How ACadenceTestPawn keeps the stick between input events, and whether it is part of the state Cadence captures, rewinds and the server pushes. */
enum class ECadenceTestPawnStick : uint8
{
	/** Held until the next event, in the state: a <predicts> var that caches the input. */
	HeldInState,
	/** Held until the next event, outside the state: a rewind leaves it where the head has it and the server does not send it. */
	HeldOutsideState,
	/** Zeroed by the tick that integrates it, in the state: a <predicts> var the handler clears each tick. */
	ZeroedInState,
	/** Zeroed by the tick that integrates it, outside the state: input the handler never caches. */
	ZeroedOutsideState,
};

/** The motion tunables of ACadenceTestPawn, read by the pawn and by the specs that compute what it should do. */
struct FCadenceTestPawnParams
{
	static constexpr int32 NumLinks = 2;

	ECadenceTestPawnModel Model = ECadenceTestPawnModel::Linear;
	ECadenceTestPawnStick Stick = ECadenceTestPawnStick::HeldInState;
	/** Whether the pawn's tick also moves link 0 by ChainDrag of the pawn's own move, and link 0's tick places link 1 at ChainFollow of its own X and Y: a handler that moves another object's state, as a manager's does. Each link's tick also drifts it by LinkDrift. */
	bool bChain = false;
	/** Whether the stick moves the pawn itself; off, it moves link 0 alone, and the server has no change of the pawn's pose to send. */
	bool bMovesSelf = true;
	double ChainDrag = 1.0;
	double ChainFollow = 0.5;
	FVector LinkDrift[NumLinks] = { FVector(0.0, 150.0, 0.0), FVector(0.0, 0.0, 40.0) };
	/** Server: the pawn's state goes out every this many frames, and each link's every LinkPushEveryFrames from frame LinkPushPhase on, so their states reach a client in different frames. */
	int32 PushEveryFrames = 1;
	int32 LinkPushEveryFrames[NumLinks] = { 1, 1 };
	int32 LinkPushPhase[NumLinks] = { 0, 0 };
	double MaxSpeed = 600.0;
	double MaxReverseSpeed = 800.0;
	double Acceleration = 1500.0;
	double Drag = 0.4;
	double StopSpeed = 5.0;
	double MinTurnRadius = 400.0;
	double TurnRadiusPerSpeed = 0.6;
	/** Server: whether the pawn hands its owner each frame's state (it gets no replicated movement); off, it is never corrected. */
	bool bPushToOwner = true;
	/** Server: whether that push also carries the held stick and velocity, so the owner's rewind restores one instant. */
	bool bPushOpaque = true;
	/** Server: whether each frame's state also goes to the clients that do not own the pawn, stamped like the owner's; off, a simulated proxy is never corrected. */
	bool bPushToProxies = true;
	/** Server: whether a frame whose pose and opaque state equal the last push's is not pushed, as a replicated transform is only sent on change; on, a stopped pawn goes silent to its owner too. */
	bool bPushOnlyWhileMoving = false;
	/** Server: whether the pawn ignores the input it receives, so the owner predicts a move the server never makes. */
	bool bServerIgnoresInput = false;
	/** How far along X each Started of the button moves the pawn, so the number of starts is in the state a rewind restores; zero leaves the button a count only. */
	double ButtonStartStep = 0.0;
};

/** One link of ACadenceTestPawn's chain: a position another object's tick moves, tracked and corrected as a source of its own. */
UCLASS(Transient)
class CADENCETESTS_API UCadenceTestLink : public UObject
{
	GENERATED_BODY()

public:
	FVector Location = FVector::ZeroVector;
};

/** A kinematic test pawn: a predicted tick, a state source and an input receiver, the same class on server and clients. */
UCLASS(NotPlaceable, Transient)
class CADENCETESTS_API ACadenceTestPawn : public APawn
{
	GENERATED_BODY()

public:
	ACadenceTestPawn();

	/** The chain's links (FCadenceTestPawnParams::bChain), there on every side whether the chain runs or not. */
	UCadenceTestLink* GetLink(int32 Index) const
	{
		return (Index >= 0 && Index < FCadenceTestPawnParams::NumLinks) ? Links[Index].Get() : nullptr;
	}

	/** The params every pawn spawned next takes, on every side; a spec sets them before its fixture makes the worlds. */
	static FCadenceTestPawnParams NextParams;

	/** The one Axis2D action the pawn binds (X forward, Y right), stably named so Cadence can send it by reference. */
	static const UInputAction* GetMoveAction();

	/** A Boolean action the pawn counts and does nothing else with, named as stably. */
	static const UInputAction* GetButtonAction();

	/** Advances Location, Rotation and Velocity by DeltaTime under Params with Stick held; pawn and specs share it. */
	static void IntegrateModel(const FCadenceTestPawnParams& Params, const FVector2D& Stick, float DeltaTime, double& InOutVelocity, FVector& InOutLocation, FQuat& InOutRotation);

	/** The held stick and velocity as the state source saves them beyond the transform. */
	void WriteOpaque(TArray<uint8>& OutBytes) const;

	FCadenceTestPawnParams Params;

	/** The stick since the last input event: X forward, Y right, held until the next event. */
	FVector2D HeldInput = FVector2D::ZeroVector;

	/** Signed speed along the forward axis, cm/s; the Linear model derives it from the stick each tick. */
	double Velocity = 0.0;

	/** Counts since spawn, forward and replayed ticks alike, for the specs' sanity checks. */
	int32 NumPredictedTicks = 0;
	int32 NumInputEvents = 0;
	int32 NumButtonEvents = 0;

	/** The button's Started and Completed events since spawn: a press and its release fire one of each, however late they arrive. */
	int32 NumButtonStarts = 0;
	int32 NumButtonEnds = 0;

	/** Set by a spec to follow every input event and tick: frame, whether a replay, the stick, the pose after. */
	TFunction<void(const ACadenceTestPawn&, const TCHAR* What, float DeltaTime)> Trace;

	bool IsEnrolled() const
	{
		return EnrolledWith.IsValid() && SourceId != INDEX_NONE && Receiver != nullptr && (!Params.bChain || (LinkSourceIds[0] != INDEX_NONE && LinkSourceIds[1] != INDEX_NONE));
	}

	/** Whether the stick is part of the state the source saves and the server pushes (FCadenceTestPawnParams::Stick). */
	bool IsStickInState() const
	{
		return Params.Stick == ECadenceTestPawnStick::HeldInState || Params.Stick == ECadenceTestPawnStick::ZeroedInState;
	}

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;

private:
	struct FPredictedTick : public FTickFunction
	{
		TWeakObjectPtr<ACadenceTestPawn> Pawn;
		virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;
		virtual FString DiagnosticMessage() override;
	};

	void Integrate(float DeltaTime);
	/** Link Index's own tick: its drift, and for link 0 the pull it gives link 1. */
	void StepLink(int32 Index, float DeltaTime);
	/** A replayed frame or an alignment step (UCadenceSubsystem::OnPredictedStep): the tick's integration again, the pawn's and each link's only while an alignment step restored it, as a handler runs for its own object. */
	void ResimStep(float DeltaTime);
	/** Server, after the frame's predicted step: the frame's state to the owner and, with bPushToProxies, to the other clients. */
	void PushServerState();
	/** Client: a server state into the state cache at its stamp, the stick and velocity into the same slot. */
	void ConsumeServerState(const FVector& Location, const FQuat& Rotation, int32 ServerFrame, const TArray<uint8>& Opaque);
	void HandleMove(const FInputActionInstance& Instance);
	void HandleMoveStopped(const FInputActionInstance& Instance);
	void HandleButton(const FInputActionInstance& Instance);
	void HandleButtonStarted(const FInputActionInstance& Instance);
	void HandleButtonCompleted(const FInputActionInstance& Instance);

	/** Server, after the frame's predicted step: its state to the owner, stamped like a replicated transform. */
	UFUNCTION(Client, Unreliable)
	void ClientReceiveState(FVector Location, FQuat Rotation, int32 ServerFrame, const TArray<uint8>& Opaque);

	/** Server, after the frame's predicted step: the same state to every client, taken only where the pawn is a simulated proxy. */
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastReceiveProxyState(FVector Location, FQuat Rotation, int32 ServerFrame, const TArray<uint8>& Opaque);

	/** Server: a link's position to the owner, stamped like the pawn's state. */
	UFUNCTION(Client, Unreliable)
	void ClientReceiveLinkState(int32 LinkIndex, FVector Location, int32 ServerFrame);

	/** Server: the same to every client, taken only where the pawn is a simulated proxy. */
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastReceiveLinkState(int32 LinkIndex, FVector Location, int32 ServerFrame);

	void ConsumeLinkState(int32 LinkIndex, const FVector& Location, int32 ServerFrame);

	/** Enrols with Cadence once it runs and the player state exists: predicted tick, state source and input receiver. */
	void EnsureEnrolled();
	void Unenroll();

	FPredictedTick PredictedTick;
	FDelegateHandle PredictedStepHandle;
	FDelegateHandle StepCompleteHandle;
	TWeakObjectPtr<UCadenceSubsystem> EnrolledWith;
	int32 SourceId = INDEX_NONE;

	UPROPERTY(Transient)
	TObjectPtr<UCadenceTestLink> Links[FCadenceTestPawnParams::NumLinks];
	int32 LinkSourceIds[FCadenceTestPawnParams::NumLinks] = { INDEX_NONE, INDEX_NONE };
	/** Server: forward frames pushed so far, what PushEveryFrames and the links' push periods count. */
	int32 NumPushFrames = 0;

	/** Owned by the player state so Cadence finds it as the player's receiver; on the controller's stack where local. */
	UPROPERTY(Transient)
	TObjectPtr<UEnhancedInputComponent> Receiver;
	TWeakObjectPtr<APlayerController> PushedOn;

	/** Server, bPushOnlyWhileMoving: what the last push carried, so an unchanged frame is not pushed. */
	bool bHasPushed = false;
	FVector LastPushedLocation = FVector::ZeroVector;
	FQuat LastPushedRotation = FQuat::Identity;
	TArray<uint8> LastPushedOpaque;
};

/** Spawns ACadenceTestPawn for every player, with no player start needed. */
UCLASS(NotPlaceable, Transient)
class CADENCETESTS_API ACadenceTestGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ACadenceTestGameMode();
};
