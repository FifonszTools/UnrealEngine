// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "NetPhysTestPawn.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestPawnFlowFlags.generated.h"

class UNetworkPhysicsSettingsComponent;

/** The two flow switches a settings data asset can override for the network physics component of its actor. */
struct FNetPhysPawnFlowFlags
{
	bool bOverrideUnreliableFlow = false;
	bool bUnreliableFlow = true;
	bool bOverrideReliableFlow = false;
	bool bReliableFlow = false;
};

/** A legacy test pawn with a settings component whose data asset overrides the flow switches the host was given: every machine's copy reads them before its components register. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestFlowFlagsPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestFlowFlagsPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	virtual void PreRegisterAllComponents() override;

	/** What the data asset of every flow flags pawn constructed from here on overrides, in every world of the process. */
	static void SetFlowFlagsForNextPawns(const FNetPhysPawnFlowFlags& InFlowFlags);

private:
	UPROPERTY()
	TObjectPtr<UNetworkPhysicsSettingsComponent> FlowSettingsComponent;

	bool bHasReadFlowFlags = false;
};
