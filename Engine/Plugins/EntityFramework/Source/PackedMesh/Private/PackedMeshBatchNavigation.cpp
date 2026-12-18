// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMeshBatchNavigation.h"

#include "AI/Navigation/NavAreaBase.h"
#include "AI/Navigation/NavCollisionBase.h"
#include "AI/Navigation/NavigationRelevantData.h"
#include "AI/Navigation/NavigationTypes.h"
#include "AI/NavigationSystemBase.h"
#include "AI/NavigationSystemHelpers.h"
#include "Engine/EngineTypes.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "InstancedStaticMeshComponentHelper.h"
#include "MeshEntityComponent.h"
#include "PackedMesh.h"
#include "PhysicsEngine/BodyInstance.h"
#include "StaticMeshEngineData.h"
#include "Templates/Function.h"
#include "Templates/SubclassOf.h"

namespace UE::SceneGraph::PackedMesh::Private
{
	/**
	 * What a registered element's export delegates read, immutable once built. Provides the component interface
	 * FInstancedStaticMeshComponentHelper's navigation templates expect from an ISM component.
	 */
	struct FBatchNavigationSnapshot
	{
		TWeakObjectPtr<UStaticMesh> Mesh;
		FTransform ComponentTransform;
		TSharedPtr<const TArray<FTransform>, ESPMode::ThreadSafe> Instances;
		/** Navigation bounds of one instance in its own space. */
		FBox InstanceNavigationBox = FBox(ForceInit);
		TSubclassOf<UNavAreaBase> NavAreaClass;
		bool bOverrideNavigationExport = false;
		bool bForceNavigationObstacle = false;
		bool bOverrideNavAreaClass = false;
		bool bFillCollisionUnderneathForNavmesh = false;
		bool bRasterizeAsFilledConvexVolume = false;

		UStaticMesh* GetStaticMesh() const
		{
			return Mesh.Get();
		}

		const FTransform& GetComponentTransform() const
		{
			return ComponentTransform;
		}

		/** As UStaticMeshComponent::ShouldExportAsObstacle. */
		bool ShouldExportAsObstacle(const UNavCollisionBase& NavCollision) const
		{
			return bOverrideNavigationExport ? bForceNavigationObstacle : NavCollision.IsDynamicObstacle();
		}

		/** As UStaticMeshComponent::HasOverrideNavAreaClass. */
		bool HasOverrideNavAreaClass() const
		{
			return bOverrideNavAreaClass && NavAreaClass != nullptr;
		}

		TSubclassOf<UNavAreaBase> GetOverrideNavAreaClass() const
		{
			return HasOverrideNavAreaClass() ? NavAreaClass : nullptr;
		}

		void ForEachInstanceMatrix(TFunctionRef<void(const FMatrix&)> Func) const
		{
			for (const FTransform& Instance : *Instances)
			{
				Func(Instance.ToMatrixWithScale());
			}
		}
	};

	/** Navigation bounds of one instance in its own space: the mesh's navigation collision bounds, else its bounds, as FInstancedStaticMeshComponentHelper::GetInstanceNavigationBounds. */
	static FBox GetInstanceNavigationBox(const UStaticMesh& Mesh)
	{
		const UNavCollisionBase* NavCollision = Mesh.GetPartial<FStaticMeshEngineData>().GetNavCollision();
		const FBox NavCollisionBox = NavCollision != nullptr ? NavCollision->GetBounds() : FBox(ForceInit);
		return NavCollisionBox.IsValid ? NavCollisionBox : Mesh.GetBounds().GetBox();
	}

	/**
	 * The navigation relevance rules that cannot change while the batch's bodies exist: the world's net mode, the
	 * descriptor's opt-out, the body's responses and the part mesh. The rest of IsNavigationRelevant can change in place.
	 */
	static bool CanEverBeNavigationRelevant(const FPackedMeshBatch& Batch, const verse::mesh_component& MeshComponent, const FBodyInstance& BodyPrototype)
	{
		const UWorld* World = MeshComponent.GetWorld();
		if (World == nullptr || (World->GetNetMode() == NM_Client && !FNavigationSystem::ShouldAllowClientSideNavigation(World)))
		{
			return false;
		}

		if (!Batch.Descriptor.bCanEverAffectNavigation)
		{
			return false;
		}

		if (BodyPrototype.GetResponseToChannel(ECC_Pawn) != ECR_Block && BodyPrototype.GetResponseToChannel(ECC_Vehicle) != ECR_Block)
		{
			return false;
		}

		const UStaticMesh* Mesh = Batch.Mesh;
		return Mesh != nullptr && Mesh->GetPartial<FStaticMeshEngineData>().IsNavigationRelevant();
	}

	/** Whether the batch's element belongs in the navigation repository: the rules static mesh entities follow, plus the descriptor's own opt-out. */
	static bool IsNavigationRelevant(const FPackedMeshBatch& Batch, const FTransform& ComponentTransform, const verse::mesh_component& MeshComponent, const FBodyInstance& BodyPrototype)
	{
		if (!CanEverBeNavigationRelevant(Batch, MeshComponent, BodyPrototype))
		{
			return false;
		}

		if (!MeshComponent.CanAffectNavigation() || ComponentTransform.GetScale3D().IsNearlyZero())
		{
			return false;
		}

		return CollisionEnabledHasQuery(BodyPrototype.GetCollisionEnabled()) && !Batch.Mesh->IsCompiling();
	}
}

FPackedMeshBatchNavigation::~FPackedMeshBatchNavigation()
{
	Reset();
}

void FPackedMeshBatchNavigation::Rebuild(const FPackedMeshBatch& Batch, int32 BatchIndex, const FTransform& ComponentTransform, const verse::mesh_component& MeshComponent, const FBodyInstance& BodyPrototype)
{
	using namespace UE::SceneGraph::PackedMesh::Private;

	Reset();

	// No copy for a batch that can never affect navigation while these bodies exist: on pure clients, or when its
	// descriptor, responses or part mesh rule navigation out.
	if (!CanEverBeNavigationRelevant(Batch, MeshComponent, BodyPrototype))
	{
		return;
	}

	InstanceNavigationBox = GetInstanceNavigationBox(*Batch.Mesh);
	TArray<FTransform> LiveInstances;
	LiveInstances.Reserve(Batch.GetNumInstances());
	for (int32 InstanceIndex = 0; InstanceIndex < Batch.GetNumInstances(); ++InstanceIndex)
	{
		const FTransform Instance = Batch.GetInstanceTransform(InstanceIndex);
		// The same skip as the batch's bodies: a zero-scale instance has no extent to export.
		if (Instance.GetScale3D().IsNearlyZero())
		{
			continue;
		}

		LiveInstances.Add(Instance);
		if (InstanceNavigationBox.IsValid)
		{
			LocalNavigationBox += InstanceNavigationBox.TransformBy(Instance);
		}
	}
	Instances = MakeShared<TArray<FTransform>, ESPMode::ThreadSafe>(MoveTemp(LiveInstances));

	Refresh(Batch, BatchIndex, ComponentTransform, MeshComponent, BodyPrototype);
}

void FPackedMeshBatchNavigation::Refresh(const FPackedMeshBatch& Batch, int32 BatchIndex, const FTransform& ComponentTransform, const verse::mesh_component& MeshComponent, const FBodyInstance& BodyPrototype)
{
	using namespace UE::SceneGraph::PackedMesh::Private;

	if (!Instances.IsValid() || Instances->IsEmpty() || !IsNavigationRelevant(Batch, ComponentTransform, MeshComponent, BodyPrototype))
	{
		Unregister();
		return;
	}

	TSharedRef<FBatchNavigationSnapshot, ESPMode::ThreadSafe> NewSnapshot = MakeShared<FBatchNavigationSnapshot, ESPMode::ThreadSafe>();
	NewSnapshot->Mesh = Batch.Mesh.Get();
	NewSnapshot->ComponentTransform = ComponentTransform;
	NewSnapshot->Instances = Instances;
	NewSnapshot->NavAreaClass = Batch.Descriptor.NavAreaClass;
	NewSnapshot->bOverrideNavigationExport = Batch.Descriptor.bOverrideNavigationExport;
	NewSnapshot->bForceNavigationObstacle = Batch.Descriptor.bForceNavigationObstacle;
	NewSnapshot->bOverrideNavAreaClass = Batch.Descriptor.bOverrideNavAreaClass;
	NewSnapshot->bFillCollisionUnderneathForNavmesh = Batch.Descriptor.bFillCollisionUnderneathForNavmesh;
	NewSnapshot->bRasterizeAsFilledConvexVolume = Batch.Descriptor.bRasterizeAsFilledConvexVolume;
	NewSnapshot->InstanceNavigationBox = InstanceNavigationBox;

	// Removed and added again rather than updated: an update only reaches the navigation octree, while the repository
	// keeps the element it was first given, and the octree is rebuilt from the repository whenever it is created.
	Unregister();
	Snapshot = NewSnapshot;

	UWorld* World = MeshComponent.GetWorld();
	FNavigationElement Element(MeshComponent, static_cast<uint64>(BatchIndex));
	ConfigureElement(MeshComponent, Element);
	// Invalid while the world's navigation is static; the next Refresh or Rebuild tries again.
	Handle = FNavigationSystem::AddNavigationElement(World, MoveTemp(Element));
	RegisteredWorld = World;
}

void FPackedMeshBatchNavigation::Reset()
{
	Unregister();
	Instances.Reset();
	InstanceNavigationBox = FBox(ForceInit);
	LocalNavigationBox = FBox(ForceInit);
}

void FPackedMeshBatchNavigation::Unregister()
{
	if (Handle.IsValid())
	{
		if (UWorld* World = RegisteredWorld.Get())
		{
			FNavigationSystem::RemoveNavigationElement(World, Handle);
		}
		Handle.Invalidate();
	}
	RegisteredWorld.Reset();
	Snapshot.Reset();
}

void FPackedMeshBatchNavigation::ConfigureElement(const verse::mesh_component& MeshComponent, FNavigationElement& OutElement) const
{
	using namespace UE::SceneGraph::PackedMesh::Private;

	check(Snapshot.IsValid());
	const TSharedRef<const FBatchNavigationSnapshot, ESPMode::ThreadSafe> ExportSnapshot = Snapshot.ToSharedRef();
	const UStaticMesh* Mesh = ExportSnapshot->GetStaticMesh();

	OutElement.SetTransform(ExportSnapshot->ComponentTransform);
	OutElement.SetBounds(LocalNavigationBox.TransformBy(ExportSnapshot->ComponentTransform));
	OutElement.SetBodySetup(Mesh != nullptr ? Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr);
	OutElement.SetGeometryExportType(EHasCustomNavigableGeometry::Yes);

	// Every delegate captures the snapshot by value: the generator can run them on a worker thread, and after this element
	// was removed and the batch's state destroyed. The per-instance one also outlives the element, inside the exported data.
	// The per-instance box was read on the game thread: tile generation runs this delegate on a worker, which must not
	// reach the part mesh.
	const FNavDataPerInstanceTransformDelegate PerInstanceTransforms = FNavDataPerInstanceTransformDelegate::CreateLambda([ExportSnapshot](const FBox& AreaBox, TArray<FTransform>& OutInstanceTransforms)
	{
		FInstancedStaticMeshComponentHelper::GetNavigationPerInstanceTransforms(*ExportSnapshot, ExportSnapshot->InstanceNavigationBox, AreaBox, OutInstanceTransforms);
	});
	OutElement.NavigationDataExportDelegate.BindWeakLambda(&MeshComponent, [ExportSnapshot, PerInstanceTransforms](const FNavigationElement& Element, FNavigationRelevantData& OutData)
	{
		FInstancedStaticMeshComponentHelper::GetNavigationData(*ExportSnapshot, OutData, PerInstanceTransforms);
	});
	OutElement.CustomGeometryExportDelegate.BindWeakLambda(&MeshComponent, [ExportSnapshot, PerInstanceTransforms](const FNavigationElement& Element, FNavigableGeometryExport& OutGeometry, bool& bOutExportDefaultGeometry)
	{
		bOutExportDefaultGeometry = FInstancedStaticMeshComponentHelper::DoCustomNavigableGeometryExport(*ExportSnapshot, OutGeometry, PerInstanceTransforms);
	});
}

#if WITH_AUTOMATION_WORKER
TSharedPtr<FNavigationElement> FPackedMeshBatchNavigation::MakeElementForTest(const verse::mesh_component& MeshComponent, int32 BatchIndex) const
{
	if (!IsRegistered())
	{
		return nullptr;
	}

	TSharedRef<FNavigationElement> Element = MakeShared<FNavigationElement>(MeshComponent, static_cast<uint64>(BatchIndex));
	ConfigureElement(MeshComponent, *Element);
	return Element;
}
#endif // WITH_AUTOMATION_WORKER
