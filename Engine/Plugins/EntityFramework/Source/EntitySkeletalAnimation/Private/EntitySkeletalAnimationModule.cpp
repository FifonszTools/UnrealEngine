// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntitySkeletalAnimation.h"
#include "MeshEntityComponent.h"
#include "Modules/ModuleManager.h"
#include "Components/ComponentInterfaces.h"
#include "MeshEntityComponentImpl_Skinned.h"
#include "Engine/SkeletalMesh.h"
#include "Animation/MeshDeformerHost.h"
#include "Entity.h"

#if WITH_EDITORONLY_DATA
#include "MetaData/MeshMaterialSlots.h"
#endif // WITH_EDITORONLY_DATA

namespace UE::EntitySkeletalAnimation::Private
{
	// Deformer host for mesh components: binding candidates are the components of the owning entity.
	class FMeshComponentMeshDeformerHost : public IMeshDeformerHost
	{
	public:
		virtual void ForEachBindingCandidate(UObject* InHost, TFunctionRef<EIteration(UObject*)> InFunction) const override
		{
			const verse::mesh_component* MeshComponent = Cast<verse::mesh_component>(InHost);
			verse::entity* Entity = MeshComponent ? MeshComponent->GetEntity() : nullptr;
			if (!Entity)
			{
				return;
			}
			
			FForEachEntityComponentHelper::ForEachComponent(TNotNull<verse::entity*>(Entity), [&InFunction](TNotNull<verse::component*> InComponent)
			{
				return InFunction(InComponent) == EIteration::Continue;
			}, EEntityIterationFlags::IncludePending);
		}
	};
}

class FEntitySkeletalAnimationModule : public IModuleInterface
{
public:

	/** IModuleInterface implementation */
	virtual void StartupModule() override
	{
		SkeletalMeshClassName = USkeletalMesh::StaticClass()->GetFName();
		SkinnedMeshComponentImplementer = ISkinnedMeshComponent::AddImplementer({verse::mesh_component::StaticClass(), [](UObject* Obj) -> TArray<ISkinnedMeshComponent*>
		{
			verse::mesh_component* Component = Cast<verse::mesh_component>(Obj);
			if (FMeshEntityComponentImpl_Skinned* SkinnedImpl = Component ? Component->GetImplementationAs<FMeshEntityComponentImpl_Skinned>() : nullptr)
			{
				return { SkinnedImpl };
			}
			return {};
		}});
		// Every mesh_component is a deformer host, only the skinned implementation creates deformer instances.
		MeshDeformerHostImplementer = IMeshDeformerHost::AddImplementer({verse::mesh_component::StaticClass(), [this](UObject*) -> IMeshDeformerHost*
		{
			return &MeshDeformerHost;
		}});
		verse::mesh_component::RegisterDefaultImplementation(SkeletalMeshClassName,
			[](verse::mesh_component& Owner) -> TUniquePtr<FMeshEntityComponentBaseImpl>
			{
				return MakeUnique<FMeshEntityComponentImpl_Skinned>(Owner);
			});
#if WITH_EDITORONLY_DATA
		UE::SceneGraph::MeshMaterialSlots::RegisterSlotReader(SkeletalMeshClassName, FMeshEntityComponentImpl_Skinned::MakeMaterialSlotReader());
#endif // WITH_EDITORONLY_DATA
	}

	virtual void ShutdownModule() override
	{
		// Removed by handle: the Verse script binding is gone at shutdown, so calling mesh_component::StaticClass() here
		// would trip the "Missing script class binding for mesh_component" ensure.
		ISkinnedMeshComponent::RemoveImplementer(SkinnedMeshComponentImplementer);
		IMeshDeformerHost::RemoveImplementer(MeshDeformerHostImplementer);
		verse::mesh_component::UnregisterDefaultImplementation(SkeletalMeshClassName);
#if WITH_EDITORONLY_DATA
		UE::SceneGraph::MeshMaterialSlots::UnregisterSlotReader(SkeletalMeshClassName);
#endif // WITH_EDITORONLY_DATA
	}

	FComponentInterfaceImplementerHandle SkinnedMeshComponentImplementer;
	FComponentInterfaceImplementerHandle MeshDeformerHostImplementer;
	// One host for every mesh_component: it keeps no per-component state.
	UE::EntitySkeletalAnimation::Private::FMeshComponentMeshDeformerHost MeshDeformerHost;

	// The key the skeletal mesh implementation factory and slot reader are registered under: USkeletalMesh's class name,
	// taken at StartupModule.
	FName SkeletalMeshClassName;
};

IMPLEMENT_MODULE(FEntitySkeletalAnimationModule, EntitySkeletalAnimation);
