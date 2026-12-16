// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "CadenceInputReplicationComponent.h"
#include "CadenceTestPawn.h"
#include "GameFramework/PlayerState.h"
#include "InputTriggers.h"
#include "CadenceTestOwnerInput.generated.h"

class UInputAction;

/** One input event the server raised to a player's listeners, and how Cadence raised it. */
struct FCadenceTestOwnerInputRaise
{
	TWeakObjectPtr<const UInputAction> Action;
	FVector Value = FVector::ZeroVector;
	ETriggerEvent Event = ETriggerEvent::None;
	/** The elapsed time the event was raised with: for an end, how long its activation lasted. */
	float ElapsedTime = 0.0f;
	/** Whether Cadence's scheduler made the raise; false for the component's own raise. */
	bool bScheduled = false;
	ECadenceOwnerInputRaiseKind Kind = ECadenceOwnerInputRaiseKind::Whole;
	/** The step and the fraction of it Cadence raised the event for; unset for the component's own raise. */
	int32 ServerFrame = INDEX_NONE;
	float StepFraction = 0.0f;
	/** The instant, in steps, the server's frame had drained its sub-step input to when it raised the event; negative before the first drain. */
	double DrainedInstant = -1.0;
};

/**
 * The owner input component with nothing behind it, on the player state as the Verse input component is: the owning client's copy takes
 * input events from a spec and sends them as the player's own input, the server's copy records every event raised to the player's
 * listeners and forwards the player's input to the other clients, and their copies hand it to Cadence as it arrives.
 */
UCLASS(NotPlaceable, Transient)
class UCadenceTestOwnerInputComponent : public UCadenceInputReplicationComponent
{
	GENERATED_BODY()

public:
	UCadenceTestOwnerInputComponent();

	/** An Axis3D action whose value is a position while pressed and zero otherwise, stably named so it can be sent by reference. */
	static const UInputAction* GetPointerAction();

	/** Client: one input event of the local player, as the input stack reports it. */
	void ClientReportInput(const UInputAction* InputAction, const FVector& InputValue, ETriggerEvent TriggerEvent, float ElapsedTime);

	/** Client: sends what was reported, and what the server has not acknowledged, to the server. */
	void ClientSend();

	/** Server: every event raised to the player's listeners, in order. */
	TArray<FCadenceTestOwnerInputRaise> ServerRaises;

	/** Server: called from inside each raise once it is recorded, as a listener of the player's input would be. */
	TFunction<void(const FCadenceTestOwnerInputRaise&)> OnServerRaise;

protected:
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void InputMappingActionTriggered(const UInputAction* InputAction, const FVector InputValue, ETriggerEvent TriggerEvent, float ElapsedTime) override;
};

/** A player state that carries UCadenceTestOwnerInputComponent on the server and on every client. */
UCLASS(NotPlaceable, Transient)
class ACadenceTestOwnerInputPlayerState : public APlayerState
{
	GENERATED_BODY()

public:
	ACadenceTestOwnerInputPlayerState();

	UPROPERTY(Transient)
	TObjectPtr<UCadenceTestOwnerInputComponent> OwnerInput;
};

/** ACadenceTestGameMode with ACadenceTestOwnerInputPlayerState for every player. */
UCLASS(NotPlaceable, Transient)
class ACadenceTestOwnerInputGameMode : public ACadenceTestGameMode
{
	GENERATED_BODY()

public:
	ACadenceTestOwnerInputGameMode();
};
