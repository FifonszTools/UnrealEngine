// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"
#include "PackedNormal.h"
#include "Rendering/MorphTargetVertexCodec.h"
#include "Serialization/MemoryArchive.h"

class USkeletalMesh;
class UStaticMesh;
class FMorphTargetVertexInfoBuffers;

/** Morph mesh vertex data used for rendering */
struct FMorphTargetDelta
{
	/** change in position */
	FVector3f			PositionDelta = FVector3f::ZeroVector;

	/** Tangent basis normal */
	FVector3f			TangentZDelta = FVector3f::ZeroVector;

	/** index of source vertex to apply deltas to */
	uint32			SourceIdx = std::numeric_limits<uint32>::max();

	/** pipe operator */
	friend FArchive& operator<<(FArchive& Ar, FMorphTargetDelta& V)
	{
		if ((Ar.UEVer() < VER_UE4_MORPHTARGET_CPU_TANGENTZDELTA_FORMATCHANGE) && Ar.IsLoading())
		{
			/** old format of change in tangent basis normal */
			FDeprecatedSerializedPackedNormal TangentZDelta_DEPRECATED;
			Ar << V.PositionDelta << TangentZDelta_DEPRECATED << V.SourceIdx;
			V.TangentZDelta = TangentZDelta_DEPRECATED;
		}
		else
		{
			Ar << V.PositionDelta << V.TangentZDelta << V.SourceIdx;
		}
		return Ar;
	}
};


class FMorphTargetDeltaIterator
{
public:
	FMorphTargetDeltaIterator() = default;
	FMorphTargetDeltaIterator(const FMorphTargetDeltaIterator&) = default;
	FMorphTargetDeltaIterator(FMorphTargetDeltaIterator&&) = default;
	FMorphTargetDeltaIterator& operator=(const FMorphTargetDeltaIterator&) = default;
	FMorphTargetDeltaIterator& operator=(FMorphTargetDeltaIterator&&) = default;

	ENGINE_API FMorphTargetDeltaIterator(const FMorphTargetVertexInfoBuffers& InMorphBuffers, uint32 InMorphIndex);

	// Support the minimal functionality required for a ranged-for.
	[[nodiscard]] const FMorphTargetDelta& operator*() const 
	{
		return CurrentDelta;
	}
	
	[[nodiscard]] const FMorphTargetDelta* operator->() const
	{
		return &CurrentDelta;
	}
	
	FMorphTargetDeltaIterator& operator++()
	{
		Advance();
		return *this;
	}

	[[nodiscard]] bool AtEnd() const
	{
		return Token == InvalidToken;
	}
	
private:
	static constexpr uint64 InvalidToken = std::numeric_limits<uint64>::max();

	void Advance()
	{
		if (bUseGpuMorphData)
		{
			uint32 LocalBatchIndex = static_cast<uint32>(Token >> 32);
			uint32 BitOffsetInBatch = static_cast<uint32>((Token >> 16) & 0xFFFFu);
			uint32 ElementIndex = static_cast<uint32>(Token & 0xFFFFu);

			while (LocalBatchIndex < GpuNumBatches)
			{
				if (ElementIndex == 0)
				{
					const int32 HeaderDwordOffset = static_cast<int32>((GpuBatchStartOffset + LocalBatchIndex) * UE::MorphTargetVertexCodec::NumBatchHeaderDwords);
					if (HeaderDwordOffset + static_cast<int32>(UE::MorphTargetVertexCodec::NumBatchHeaderDwords) > GpuMorphData.Num())
					{
						Clear();
						return;
					}
					UE::MorphTargetVertexCodec::ReadHeader(
						CachedBatchHeader,
						GpuMorphData.Slice(HeaderDwordOffset, UE::MorphTargetVertexCodec::NumBatchHeaderDwords));
				}

				if (CachedBatchHeader.NumElements > 0)
				{
					break;
				}

				++LocalBatchIndex;
				BitOffsetInBatch = 0;
			}

			if (LocalBatchIndex >= GpuNumBatches)
			{
				Clear();
				return;
			}

			const int32 BatchDwordOffset = static_cast<int32>(CachedBatchHeader.DataOffset / sizeof(uint32));
			if (BatchDwordOffset > GpuMorphData.Num())
			{
				Clear();
				return;
			}

			CurrentDelta = UE::MorphTargetVertexCodec::DecodeBatchElement(
				CachedBatchHeader,
				GpuMorphData.RightChop(BatchDwordOffset),
				ElementIndex,
				BitOffsetInBatch,
				GpuPositionPrecision,
				GpuTangentZPrecision);

			++ElementIndex;
			if (ElementIndex >= CachedBatchHeader.NumElements)
			{
				ElementIndex = 0;
				BitOffsetInBatch = 0;
				++LocalBatchIndex;
			}

			Token = (static_cast<uint64>(LocalBatchIndex) << 32)
				| (static_cast<uint64>(BitOffsetInBatch) << 16)
				| ElementIndex;
		}
		else
		{
			Clear();
		}
	}

	void Clear()
	{
		Token = InvalidToken;
		GpuMorphData = {};
		GpuBatchStartOffset = 0;
		GpuNumBatches = 0;
		bUseGpuMorphData = false;
	}

	// Non-owning view into LOD render data; FSkeletalMeshLODRenderDataToDynamicMesh::Convert runs on the game thread before stream-out advances PendingFirstLODIdx.
	uint64 Token = InvalidToken;
	TConstArrayView<uint32> GpuMorphData;
	uint32 GpuBatchStartOffset = 0;
	uint32 GpuNumBatches = 0;
	float GpuPositionPrecision = 0.0f;
	float GpuTangentZPrecision = 0.0f;
	bool bUseGpuMorphData = false;
	UE::MorphTargetVertexCodec::FDeltaBatchHeader CachedBatchHeader;
	FMorphTargetDelta CurrentDelta;
};


/**
* Mesh data for a single LOD model of a morph target
*/
struct FMorphTargetLODModel
{
	/** vertex data for a single LOD morph mesh */
	TArray<FMorphTargetDelta> Vertices;

	/** Number of elements in Vertices array. This property is set at runtime and is not serialized. */
	int32 NumVertices = 0;

	/** number of original verts in the base mesh */
	int32 NumBaseMeshVerts = 0;
	
	/** list of sections this morph is used */
	TArray<int32> SectionIndices;

	/** Is this LOD generated by reduction setting */
	bool bGeneratedByEngine = false;

	/** The source filename use to import this morph target. If source is empty this morph target was import with the LOD geometry.
	    Only defined in editor, since we don't need this information to spill into a cooked build. 
	    */
	FString SourceFilename;
	
	FMorphTargetLODModel() = default;

	/** pipe operator */
	friend FArchive& operator<<(FArchive& Ar, FMorphTargetLODModel& M);

	void Reset()
	{
		Vertices.Reset();
		NumVertices = 0;
		NumBaseMeshVerts = 0;
		SectionIndices.Reset();
		// since engine cleared it, we mark as engine generated
		// this makes it clear to clear up later
		bGeneratedByEngine = true;
		SourceFilename.Empty();
	}

#if WITH_EDITOR
	/** Populates this LOD model from unfiltered morph deltas, computing affected sections and sorting by SourceIdx. */
	ENGINE_API void PopulateDeltas(
		TConstArrayView<FMorphTargetDelta> Deltas,
		TConstArrayView<struct FSkelMeshSection> Sections,
		bool bCompareNormal = false,
		bool bGeneratedByReductionSetting = false,
		float PositionThreshold = UE_THRESH_POINTS_ARE_NEAR);
#endif
};


#if WITH_EDITOR
class FSkeletalMeshModel;

/**
* Data to cache serialization results for async asset building
*/
struct FFinishBuildMorphTargetData
{
	struct FMorphBuildEntry
	{
		FName MorphTargetName = NAME_None;
		TArray<FMorphTargetLODModel> MorphLODModels;
	};

	virtual ~FFinishBuildMorphTargetData() = default;

	/** Load morph target data in exact DDC [0..N-1] order */
	ENGINE_API virtual void LoadFromMemoryArchive(FMemoryArchive& Ar);

	/** Save morph target data in exact DDC [0..N-1] order from MorphTargetNames and per-LOD MorphTargets maps */
	ENGINE_API static void SaveFromLODModels(
		FMemoryArchive& Ar,
		TConstArrayView<FName> MorphTargetNames,
		const FSkeletalMeshModel& SkelMeshModel,
		int32 MinLODCount = 0);

	/** Returns true when LoadFromMemoryArchive populated build entries from DDC. */
	bool HasMorphBuildEntries() const
	{
		return bApplyMorphTargetsData;
	}

	/** Returns the ordered morph build entries loaded from DDC. */
	TConstArrayView<FMorphBuildEntry> GetMorphBuildEntries() const
	{
		return MorphBuildEntries;
	}

	/** Apply serialized data to skeletal mesh in game thread */
	ENGINE_API virtual void ApplyEditorData(USkeletalMesh* SkeletalMesh, bool bIsSerializeSaving) const;

protected:
	bool bApplyMorphTargetsData = false;
	TArray<FMorphBuildEntry> MorphBuildEntries;
};
#endif
