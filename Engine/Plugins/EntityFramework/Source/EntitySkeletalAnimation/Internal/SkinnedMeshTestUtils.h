// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Math/Transform.h"
#include "Module/UAFWeakSystemReference.h"

#if WITH_DEV_AUTOMATION_TESTS

class UMeshDeformerInstance;

namespace verse
{
class mesh_component;
}

namespace UE::EntitySkeletalAnimation
{

// Test access to the private skinned implementation, for tests without a renderer (no render data is built there).
struct FSkinnedMeshTestUtils
{
	// True if backed by the skinned implementation
	ENTITYSKELETALANIMATION_API static bool IsSkinned(verse::mesh_component& InMesh);

	// True if a modifier stack is bound (has_skeletal_animation owners only)
	ENTITYSKELETALANIMATION_API static bool HasModifierStack(verse::mesh_component& InMesh);

	// The system UpdateSkinning would read its pose from; invalid when it reads none
	ENTITYSKELETALANIMATION_API static FUAFWeakSystemReference GetRenderOutputSystemToRead(verse::mesh_component& InMesh);

	// A pose and its reference pose, both in bone (parent) space and LOD bone order
	struct FRenderOutputPose
	{
		TArray<FTransform> LocalTransforms;
		TArray<FTransform> RefLocalTransforms;
	};

	// The last pose written by GetRenderOutputSystemToRead. False when there is no system or no pose yet.
	ENTITYSKELETALANIMATION_API static bool ReadRenderOutputPose(verse::mesh_component& InMesh, FRenderOutputPose& OutPose);

	// Stands in for UpdateSkinning's pose read: the component space pose socket queries read, and which of its bones were written
	ENTITYSKELETALANIMATION_API static void SetCachedPose(verse::mesh_component& InMesh, TConstArrayView<FTransform> InComponentSpacePose, const TBitArray<>& InValidBones);

	// Populates the skinned implementation's dynamic FSkinnedMeshSceneProxyDesc fields and reads the resulting WPO settings.
	// Returns false when InMesh is not backed by FMeshEntityComponentImpl_Skinned.
	ENTITYSKELETALANIMATION_API static bool ReadWorldPositionOffsetProxyDesc(verse::mesh_component& InMesh, bool& bOutEvaluateWorldPositionOffset, int32& OutWorldPositionOffsetDisableDistance);

	// The mesh deformer instance hosted by InMesh at InLODIndex, or null when unskinned or no deformer is active for that LOD.
	ENTITYSKELETALANIMATION_API static UMeshDeformerInstance* GetMeshDeformerInstanceForLOD(verse::mesh_component& InMesh, int32 InLODIndex);
};

}

#endif
