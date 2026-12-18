// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditMeshSkeletonDataflowNode.h"

#include "Dataflow/DataflowMesh.h"
#include "DynamicMesh/DynamicBoneAttribute.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "ReferenceSkeleton.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(EditMeshSkeletonDataflowNode)

#define LOCTEXT_NAMESPACE "EditMeshSkeletonDataflowNode"

FDataflowEditMeshSkeletonNode::FDataflowEditMeshSkeletonNode(const UE::Dataflow::FNodeParameters& InParam, FGuid InGuid)
	: FDataflowSkeletonEditNodeBase(InParam, InGuid)
{
	RegisterInputConnection(&Mesh);
	RegisterOutputConnection(&Mesh, &Mesh);
	RegisterOutputConnection(&Skeleton);
}

bool FDataflowEditMeshSkeletonNode::GetInputSkeleton(UE::Dataflow::FContext& Context, TArray<FName>& OutBoneNames, TArray<int32>& OutParentIndices, TArray<FTransform>& OutLocalPoses) const
{
	using namespace UE::Geometry;

	const TObjectPtr<const UDataflowMesh> InMesh = GetValue(Context, &Mesh);
	const FDynamicMesh3* InDynamicMesh = InMesh ? InMesh->GetDynamicMesh() : nullptr;
	const FDynamicMeshAttributeSet* InAttributes = (InDynamicMesh && InDynamicMesh->HasAttributes()) ? InDynamicMesh->Attributes() : nullptr;
	if (!InAttributes || !InAttributes->HasBones() || InAttributes->GetNumBones() == 0 || !InAttributes->CheckBoneValidity(EValidityCheckFailMode::ReturnOnly)
		|| !UE::Dataflow::Skeleton::IsValidHierarchy(InAttributes->GetBoneNames()->GetAttribValues(), InAttributes->GetBoneParentIndices()->GetAttribValues()))
	{
		return false;
	}

	OutBoneNames = InAttributes->GetBoneNames()->GetAttribValues();
	OutParentIndices = InAttributes->GetBoneParentIndices()->GetAttribValues();
	OutLocalPoses = InAttributes->GetBonePoses()->GetAttribValues();
	return true;
}

void FDataflowEditMeshSkeletonNode::Evaluate(UE::Dataflow::FContext& Context, const FDataflowOutput* Out) const
{
	using namespace UE::Geometry;

	const TObjectPtr<UDataflowMesh> InMesh = GetValue(Context, &Mesh);
	const FDynamicMesh3* InDynamicMesh = InMesh ? InMesh->GetDynamicMesh() : nullptr;
	const FDynamicMeshAttributeSet* InAttributes = (InDynamicMesh && InDynamicMesh->HasAttributes()) ? InDynamicMesh->Attributes() : nullptr;

	auto PassThrough = [this, &Context, InMesh]()
	{
		SetValue(Context, InMesh, &Mesh);
		SetValue(Context, FDataflowSkeleton(), &Skeleton);
	};

	if (!InAttributes || !InAttributes->HasBones() || InAttributes->GetNumBones() == 0)
	{
		Context.Warning(LOCTEXT("NoBones", "Mesh has no skeleton (no bone attributes): nothing to edit."), this, Out);
		PassThrough();
		return;
	}

	if (!InAttributes->CheckBoneValidity(EValidityCheckFailMode::ReturnOnly))
	{
		Context.Error(LOCTEXT("InvalidBones", "The bone attributes of the mesh are not valid (some are missing or have the wrong size), the mesh is left unchanged."), this, Out);
		PassThrough();
		return;
	}

	// make sure the bones can build a reference skeleton, as both the edits and the skeleton output rely on parents coming first
	if (!UE::Dataflow::Skeleton::IsValidHierarchy(InAttributes->GetBoneNames()->GetAttribValues(), InAttributes->GetBoneParentIndices()->GetAttribValues()))
	{
		Context.Error(LOCTEXT("InvalidHierarchy", "The bones of the mesh do not form a valid skeleton (duplicate or empty names, several roots or a parent after its child), the mesh is left unchanged."), this, Out);
		PassThrough();
		return;
	}

	const TArray<FName>& BoneNames = InAttributes->GetBoneNames()->GetAttribValues();
	const TArray<int32>& ParentIndices = InAttributes->GetBoneParentIndices()->GetAttribValues();
	TArray<FTransform> LocalPoses = InAttributes->GetBonePoses()->GetAttribValues();

	TArray<FName> MissingBones;
	UE::Dataflow::Skeleton::ApplySkeletonEdits(BoneNames, ParentIndices, LocalPoses, SkeletonEdits, MissingBones);

	// make sure we report edits that are skipped because their bone is gone upstream, they are kept in the node in case the bone comes back
	if (!MissingBones.IsEmpty())
	{
		const FString MissingList = FString::JoinBy(MissingBones, TEXT(", "), [](const FName BoneName) { return BoneName.ToString(); });
		Context.Warning(FText::Format(LOCTEXT("MissingBones", "Edits skipped as their bones are not in the mesh: {0}"), FText::FromString(MissingList)), this, Out);
	}

	if (Out->IsA(&Mesh))
	{
		if (SkeletonEdits.IsEmpty())
		{
			SetValue(Context, InMesh, &Mesh);
			return;
		}

		// only the reference pose changes, the bone order is the same so the skin weights are still valid
		FDynamicMesh3 OutDynamicMesh;
		OutDynamicMesh.Copy(*InDynamicMesh);
		FDynamicMeshBonePoseAttribute* OutBonePoses = OutDynamicMesh.Attributes()->GetBonePoses();
		for (int32 BoneIndex = 0; BoneIndex < LocalPoses.Num(); ++BoneIndex)
		{
			OutBonePoses->SetValue(BoneIndex, LocalPoses[BoneIndex]);
		}

		TObjectPtr<UDataflowMesh> OutMesh = NewObject<UDataflowMesh>();
		OutMesh->SetDynamicMesh(MoveTemp(OutDynamicMesh));
		OutMesh->SetMaterials(InMesh->GetMaterials());
		SetValue(Context, OutMesh, &Mesh);
	}
	else if (Out->IsA(&Skeleton))
	{
		SetValue(Context, UE::Dataflow::Skeleton::MakeDataflowSkeleton(BoneNames, ParentIndices, LocalPoses), &Skeleton);
	}
}

#undef LOCTEXT_NAMESPACE
