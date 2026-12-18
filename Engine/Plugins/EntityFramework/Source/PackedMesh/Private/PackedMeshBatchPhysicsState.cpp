// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMeshBatchPhysicsState.h"

#include "BodySetupEnums.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "PackedMesh.h"
#include "PackedMeshBodyInstanceOwner.h"
#include "PackedMeshRetiredRenderStates.h"
#include "MeshEntityComponent.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/VersePhysicsScene.h"
#include "Physics/VerseRigidBody.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsObjectExternalInterface.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "StaticMeshEngineData.h"
#include "UObject/UObjectGlobals.h"

#if WITH_AUTOMATION_WORKER
namespace
{
	// Backs UE::SceneGraph::PackedMesh::GetNumPhysicsStateRebuildsForTest/ResetNumPhysicsStateRebuildsForTest below.
	int32 GNumPhysicsStateRebuildsForTest = 0;
}

int32 UE::SceneGraph::PackedMesh::GetNumPhysicsStateRebuildsForTest()
{
	return GNumPhysicsStateRebuildsForTest;
}

void UE::SceneGraph::PackedMesh::ResetNumPhysicsStateRebuildsForTest()
{
	GNumPhysicsStateRebuildsForTest = 0;
}
#endif // WITH_AUTOMATION_WORKER

FPackedMeshBatchPhysicsState::FPackedMeshBatchPhysicsState(FPackedMeshBodyInstanceOwner& InOwner, int32 InBatchIndex, TWeakPtr<verse::FVersePhysicsScene> InVersePhysicsScene)
	: Owner(InOwner)
	, BatchIndex(InBatchIndex)
	, VersePhysicsScene(MoveTemp(InVersePhysicsScene))
{
	Owner.AttachPhysicsState(this);
}

FPackedMeshBatchPhysicsState::~FPackedMeshBatchPhysicsState()
{
	DestroyBodies();
	Owner.DetachPhysicsState(this);
}

/**
 * Whether the body setup can produce at least one collision shape. A body that ends up with none makes
 * FBodyInstance::InitStaticBodies log "Init Instance ... of Primitive Component null (...) failed. Does it have
 * collision data available?", naming a primitive component a packed mesh batch does not have, so such a setup has
 * to be refused before any body is created. The count mirrors the one ChaosInterface::CreateGeometry derives from
 * the trace flag, the simple elements and the cooked triangle meshes.
 */
static bool CanBodySetupMakeShapes(UBodySetup& BodySetup)
{
	// The triangle meshes only exist once the cooked data has been turned into geometry, which is what the
	// shape creation path does first; the call is a no-op when they are already built.
	BodySetup.CreatePhysicsMeshes();

	const ECollisionTraceFlag TraceFlag = BodySetup.GetCollisionTraceFlag();
	const FKAggregateGeom& AggGeom = BodySetup.AggGeom;
	const int32 SimpleShapeCount = AggGeom.SphereElems.Num() + AggGeom.BoxElems.Num() + AggGeom.SphylElems.Num() + AggGeom.TaperedCapsuleElems.Num() + AggGeom.ConvexElems.Num();
	const int32 TriangleMeshCount = BodySetup.TriMeshGeometries.Num();

	const bool bMakeSimpleGeometry = TraceFlag != CTF_UseComplexAsSimple || TriangleMeshCount == 0;
	const bool bMakeComplexGeometry = TraceFlag != CTF_UseSimpleAsComplex || SimpleShapeCount == 0;
	return (bMakeSimpleGeometry ? SimpleShapeCount : 0) + (bMakeComplexGeometry ? TriangleMeshCount : 0) > 0;
}

void FPackedMeshBatchPhysicsState::CreateBodies(const FPackedMeshBatch& Batch, const FTransform& ComponentTransform, ECollisionEnabled::Type GatedCollisionEnabled, FPhysScene& PhysScene)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPackedMeshBatchPhysicsState::CreateBodies);
	check(IsInGameThread());
	check(Bodies.IsEmpty());

#if WITH_AUTOMATION_WORKER
	++GNumPhysicsStateRebuildsForTest;
#endif // WITH_AUTOMATION_WORKER

	// Recorded even when no body is created, so the follow-the-entity path can tell a real move from a no-op, and a
	// later rebuild check can tell the batch's current instance count from the one this state was built against.
	AppliedComponentTransform = ComponentTransform;
	NumInstancesBuiltFor = Batch.GetNumInstances();

	UBodySetup* Setup = Batch.Mesh ? Batch.Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr;
	if (Setup == nullptr || GatedCollisionEnabled == ECollisionEnabled::NoCollision || !CanBodySetupMakeShapes(*Setup))
	{
		return;
	}
	BodySetup = Setup;
	Mesh = Batch.Mesh;

	// The batch collides the way an ISM component built from its descriptor would (profile, object type, responses,
	// physical material override); only the enable mode is gated by the component. Both possible sources are
	// template bodies with no owning component or physics actor, so the full copy's check() preconditions hold.
	const FBodyInstance& DescriptorBody = Batch.Descriptor.bUseDefaultCollision ? Setup->DefaultInstance : Batch.Descriptor.BodyInstance;
	BodyPrototype.CopyBodyInstancePropertiesFrom(&DescriptorBody);
	BodyPrototype.SetCollisionEnabled(GatedCollisionEnabled, /*bUpdatePhysicsFilterData=*/false);

	// An interactable entity blocks the interaction trace whatever its profile authored, as FVerseRigidBody does for a
	// rigid body: interactable_component does not require content to author collision for it.
	const verse::FShouldEntityBlockInteractionTrace& ShouldBlockInteractionTrace = verse::GetShouldEntityBlockInteractionTraceDelegate();
	if (ShouldBlockInteractionTrace.IsBound() && ShouldBlockInteractionTrace.Execute(*Owner.GetComponent()))
	{
		BodyPrototype.SetResponseToChannel(ECC_GameTraceChannel1 /*FCC_Trace_Interaction*/, ECR_Block);
	}
	BodyPrototype.bAutoWeld = false;
	BodyPrototype.bSimulatePhysics = false;

	// Walkable slope is authored on the body setup unless the descriptor body overrides it per instance.
	if (!BodyPrototype.GetOverrideWalkableSlopeOnInstance())
	{
		BodyPrototype.SetWalkableSlopeOverride(Setup->WalkableSlopeOverride, /*bNewOverideSetting=*/false);
	}

	// The bodies leave the physical material override to their owner, which answers from the prototype: the prototype is the only
	// copy reported to the garbage collector, so it is the only one a consolidation or a force delete repoints.
	FBodyInstance BodyTemplate;
	BodyTemplate.CopyBodyInstancePropertiesFrom(&BodyPrototype);
	BodyTemplate.SetPhysMaterialOverride(nullptr);

	const int32 NumInstances = Batch.GetNumInstances();
	Bodies.SetNumZeroed(NumInstances);

	TArray<FBodyInstance*> LiveBodies;
	TArray<FTransform> Transforms;
	LiveBodies.Reserve(NumInstances);
	Transforms.Reserve(NumInstances);
	for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
	{
		const FTransform InstanceTransform = Batch.GetInstanceTransform(InstanceIndex) * ComponentTransform;
		if (InstanceTransform.GetScale3D().IsNearlyZero())
		{
			continue;
		}

		FBodyInstance* Body = new FBodyInstance;
		Body->CopyBodyInstancePropertiesFrom(&BodyTemplate);
		Body->InstanceBodyIndex = InstanceIndex;
		Body->bAutoWeld = false;
		Body->bSimulatePhysics = false;
		Bodies[InstanceIndex] = Body;
		LiveBodies.Add(Body);
		Transforms.Add(InstanceTransform);
	}

	if (LiveBodies.IsEmpty())
	{
		// Bodies stays empty whenever no body survives, so a later CreateBodies always starts from a clean state.
		DestroyBodies();
		return;
	}
	NumBodies = LiveBodies.Num();

	FBodyInstance::InitStaticBodies(MoveTemp(LiveBodies), MoveTemp(Transforms), Setup, nullptr, &PhysScene, &Owner);

	// A body whose shapes failed to initialize keeps its slot with its physics actor released, so the live count
	// is only known once the bodies are back.
	NumBodies = CountInitializedBodies();
	if (NumBodies == 0)
	{
		DestroyBodies();
		return;
	}

	TArray<Chaos::FPhysicsObject*> PhysicsObjects = GetAllPhysicsObjects();
	FPhysicsObjectExternalInterface::LockWrite(PhysicsObjects)->SetUserDefinedEntity(PhysicsObjects, &Owner);
	Owner.SetLivePhysicsObjects(PhysicsObjects);
	RegisterVerseProxies();
#if WITH_EDITOR
	GetMaterialKeys(BodyMaterialKeys);
#endif

	// Navigation follows the bodies: it needs their query collision, and DestroyBodies takes it away with them.
	Navigation.Rebuild(Batch, BatchIndex, ComponentTransform, *Owner.GetComponent(), BodyPrototype);
}

void FPackedMeshBatchPhysicsState::DestroyBodies()
{
	check(IsInGameThread());
	// Ahead of the early-out: every rebuild of the bodies goes through here, so CreateBodies never registers the batch's element twice.
	Navigation.Reset();
	UnregisterVerseProxies();
	if (Bodies.IsEmpty())
	{
		return;
	}

	// A caller can keep a handle to one of these physics objects past their release (a character's floor hit), and resolving
	// it again must not find the batch owner once they are freed.
	Owner.ResetLivePhysicsObjects();
	TArray<Chaos::FPhysicsObject*> PhysicsObjects = GetAllPhysicsObjects();
	if (!PhysicsObjects.IsEmpty())
	{
		FPhysicsObjectExternalInterface::LockWrite(PhysicsObjects)->SetUserDefinedEntity(PhysicsObjects, nullptr);
	}

	for (FBodyInstance*& Body : Bodies)
	{
		if (Body != nullptr)
		{
			// Releasing a body touches game-thread-only state on the owning scene, so this never moves off it.
			Body->TermBody();
			delete Body;
			Body = nullptr;
		}
	}
	Bodies.Empty();
	NumBodies = 0;
	BodySetup.Reset();
	Mesh.Reset();
#if WITH_EDITOR
	BodyMaterialKeys.Reset();
#endif
}

void FPackedMeshBatchPhysicsState::SetCollisionEnabled(ECollisionEnabled::Type NewCollisionEnabled)
{
	if (BodyPrototype.GetCollisionEnabled() == NewCollisionEnabled)
	{
		return;
	}

	BodyPrototype.SetCollisionEnabled(NewCollisionEnabled, /*bUpdatePhysicsFilterData=*/false);
	for (FBodyInstance* Body : Bodies)
	{
		if (Body != nullptr)
		{
			Body->SetCollisionEnabled(NewCollisionEnabled, /*bUpdatePhysicsFilterData=*/true);
		}
	}

	// Losing or regaining query collision decides whether the batch affects navigation.
	RefreshNavigation();
}

void FPackedMeshBatchPhysicsState::UpdateBodyTransforms(const FPackedMeshBatch& Batch, const FTransform& ComponentTransform, ECollisionEnabled::Type GatedCollisionEnabled, FPhysScene& PhysScene)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPackedMeshBatchPhysicsState::UpdateBodyTransforms);
	if (ComponentTransform.Equals(AppliedComponentTransform, UE_KINDA_SMALL_NUMBER))
	{
		return;
	}

	// Shape scale and the zero-scale skip are decided once, when the bodies are created, and a pose update cannot
	// revisit either, so a scale change rebuilds the batch instead.
	if (!ComponentTransform.GetScale3D().Equals(AppliedComponentTransform.GetScale3D(), UE_KINDA_SMALL_NUMBER))
	{
		DestroyBodies();
		CreateBodies(Batch, ComponentTransform, GatedCollisionEnabled, PhysScene);
		return;
	}

	AppliedComponentTransform = ComponentTransform;
	for (int32 InstanceIndex = 0; InstanceIndex < Bodies.Num(); ++InstanceIndex)
	{
		if (FBodyInstance* Body = Bodies[InstanceIndex])
		{
			Body->SetBodyTransform(Batch.GetInstanceTransform(InstanceIndex) * ComponentTransform, ETeleportType::TeleportPhysics);
		}
	}

	Navigation.Refresh(Batch, BatchIndex, ComponentTransform, *Owner.GetComponent(), BodyPrototype);
}

void FPackedMeshBatchPhysicsState::RefreshNavigation()
{
	if (const FPackedMeshBatch* Batch = GetBatch())
	{
		Navigation.Refresh(*Batch, BatchIndex, AppliedComponentTransform, *Owner.GetComponent(), BodyPrototype);
	}
}

void FPackedMeshBatchPhysicsState::ResetNavigation()
{
	Navigation.Reset();
}

FBodyInstance* FPackedMeshBatchPhysicsState::GetBodyInstance(int32 Index) const
{
	if (Index == INDEX_NONE)
	{
		// Same liveness rule as CountInitializedBodies: a body that kept its slot with no physics actor (its shapes
		// failed to initialize in CreateBodies) is not a live body, so it is skipped rather than returned as the first one.
		for (FBodyInstance* Body : Bodies)
		{
			if (Body != nullptr && Body->GetPhysicsActor())
			{
				return Body;
			}
		}
		return nullptr;
	}
	return Bodies.IsValidIndex(Index) ? Bodies[Index] : nullptr;
}

TArray<Chaos::FPhysicsObject*> FPackedMeshBatchPhysicsState::GetAllPhysicsObjects() const
{
	TArray<Chaos::FPhysicsObject*> PhysicsObjects;
	PhysicsObjects.Reserve(NumBodies);
	for (FBodyInstance* Body : Bodies)
	{
		if (Body != nullptr && Body->GetPhysicsActor())
		{
			PhysicsObjects.Add(Body->GetPhysicsActor()->GetPhysicsObject());
		}
	}
	return PhysicsObjects;
}

int32 FPackedMeshBatchPhysicsState::GetNumMaterials() const
{
	const FPackedMeshBatch* Batch = GetBatch();
	const UStaticMesh* BatchMesh = Batch != nullptr ? Batch->Mesh.Get() : nullptr;
	return BatchMesh != nullptr ? BatchMesh->GetStaticMaterials().Num() : 0;
}

UMaterialInterface* FPackedMeshBatchPhysicsState::GetMaterial(int32 SlotIndex) const
{
	const FPackedMeshBatch* Batch = GetBatch();
	if (Batch == nullptr || Batch->Mesh == nullptr)
	{
		return nullptr;
	}

	const int32 UniqueMaterialIndex = Batch->ResolveUniqueMaterial(*Batch->Mesh, SlotIndex);
	if (UniqueMaterialIndex != INDEX_NONE)
	{
		const UPackedMesh* PackedMesh = GetPackedMesh();
		if (PackedMesh != nullptr && PackedMesh->UniqueMaterials.IsValidIndex(UniqueMaterialIndex) && PackedMesh->UniqueMaterials[UniqueMaterialIndex] != nullptr)
		{
			return PackedMesh->UniqueMaterials[UniqueMaterialIndex];
		}
	}

	return Batch->Mesh->GetMaterial(SlotIndex);
}

#if WITH_EDITOR
void FPackedMeshBatchPhysicsState::RefreshPhysicalMaterials()
{
	check(IsInGameThread());
	if (NumBodies == 0)
	{
		return;
	}

	TArray<FObjectKey> MaterialKeys;
	GetMaterialKeys(MaterialKeys);
	if (MaterialKeys == BodyMaterialKeys)
	{
		return;
	}

	BodyMaterialKeys = MoveTemp(MaterialKeys);
	for (FBodyInstance* Body : Bodies)
	{
		if (Body != nullptr && Body->IsValidBodyInstance())
		{
			// Resolves the physical materials again through the body owner, which answers with GetMaterial.
			Body->UpdatePhysicalMaterials();
		}
	}
}

void FPackedMeshBatchPhysicsState::GetMaterialKeys(TArray<FObjectKey>& OutMaterialKeys) const
{
	const int32 NumMaterials = GetNumMaterials();
	OutMaterialKeys.Reset(NumMaterials);
	for (int32 SlotIndex = 0; SlotIndex < NumMaterials; ++SlotIndex)
	{
		OutMaterialKeys.Emplace(GetMaterial(SlotIndex));
	}

	// The physical materials the bodies resolve are keyed too: consolidating the physical material a descriptor body overrides
	// repoints that override in place, which leaves the materials above as they were.
	if (const FBodyInstance* Body = GetBodyInstance(INDEX_NONE))
	{
		OutMaterialKeys.Emplace(Body->GetSimplePhysicalMaterial());
		for (UPhysicalMaterial* ComplexPhysicalMaterial : Body->GetComplexPhysicalMaterials())
		{
			OutMaterialKeys.Emplace(ComplexPhysicalMaterial);
		}
	}
}
#endif // WITH_EDITOR

void FPackedMeshBatchPhysicsState::AddReferencedObjects(FReferenceCollector& Collector, const UObject* ReferencingObject)
{
	Collector.AddPropertyReferences(FBodyInstance::StaticStruct(), &BodyPrototype, ReferencingObject);
}

void FPackedMeshBatchPhysicsState::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) const
{
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FPackedMeshBatchPhysicsState) + Bodies.GetAllocatedSize() + RegisteredVerseProxies.GetAllocatedSize() + Navigation.GetAllocatedSize());
	for (const FBodyInstance* Body : Bodies)
	{
		if (Body != nullptr)
		{
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FBodyInstance));
			Body->GetBodyInstanceResourceSizeEx(CumulativeResourceSize);
		}
	}
}

int32 FPackedMeshBatchPhysicsState::CountInitializedBodies() const
{
	int32 Count = 0;
	for (const FBodyInstance* Body : Bodies)
	{
		if (Body != nullptr && Body->GetPhysicsActor())
		{
			++Count;
		}
	}
	return Count;
}

void FPackedMeshBatchPhysicsState::RegisterVerseProxies()
{
	check(RegisteredVerseProxies.IsEmpty());
	const TSharedPtr<verse::FVersePhysicsScene> PinnedVersePhysicsScene = VersePhysicsScene.Pin();
	if (!PinnedVersePhysicsScene.IsValid())
	{
		return;
	}

	RegisteredVerseProxies.Reserve(NumBodies);
	for (const FBodyInstance* Body : Bodies)
	{
		if (Body != nullptr && Body->GetPhysicsActor() != nullptr)
		{
			const IPhysicsProxyBase* Proxy = Body->GetPhysicsActor();
			PinnedVersePhysicsScene->RegisterProxy(Proxy);
			RegisteredVerseProxies.Add(Proxy);
		}
	}
}

void FPackedMeshBatchPhysicsState::UnregisterVerseProxies()
{
	if (const TSharedPtr<verse::FVersePhysicsScene> PinnedVersePhysicsScene = VersePhysicsScene.Pin())
	{
		for (const IPhysicsProxyBase* Proxy : RegisteredVerseProxies)
		{
			PinnedVersePhysicsScene->UnregisterProxy(Proxy);
		}
	}
	RegisteredVerseProxies.Reset();
}

const UPackedMesh* FPackedMeshBatchPhysicsState::GetPackedMesh() const
{
	const verse::mesh_component* MeshComponent = Owner.GetComponent();
	return MeshComponent != nullptr ? Cast<UPackedMesh>(MeshComponent->GetUEAsset()) : nullptr;
}

const FPackedMeshBatch* FPackedMeshBatchPhysicsState::GetBatch() const
{
	const UPackedMesh* PackedMesh = GetPackedMesh();
	return PackedMesh != nullptr && PackedMesh->Batches.IsValidIndex(BatchIndex) ? &PackedMesh->Batches[BatchIndex] : nullptr;
}
