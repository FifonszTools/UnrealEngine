// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassCharactersTestFixtures.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Components/InstancedSkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "InstanceDataTypes.h"
#include "MassCharacterSubsystem.h"
#include "MassCommonFragments.h"
#include "MassLODTypes.h"
#include "MassRepresentationSubsystem.h"
#include "MassSkinnedMeshRepresentationTypes.h"
#include "MassVisualizationComponent.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "StructUtils/InstancedStruct.h"

UE_DISABLE_OPTIMIZATION_SHIP

/**
 * Bone attachment resolution in UMassVisualizationComponent, driven directly through the representation subsystem's
 * visualization component with descs that share an attached child mesh.
 */
namespace UE::MassCharacters::Tests::RepresentationAttachment
{

struct FRepresentationAttachmentTestBase : FCharacterTestBase
{
protected:
	struct FPlacement
	{
		FSkinnedMeshInstanceVisualizationDescHandle Handle;
		FMassEntityHandle Entity;
		float LODSignificance = VisibleLODSignificance;
	};

	// Inside the child's range and past a parent capped at ParentOnlyBelowMedium.
	static constexpr float ChildOnlyLODSignificance = 1.5f;
	static constexpr float ParentOnlyBelowMedium = static_cast<float>(EMassLOD::Medium);

	FMassEntityHandle CreateTestEntity()
	{
		const FInstancedStruct InitialFragments[] = { FInstancedStruct::Make(FTransformFragment()) };
		return CreateEntity({}, InitialFragments);
	}

	/**
	 * A desc of ParentAssets followed by ChildAsset, which attaches to AttachBoneName on ParentAssets[ParentMeshIndex].
	 * Mesh entries with the same GetTypeHash share one component across descs.
	 */
	FSkinnedMeshInstanceVisualizationDescHandle RegisterDesc(
		TConstArrayView<USkinnedAsset*> ParentAssets,
		USkinnedAsset* const ChildAsset,
		const int32 ParentMeshIndex,
		const float ParentMaxLODSignificance = static_cast<float>(EMassLOD::Max))
	{
		FSkinnedMeshInstanceVisualizationDesc Desc;
		for (USkinnedAsset* const ParentAsset : ParentAssets)
		{
			FMassSkinnedMeshInstanceVisualizationMeshDesc& ParentDesc = Desc.Meshes.AddDefaulted_GetRef();
			ParentDesc.Asset = ParentAsset;
			ParentDesc.MaxLODSignificance = ParentMaxLODSignificance;
		}
		FMassSkinnedMeshInstanceVisualizationMeshDesc& ChildDesc = Desc.Meshes.AddDefaulted_GetRef();
		ChildDesc.Asset = ChildAsset;
		ChildDesc.AttachParentMeshIndex = ParentMeshIndex;
		ChildDesc.AttachSocketName = AttachBoneName;
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		return RepresentationSubsystem.FindOrAddSkinnedMeshVisualizationDesc(Desc);
	}

	/** One parent at index 0 that drops out below Medium while its child stays, which desc validation reports once. */
	FSkinnedMeshInstanceVisualizationDescHandle RegisterNarrowParentDesc()
	{
		constexpr int32 ExpectedOnce = 1;
		GetTestRunner().AddExpectedErrorPlain(TEXT("is not contained by parent"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		USkinnedAsset* const ParentMeshes[] = { MakeTransientMeshWithBone(AttachBoneName) };
		constexpr int32 ParentMeshIndex = 0;
		return RegisterDesc(ParentMeshes, NewAutoDestroyObject<USkeletalMesh>(), ParentMeshIndex, ParentOnlyBelowMedium);
	}

	/** One frame of instance placement. Instances of entities missing from Placements are removed. */
	bool RunFrame(TConstArrayView<FPlacement> Placements)
	{
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		UMassVisualizationComponent* const VisualizationComponent = RepresentationSubsystem.GetVisualizationComponent();
		AITEST_NOT_NULL("The representation subsystem is expected to own a visualization component", VisualizationComponent);
		VisualizationComponent->BeginVisualChanges();
		bool bAllPlaced = true;
		{
			FMassInstancedSkinnedMeshInfoArrayView MeshInfos = RepresentationSubsystem.GetMutableInstancedSkinnedMeshInfos();
			for (const FPlacement& Placement : Placements)
			{
				const int32 InfoIndex = Placement.Handle.ToIndex();
				if (!MeshInfos.IsValidIndex(InfoIndex) || MeshInfos[InfoIndex].GetLODSignificanceRange(Placement.LODSignificance) == nullptr)
				{
					bAllPlaced = false;
					continue;
				}
				MeshInfos[InfoIndex].AddBatchedTransform(Placement.Entity, FTransform::Identity, FTransform::Identity, Placement.LODSignificance);
			}
		}
		VisualizationComponent->EndVisualChanges();
		return bAllPlaced;
	}

	/** Sockets are shared per parent component, so equal indices on the child component mean the same parent. INDEX_NONE when unattached. */
	int32 GetChildSocketIndex(const FSkinnedMeshInstanceVisualizationDescHandle Handle, const int32 ChildMeshIndex,
		const FMassEntityHandle Entity) const
	{
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedData = FindDescMeshSharedData(Handle, ChildMeshIndex);
		const UInstancedSkinnedMeshComponent* const Component = SharedData ? SharedData->GetInstancedSkinnedMeshComponent() : nullptr;
		const FPrimitiveInstanceId InstanceId = FindInstanceId(Handle, ChildMeshIndex, Entity);
		return (Component && InstanceId.IsValid()) ? Component->GetInstanceBoneAttachmentSocketIndex(InstanceId) : INDEX_NONE;
	}
};


struct FAttachmentParentAddRequeuesChildTest : FRepresentationAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const int32 ParentMeshIndex = 0;
		const int32 ChildMeshIndex = 1;
		USkeletalMesh* const ChildMesh = NewAutoDestroyObject<USkeletalMesh>();
		USkinnedAsset* const FirstParent[] = { MakeTransientMeshWithBone(AttachBoneName) };
		USkinnedAsset* const SecondParent[] = { MakeTransientMeshWithBone(AttachBoneName) };
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = RegisterDesc(FirstParent, ChildMesh, ParentMeshIndex);
		const FSkinnedMeshInstanceVisualizationDescHandle SecondHandle = RegisterDesc(SecondParent, ChildMesh, ParentMeshIndex);
		AITEST_TRUE("Setup: both descs are expected to register", FirstHandle.IsValid() && SecondHandle.IsValid() && FirstHandle != SecondHandle);

		const FMassEntityHandle MovingEntity = CreateTestEntity();
		const FMassEntityHandle FirstAnchor = CreateTestEntity();
		const FMassEntityHandle SecondAnchor = CreateTestEntity();

		const FPlacement FirstFrame[] = { { FirstHandle, MovingEntity }, { FirstHandle, FirstAnchor }, { SecondHandle, SecondAnchor } };
		AITEST_TRUE("Setup: the first frame is expected to place every entity", RunFrame(FirstFrame));
		AITEST_TRUE("Setup: both descs are expected to share the child component"
			, FindDescMeshSharedData(FirstHandle, ChildMeshIndex) == FindDescMeshSharedData(SecondHandle, ChildMeshIndex));
		const FPrimitiveInstanceId ChildInstance = FindInstanceId(FirstHandle, ChildMeshIndex, MovingEntity);
		AITEST_TRUE("Setup: the moving entity is expected to have a child instance", ChildInstance.IsValid());
		const int32 FirstSocket = GetChildSocketIndex(FirstHandle, ChildMeshIndex, FirstAnchor);
		const int32 SecondSocket = GetChildSocketIndex(SecondHandle, ChildMeshIndex, SecondAnchor);
		AITEST_TRUE("Setup: each parent is expected to get its own socket"
			, FirstSocket != INDEX_NONE && SecondSocket != INDEX_NONE && FirstSocket != SecondSocket);
		AITEST_EQUAL("Setup: the moving entity is expected to attach to the first parent"
			, GetChildSocketIndex(FirstHandle, ChildMeshIndex, MovingEntity), FirstSocket);

		const FPlacement SecondFrame[] = { { SecondHandle, MovingEntity }, { FirstHandle, FirstAnchor }, { SecondHandle, SecondAnchor } };
		AITEST_TRUE("The second frame is expected to place every entity", RunFrame(SecondFrame));
		AITEST_FALSE("The first parent instance is expected to be removed", FindInstanceId(FirstHandle, ParentMeshIndex, MovingEntity).IsValid());
		AITEST_TRUE("The second parent instance is expected to be added", FindInstanceId(SecondHandle, ParentMeshIndex, MovingEntity).IsValid());
		AITEST_TRUE("The child instance is expected to survive the parent change"
			, FindInstanceId(SecondHandle, ChildMeshIndex, MovingEntity) == ChildInstance);
		AITEST_EQUAL("The surviving child instance is expected to re-attach to the second parent"
			, GetChildSocketIndex(SecondHandle, ChildMeshIndex, MovingEntity), SecondSocket);
		AITEST_EQUAL("An entity whose parent stayed is expected to keep its socket"
			, GetChildSocketIndex(FirstHandle, ChildMeshIndex, FirstAnchor), FirstSocket);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FAttachmentParentAddRequeuesChildTest
	, "System.Mass.Representation.Attachment.ParentAddRequeuesChild", WorldTestFlags);


/**
 * The shared mesh is the child's parent in one desc and an unrelated mesh in another, at a different index. Adding a bystander's
 * instance of it must leave the bystander's child on the bystander's own parent.
 */
struct FAttachmentParentAddKeepsBystanderChildTest : FRepresentationAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const int32 ParentMeshIndex = 1;
		const int32 ChildMeshIndex = 2;
		USkeletalMesh* const ChildMesh = NewAutoDestroyObject<USkeletalMesh>();
		USkeletalMesh* const SharedMesh = MakeTransientMeshWithBone(AttachBoneName);
		USkeletalMesh* const BystanderParentMesh = MakeTransientMeshWithBone(AttachBoneName);

		// SharedMesh is the child's parent in the first desc, and the first entry of the bystander's target desc.
		USkinnedAsset* const SharedParentMeshes[] = { MakeTransientMeshWithBone(AttachBoneName), SharedMesh };
		USkinnedAsset* const BystanderStartMeshes[] = { MakeTransientMeshWithBone(AttachBoneName), BystanderParentMesh };
		USkinnedAsset* const BystanderTargetMeshes[] = { SharedMesh, BystanderParentMesh };
		const FSkinnedMeshInstanceVisualizationDescHandle SharedParentHandle = RegisterDesc(SharedParentMeshes, ChildMesh, ParentMeshIndex);
		const FSkinnedMeshInstanceVisualizationDescHandle StartHandle = RegisterDesc(BystanderStartMeshes, ChildMesh, ParentMeshIndex);
		const FSkinnedMeshInstanceVisualizationDescHandle TargetHandle = RegisterDesc(BystanderTargetMeshes, ChildMesh, ParentMeshIndex);
		AITEST_TRUE("Setup: every desc is expected to register", SharedParentHandle.IsValid() && StartHandle.IsValid() && TargetHandle.IsValid());

		const FMassEntityHandle Bystander = CreateTestEntity();
		const FMassEntityHandle SharedParentAnchor = CreateTestEntity();
		const FMassEntityHandle BystanderParentAnchor = CreateTestEntity();

		const FPlacement FirstFrame[] =
		{
			{ StartHandle, Bystander },
			{ SharedParentHandle, SharedParentAnchor },
			{ StartHandle, BystanderParentAnchor }
		};
		AITEST_TRUE("Setup: the first frame is expected to place every entity", RunFrame(FirstFrame));
		AITEST_TRUE("Setup: every desc is expected to share the child component"
			, FindDescMeshSharedData(SharedParentHandle, ChildMeshIndex) == FindDescMeshSharedData(StartHandle, ChildMeshIndex)
			&& FindDescMeshSharedData(StartHandle, ChildMeshIndex) == FindDescMeshSharedData(TargetHandle, ChildMeshIndex));
		const int32 SharedMeshTargetIndex = 0;
		AITEST_TRUE("Setup: the shared mesh is expected to have one component at different indices"
			, FindDescMeshSharedData(SharedParentHandle, ParentMeshIndex) == FindDescMeshSharedData(TargetHandle, SharedMeshTargetIndex));
		AITEST_TRUE("Setup: the bystander's parent is expected to have one component across its descs"
			, FindDescMeshSharedData(StartHandle, ParentMeshIndex) == FindDescMeshSharedData(TargetHandle, ParentMeshIndex));
		const FPrimitiveInstanceId ChildInstance = FindInstanceId(StartHandle, ChildMeshIndex, Bystander);
		AITEST_TRUE("Setup: the bystander is expected to have a child instance", ChildInstance.IsValid());
		const int32 SharedParentSocket = GetChildSocketIndex(SharedParentHandle, ChildMeshIndex, SharedParentAnchor);
		const int32 BystanderParentSocket = GetChildSocketIndex(StartHandle, ChildMeshIndex, BystanderParentAnchor);
		AITEST_TRUE("Setup: each parent is expected to get its own socket"
			, SharedParentSocket != INDEX_NONE && BystanderParentSocket != INDEX_NONE && SharedParentSocket != BystanderParentSocket);
		AITEST_EQUAL("Setup: the bystander's child is expected to follow its own parent"
			, GetChildSocketIndex(StartHandle, ChildMeshIndex, Bystander), BystanderParentSocket);

		const FPlacement SecondFrame[] =
		{
			{ TargetHandle, Bystander },
			{ SharedParentHandle, SharedParentAnchor },
			{ StartHandle, BystanderParentAnchor }
		};
		AITEST_TRUE("The second frame is expected to place every entity", RunFrame(SecondFrame));
		AITEST_TRUE("The bystander's instance of the shared mesh is expected to be added"
			, FindInstanceId(TargetHandle, SharedMeshTargetIndex, Bystander).IsValid());
		AITEST_TRUE("The bystander's child instance is expected to survive the desc change"
			, FindInstanceId(TargetHandle, ChildMeshIndex, Bystander) == ChildInstance);
		AITEST_EQUAL("The bystander's child is expected to stay on its own parent"
			, GetChildSocketIndex(TargetHandle, ChildMeshIndex, Bystander), BystanderParentSocket);
		AITEST_EQUAL("The anchor on the shared parent is expected to keep its socket"
			, GetChildSocketIndex(SharedParentHandle, ChildMeshIndex, SharedParentAnchor), SharedParentSocket);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FAttachmentParentAddKeepsBystanderChildTest
	, "System.Mass.Representation.Attachment.ParentAddKeepsBystanderChild", WorldTestFlags);


struct FAttachmentParentRemovalDetachesChildTest : FRepresentationAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const int32 ParentMeshIndex = 0;
		const int32 ChildMeshIndex = 1;
		const FSkinnedMeshInstanceVisualizationDescHandle Handle = RegisterNarrowParentDesc();
		AITEST_TRUE("Setup: the desc is expected to register", Handle.IsValid());
		const FMassEntityHandle Entity = CreateTestEntity();

		const FPlacement ShownFrame[] = { { Handle, Entity } };
		AITEST_TRUE("Setup: the first frame is expected to place the entity", RunFrame(ShownFrame));
		const FPrimitiveInstanceId ChildInstance = FindInstanceId(Handle, ChildMeshIndex, Entity);
		const int32 Socket = GetChildSocketIndex(Handle, ChildMeshIndex, Entity);
		AITEST_TRUE("Setup: the child is expected to attach to its parent", ChildInstance.IsValid() && Socket != INDEX_NONE);

		const FPlacement ChildOnlyFrame[] = { { Handle, Entity, ChildOnlyLODSignificance } };
		AITEST_TRUE("The child-only frame is expected to place the entity", RunFrame(ChildOnlyFrame));
		AITEST_FALSE("The parent instance is expected to be removed", FindInstanceId(Handle, ParentMeshIndex, Entity).IsValid());
		AITEST_TRUE("The child instance is expected to survive", FindInstanceId(Handle, ChildMeshIndex, Entity) == ChildInstance);
		AITEST_EQUAL("Removing the parent instance is expected to detach the child", GetChildSocketIndex(Handle, ChildMeshIndex, Entity), INDEX_NONE);

		AITEST_TRUE("A second child-only frame is expected to run", RunFrame(ChildOnlyFrame));
		AITEST_EQUAL("A child with no parent instance is expected to stay detached", GetChildSocketIndex(Handle, ChildMeshIndex, Entity), INDEX_NONE);

		AITEST_TRUE("The frame that brings the parent back is expected to run", RunFrame(ShownFrame));
		AITEST_TRUE("The parent instance is expected to return", FindInstanceId(Handle, ParentMeshIndex, Entity).IsValid());
		AITEST_EQUAL("The child is expected to attach again once its parent returns", GetChildSocketIndex(Handle, ChildMeshIndex, Entity), Socket);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FAttachmentParentRemovalDetachesChildTest
	, "System.Mass.Representation.Attachment.ParentRemovalDetachesChild", WorldTestFlags);


/** A parent instance id freed by one entity and reused by another must leave the first entity's child detached. */
struct FAttachmentReusedParentIdLeavesChildDetachedTest : FRepresentationAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const int32 ParentMeshIndex = 0;
		const int32 ChildMeshIndex = 1;
		const FSkinnedMeshInstanceVisualizationDescHandle Handle = RegisterNarrowParentDesc();
		AITEST_TRUE("Setup: the desc is expected to register", Handle.IsValid());
		const FMassEntityHandle Leaving = CreateTestEntity();
		const FMassEntityHandle Arriving = CreateTestEntity();

		const FPlacement FirstFrame[] = { { Handle, Leaving } };
		AITEST_TRUE("Setup: the first frame is expected to place the entity", RunFrame(FirstFrame));
		const FPrimitiveInstanceId FreedParentId = FindInstanceId(Handle, ParentMeshIndex, Leaving);
		AITEST_TRUE("Setup: the leaving entity is expected to attach", GetChildSocketIndex(Handle, ChildMeshIndex, Leaving) != INDEX_NONE);

		const FPlacement SecondFrame[] = { { Handle, Leaving, ChildOnlyLODSignificance }, { Handle, Arriving } };
		AITEST_TRUE("The second frame is expected to place both entities", RunFrame(SecondFrame));
		AITEST_TRUE("Setup: the arriving parent instance is expected to reuse the freed id"
			, FindInstanceId(Handle, ParentMeshIndex, Arriving) == FreedParentId);
		AITEST_EQUAL("The leaving entity's child is expected to stay detached", GetChildSocketIndex(Handle, ChildMeshIndex, Leaving), INDEX_NONE);
		AITEST_TRUE("The arriving entity's child is expected to attach", GetChildSocketIndex(Handle, ChildMeshIndex, Arriving) != INDEX_NONE);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FAttachmentReusedParentIdLeavesChildDetachedTest
	, "System.Mass.Representation.Attachment.ReusedParentIdLeavesChildDetached", WorldTestFlags);


struct FAttachmentChildWithoutSocketDrainsQueueTest : FRepresentationAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		constexpr int32 ExpectedOnce = 1;
		GetTestRunner().AddExpectedErrorPlain(TEXT("never attaches"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		const int32 ParentMeshIndex = 0;
		const int32 ChildMeshIndex = 1;
		FSkinnedMeshInstanceVisualizationDesc Desc;
		Desc.Meshes.AddDefaulted_GetRef().Asset = MakeTransientMeshWithBone(AttachBoneName);
		FMassSkinnedMeshInstanceVisualizationMeshDesc& ChildDesc = Desc.Meshes.AddDefaulted_GetRef();
		ChildDesc.Asset = NewAutoDestroyObject<USkeletalMesh>();
		ChildDesc.AttachParentMeshIndex = ParentMeshIndex;
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		const FSkinnedMeshInstanceVisualizationDescHandle Handle = RepresentationSubsystem.FindOrAddSkinnedMeshVisualizationDesc(Desc);
		AITEST_TRUE("Setup: the desc is expected to register", Handle.IsValid());
		const FMassEntityHandle Entity = CreateTestEntity();

		const FPlacement ShownFrame[] = { { Handle, Entity } };
		AITEST_TRUE("The first frame is expected to place the entity", RunFrame(ShownFrame));
		AITEST_TRUE("The second frame is expected to place the entity", RunFrame(ShownFrame));
		const FMassInstancedSkinnedMeshComponentSharedData* const ChildSharedData = FindDescMeshSharedData(Handle, ChildMeshIndex);
		AITEST_NOT_NULL("The child mesh is expected to have shared data", ChildSharedData);
		AITEST_TRUE("A child without a socket is expected to leave nothing queued for attachment"
			, ChildSharedData->GetEntitiesRequiringAttachmentUpdate().IsEmpty());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FAttachmentChildWithoutSocketDrainsQueueTest
	, "System.Mass.Representation.Attachment.ChildWithoutSocketDrainsQueue", WorldTestFlags);


/** A parent component shared by two descs, which must drop the key of a child freed with one desc and keep the other desc's child. */
struct FAttachmentRemovedDescPrunesChildKeysTest : FRepresentationAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const int32 ParentMeshIndex = 0;
		const int32 ChildMeshIndex = 1;
		USkinnedAsset* const SharedParentMeshes[] = { MakeTransientMeshWithBone(AttachBoneName) };
		const FSkinnedMeshInstanceVisualizationDescHandle RemovedHandle =
			RegisterDesc(SharedParentMeshes, NewAutoDestroyObject<USkeletalMesh>(), ParentMeshIndex);
		const FSkinnedMeshInstanceVisualizationDescHandle KeptHandle =
			RegisterDesc(SharedParentMeshes, NewAutoDestroyObject<USkeletalMesh>(), ParentMeshIndex);
		AITEST_TRUE("Setup: both descs are expected to register", RemovedHandle.IsValid() && KeptHandle.IsValid() && RemovedHandle != KeptHandle);
		AITEST_TRUE("Setup: a frame is expected to run", RunFrame({}));

		const FMassInstancedSkinnedMeshComponentSharedData* KeptParentSharedData = FindDescMeshSharedData(KeptHandle, ParentMeshIndex);
		const FMassInstancedSkinnedMeshComponentSharedData* const KeptChildSharedData = FindDescMeshSharedData(KeptHandle, ChildMeshIndex);
		AITEST_NOT_NULL("Setup: the kept parent is expected to have shared data", KeptParentSharedData);
		AITEST_NOT_NULL("Setup: the kept child is expected to have shared data", KeptChildSharedData);
		AITEST_TRUE("Setup: both descs are expected to share the parent component"
			, KeptParentSharedData == FindDescMeshSharedData(RemovedHandle, ParentMeshIndex));
		AITEST_EQUAL("Setup: the shared parent is expected to list both children", KeptParentSharedData->GetAttachmentChildKeys().Num(), 2);
		const FInstancedSkinnedMeshComponentSharedDataKey KeptChildKey(KeptChildSharedData->GetInstancedSkinnedMeshComponent());

		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(RemovedHandle);
		KeptParentSharedData = FindDescMeshSharedData(KeptHandle, ParentMeshIndex);
		AITEST_NOT_NULL("The kept parent is expected to keep its shared data", KeptParentSharedData);
		AITEST_EQUAL("The kept parent is expected to drop the removed child's key", KeptParentSharedData->GetAttachmentChildKeys().Num(), 1);
		AITEST_TRUE("The kept parent is expected to keep the kept child's key", KeptParentSharedData->GetAttachmentChildKeys()[0] == KeptChildKey);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FAttachmentRemovedDescPrunesChildKeysTest
	, "System.Mass.Representation.Attachment.RemovedDescPrunesChildKeys", WorldTestFlags);


/** Pins on one desc, used by the pin tests. */
struct FRepresentationPinTestBase : FRepresentationAttachmentTestBase
{
protected:
	static constexpr int32 ParentMeshIndex = 0;

	FSkinnedMeshInstanceVisualizationDescHandle RegisterPinTestDesc()
	{
		USkinnedAsset* const ParentMeshes[] = { MakeTransientMeshWithBone(AttachBoneName) };
		return RegisterDesc(ParentMeshes, NewAutoDestroyObject<USkeletalMesh>(), ParentMeshIndex);
	}

	bool IsDescAlive(const FSkinnedMeshInstanceVisualizationDescHandle Handle) const
	{
		return FindDescMeshSharedData(Handle, ParentMeshIndex) != nullptr;
	}
};


struct FRepresentationPinnedDescOutlivesRemovalTest : FRepresentationPinTestBase
{
	virtual bool InstantTest() override
	{
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		const FSkinnedMeshInstanceVisualizationDescHandle Handle = RegisterPinTestDesc();
		AITEST_TRUE("Setup: the desc is expected to register", Handle.IsValid() && IsDescAlive(Handle));

		RepresentationSubsystem.PinSkinnedMeshVisualizationDesc(Handle);
		RepresentationSubsystem.PinSkinnedMeshVisualizationDesc(Handle);
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(Handle);
		AITEST_TRUE("A pinned desc is expected to survive removal", IsDescAlive(Handle));

		RepresentationSubsystem.UnpinSkinnedMeshVisualizationDesc(Handle);
		AITEST_TRUE("A desc with a pin left is expected to stay", IsDescAlive(Handle));

		RepresentationSubsystem.UnpinSkinnedMeshVisualizationDesc(Handle);
		AITEST_FALSE("The last unpin of a removed desc is expected to free it", IsDescAlive(Handle));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationPinnedDescOutlivesRemovalTest
	, "System.Mass.Representation.Desc.PinnedDescOutlivesRemoval", WorldTestFlags);


struct FRepresentationUnpinnedDescRemovedAtOnceTest : FRepresentationPinTestBase
{
	virtual bool InstantTest() override
	{
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		const FSkinnedMeshInstanceVisualizationDescHandle Handle = RegisterPinTestDesc();
		AITEST_TRUE("Setup: the desc is expected to register", Handle.IsValid());

		RepresentationSubsystem.PinSkinnedMeshVisualizationDesc(Handle);
		RepresentationSubsystem.UnpinSkinnedMeshVisualizationDesc(Handle);
		AITEST_TRUE("An unpin without a removal is expected to leave the desc", IsDescAlive(Handle));

		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(Handle);
		AITEST_FALSE("An unpinned desc is expected to be removed at once", IsDescAlive(Handle));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationUnpinnedDescRemovedAtOnceTest
	, "System.Mass.Representation.Desc.UnpinnedDescRemovedAtOnce", WorldTestFlags);


struct FRepresentationRegistrationCancelsPendingRemovalTest : FRepresentationPinTestBase
{
	virtual bool InstantTest() override
	{
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		const int32 ChildIndex = 1;
		USkinnedAsset* const ParentMeshes[] = { MakeTransientMeshWithBone(AttachBoneName) };
		USkinnedAsset* const ChildMesh = NewAutoDestroyObject<USkeletalMesh>();
		const FSkinnedMeshInstanceVisualizationDescHandle Handle = RegisterDesc(ParentMeshes, ChildMesh, ParentMeshIndex);
		AITEST_TRUE("Setup: the desc is expected to register", Handle.IsValid());

		RepresentationSubsystem.PinSkinnedMeshVisualizationDesc(Handle);
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(Handle);
		AITEST_TRUE("Setup: the equal desc is expected to find the pinned one"
			, RegisterDesc(ParentMeshes, ChildMesh, ParentMeshIndex) == Handle);

		RepresentationSubsystem.UnpinSkinnedMeshVisualizationDesc(Handle);
		AITEST_TRUE("A desc registered again while pending is expected to survive the last unpin", IsDescAlive(Handle));
		AITEST_NOT_NULL("Its attached child mesh is expected to stay too", FindDescMeshSharedData(Handle, ChildIndex));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationRegistrationCancelsPendingRemovalTest
	, "System.Mass.Representation.Desc.RegistrationCancelsPendingRemoval", WorldTestFlags);


/** A desc registered while components cannot be built gets them on a later lookup that can build them. */
struct FRepresentationLookupBuildsUnbuiltDescTest : FRepresentationAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const int32 ParentMeshIndex = 0;
		USkinnedAsset* const ParentMeshes[] = { MakeTransientMeshWithBone(AttachBoneName) };
		USkinnedAsset* const ChildMesh = NewAutoDestroyObject<USkeletalMesh>();
		FSkinnedMeshInstanceVisualizationDescHandle UnbuiltHandle;
		{
			const bool bConstructOnRegistration = false;
			const FScopedCVar<bool> NoConstruction(TEXT("mass.representation.ISKM.ConstructComponentsOnRegistration"), bConstructOnRegistration);
			UnbuiltHandle = RegisterDesc(ParentMeshes, ChildMesh, ParentMeshIndex);
		}
		AITEST_TRUE("Setup: the desc is expected to register", UnbuiltHandle.IsValid());
		AITEST_NULL("Setup: the desc is expected to wait for its components", FindDescMeshSharedData(UnbuiltHandle, ParentMeshIndex));

		const FSkinnedMeshInstanceVisualizationDescHandle LookedUpHandle = RegisterDesc(ParentMeshes, ChildMesh, ParentMeshIndex);
		AITEST_TRUE("The lookup is expected to return the same desc", LookedUpHandle == UnbuiltHandle);
		AITEST_NOT_NULL("The lookup is expected to build the desc's components", FindDescMeshSharedData(LookedUpHandle, ParentMeshIndex));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationLookupBuildsUnbuiltDescTest
	, "System.Mass.Representation.Desc.LookupBuildsUnbuiltDesc", WorldTestFlags);


/** Descs with distinct parents that share their child component, as mesh entries with the same GetTypeHash do. The first desc builds it. */
struct FRepresentationSharedComponentTestBase : FRepresentationAttachmentTestBase
{
protected:
	static constexpr int32 ParentMeshIndex = 0;
	static constexpr int32 ChildMeshIndex = 1;

	USkinnedAsset* SharedChildMesh = nullptr;

	FSkinnedMeshInstanceVisualizationDescHandle RegisterSharingDesc()
	{
		if (SharedChildMesh == nullptr)
		{
			SharedChildMesh = NewAutoDestroyObject<USkeletalMesh>();
		}
		USkinnedAsset* const ParentMeshes[] = { MakeTransientMeshWithBone(AttachBoneName) };
		return RegisterDesc(ParentMeshes, SharedChildMesh, ParentMeshIndex);
	}

	const FMassInstancedSkinnedMeshComponentSharedData* FindComponentSharedData(const UInstancedSkinnedMeshComponent* Component) const
	{
		const UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		return VisualizationComponent ? VisualizationComponent->GetSharedDataForInstancedSkinnedMeshComponent(Component) : nullptr;
	}
};


struct FRepresentationFreeKeepsComponentSharedWithLiveDescTest : FRepresentationSharedComponentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle FreedHandle = RegisterSharingDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle KeptHandle = RegisterSharingDesc();
		AITEST_TRUE("Setup: both descs are expected to register", FreedHandle.IsValid() && KeptHandle.IsValid() && FreedHandle != KeptHandle);

		const FMassEntityHandle KeptEntity = CreateTestEntity();
		const FPlacement Frame[] = { { KeptHandle, KeptEntity } };
		AITEST_TRUE("Setup: the first frame is expected to place the kept entity", RunFrame(Frame));
		FMassInstancedSkinnedMeshComponentSharedData* const SharedChild = FindDescMeshSharedData(KeptHandle, ChildMeshIndex);
		AITEST_NOT_NULL("Setup: the kept child is expected to have shared data", SharedChild);
		AITEST_TRUE("Setup: both descs are expected to share the child component"
			, SharedChild == FindDescMeshSharedData(FreedHandle, ChildMeshIndex));
		const UInstancedSkinnedMeshComponent* const ChildComponent = SharedChild->GetInstancedSkinnedMeshComponent();
		AITEST_NOT_NULL("Setup: the shared child is expected to have a component", ChildComponent);
		const FInstancedSkinnedMeshComponentSharedDataKey SharedChildKey(ChildComponent);
		const FMassInstancedSkinnedMeshComponentSharedData* KeptParent = FindDescMeshSharedData(KeptHandle, ParentMeshIndex);
		AITEST_NOT_NULL("Setup: the kept parent is expected to have shared data", KeptParent);
		AITEST_TRUE("Setup: the kept parent is expected to list the shared child", KeptParent->GetAttachmentChildKeys().Contains(SharedChildKey));
		const FPrimitiveInstanceId ChildInstance = FindInstanceId(KeptHandle, ChildMeshIndex, KeptEntity);
		AITEST_TRUE("Setup: the kept entity is expected to have a child instance", ChildInstance.IsValid());
		const int32 InstanceCount = ChildComponent->GetInstanceCount();
		const int32 StandInTrackId = 7;
		bool bAlreadyPresent = false;
		SharedChild->GetMutableEntityToTrackMap().FindOrAddId(KeptEntity, StandInTrackId, bAlreadyPresent);
		AITEST_FALSE("Setup: the kept entity is expected to hold no track yet", bAlreadyPresent);

		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(FreedHandle);
		const FMassInstancedSkinnedMeshComponentSharedData* const KeptChild = FindDescMeshSharedData(KeptHandle, ChildMeshIndex);
		AITEST_NOT_NULL("The kept desc is expected to keep the shared child's data", KeptChild);
		AITEST_TRUE("The kept desc is expected to keep the same child component"
			, KeptChild->GetInstancedSkinnedMeshComponent() == ChildComponent);
		AITEST_TRUE("The visualization component is expected to keep tracking the child component"
			, FindComponentSharedData(ChildComponent) == KeptChild);
		AITEST_EQUAL("The child component is expected to keep its instances", ChildComponent->GetInstanceCount(), InstanceCount);
		AITEST_TRUE("The kept entity is expected to keep its child instance"
			, FindInstanceId(KeptHandle, ChildMeshIndex, KeptEntity) == ChildInstance);
		KeptParent = FindDescMeshSharedData(KeptHandle, ParentMeshIndex);
		AITEST_NOT_NULL("The kept parent is expected to keep its shared data", KeptParent);
		AITEST_TRUE("The kept parent is expected to keep listing the shared child", KeptParent->GetAttachmentChildKeys().Contains(SharedChildKey));
		const int32* const KeptTrackId = KeptChild->GetEntityToTrackMap().Find(KeptEntity);
		AITEST_TRUE("The kept entity is expected to keep its track", KeptTrackId != nullptr && *KeptTrackId == StandInTrackId);
		// No transform provider allocated the stand-in id, so it must not reach DeallocateTrack.
		FindDescMeshSharedData(KeptHandle, ChildMeshIndex)->GetMutableEntityToTrackMap().Remove(KeptEntity);

		AITEST_TRUE("A later frame is expected to place the kept entity", RunFrame(Frame));
		AITEST_TRUE("The child instance is expected to survive a later frame"
			, FindInstanceId(KeptHandle, ChildMeshIndex, KeptEntity) == ChildInstance);
		AITEST_EQUAL("The child component is expected to keep its instance count", ChildComponent->GetInstanceCount(), InstanceCount);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationFreeKeepsComponentSharedWithLiveDescTest
	, "System.Mass.Representation.Desc.FreeKeepsComponentSharedWithLiveDesc", WorldTestFlags);


struct FRepresentationFreeingAllSharingDescsDropsSharedDataTest : FRepresentationSharedComponentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = RegisterSharingDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle SecondHandle = RegisterSharingDesc();
		AITEST_TRUE("Setup: both descs are expected to register"
			, FirstHandle.IsValid() && SecondHandle.IsValid() && FirstHandle != SecondHandle);
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedChild = FindDescMeshSharedData(SecondHandle, ChildMeshIndex);
		AITEST_NOT_NULL("Setup: the shared child is expected to have shared data", SharedChild);
		AITEST_TRUE("Setup: both descs are expected to share the child component"
			, SharedChild == FindDescMeshSharedData(FirstHandle, ChildMeshIndex));
		const UInstancedSkinnedMeshComponent* const ChildComponent = SharedChild->GetInstancedSkinnedMeshComponent();

		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(FirstHandle);
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(SecondHandle);
		AITEST_NULL("Freeing the last desc that uses the child component is expected to drop its shared data"
			, FindComponentSharedData(ChildComponent));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationFreeingAllSharingDescsDropsSharedDataTest
	, "System.Mass.Representation.Desc.FreeingAllSharingDescsDropsSharedData", WorldTestFlags);


/** Frees the desc that did not build the shared component first, so the building desc is its last user. */
struct FRepresentationFreeingLaterDescFirstKeepsComponentTest : FRepresentationSharedComponentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle BuildingHandle = RegisterSharingDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle LaterHandle = RegisterSharingDesc();
		AITEST_TRUE("Setup: both descs are expected to register"
			, BuildingHandle.IsValid() && LaterHandle.IsValid() && BuildingHandle != LaterHandle);
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedChild = FindDescMeshSharedData(BuildingHandle, ChildMeshIndex);
		AITEST_NOT_NULL("Setup: the shared child is expected to have shared data", SharedChild);
		AITEST_TRUE("Setup: both descs are expected to share the child component"
			, SharedChild == FindDescMeshSharedData(LaterHandle, ChildMeshIndex));
		const UInstancedSkinnedMeshComponent* const ChildComponent = SharedChild->GetInstancedSkinnedMeshComponent();

		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(LaterHandle);
		const FMassInstancedSkinnedMeshComponentSharedData* const BuildingChild = FindDescMeshSharedData(BuildingHandle, ChildMeshIndex);
		AITEST_NOT_NULL("The building desc is expected to keep the shared child's data", BuildingChild);
		AITEST_TRUE("The building desc is expected to keep the same child component"
			, BuildingChild->GetInstancedSkinnedMeshComponent() == ChildComponent);

		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(BuildingHandle);
		AITEST_NULL("Freeing the building desc last is expected to drop the child's shared data", FindComponentSharedData(ChildComponent));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationFreeingLaterDescFirstKeepsComponentTest
	, "System.Mass.Representation.Desc.FreeingLaterDescFirstKeepsComponent", WorldTestFlags);


/** A desc whose meshes all use one LOD significance builds no significance ranges, and still releases the component it shares. */
struct FRepresentationDescWithoutLODRangesReleasesSharedComponentTest : FRepresentationSharedComponentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle RangedHandle = RegisterSharingDesc();
		AITEST_TRUE("Setup: the ranged desc is expected to register", RangedHandle.IsValid());
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedChild = FindDescMeshSharedData(RangedHandle, ChildMeshIndex);
		AITEST_NOT_NULL("Setup: the shared child is expected to have shared data", SharedChild);
		const UInstancedSkinnedMeshComponent* const ChildComponent = SharedChild->GetInstancedSkinnedMeshComponent();

		const float SingleLODSignificance = static_cast<float>(EMassLOD::High);
		FSkinnedMeshInstanceVisualizationDesc Desc;
		FMassSkinnedMeshInstanceVisualizationMeshDesc& ParentDesc = Desc.Meshes.AddDefaulted_GetRef();
		ParentDesc.Asset = MakeTransientMeshWithBone(AttachBoneName);
		FMassSkinnedMeshInstanceVisualizationMeshDesc& ChildDesc = Desc.Meshes.AddDefaulted_GetRef();
		ChildDesc.Asset = SharedChildMesh;
		ChildDesc.AttachParentMeshIndex = ParentMeshIndex;
		ChildDesc.AttachSocketName = AttachBoneName;
		for (FMassSkinnedMeshInstanceVisualizationMeshDesc& MeshDesc : Desc.Meshes)
		{
			MeshDesc.MinLODSignificance = SingleLODSignificance;
			MeshDesc.MaxLODSignificance = SingleLODSignificance;
		}
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		const FSkinnedMeshInstanceVisualizationDescHandle RangelessHandle = RepresentationSubsystem.FindOrAddSkinnedMeshVisualizationDesc(Desc);
		AITEST_TRUE("Setup: the rangeless desc is expected to register", RangelessHandle.IsValid() && RangelessHandle != RangedHandle);
		AITEST_EQUAL("Setup: the rangeless desc is expected to have no LOD significance ranges"
			, RepresentationSubsystem.GetMutableInstancedSkinnedMeshInfos()[RangelessHandle.ToIndex()].GetLODSignificanceRangesNum(), 0);

		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(RangedHandle);
		AITEST_NOT_NULL("The rangeless desc is expected to keep the shared child's data after the ranged desc is freed"
			, FindComponentSharedData(ChildComponent));

		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(RangelessHandle);
		AITEST_NULL("Freeing the rangeless desc last is expected to drop the child's shared data", FindComponentSharedData(ChildComponent));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationDescWithoutLODRangesReleasesSharedComponentTest
	, "System.Mass.Representation.Desc.DescWithoutLODRangesReleasesSharedComponent", WorldTestFlags);


/** A desc registered after a pinned desc's removal shares its component, and the last unpin frees the pinned desc. */
struct FRepresentationLastUnpinKeepsComponentOfLaterDescTest : FRepresentationSharedComponentTestBase
{
	virtual bool InstantTest() override
	{
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		const FSkinnedMeshInstanceVisualizationDescHandle PinnedHandle = RegisterSharingDesc();
		AITEST_TRUE("Setup: the pinned desc is expected to register", PinnedHandle.IsValid());
		RepresentationSubsystem.PinSkinnedMeshVisualizationDesc(PinnedHandle);
		RepresentationSubsystem.RemoveSkinnedMeshVisualizationDesc(PinnedHandle);

		const FSkinnedMeshInstanceVisualizationDescHandle LaterHandle = RegisterSharingDesc();
		AITEST_TRUE("Setup: the later desc is expected to register", LaterHandle.IsValid() && LaterHandle != PinnedHandle);
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedChild = FindDescMeshSharedData(LaterHandle, ChildMeshIndex);
		AITEST_NOT_NULL("Setup: the later child is expected to have shared data", SharedChild);
		AITEST_TRUE("Setup: both descs are expected to share the child component"
			, SharedChild == FindDescMeshSharedData(PinnedHandle, ChildMeshIndex));
		const UInstancedSkinnedMeshComponent* const ChildComponent = SharedChild->GetInstancedSkinnedMeshComponent();

		RepresentationSubsystem.UnpinSkinnedMeshVisualizationDesc(PinnedHandle);
		AITEST_NULL("Setup: the last unpin is expected to free the pinned desc", FindDescMeshSharedData(PinnedHandle, ParentMeshIndex));
		const FMassInstancedSkinnedMeshComponentSharedData* const LaterChild = FindDescMeshSharedData(LaterHandle, ChildMeshIndex);
		AITEST_NOT_NULL("The later desc is expected to keep the shared child's data", LaterChild);
		AITEST_TRUE("The later desc is expected to keep the same child component"
			, LaterChild->GetInstancedSkinnedMeshComponent() == ChildComponent);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FRepresentationLastUnpinKeepsComponentOfLaterDescTest
	, "System.Mass.Representation.Desc.LastUnpinKeepsComponentOfLaterDesc", WorldTestFlags);


/** A body desc and a separate child desc joined per entity through UMassVisualizationComponent::SetEntityAttachment. */
struct FEntityAttachmentTestBase : FRepresentationAttachmentTestBase
{
protected:
	static constexpr int32 ParentMeshIndex = 0;
	static constexpr int32 ChildMeshIndex = 0;

	FSkinnedMeshInstanceVisualizationDescHandle RegisterParentDesc()
	{
		FSkinnedMeshInstanceVisualizationDesc Desc;
		Desc.Meshes.AddDefaulted_GetRef().Asset = MakeTransientMeshWithBone(AttachBoneName);
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		return RepresentationSubsystem.FindOrAddSkinnedMeshVisualizationDesc(Desc);
	}

	FSkinnedMeshInstanceVisualizationDescHandle RegisterChildDesc()
	{
		FSkinnedMeshInstanceVisualizationDesc Desc;
		FMassSkinnedMeshInstanceVisualizationMeshDesc& ChildDesc = Desc.Meshes.AddDefaulted_GetRef();
		ChildDesc.Asset = NewAutoDestroyObject<USkeletalMesh>();
		ChildDesc.AttachSocketName = AttachBoneName;
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		return RepresentationSubsystem.FindOrAddSkinnedMeshVisualizationDesc(Desc);
	}

	bool Attach(const FMassEntityHandle Entity, const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle
		, const FSkinnedMeshInstanceVisualizationDescHandle ParentHandle)
	{
		const int32 ParentMeshIndices[] = { ParentMeshIndex };
		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		return VisualizationComponent && VisualizationComponent->SetEntityAttachment(Entity, ChildHandle, ParentHandle, ParentMeshIndices);
	}

	int32 GetSocketIndex(const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle, const FMassEntityHandle Entity) const
	{
		return GetChildSocketIndex(ChildHandle, ChildMeshIndex, Entity);
	}
};


struct FEntityAttachmentAttachesAcrossDescsTest : FEntityAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle ParentHandle = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle = RegisterChildDesc();
		const FMassEntityHandle Entity = CreateTestEntity();
		AITEST_TRUE("Setup: both descs are expected to register", ParentHandle.IsValid() && ChildHandle.IsValid());
		AITEST_TRUE("The attachment is expected to be accepted", Attach(Entity, ChildHandle, ParentHandle));

		const FPlacement BothPlaced[] = { { ParentHandle, Entity }, { ChildHandle, Entity } };
		AITEST_TRUE("The frame is expected to place both instances", RunFrame(BothPlaced));
		AITEST_TRUE("The child instance is expected to attach in the frame it is added", GetSocketIndex(ChildHandle, Entity) != INDEX_NONE);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FEntityAttachmentAttachesAcrossDescsTest
	, "System.Mass.Representation.EntityAttachment.AttachesAcrossDescs", WorldTestFlags);


struct FEntityAttachmentRejectsBadRequestTest : FEntityAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle ParentHandle = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle = RegisterChildDesc();
		const FMassEntityHandle Entity = CreateTestEntity();
		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("Setup: the visualization component is expected to exist", VisualizationComponent);

		const int32 OutOfRangeParent[] = { ParentMeshIndex + 1 };
		const int32 TooManyParents[] = { ParentMeshIndex, ParentMeshIndex };
		AITEST_FALSE("A parent mesh index out of range is expected to be refused"
			, VisualizationComponent->SetEntityAttachment(Entity, ChildHandle, ParentHandle, OutOfRangeParent));
		AITEST_FALSE("A parent index count unlike the child's mesh count is expected to be refused"
			, VisualizationComponent->SetEntityAttachment(Entity, ChildHandle, ParentHandle, TooManyParents));
		AITEST_FALSE("An invalid parent desc is expected to be refused", Attach(Entity, ChildHandle, FSkinnedMeshInstanceVisualizationDescHandle()));
		AITEST_FALSE("A child mesh with no socket is expected to be refused", Attach(Entity, RegisterParentDesc(), ParentHandle));
		AITEST_FALSE("A mesh attached to itself is expected to be refused", Attach(Entity, ChildHandle, ChildHandle));

		// A child mesh can attach in its own desc or per entity, never both.
		FSkinnedMeshInstanceVisualizationDesc MixedDesc;
		FMassSkinnedMeshInstanceVisualizationMeshDesc& MixedParent = MixedDesc.Meshes.AddDefaulted_GetRef();
		MixedParent.Asset = MakeTransientMeshWithBone(AttachBoneName);
		MixedParent.AttachSocketName = AttachBoneName;
		FMassSkinnedMeshInstanceVisualizationMeshDesc& MixedChild = MixedDesc.Meshes.AddDefaulted_GetRef();
		MixedChild.Asset = NewAutoDestroyObject<USkeletalMesh>();
		MixedChild.AttachParentMeshIndex = 0;
		MixedChild.AttachSocketName = AttachBoneName;
		UMassRepresentationSubsystem& RepresentationSubsystem = *CharacterSubsystem;
		const FSkinnedMeshInstanceVisualizationDescHandle MixedHandle = RepresentationSubsystem.FindOrAddSkinnedMeshVisualizationDesc(MixedDesc);
		const int32 BothOnParent[] = { ParentMeshIndex, ParentMeshIndex };
		AITEST_TRUE("Setup: the mixed desc is expected to register", MixedHandle.IsValid());
		AITEST_FALSE("A child mesh with a parent in its own desc is expected to be refused"
			, VisualizationComponent->SetEntityAttachment(Entity, MixedHandle, ParentHandle, BothOnParent));

		const FPlacement BothPlaced[] = { { ParentHandle, Entity }, { ChildHandle, Entity } };
		AITEST_TRUE("The frame is expected to place both instances", RunFrame(BothPlaced));
		AITEST_EQUAL("A refused attachment is expected to leave the child unattached"
			, GetSocketIndex(ChildHandle, Entity), static_cast<int32>(INDEX_NONE));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FEntityAttachmentRejectsBadRequestTest
	, "System.Mass.Representation.EntityAttachment.RejectsBadRequest", WorldTestFlags);


struct FEntityAttachmentReattachesAfterParentReturnsTest : FEntityAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle ParentHandle = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle = RegisterChildDesc();
		const FMassEntityHandle Entity = CreateTestEntity();
		AITEST_TRUE("Setup: the attachment is expected to be accepted", Attach(Entity, ChildHandle, ParentHandle));
		const FPlacement BothPlaced[] = { { ParentHandle, Entity }, { ChildHandle, Entity } };
		const FPlacement ChildOnly[] = { { ChildHandle, Entity } };
		AITEST_TRUE("Setup: the first frame is expected to place both instances", RunFrame(BothPlaced));
		AITEST_TRUE("Setup: the child is expected to attach", GetSocketIndex(ChildHandle, Entity) != INDEX_NONE);

		AITEST_TRUE("The frame without the parent is expected to run", RunFrame(ChildOnly));
		AITEST_EQUAL("Removing the parent instance is expected to detach the child"
			, GetSocketIndex(ChildHandle, Entity), static_cast<int32>(INDEX_NONE));

		AITEST_TRUE("The frame with the parent back is expected to run", RunFrame(BothPlaced));
		AITEST_TRUE("The child is expected to attach again once the parent returns", GetSocketIndex(ChildHandle, Entity) != INDEX_NONE);

		AITEST_TRUE("The frame without either instance is expected to run", RunFrame({}));
		AITEST_TRUE("The frame placing both again is expected to run", RunFrame(BothPlaced));
		AITEST_TRUE("A child added again is expected to attach again", GetSocketIndex(ChildHandle, Entity) != INDEX_NONE);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FEntityAttachmentReattachesAfterParentReturnsTest
	, "System.Mass.Representation.EntityAttachment.ReattachesAfterParentReturns", WorldTestFlags);


struct FEntityAttachmentFollowsNewParentTest : FEntityAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle FirstParent = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle SecondParent = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle = RegisterChildDesc();
		AITEST_TRUE("Setup: the parents are expected to differ", FirstParent.IsValid() && SecondParent.IsValid() && FirstParent != SecondParent);
		const FMassEntityHandle Entity = CreateTestEntity();
		const FMassEntityHandle SecondAnchor = CreateTestEntity();
		AITEST_TRUE("Setup: the entity is expected to attach to the first parent", Attach(Entity, ChildHandle, FirstParent));
		AITEST_TRUE("Setup: the anchor is expected to attach to the second parent", Attach(SecondAnchor, ChildHandle, SecondParent));

		const FPlacement FirstFrame[] =
		{
			{ FirstParent, Entity },
			{ ChildHandle, Entity },
			{ SecondParent, SecondAnchor },
			{ ChildHandle, SecondAnchor }
		};
		AITEST_TRUE("Setup: the first frame is expected to place every instance", RunFrame(FirstFrame));
		const int32 FirstSocketIndex = GetSocketIndex(ChildHandle, Entity);
		const int32 SecondSocketIndex = GetSocketIndex(ChildHandle, SecondAnchor);
		AITEST_TRUE("Setup: both children are expected to attach to different parents"
			, FirstSocketIndex != INDEX_NONE && SecondSocketIndex != INDEX_NONE && FirstSocketIndex != SecondSocketIndex);

		AITEST_TRUE("The move to the second parent is expected to be accepted", Attach(Entity, ChildHandle, SecondParent));
		const FPlacement SecondFrame[] =
		{
			{ SecondParent, Entity },
			{ ChildHandle, Entity },
			{ SecondParent, SecondAnchor },
			{ ChildHandle, SecondAnchor }
		};
		AITEST_TRUE("The frame on the second parent is expected to run", RunFrame(SecondFrame));
		AITEST_EQUAL("The child is expected to follow the second parent", GetSocketIndex(ChildHandle, Entity), SecondSocketIndex);
		AITEST_EQUAL("The anchor is expected to stay on the second parent", GetSocketIndex(ChildHandle, SecondAnchor), SecondSocketIndex);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FEntityAttachmentFollowsNewParentTest
	, "System.Mass.Representation.EntityAttachment.FollowsNewParent", WorldTestFlags);


struct FEntityAttachmentClearDetachesTest : FEntityAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle ParentHandle = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle = RegisterChildDesc();
		const FMassEntityHandle Entity = CreateTestEntity();
		AITEST_TRUE("Setup: the attachment is expected to be accepted", Attach(Entity, ChildHandle, ParentHandle));
		const FPlacement BothPlaced[] = { { ParentHandle, Entity }, { ChildHandle, Entity } };
		AITEST_TRUE("Setup: the first frame is expected to place both instances", RunFrame(BothPlaced));
		AITEST_TRUE("Setup: the child is expected to attach", GetSocketIndex(ChildHandle, Entity) != INDEX_NONE);

		CharacterSubsystem->GetVisualizationComponent()->ClearEntityAttachment(Entity, ChildHandle);
		AITEST_EQUAL("Clearing is expected to detach the child at once", GetSocketIndex(ChildHandle, Entity), static_cast<int32>(INDEX_NONE));
		AITEST_TRUE("The next frame is expected to run", RunFrame(BothPlaced));
		AITEST_EQUAL("A cleared child is expected to stay detached", GetSocketIndex(ChildHandle, Entity), static_cast<int32>(INDEX_NONE));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FEntityAttachmentClearDetachesTest
	, "System.Mass.Representation.EntityAttachment.ClearDetaches", WorldTestFlags);


/** A body and its attachment removed in the same frame leave nothing queued, and both attach again when they return. */
struct FEntityAttachmentCulledTogetherReattachTest : FEntityAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle ParentHandle = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle = RegisterChildDesc();
		const FMassEntityHandle Entity = CreateTestEntity();
		AITEST_TRUE("Setup: the attachment is expected to be accepted", Attach(Entity, ChildHandle, ParentHandle));
		const FPlacement BothPlaced[] = { { ParentHandle, Entity }, { ChildHandle, Entity } };
		AITEST_TRUE("Setup: the first frame is expected to place both instances", RunFrame(BothPlaced));
		AITEST_TRUE("Setup: the child is expected to attach", GetSocketIndex(ChildHandle, Entity) != INDEX_NONE);

		AITEST_TRUE("The frame that removes both is expected to run", RunFrame({}));
		const FMassInstancedSkinnedMeshComponentSharedData* const ChildSharedData = FindDescMeshSharedData(ChildHandle, ChildMeshIndex);
		AITEST_NOT_NULL("The child mesh is expected to keep its shared data", ChildSharedData);
		AITEST_TRUE("A child removed with its parent is expected to queue nothing"
			, ChildSharedData->GetEntitiesRequiringAttachmentUpdate().IsEmpty());

		AITEST_TRUE("The frame that places both again is expected to run", RunFrame(BothPlaced));
		AITEST_TRUE("The child is expected to attach again", GetSocketIndex(ChildHandle, Entity) != INDEX_NONE);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FEntityAttachmentCulledTogetherReattachTest
	, "System.Mass.Representation.EntityAttachment.CulledTogetherReattach", WorldTestFlags);


struct FEntityAttachmentClearLeavesNothingQueuedTest : FEntityAttachmentTestBase
{
	virtual bool InstantTest() override
	{
		const FSkinnedMeshInstanceVisualizationDescHandle ParentHandle = RegisterParentDesc();
		const FSkinnedMeshInstanceVisualizationDescHandle ChildHandle = RegisterChildDesc();
		const FMassEntityHandle Entity = CreateTestEntity();
		AITEST_TRUE("Setup: the attachment is expected to be accepted", Attach(Entity, ChildHandle, ParentHandle));
		CharacterSubsystem->GetVisualizationComponent()->ClearEntityAttachment(Entity, ChildHandle);

		const FPlacement BothPlaced[] = { { ParentHandle, Entity }, { ChildHandle, Entity } };
		constexpr int32 Frames = 3;
		for (int32 Frame = 0; Frame < Frames; ++Frame)
		{
			AITEST_TRUE("Each frame is expected to place both instances", RunFrame(BothPlaced));
		}
		const FMassInstancedSkinnedMeshComponentSharedData* const ChildSharedData = FindDescMeshSharedData(ChildHandle, ChildMeshIndex);
		AITEST_NOT_NULL("The child mesh is expected to have shared data", ChildSharedData);
		AITEST_TRUE("A child with no attachments left is expected to queue nothing"
			, ChildSharedData->GetEntitiesRequiringAttachmentUpdate().IsEmpty());
		AITEST_EQUAL("The child is expected to stay unattached", GetSocketIndex(ChildHandle, Entity), static_cast<int32>(INDEX_NONE));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FEntityAttachmentClearLeavesNothingQueuedTest
	, "System.Mass.Representation.EntityAttachment.ClearLeavesNothingQueued", WorldTestFlags);

} // namespace UE::MassCharacters::Tests::RepresentationAttachment

UE_ENABLE_OPTIMIZATION_SHIP

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
