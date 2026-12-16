// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/DynamicRHIResourceArray.h"
#include "Math/Vector4.h"
#include "RenderResource.h"

struct FSkelMeshRenderSection;
struct FMorphTargetLODModel;
class ITargetPlatform;
enum class ESkinVertexColorChannel : uint8;

class FMorphTargetVertexInfoBuffers : public FRenderResource
{
public:
	ENGINE_API FMorphTargetVertexInfoBuffers();
	ENGINE_API ~FMorphTargetVertexInfoBuffers();

	ENGINE_API void InitMorphResourcesStreaming(EShaderPlatform ShaderPlatform, const TArray<FSkelMeshRenderSection>& RenderSections, TConstArrayView<const FMorphTargetLODModel*> MorphTargets, int32 NumVertices, float TargetPositionErrorTolerance, bool bEncodeTangentsForAllVertices = false);

	ENGINE_API TArrayView<uint32> AllocatePackedMorphData(
		EShaderPlatform ShaderPlatform,
		TConstArrayView<uint32> InBatchesPerMorph,
		TConstArrayView<FVector4f> InMinimumValuePerMorph,
		TConstArrayView<FVector4f> InMaximumValuePerMorph,
		uint32 InTotalPayloadDwords,
		float InPositionPrecision,
		float InTangentZPrecision);

	inline bool IsMorphResourcesInitialized() const { return bResourcesInitialized; }
	inline bool IsRHIInitialized() const { return bRHIInitialized; }
	inline bool IsMorphCPUDataValid() const{ return bIsMorphCPUDataValid; }

	bool HasEncodedTangentsForAllVertices() const
	{
		return bEncodedTangentsForAllVertices;
	}

	bool HasCookedCPUMorphTangentsForShaderPlatform(EShaderPlatform ShaderPlatform) const
	{
		const bool bExpectGpuSkippableFlags = IsPlatformShaderSupported(ShaderPlatform);
		return bEncodedTangentsForAllVertices && (bEncodedGpuSkippableTangentFlags == bExpectGpuSkippableFlags);
	}
	
	bool GetEmptyMorphCPUDataOnInitRHI() const
	{
		return bEmptyMorphCPUDataOnInitRHI;
	}

	void SetEmptyMorphCPUDataOnInitRHI(bool bEmpty)
	{
		bEmptyMorphCPUDataOnInitRHI = bEmpty;
		MorphData.SetAllowCPUAccess(!bEmpty);
	}

	bool GetAllowCPUAccess() const
	{
		return MorphData.GetAllowCPUAccess();
	}

	ENGINE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	ENGINE_API virtual void ReleaseRHI() override;

	UE_DEPRECATED(5.2, "GetMaximumThreadGroupSize will be removed as it is no longer used.")
	static ENGINE_API uint32 GetMaximumThreadGroupSize();

	uint32 GetNumBatches(uint32 index = UINT_MAX) const
	{
		check(index == UINT_MAX || index < (uint32)BatchesPerMorph.Num());
		return index != UINT_MAX ? BatchesPerMorph[index] : NumTotalBatches;
	}

	uint32 GetNumMorphs() const
	{
		return BatchesPerMorph.Num();
	}

	uint32 GetBatchStartOffset(uint32 Index) const
	{
		check(Index < (uint32)BatchStartOffsetPerMorph.Num());
		return BatchStartOffsetPerMorph[Index];
	}

	const FVector4f& GetMaximumMorphScale(uint32 Index) const
	{
		check(Index < (uint32)MaximumValuePerMorph.Num());
		return MaximumValuePerMorph[Index];
	}

	const FVector4f& GetMinimumMorphScale(uint32 Index) const
	{
		check(Index < (uint32)MinimumValuePerMorph.Num());
		return MinimumValuePerMorph[Index];
	}

	float GetPositionPrecision() const
	{
		return PositionPrecision;
	}

	float GetTangentZPrecision() const
	{
		return TangentZPrecision;
	}

	const uint32* GetData() const
	{
		return MorphData.GetData();
	}

	TConstArrayView<uint32> GetDataView() const
	{
		return TConstArrayView<uint32>(MorphData.GetData(), MorphData.Num());
	}
	
	uint64 GetMorphDataSizeInBytes() const 
	{ 
		return MorphData.Num() * sizeof(uint32);
	}

	SIZE_T GetResourceSize() const
	{
		const SIZE_T RhiBufferBytes = bRHIInitialized ? RhiMorphBufferSizeBytes : 0;
		const SIZE_T CpuMorphBytes = MorphData.GetAllocatedSize();
		return RhiBufferBytes
			+ CpuMorphBytes
			+ MaximumValuePerMorph.GetAllocatedSize()
			+ MinimumValuePerMorph.GetAllocatedSize()
			+ BatchStartOffsetPerMorph.GetAllocatedSize()
			+ BatchesPerMorph.GetAllocatedSize();
	}
	
	static ENGINE_API bool IsPlatformShaderSupported(EShaderPlatform ShaderPlatform);
	/** Returns true when ShaderPlatform supports GPU morph compute shaders and GPU morph evaluation is active (r.MorphTarget.Mode != 0). */
	static ENGINE_API bool IsGPUMorphTargetsEnabled(EShaderPlatform ShaderPlatform);
#if WITH_EDITOR
	/** Returns true when Platform cooks mobile shaders or configures CPU-only morph evaluation (r.MorphTarget.Mode=0 / bUseGPUMorphTargets=false). */
	static ENGINE_API bool DoesCookTargetRequireCPUMorphTangents(const ITargetPlatform& Platform);
	/** Selects the morph shader platform targeted when cooking for Platform, preferring a GPU-morph-capable format when available. */
	static ENGINE_API EShaderPlatform GetCookTargetMorphShaderPlatform(const ITargetPlatform& Platform);
#endif
	static ENGINE_API bool NeedsTangents(bool bRecomputeTangents);
	static ENGINE_API bool NeedsTangents(bool bRecomputeTangents, ESkinVertexColorChannel VertexMaskChannel);

	ENGINE_API void ResetCPUData();

	FBufferRHIRef MorphDataBuffer;
	FShaderResourceViewRHIRef MorphDataSRV;

protected:
	ENGINE_API void ValidateVertexBuffers(bool bMorphTargetsShouldBeValid);
	ENGINE_API void Serialize(FArchive& Ar);

	void Compress(const TArray<FSkelMeshRenderSection>& RenderSections, TConstArrayView<const FMorphTargetLODModel*> MorphTargets, int32 NumVertices, float TargetPositionErrorTolerance, bool bEncodeAllTangents = false, bool bFlagGpuSkippableTangents = false);

	// Transient data. Gets deleted as soon as the GPU resource has been initialized (unless excplicitly disabled by bEmptyMorphCPUDataOnInitRHI).
	TResourceArray<uint32> MorphData;

	//x,y,z separate for position and shared w for tangent

	TArray<FVector4f> MaximumValuePerMorph;
	TArray<FVector4f> MinimumValuePerMorph;
	TArray<uint32> BatchStartOffsetPerMorph;
	TArray<uint32> BatchesPerMorph;
	
	uint32 NumTotalBatches = 0;
	SIZE_T RhiMorphBufferSizeBytes = 0;
	float PositionPrecision = 0.0f;
	float TangentZPrecision = 0.0f;

	bool bIsMorphCPUDataValid = false;
	bool bResourcesInitialized = false;
	bool bRHIInitialized = false;
	bool bEmptyMorphCPUDataOnInitRHI = true;
	bool bEncodedTangentsForAllVertices = false;
	bool bEncodedGpuSkippableTangentFlags = false;

	friend class FSkeletalMeshLODRenderData;
	ENGINE_API friend FArchive& operator<<(FArchive& Ar, FMorphTargetVertexInfoBuffers& MorphTargetVertexInfoBuffers);
};

ENGINE_API FArchive& operator<<(FArchive& Ar, FMorphTargetVertexInfoBuffers& MorphTargetVertexInfoBuffers);
