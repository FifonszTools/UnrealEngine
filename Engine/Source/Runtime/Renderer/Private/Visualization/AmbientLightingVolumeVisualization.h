// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/BitArray.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "AmbientLightingVolumeVisualization.generated.h"

class FRDGBuilder;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of AmbientLightingVolume.Priority. */
USTRUCT(meta = (PythonType))
struct FAmbientLightingVolumePriorityResponseData
{
	GENERATED_BODY()

	/** Range of the authored priorities of the scene's volumes, which the wireframe colors ramp over, from blue to red. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 MinPriority = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int32 MaxPriority = 0;

	/** Volumes in the scene. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 TotalCount = 0;

	/** Volumes submitted to the GPU for the view. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 SubmittedCount = 0;

	/** Visible volumes dropped by the r.AmbientLightingVolume.MaxInstanceCount budget. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 BudgetCulledCount = 0;

	/** r.AmbientLightingVolume.MaxInstanceCount, clamped. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 MaxInstanceCount = 0;

	/** Cubemap array slots shared by volumes with CaptureSource=SpecifiedCubemap, and the number of volumes sharing them. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 SharedCubemapSlotCount = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int32 SharedCubemapMemberCount = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int32 CubemapArraySlotsUsed = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int32 CubemapArraySlotsMax = 0;
};

/** FResponse::Data of AmbientLightingVolume.WorldCulling. */
USTRUCT(meta = (PythonType))
struct FAmbientLightingVolumeWorldCullingResponseData
{
	GENERATED_BODY()

	/** Volumes submitted to the GPU for the view. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 InstanceCount = 0;

	/** The capacity of a world culling voxel. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 MaxVoxelInstanceCount = 0;

	/** r.AmbientLightingVolume.FixedVolumesPerVoxel: MaxVoxelInstanceCount is hardcoded at cook time. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bFixedVolumesPerVoxel = false;

	/** Mobile deferred lighting reads ALVs from the texture baked by RenderMobileAmbientLightingVolumeBakedTints() instead of sampling world culling directly. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bBakedTints = false;
};

namespace UE::Renderer::AmbientLightingVolume
{
	inline const FLazyName PriorityEndpoint(TEXT("AmbientLightingVolume.Priority"));

	/** The output of AmbientLightingVolume.Priority. */
	inline const FLazyName PriorityEndpointOutput(TEXT("Wireframes"));

	/** The classification bits are ALV_VIS_CLASSIFICATION_* in AmbientLightingVolumeVis.usf. */
	inline const FLazyName WorldCullingEndpoint(TEXT("AmbientLightingVolume.WorldCulling"));

	/** The output of AmbientLightingVolume.WorldCulling. */
	inline const FLazyName WorldCullingEndpointOutput(TEXT("Classification"));

	/**
	 * The mask to fill with the volumes submitted to the GPU for the view at ViewIndex in the active scene renderer, indexed like the
	 * scene's volumes, or null when the endpoints aren't answered in this render.
	 */
	TBitArray<>* GetSubmittedMaskForVisualization(FRDGBuilder& GraphBuilder, int32 ViewIndex);
}

namespace UE::Renderer::AmbientLightingVolume::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
