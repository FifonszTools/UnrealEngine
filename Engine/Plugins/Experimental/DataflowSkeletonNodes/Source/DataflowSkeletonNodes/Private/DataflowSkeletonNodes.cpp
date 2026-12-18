// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataflowSkeletonNodes.h"
#include "BoneNamingDataflowNode.h"
#include "DeprecatedBoneNamingNodes.h"
#include "AppendBonesToSkeletonDataflowNode.h"
#include "AttachBonesAtMeshIntersectionsDataflowNode.h"
#include "AttachBonesToNearestBodyDataflowNode.h"
#include "CombineLimbSkeletonsDataflowNode.h"
#include "CombineSkeletonsDataflowNode.h"
#include "InferSkeletonHierarchyDataflowNode.h"
#include "OrganizeTreeSkeletonBonesDataflowNode.h"
#include "ParentSkeletonsAtRootDataflowNode.h"
#include "ReRootSkeletonDataflowNode.h"
#include "RemoveCollinearBonesDataflowNode.h"
#include "AttachSkeletonToMeshBoneDataflowNode.h"
#include "SkeletonToDataflowSkeletonDataflowNode.h"
#include "MergeMeshesUsingSkeletonDataflowNode.h"
#include "MergeSkeletalMeshesDataflowNode.h"
#include "MergeUnderCommonRootDataflowNode.h"
#include "OrganizeTreeSkeletonDataflowNode.h"
#include "ReRootSkeletalMeshDataflowNode.h"
#include "EditSkeletonDataflowNode.h"
#include "EditMeshSkeletonDataflowNode.h"
#include "Dataflow/DataflowNodeFactory.h"

IMPLEMENT_MODULE(FDataflowSkeletonNodesModule, DataflowSkeletonNodes)

void FDataflowSkeletonNodesModule::StartupModule()
{
	// The unified naming node; new work should use this one.
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FBoneNamingDataflowNode>();

	// The six deprecated per-creature naming nodes are retained only so existing graphs keep loading.
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FBipedBoneNamingDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FRadialLimbBoneNamingDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FQuadrupedBoneNamingDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FDragonBoneNamingDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FSegmentedBodyBoneNamingDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FMultiLeggedBoneNamingDataflowNode>();

	// Skeleton editing nodes.
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FRemoveCollinearBonesDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FReRootSkeletonDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FParentSkeletonsAtRootDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FAttachBonesToNearestBodyDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FCombineSkeletonsDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FCombineLimbSkeletonsDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FAppendBonesToSkeletonDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FAttachBonesAtMeshIntersectionsDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FInferSkeletonHierarchyDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FOrganizeTreeSkeletonBonesDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FDataflowEditSkeletonNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FDataflowEditMeshSkeletonNode>();

	// Skeletal mesh editing nodes.
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FAttachSkeletonToMeshBoneDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FMergeSkeletalMeshesDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FMergeUnderCommonRootDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FMergeMeshesUsingSkeletonDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FOrganizeTreeSkeletonDataflowNode>();
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FReRootSkeletalMeshDataflowNode>();

	// Conversion nodes.
	UE::Dataflow::FNodeFactory::RegisterNodeFromType<FSkeletonToDataflowSkeletonDataflowNode>();
}
