// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "NetPhysTestPawn.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Templates/SharedPointer.h"

#include <atomic>

#include "NetPhysTestPawnPayload.generated.h"

/** The input of the test pawn on the payload network physics data model: only reflected fields go on the wire. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestPawnPayloadInput : public FNetworkPhysicsPayload
{
	GENERATED_BODY()

	UPROPERTY()
	float MoveX = 0.0f;

	UPROPERTY()
	float MoveY = 0.0f;

	virtual void InterpolateData(const FNetworkPhysicsPayload& MinData, const FNetworkPhysicsPayload& MaxData, float LerpAlpha) override;
	virtual void MergeData(const FNetworkPhysicsPayload& FromData) override;
	virtual void DecayData(float DecayAmount) override;
	virtual bool CompareData(const FNetworkPhysicsPayload& PredictedData) const override;

	/** Not sent: what the data callbacks did to this input on this machine. */
	FNetPhysPawnDataMarks Marks;
};

/** The state of the test pawn on the payload network physics data model: the charge of the legacy state. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestPawnPayloadState : public FNetworkPhysicsPayload
{
	GENERATED_BODY()

	UPROPERTY()
	float Charge = 0.0f;

	virtual bool CompareData(const FNetworkPhysicsPayload& PredictedData) const override;
};

/** The payload model's consumer of the test pawn: moves the same move and charge as the legacy data structs and logs the same rows. */
class FNetPhysTestDrivePayloadHandler final : public TNetworkPhysicsInputState_Internal<FNetPhysTestPawnPayloadInput, FNetPhysTestPawnPayloadState>
{
public:
	NETPHYSICSTESTKIT_API explicit FNetPhysTestDrivePayloadHandler(const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>& InCallbackLog);
	virtual ~FNetPhysTestDrivePayloadHandler() = default;

	/** The physics thread half of the drive the callbacks read and write; a callback before it is set does nothing. */
	NETPHYSICSTESTKIT_API void SetAsync(FNetPhysTestDriveAsync* InAsync);

	/** The drive is gone: a callback from here on is counted and does nothing else. */
	NETPHYSICSTESTKIT_API void Shutdown();

	virtual void BuildInput_Internal(FNetPhysTestPawnPayloadInput& Input) const override;
	virtual void ValidateInput_Internal(FNetPhysTestPawnPayloadInput& Input) const override;
	virtual void ApplyInput_Internal(const FNetPhysTestPawnPayloadInput& Input) override;
	virtual void BuildState_Internal(FNetPhysTestPawnPayloadState& State) const override;
	virtual void ApplyState_Internal(const FNetPhysTestPawnPayloadState& State) override;

private:
	/** The physics thread half of the drive; null, and the call counted, once the drive is gone. */
	FNetPhysTestDriveAsync* GetAsyncOrCount() const;

	const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> CallbackLog;
	std::atomic<FNetPhysTestDriveAsync*> Async;
	std::atomic<bool> bIsShutDown;
};
