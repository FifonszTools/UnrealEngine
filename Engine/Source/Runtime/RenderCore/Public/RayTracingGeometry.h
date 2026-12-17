// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "RayTracingGeometryManagerTypes.h"
#include "Containers/DynamicRHIResourceArray.h"
#include "RenderResource.h"
#include "RHI.h"

class FRHICommandListBase;
class FRHIComputeCommandList;
struct FRayTracingGeometryBuildParams;

namespace RayTracing
{
	RENDERCORE_API bool ShouldForceRuntimeBLAS();

	/**
	 * Builds the given acceleration structures using transient scratch buffers, split into batches that fit r.RayTracing.MaxAccelerationStructureBuildScratchSize.
	 * ScratchSizes must have one entry per Params entry, matching its BuildMode (build or update scratch size).
	 */
	RENDERCORE_API void BuildAccelerationStructures(FRHIComputeCommandList& RHICmdList, TConstArrayView<FRayTracingGeometryBuildParams> Params, TConstArrayView<uint64> ScratchSizes);
	RENDERCORE_API void BuildAccelerationStructures(FRHIComputeCommandList& RHICmdList, TConstArrayView<FRHIOpacityMicromapBuildParams> Params, TConstArrayView<uint64> ScratchSizes);
}

enum class ERTAccelerationStructureBuildPriority : uint8
{
	Immediate,
	High,
	Normal,
	Low,
	Skip
};

namespace RayTracing
{
	class FOpacityMicromapArray : public FRenderResource
	{
	public:
		struct FEntryDesc
		{
			uint32 ByteOffset = 0;
			uint16 SubdivisionLevel = 0;
			bool bTwoState = true;

			friend inline FArchive& operator<<(FArchive& Ar, FEntryDesc& Desc)
			{
				Ar << Desc.ByteOffset;
				Ar << Desc.SubdivisionLevel;
				Ar << Desc.bTwoState;
				return Ar;
			}
		};

		RENDERCORE_API void SetData(TConstArrayView<uint8> InData, TConstArrayView<FEntryDesc> InEntries);

		RENDERCORE_API void Serialize(FArchive& Ar);

		RENDERCORE_API void DiscardCPUData();

		FRHIOpacityMicromapArray* GetRHI() const
		{
			return OpacityMicromapArrayRHI;
		}

		const FRHIOpacityMicromapArraySize& GetSizeInfo() const
		{
			return SizeInfo;
		}

#if RHI_RAYTRACING
		// The pending build request, or null
		RayTracing::FOpacityMicromapBuildRequestHandle GetBuildRequestHandle() const { return BuildRequestHandle; }
#endif // RHI_RAYTRACING

		// FRenderResource interface

		virtual FString GetFriendlyName() const override { return TEXT("RayTracing::OpacityMicromapArray"); }

		RENDERCORE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
		RENDERCORE_API virtual void ReleaseRHI() override;

	protected:

		FRHIOpacityMicromapArrayDesc GetRHIDesc() const;

		void RequestBuild(FRHICommandListBase& RHICmdList, ERTAccelerationStructureBuildPriority InBuildPriority);
		void RemoveBuildRequest();

		FOpacityMicromapArrayRHIRef OpacityMicromapArrayRHI;
		FRHIOpacityMicromapArraySize SizeInfo;

		TResourceArray<uint8> Data;
		TArray<FEntryDesc> Entries;

#if RHI_RAYTRACING
		RayTracing::FOpacityMicromapBuildRequestHandle BuildRequestHandle;

		// Sets BuildRequestHandle when the build is queued or done
		friend class ::IRayTracingGeometryManager;
#endif // RHI_RAYTRACING
	};
}

/** A ray tracing geometry resource */
class FRayTracingGeometry : public FRenderResource
{
public:
	FRayTracingGeometryOfflineDataHeader RawDataHeader;
	TResourceArray<uint8> RawData;

#if RHI_RAYTRACING

	/** When set to NonSharedVertexBuffers, then shared vertex buffers are not used  */
	static constexpr int64 NonSharedVertexBuffers = -1;

	/**
	Vertex buffers for dynamic geometries may be sub-allocated from a shared pool, which is periodically reset and its generation ID is incremented.
	Geometries that use the shared buffer must be updated (rebuilt or refit) before they are used for rendering after the pool is reset.
	This is validated by comparing the current shared pool generation ID against generation IDs stored in FRayTracingGeometry during latest update.
	*/
	int64 DynamicGeometrySharedBufferGenerationID = NonSharedVertexBuffers;

	// Last frame when geometry was updated (only dynamic geometry)
	uint64 LastUpdatedFrame = 0;

	// How many updates since the last build (only dynamic geometry)
	uint32 NumUpdatesSinceLastBuild = 0;

	UE_DEPRECATED(5.8, "Use SetInitializer(...) / GetInitializer() instead.")
	FRayTracingGeometryInitializer Initializer;

	FRHIRayTracingGeometry* GetRHI() const
	{
		return RayTracingGeometryRHI;
	}

	const FRayTracingAccelerationStructureSize& GetSizeInfo() const
	{
		return SizeInfo;
	}

	/**
	When LODIndex is set to AdditionalGeometryLODIndex, the geometry is added to the group as an "additional geometry".
	"Additional geometries" skips LOD-based streaming/eviction logic but still contribute to reference tracking and invalidation of cached ray tracing state in proxies.
	*/
	static constexpr int8 AdditionalGeometryLODIndex = INT8_MIN;

	RayTracing::FGeometryGroupHandle GroupHandle;

	/** LOD of the mesh associated with this ray tracing geometry object (-1 if unknown) */
	int8 LODIndex = -1;

	// Flags for tracking the state of RayTracingGeometryRHI.
	enum class EGeometryStateFlags : uint32
	{
		// Initial state when the geometry was not created or was created for streaming but not yet streamed in.
		Invalid = 0,

		// If the geometry needs to be built.
		RequiresBuild = 1 << 0,

		// If the geometry was successfully created or streamed in.
		Valid = 1 << 1,

		StreamedIn UE_DEPRECATED(6.0, "Use FRayTracingGeometry::IsStreamedIn() instead.") = 1 << 2,

		// If the geometry is initialized but was evicted
		Evicted = 1 << 3,

		// If geometry requires an update (dynamic geometry only)
		RequiresUpdate = 1 << 4
	};
	FRIEND_ENUM_CLASS_FLAGS(EGeometryStateFlags);

	// Streaming state of the acceleration structure. Persists across ReleaseRHI() / InitRHI().
	enum class EStreamingState : uint8
	{
		// Created with its acceleration structure and never streamed (non-streaming geometry, inlined mesh LODs).
		NotStreamable,

		// RHI object is a null placeholder (see FRayTracingGeometryInitializer::CreateNull) until InitRHIForStreaming(...).
		StreamedOut,

		// Has its acceleration structure and can be streamed out using ReleaseRHIForStreaming(...).
		StreamedIn,
	};

	/**
	 * Sets the initializer and streaming state used by the next InitRHI().
	 * StreamedIn geometries created while ray tracing is disabled start StreamedOut instead, so the geometry manager streams them in once ray tracing is enabled.
	 * The streaming state of an initialized geometry is kept, since InitResource() won't recreate its RHI object.
	 */
	RENDERCORE_API void SetInitializer(FRayTracingGeometryInitializer InInitializer, EStreamingState InStreamingState = EStreamingState::NotStreamable);
	const FRayTracingGeometryInitializer& GetInitializer() const
	{
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		return Initializer;
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
	}

	RENDERCORE_API bool HasValidInitializer() const;
	RENDERCORE_API bool IsValid() const;
	RENDERCORE_API bool IsEvicted() const;

	RENDERCORE_API bool HasOfflineData() const;

	EStreamingState GetStreamingState() const
	{
		return StreamingState;
	}

	bool IsStreamedOut() const
	{
		return StreamingState == EStreamingState::StreamedOut;
	}

	bool IsStreamedIn() const
	{
		return StreamingState == EStreamingState::StreamedIn;
	}

	UE_DEPRECATED(6.0, "Pass FRayTracingGeometry::EStreamingState::StreamedIn to SetInitializer(...) instead.")
	void SetAsStreamedIn()
	{
		StreamingState = EStreamingState::StreamedIn;
	}

	bool GetRequiresBuild() const
	{
		return EnumHasAnyFlags(GeometryState, EGeometryStateFlags::RequiresBuild);
	}

	void SetRequiresBuild(bool bBuild)
	{
		if (bBuild)
		{
			EnumAddFlags(GeometryState, EGeometryStateFlags::RequiresBuild);
		}
		else
		{
			EnumRemoveFlags(GeometryState, EGeometryStateFlags::RequiresBuild);
		}
	}

	bool GetRequiresUpdate() const
	{
		return EnumHasAnyFlags(GeometryState, EGeometryStateFlags::RequiresUpdate);
	}

	void SetRequiresUpdate(bool bUpdate)
	{
		if (bUpdate)
		{
			EnumAddFlags(GeometryState, EGeometryStateFlags::RequiresUpdate);
		}
		else
		{
			EnumRemoveFlags(GeometryState, EGeometryStateFlags::RequiresUpdate);
		}
	}

	EGeometryStateFlags GetGeometryState() const
	{
		return GeometryState;
	}

	RENDERCORE_API void InitRHIForStreaming(FRHIRayTracingGeometry* IntermediateGeometry, FRHIResourceReplaceBatcher& Batcher);
	RENDERCORE_API void ReleaseRHIForStreaming(FRHIResourceReplaceBatcher& Batcher);

	RENDERCORE_API void RequestBuildIfNeeded(FRHICommandListBase& RHICmdList, ERTAccelerationStructureBuildPriority InBuildPriority);

	RENDERCORE_API void CreateRayTracingGeometry(FRHICommandListBase& RHICmdList, ERTAccelerationStructureBuildPriority InBuildPriority);

	RENDERCORE_API void MakeResident(FRHICommandList& RHICmdList);
	RENDERCORE_API void Evict();
	
	RENDERCORE_API bool HasPendingBuildRequest() const;

	RENDERCORE_API void BoostBuildPriority(float InBoostValue = 0.01f) const;

	// FRenderResource interface

	virtual FString GetFriendlyName() const override { return TEXT("FRayTracingGeometry"); }

	RENDERCORE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	RENDERCORE_API virtual void ReleaseRHI() override;

	RENDERCORE_API virtual void InitResource(FRHICommandListBase& RHICmdList) override;
	RENDERCORE_API virtual void ReleaseResource() override;

	RayTracing::FGeometryHandle GetGeometryHandle() const { return RayTracingGeometryHandle; }

	// The pending acceleration structure build request, or null
	RayTracing::FBuildRequestHandle GetBuildRequestHandle() const { return RayTracingBuildRequestIndex; }

protected:
	RENDERCORE_API void RemoveBuildRequest();

	FRayTracingGeometryRHIRef RayTracingGeometryRHI;
	FRayTracingAccelerationStructureSize SizeInfo;

	EGeometryStateFlags GeometryState = EGeometryStateFlags::Invalid;
	EStreamingState StreamingState = EStreamingState::NotStreamable;

	RayTracing::FBuildRequestHandle RayTracingBuildRequestIndex;
	RayTracing::FGeometryHandle RayTracingGeometryHandle; // Only valid when ray tracing is dynamic

	// Sets RayTracingBuildRequestIndex when the build is queued or done
	friend class IRayTracingGeometryManager;
#endif
};

#if RHI_RAYTRACING
ENUM_CLASS_FLAGS(FRayTracingGeometry::EGeometryStateFlags);
#endif
