// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "RayTracingGeometryManagerTypes.h"
#include "RHI.h"
#include "Containers/ArrayView.h"
#include "HAL/IConsoleManager.h"

#if RHI_RAYTRACING

class FRayTracingGeometry;
class FRayTracingStreamableAsset;
class FRHICommandList;
class FRHICommandListBase;
class FRHIComputeCommandList;
enum class ERTAccelerationStructureBuildPriority : uint8;

namespace RayTracing
{
	class FOpacityMicromapArray;
}

class IRayTracingGeometryManager
{
public:

	virtual ~IRayTracingGeometryManager() = default;

	struct FOpacityMicromapBuildParams
	{
		RayTracing::FOpacityMicromapArray* MicromapArray = nullptr;
		FRHIBuffer* InputBuffer = nullptr;
		TConstArrayView<FRHIOpacityMicromapDesc> Descs;
		ERTAccelerationStructureBuildPriority Priority = {};
	};

	virtual RayTracing::FBuildRequestHandle RequestBuildAccelerationStructure(FRayTracingGeometry* InGeometry, ERTAccelerationStructureBuildPriority InPriority, EAccelerationStructureBuildMode InBuildMode) = 0;

	RayTracing::FBuildRequestHandle RequestBuildAccelerationStructure(FRayTracingGeometry* InGeometry, ERTAccelerationStructureBuildPriority InPriority)
	{
		return RequestBuildAccelerationStructure(InGeometry, InPriority, EAccelerationStructureBuildMode::Build);
	}

	virtual RayTracing::FOpacityMicromapBuildRequestHandle RequestBuildAccelerationStructure(const FOpacityMicromapBuildParams& OpacityMicromapBuildParams) = 0;

	virtual void RemoveBuildRequest(RayTracing::FBuildRequestHandle RequestHandle) = 0;
	virtual void RemoveBuildRequest(RayTracing::FOpacityMicromapBuildRequestHandle RequestHandle) = 0;
	virtual void BoostPriority(RayTracing::FBuildRequestHandle RequestHandle, float InBoostValue) = 0;
	virtual void BoostPriority(RayTracing::FOpacityMicromapBuildRequestHandle RequestHandle, float InBoostValue) = 0;
	virtual void ForceBuildIfPending(FRHIComputeCommandList& InCmdList, const TArrayView<const FRayTracingGeometry*> InGeometries) = 0;
	virtual void ProcessBuildRequests(FRHIComputeCommandList& InCmdList, bool bInBuildAll = false) = 0;

	virtual RayTracing::FGeometryHandle RegisterRayTracingGeometry(FRayTracingGeometry* InGeometry) = 0;
	virtual void ReleaseRayTracingGeometryHandle(RayTracing::FGeometryHandle Handle) = 0;

	/*
	* RayTracing::FGeometryGroupHandle is used to group multiple FRayTracingGeometry that are associated with the same asset.
	* For example, the FRayTracingGeometry of all the LODs of UStaticMesh should use the same RayTracing::FGeometryGroupHandle.
	* This grouping is useful to keep track which proxies need to be invalidated when a FRayTracingGeometry is built or made resident.
	*/
	virtual RayTracing::FGeometryGroupHandle RegisterRayTracingGeometryGroup(uint32 NumLODs, uint32 CurrentFirstLODIdx = 0) = 0;
	virtual void ReleaseRayTracingGeometryGroup(RayTracing::FGeometryGroupHandle Handle) = 0;

	virtual void RequestUpdateCachedRenderState(RayTracing::FGeometryGroupHandle InRayTracingGeometryGroupHandle) = 0;

	virtual void RefreshRegisteredGeometry(RayTracing::FGeometryHandle Handle) = 0;

	/** Registers the asset that streams the BVH and buffers of a registered geometry. */
	virtual void SetRayTracingGeometryStreamingData(const FRayTracingGeometry* Geometry, FRayTracingStreamableAsset& StreamableAsset) = 0;

	/** Sets the first resident LOD of a geometry group, after its owner streamed LODs in or out. */
	virtual void SetRayTracingGeometryGroupCurrentFirstLODIndex(FRHICommandListBase& RHICmdList, RayTracing::FGeometryGroupHandle Handle, uint8 CurrentFirstLODIdx) = 0;

	virtual void PreRender() = 0;
	virtual void Update(FRHICommandList& RHICmdList) = 0;
	virtual void Tick(FRHICommandList& RHICmdList) = 0;

protected:

	static uint32 GetHandleVersion(const RayTracing::FGeometryManagerHandle& Handle)
	{
		return Handle.GetVersion();
	}

	static uint32 GetHandleIndex(const RayTracing::FGeometryManagerHandle& Handle)
	{
		return Handle.GetIndex();
	}

	static RayTracing::FGeometryHandle MakeGeometryHandle(uint32 Version, uint32 Index)
	{
		return RayTracing::FGeometryHandle(RayTracing::FGeometryManagerHandle::Pack(Version, Index));
	}

	static RayTracing::FGeometryGroupHandle MakeGeometryGroupHandle(uint32 Version, uint32 Index)
	{
		return RayTracing::FGeometryGroupHandle(RayTracing::FGeometryManagerHandle::Pack(Version, Index));
	}

	static RayTracing::FBuildRequestHandle MakeBuildRequestHandle(uint32 Version, uint32 Index)
	{
		return RayTracing::FBuildRequestHandle(RayTracing::FGeometryManagerHandle::Pack(Version, Index));
	}

	static RayTracing::FOpacityMicromapBuildRequestHandle MakeOpacityMicromapBuildRequestHandle(uint32 Version, uint32 Index)
	{
		return RayTracing::FOpacityMicromapBuildRequestHandle(RayTracing::FGeometryManagerHandle::Pack(Version, Index));
	}

	static uint32 GetNextHandleVersion(uint32 Version)
	{
		return RayTracing::FGeometryManagerHandle::GetNextVersion(Version);
	}

	// Records the pending build request on its owner, or clears it with {}
	RENDERCORE_API static void SetBuildRequestHandle(FRayTracingGeometry& Geometry, RayTracing::FBuildRequestHandle Handle);
	RENDERCORE_API static void SetBuildRequestHandle(RayTracing::FOpacityMicromapArray& MicromapArray, RayTracing::FOpacityMicromapBuildRequestHandle Handle);
};

extern RENDERCORE_API IRayTracingGeometryManager* GRayTracingGeometryManager;

// r.RayTracing.Enable and r.RayTracing.UseReferenceBasedResidency. Exported so that a module above this one can bind a change handler to them.
extern RENDERCORE_API TAutoConsoleVariable<int32> CVarRayTracingEnable;
extern RENDERCORE_API TAutoConsoleVariable<bool> CVarRayTracingUseReferenceBasedResidency;

#endif // RHI_RAYTRACING
