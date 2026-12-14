// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshDeformer/MeshEntityDeformerHostImpl.h"

#include "Animation/MeshDeformer.h"
#include "Animation/SkinnedMeshDeformerSelection.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/World.h"
#include "EntitySkeletalAnimation.h"
#include "HAL/IConsoleManager.h"
#include "MeshDeformer/MeshEntityDeformerSubsystem.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl_Skinned.h"
#include "SceneInterface.h"
#include "SkeletalMeshDeformerHelpers.h"
#include "SkinnedMeshComponentHelper.h"
#include "UObject/UObjectGlobals.h"

namespace UE::EntitySkeletalAnimation::Private
{
	// Off until the Scene Graph deformer host is validated on the deformer test level.
	// NOTE: A follow-up CL will turn it on.
	static bool bMeshDeformersEnabled = false;
	static FAutoConsoleVariableRef CVarMeshDeformers(
		TEXT("SceneGraph.Mesh.MeshDeformers"),
		bMeshDeformersEnabled,
		TEXT("When true, Scene Graph skinned mesh components run the mesh deformer of their mesh (its default mesh deformer).\n")
		TEXT("Read when a component is added to the world: changing it affects components added afterwards."),
		ECVF_Default);
}

FMeshEntityDeformerHostImpl::FMeshEntityDeformerHostImpl(FMeshEntityComponentImpl_Skinned& InMeshImpl)
	: MeshImpl(InMeshImpl)
{}

FMeshEntityDeformerHostImpl::~FMeshEntityDeformerHostImpl()
{
	if (UMeshEntityDeformerSubsystem* Subsystem = RegisteredSubsystem.Get())
	{
		Subsystem->UnregisterHost(*this);
	}
}

void FMeshEntityDeformerHostImpl::CreateInstances()
{
	USkinnedAsset* SkinnedAsset = MeshImpl.GetSkinnedAsset();
	if (SkinnedAsset && SkinnedAsset->IsCompiling())
	{
		// Leave any existing instances intact until compilation finishes and PostAssetCompilation rebuilds both instances and render state.
		return;
	}

	DestroyInstances();

	if (!UE::EntitySkeletalAnimation::Private::bMeshDeformersEnabled)
	{
		return;
	}

	verse::mesh_component* MeshComponent = MeshImpl.GetMeshComponent();
	UWorld* World = MeshImpl.GetWorld();
	if (!verse::SkeletalAnimation::IsOutputObservable(World) || !MeshComponent || !SkinnedAsset)
	{
		return;
	}

	UE::MeshDeformer::FSkinnedMeshDeformerSelectionParams Params;
	Params.SkinnedAsset = SkinnedAsset;
	Params.RenderData = SkinnedAsset->GetResourceForRendering();
	Params.Scene = MeshImpl.GetScene();
	Params.bNaniteSkinned = Params.RenderData && FSkinnedMeshComponentHelper::ShouldNaniteSkin(MeshImpl);
	const FMeshDeformerSet DeformerSet = UE::MeshDeformer::SelectSkinnedMeshDeformers(Params);

	// Only one deformer is supported for now, as on skinned mesh components.
	check(DeformerSet.Deformers.Num() <= 1);
	UMeshDeformer* Deformer = DeformerSet.Deformers.IsEmpty() ? nullptr : DeformerSet.Deformers[0].Get();
	UMeshDeformerInstance* Instance = Deformer ? Deformer->CreateInstanceOnObject(MeshComponent, nullptr) : nullptr;
	if (!Instance)
	{
		return;
	}

	Instances.DeformerInstances.Add(Instance);
	Instances.InstanceIndexForLOD = DeformerSet.DeformerIndexForLOD;

	if (UMeshEntityDeformerSubsystem* Subsystem = World->GetSubsystem<UMeshEntityDeformerSubsystem>())
	{
		Subsystem->RegisterHost(*this);
		RegisteredSubsystem = Subsystem;
	}
}

void FMeshEntityDeformerHostImpl::DestroyInstances()
{
	if (UMeshEntityDeformerSubsystem* Subsystem = RegisteredSubsystem.Get())
	{
		Subsystem->UnregisterHost(*this);
	}
	RegisteredSubsystem.Reset();
	ReleaseResources();
	Instances = FMeshDeformerInstanceSet();
}

void FMeshEntityDeformerHostImpl::ReleaseResources()
{
	LastEnqueuedFrame.Reset();
	for (UMeshDeformerInstance* Instance : Instances.DeformerInstances)
	{
		if (Instance)
		{
			Instance->ReleaseResources();
		}
	}
}

void FMeshEntityDeformerHostImpl::EnqueueWork(bool bFromCreateRenderState)
{
	FSkeletalMeshObject* MeshObject = MeshImpl.MeshObject;
	if (!MeshObject || Instances.DeformerInstances.IsEmpty())
	{
		return;
	}

	// Render state creation already enqueues the deformer for its frame, so skip the EndFrame post-phase call on that same frame.
	if (!bFromCreateRenderState && LastEnqueuedFrame.IsSet() && *LastEnqueuedFrame == GFrameCounter)
	{
		return;
	}

	if (bFromCreateRenderState)
	{
		for (UMeshDeformerInstance* Instance : Instances.DeformerInstances)
		{
			if (Instance)
			{
				Instance->AllocateResources();
			}
		}
	}

	const int32 LODIndex = MeshImpl.GetRenderLODIndex();
	UMeshDeformerInstance* Instance = GetInstanceForLOD(LODIndex);
	if (!Instance)
	{
		return;
	}

	UMeshDeformerInstance::FEnqueueWorkDesc Desc;
	Desc.Scene = MeshImpl.GetScene();
	Desc.OwnerName = MeshImpl.GetSkinnedAsset() ? MeshImpl.GetSkinnedAsset()->GetFName() : FName(MeshImpl.GetName());
	if (bFromCreateRenderState)
	{
		// Some deformer outputs are written for the first frame, as skinned mesh components do in CreateRenderState.
		Desc.bFromCreateRenderState = true;
	}
	else
	{
		// The passthrough vertex factory is reset if the deformer fails to run.
		Desc.FallbackDelegate.BindLambda([MeshObject, LODIndex]()
		{
			FSkeletalMeshDeformerHelpers::ResetVertexFactoryBufferOverrides(MeshObject, LODIndex);
		});
	}
	LastEnqueuedFrame = GFrameCounter;
	Instance->EnqueueWork(Desc);
}

UMeshDeformerInstance* FMeshEntityDeformerHostImpl::GetInstance() const
{
	return Instances.DeformerInstances.IsEmpty() ? nullptr : Instances.DeformerInstances[0].Get();
}

UMeshDeformerInstance* FMeshEntityDeformerHostImpl::GetInstanceForLOD(int32 LODIndex) const
{
	if (!Instances.InstanceIndexForLOD.IsValidIndex(LODIndex))
	{
		return nullptr;
	}

	const int8 InstanceIndex = Instances.InstanceIndexForLOD[LODIndex];
	return Instances.DeformerInstances.IsValidIndex(InstanceIndex) ? Instances.DeformerInstances[InstanceIndex].Get() : nullptr;
}

void FMeshEntityDeformerHostImpl::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObjects(Instances.DeformerInstances);
}
