// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "NetPhysTestPawn.h"
#include "NetPhysTestPawnFlow.h"
#include "NetPhysTestPawnPayload.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "NetPhysTestPawnSettings.generated.h"

class UNetworkPhysicsSettingsComponent;

/**
 * Test pawns with a network physics settings component, and the game thread half of the payload model's consumer. The settings
 * are read by every machine's copy before its components register, so they are held process-wide from the spawn on the server.
 */

/** The pawn with a settings component as a default subobject, whose data asset holds the settings the host was given for it. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestSettingsPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestSettingsPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	virtual void PreRegisterAllComponents() override;

	/** What the settings component of every settings pawn constructed from here on carries, in every world of the process. */
	static void SetSettingsForNextPawns(const FNetPhysPawnSettings& InSettings);

private:
	UPROPERTY()
	TObjectPtr<UNetworkPhysicsSettingsComponent> SettingsComponent;

	bool bHasReadSettings = false;
};

/** As ANetPhysTestSettingsPawn, on the payload data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestSettingsPayloadPawn : public ANetPhysTestSettingsPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestSettingsPayloadPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** The game thread half of the payload model's consumer of the test pawn: validates a received input as the physics thread half does and logs the call with the game thread flag. */
class FNetPhysTestDrivePayloadExternalHandler final : public TNetworkPhysicsInputState_External<FNetPhysTestPawnPayloadInput, FNetPhysTestPawnPayloadState>
{
public:
	NETPHYSICSTESTKIT_API FNetPhysTestDrivePayloadExternalHandler(const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>& InCallbackLog, UNetPhysTestDriveComponent* InDrive);
	virtual ~FNetPhysTestDrivePayloadExternalHandler() = default;

	virtual void ValidateInput_External(FNetPhysTestPawnPayloadInput& Input) const override;

private:
	const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> CallbackLog;
	TWeakObjectPtr<UNetPhysTestDriveComponent> Drive;
};
