// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderTransform.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR
#include "InstanceDataSceneProxy.h"
#include "Math/Sphere.h"
#include "Math/Vector.h"
#endif

class FInstanceDataSceneProxy;
class FInstanceDataUpdateTaskInfo;
struct FInstanceDataBufferHeader;
struct FInstancedStaticMeshRandomSeed;

/**
 * Shared utility functions for instance data processing.
 * Used by FInstanceDataManager, FPrimitiveInstanceDataManager, and FastGeo to avoid code duplication.
 */
class FInstanceDataHelpers
{
public:
	/**
	 * Hash a primitive transform for spatial hash validation.
	 * Rounds components to int to reduce floating point precision sensitivity.
	 * Used to detect whether a primitive's transform has changed since spatial hashes were computed.
	 */
	ENGINE_API static uint32 HashPrimitiveLocalToWorld(const FRenderTransform& PrimitiveToRelativeWorld, const FVector& PrimitiveWorldSpaceOffset);

	/**
	 * Generate per-instance random IDs using the same deterministic algorithm as UInstancedStaticMeshComponent.
	 * Iterates through instances, advancing a random stream seeded with InstancingRandomSeed,
	 * and resetting the stream at indices specified by AdditionalRandomSeeds.
	 * Fills the provided array in-place. The array must be pre-sized to the desired instance count.
	 */
	ENGINE_API static void GenerateInstanceRandomIDs(int32 InstancingRandomSeed, const TArray<FInstancedStaticMeshRandomSeed>& AdditionalRandomSeeds, TArrayView<float> OutRandomIDs);

	/**
	 * Generate per-instance random IDs and return them as a new array.
	 * @see GenerateInstanceRandomIDs(int32, const TArray<FInstancedStaticMeshRandomSeed>&, TArrayView<float>)
	 */
	ENGINE_API static TArray<float> GenerateInstanceRandomIDs(int32 InstanceCount, int32 InstancingRandomSeed, const TArray<FInstancedStaticMeshRandomSeed>& AdditionalRandomSeeds);

	/**
	 * Initializes the cached header on a newly constructed, unattached FInstanceDataUpdateTaskInfo.
	 * Asserts (where DO_CHECK is enabled) that no update task has been launched yet.
	 */
	ENGINE_API static void InitializeUpdateTaskHeader(FInstanceDataUpdateTaskInfo& TaskInfo, const FInstanceDataBufferHeader& InHeader);

	/**
	 * Dispatches an async instance buffer update task for InDataProxy while retaining a strong proxy reference across the RT handoff and worker task.
	 */
	ENGINE_API static void DispatchInstanceDataUpdateTask(bool bIsUnattached
		, const TSharedRef<FInstanceDataSceneProxy, ESPMode::ThreadSafe>& InDataProxy
		, const FInstanceDataBufferHeader& InHeader, TUniqueFunction<void()>&& TaskFunc);

	/**
	 * Reads the construction-immutable GPU-only flag from InDataProxy without synchronizing in-flight update tasks.
	 * Safe to call from the game thread during proxy construction while an async update task may be queued or running.
	 */
	ENGINE_API static bool IsInstanceDataGPUOnly(const FInstanceDataSceneProxy& InDataProxy);

#if WITH_EDITOR
	/** Result of BuildSpatialHashData, containing the compressed spatial hashes and the instance reorder table. */
	struct FSpatialHashResult
	{
		/** Compressed spatial hash items. Each item represents a contiguous range of instances sharing the same spatial hash cell. */
		TArray<FInstanceSceneDataBuffers::FCompressedSpatialHashItem> SpatialHashes;
		/** Reorder table mapping new index -> original index. Empty if instances were already in optimal order. */
		TArray<int32> ReorderTable;
	};

	/** World-space bounding sphere and transform axis lengths for one instance. */
	struct FSphereAndScale
	{
		FSphere Sphere;
		FVector3f Scale;
	};

	/**
	 * Build compressed spatial hash data from instance world-space spheres.
	 * Sorts instances by spatial locality using FSpatialHashSortBuilder, then compresses
	 * consecutive same-location instances into FCompressedSpatialHashItem ranges.
	 *
	 * @param NumInstances                  Number of instances to process.
	 * @param GetWorldSpaceInstanceBounds   Callback returning the world-space sphere and transform axis lengths for each instance index.
	 * @return Compressed spatial hash items and reorder table.
	 */
	ENGINE_API static FSpatialHashResult BuildSpatialHashData(int32 NumInstances, TFunctionRef<FSphereAndScale(int32)> GetWorldSpaceInstanceBounds);
#endif
};
