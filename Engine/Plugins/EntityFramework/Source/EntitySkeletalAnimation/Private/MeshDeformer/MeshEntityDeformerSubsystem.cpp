// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshDeformer/MeshEntityDeformerSubsystem.h"

#include "Engine/World.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "MeshDeformer/MeshEntityDeformerHostImpl.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MeshEntityDeformerSubsystem)

void UMeshEntityDeformerSubsystem::Deinitialize()
{
	UnregisterUpdateNode();
	ActiveHosts.Reset();
	Super::Deinitialize();
}

void UMeshEntityDeformerSubsystem::BeginDestroy()
{
	// A world purged without CleanupWorld skips Deinitialize, so release the node here too.
	UnregisterUpdateNode();
	ActiveHosts.Reset();
	Super::BeginDestroy();
}

bool UMeshEntityDeformerSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	return Super::ShouldCreateSubsystem(Outer) && !IsRunningDedicatedServer();
}

bool UMeshEntityDeformerSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	// Match UWorldExecutionSubsystem so every world with an EndFrame phase can dispatch deformers.
	return Super::DoesSupportWorldType(WorldType) ||
			WorldType == EWorldType::Inactive ||
			WorldType == EWorldType::EditorPreview ||
			WorldType == EWorldType::GamePreview ||
			WorldType == EWorldType::GameRPC;
}

void UMeshEntityDeformerSubsystem::RegisterHost(FMeshEntityDeformerHostImpl& InHost)
{
	const bool bWasEmpty = ActiveHosts.IsEmpty();
	ActiveHosts.Add(&InHost);
	if (bWasEmpty)
	{
		RegisterUpdateNode();
	}
}

void UMeshEntityDeformerSubsystem::UnregisterHost(FMeshEntityDeformerHostImpl& InHost)
{
	ActiveHosts.Remove(&InHost);
	if (ActiveHosts.IsEmpty())
	{
		UnregisterUpdateNode();
	}
}

void UMeshEntityDeformerSubsystem::RegisterUpdateNode()
{
	if (DeformerUpdate.IsConnected())
	{
		return;
	}

	// Runs after render proxy updates so deformers read this frame's pose.
	// Not signal-gated because a deformer can animate without a new pose (e.g. time-driven or external inputs).
	// TODO: Once UMeshDeformerInstance exposes whether it needs per-frame updates, only register hosts that do
	// and enqueue pose-only deformers directly when UpdateSkinning writes a new pose.
	UWorld* World = GetWorld();
	UWorldExecutionSubsystem* ExecutionSubsystem = World ? World->GetSubsystem<UWorldExecutionSubsystem>() : nullptr;
	FStandAloneCompositeExecutionPhase* EndFrame = ExecutionSubsystem ? ExecutionSubsystem->GetEndFrame() : nullptr;
	if (ensure(EndFrame))
	{
		DeformerUpdate = EndFrame->GetPostPhase().RegisterFunction(FName(TEXT("MeshDeformerUpdate")), [this](float)
		{
			EnqueueAllWork();
		});
	}
}

void UMeshEntityDeformerSubsystem::UnregisterUpdateNode()
{
	if (DeformerUpdate.IsConnected())
	{
		if (FExecutionManager* ExecutionManager = FExecutionManager::TryGet())
		{
			ExecutionManager->Unregister(DeformerUpdate);
		}
	}
}

void UMeshEntityDeformerSubsystem::EnqueueAllWork()
{
	constexpr bool bFromCreateRenderState = false;
	for (FMeshEntityDeformerHostImpl* Host : ActiveHosts)
	{
		Host->EnqueueWork(bFromCreateRenderState);
	}
}
