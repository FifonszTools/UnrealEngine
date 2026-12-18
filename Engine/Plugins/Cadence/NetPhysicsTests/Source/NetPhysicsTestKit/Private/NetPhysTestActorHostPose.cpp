// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Components/PrimitiveComponent.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"
#include "NetPhysTestFixture.h"

/** The Actor host's operations for game code that keyframes a body from the game thread, and for a system that tracks game-thread state by object. */
namespace UE::NetPhysics::Tests
{

void FNetPhysActorHost::SetBodyPose(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Location, const FQuat& Rotation)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->SetWorldLocationAndRotation(Location, Rotation, /*bSweep*/ false, nullptr, ETeleportType::None);
	}
}

UObject* FNetPhysActorHost::GetBodyObject(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const UPrimitiveComponent* Root = FindRoot(Body, WorldIndex);
	return Root ? Root->GetOwner() : nullptr;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
