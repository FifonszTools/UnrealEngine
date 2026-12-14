// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Subsystems/WorldSubsystem.h"
#include "UpdateConnector.h"

#include "MeshEntityDeformerSubsystem.generated.h"

struct FMeshEntityDeformerHostImpl;

/**
 * Drives per-frame deformer dispatch for all Scene Graph skinned mesh deformer hosts in a world
 * from a single EndFrame post-phase node, registered only while at least one host is active.
 */
UCLASS()
class UMeshEntityDeformerSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;
	virtual void BeginDestroy() override;
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	// Starts dispatching InHost every frame after render proxy updates.
	void RegisterHost(FMeshEntityDeformerHostImpl& InHost);

	// Stops dispatching InHost and releases the EndFrame node once no hosts remain.
	void UnregisterHost(FMeshEntityDeformerHostImpl& InHost);

private:
	// Registers the world's single EndFrame post-phase node if it is not already connected.
	void RegisterUpdateNode();

	// Unregisters the EndFrame post-phase node if it is connected.
	void UnregisterUpdateNode();

	// Enqueues deformer work for every registered host.
	void EnqueueAllWork();

	// Hosts currently registered for per-frame dispatch.
	TSet<FMeshEntityDeformerHostImpl*> ActiveHosts;

	// Runs EnqueueAllWork in the EndFrame post-phase while ActiveHosts is non-empty.
	FUpdateConnector DeformerUpdate;
};
