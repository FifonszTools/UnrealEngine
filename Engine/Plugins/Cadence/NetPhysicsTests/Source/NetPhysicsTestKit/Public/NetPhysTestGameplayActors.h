// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "GameFramework/Actor.h"
#include "HAL/CriticalSection.h"
#include "Math/Vector.h"
#include "Templates/SharedPointer.h"
#include "NetPhysTestGameplayActors.generated.h"

namespace Chaos
{
	class ISimCallbackObject;
}

/**
 * Actors of the gameplay scenarios: the owner of the sim callbacks a case registers in one world, and the actor a client
 * sends the server an impulse through, with the server frame the client applied it on.
 */

/** Keeps sim callbacks a case registered with the solver of its world and frees them when the world ends. Lives in one world only. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestCallbackOwner : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestCallbackOwner();

	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** Takes a callback that is registered with the solver of this actor's world. */
	void Own(Chaos::ISimCallbackObject* Callback);

private:
	TArray<Chaos::ISimCallbackObject*> Callbacks;
};

/** One run of an impulse's solver command, as the physics thread ran it. */
struct FNetPhysTestClientImpulseRun
{
	int32 ImpulseIndex = INDEX_NONE;
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	int32 NamedServerFrame = 0;
	bool bIsResim = false;
};

/** Written by the physics thread when a command runs, read by the game thread between steps. */
struct FNetPhysTestClientImpulseRunLog
{
	FCriticalSection Lock;
	TArray<FNetPhysTestClientImpulseRun> Runs;
};

/** Owned by one client's player: that client schedules an impulse on its own next step and tells the server the server frame of that step by a reliable call, and the server schedules the same impulse on the frame it was told. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestClientImpulseRelay : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestClientImpulseRelay();

	/** On the owning client: schedules the velocity change on the step this machine runs next and asks the server for it on the server frame of that step. */
	void SendImpulse(AActor* Target, const FVector& VelocityChange, int32 ImpulseIndex);

	TArray<FNetPhysTestClientImpulseRun> CopyRuns() const;

private:
	UFUNCTION(Server, Reliable)
	void ServerApplyImpulse(AActor* Target, FVector VelocityChange, int32 ImpulseIndex, int32 ServerFrame);

	/** Schedules the solver command of an impulse on a local step of this world. */
	void Schedule(AActor* Target, const FVector& VelocityChange, int32 ImpulseIndex, int32 LocalFrame, int32 NamedServerFrame);

	TSharedPtr<FNetPhysTestClientImpulseRunLog, ESPMode::ThreadSafe> RunLog;
};
