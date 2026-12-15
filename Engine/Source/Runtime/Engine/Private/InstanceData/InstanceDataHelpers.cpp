// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InstanceData/InstanceDataHelpers.h"
#include "Engine/InstancedStaticMesh.h"
#include "InstanceData/InstanceDataUpdateUtils.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/TypeHash.h"

#if WITH_EDITOR
#include "SceneDefinitions.h"
#endif

uint32 FInstanceDataHelpers::HashPrimitiveLocalToWorld(const FRenderTransform& M, const FVector& PrimitiveWorldSpaceOffset)
{
	// Round to reduce risk of floating point precision causing otherwise same transforms from being considered different
	return HashCombineFast(
		GetTypeHash(FMath::RoundToInt(M.TransformRows[0][0])), GetTypeHash(FMath::RoundToInt(M.TransformRows[0][1])), GetTypeHash(FMath::RoundToInt(M.TransformRows[0][2])),
		GetTypeHash(FMath::RoundToInt(M.TransformRows[1][0])), GetTypeHash(FMath::RoundToInt(M.TransformRows[1][1])), GetTypeHash(FMath::RoundToInt(M.TransformRows[1][2])),
		GetTypeHash(FMath::RoundToInt(M.TransformRows[2][0])), GetTypeHash(FMath::RoundToInt(M.TransformRows[2][1])), GetTypeHash(FMath::RoundToInt(M.TransformRows[2][2])),
		GetTypeHash(FMath::RoundToInt(M.Origin[0])), GetTypeHash(FMath::RoundToInt(M.Origin[1])), GetTypeHash(FMath::RoundToInt(M.Origin[2])),
		GetTypeHash(FMath::RoundToInt(PrimitiveWorldSpaceOffset[0])), GetTypeHash(FMath::RoundToInt(PrimitiveWorldSpaceOffset[1])), GetTypeHash(FMath::RoundToInt(PrimitiveWorldSpaceOffset[2]))
	);
}

void FInstanceDataHelpers::GenerateInstanceRandomIDs(int32 InstancingRandomSeed, const TArray<FInstancedStaticMeshRandomSeed>& AdditionalRandomSeeds, TArrayView<float> OutRandomIDs)
{
	FRandomStream RandomStream(InstancingRandomSeed);
	TArray<FInstancedStaticMeshRandomSeed>::TConstIterator SeedsIt = AdditionalRandomSeeds.CreateConstIterator();
	int32 SeedResetIndex = SeedsIt ? SeedsIt->StartInstanceIndex : INDEX_NONE;
	for (int32 Index = 0; Index < OutRandomIDs.Num(); ++Index)
	{
		if (Index == SeedResetIndex)
		{
			RandomStream = FRandomStream(SeedsIt->RandomSeed);
			++SeedsIt;
			SeedResetIndex = SeedsIt ? SeedsIt->StartInstanceIndex : INDEX_NONE;
		}
		OutRandomIDs[Index] = RandomStream.GetFraction();
	}
}

TArray<float> FInstanceDataHelpers::GenerateInstanceRandomIDs(int32 InstanceCount, int32 InstancingRandomSeed, const TArray<FInstancedStaticMeshRandomSeed>& AdditionalRandomSeeds)
{
	TArray<float> RandomIDs;
	RandomIDs.SetNumUninitialized(InstanceCount);
	GenerateInstanceRandomIDs(InstancingRandomSeed, AdditionalRandomSeeds, RandomIDs);
	return RandomIDs;
}

void FInstanceDataHelpers::InitializeUpdateTaskHeader(FInstanceDataUpdateTaskInfo& TaskInfo, const FInstanceDataBufferHeader& InHeader)
{
	check(!TaskInfo.UpdateTaskHandle.IsValid());
	TaskInfo.InstanceDataBufferHeader = InHeader;
}

void FInstanceDataHelpers::DispatchInstanceDataUpdateTask(const bool bIsUnattached
	, const TSharedRef<FInstanceDataSceneProxy, ESPMode::ThreadSafe>& InDataProxy
	, const FInstanceDataBufferHeader& InHeader
	, TUniqueFunction<void()>&& TaskFunc)
{
	const TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> ProxyPtr = InDataProxy;
	::DispatchInstanceDataUpdateTask(bIsUnattached, ProxyPtr, InHeader
		, [ProxyPtr, InnerTaskFunc = MoveTemp(TaskFunc)]() mutable
		{
			InnerTaskFunc();
		});
}

bool FInstanceDataHelpers::IsInstanceDataGPUOnly(const FInstanceDataSceneProxy& InDataProxy)
{
	const FInstanceSceneDataBuffers* Buffers = InDataProxy.GeInstanceSceneDataBuffers();
	return ensure(Buffers != nullptr) && Buffers->bInstanceDataIsGPUOnly;
}

#if WITH_EDITOR

FInstanceDataHelpers::FSpatialHashResult FInstanceDataHelpers::BuildSpatialHashData(int32 NumInstances, TFunctionRef<FSphereAndScale(int32)> GetWorldSpaceInstanceBounds)
{
	int32 MinLevel = 0;
	static const auto CVarInstanceHierarchyMinCellSize = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.SceneCulling.MinCellSize"));
	if (CVarInstanceHierarchyMinCellSize)
	{
		MinLevel = RenderingSpatialHash::CalcLevel(CVarInstanceHierarchyMinCellSize->GetValueOnAnyThread() - 1.0);
	}

	FSpatialHashSortBuilder SortBuilder;
	SortBuilder.BuildOptimizedSpatialHashOrder(NumInstances, MinLevel, [&GetWorldSpaceInstanceBounds](int32 InstanceIndex)
	{
		return GetWorldSpaceInstanceBounds(InstanceIndex).Sphere;
	});

	// Build reorder table and compress spatial hashes in a single pass over the sorted instances.
	// This logic is extracted from FInstanceDataManager::PrecomputeOptimizationData and
	// FPrimitiveInstanceDataManager::PrecomputeOptimizationData with no behavioral changes.
	FSpatialHashResult Result;
	Result.ReorderTable.SetNumUninitialized(NumInstances);

	FInstanceSceneDataBuffers::FCompressedSpatialHashItem CurrentItem;
	CurrentItem.NumInstances = 0;

	bool bIsIdentityIndexMap = true;

	for (int32 Index = 0; Index < SortBuilder.SortedInstances.Num(); ++Index)
	{
		// Reorder table
		int32 ComponentInstanceIndex = SortBuilder.SortedInstances[Index].InstanceIndex;
		bIsIdentityIndexMap = bIsIdentityIndexMap && (Index == ComponentInstanceIndex);
		Result.ReorderTable[Index] = ComponentInstanceIndex;

		// Append cell-relative bounds
		const FSphereAndScale InstanceBounds = GetWorldSpaceInstanceBounds(ComponentInstanceIndex);
		FSphere CellRelInstanceSphere = InstanceBounds.Sphere;
		CellRelInstanceSphere.Center -= RenderingSpatialHash::CalcWorldCellCenter(SortBuilder.SortedInstances[Index].InstanceLoc);

		const FVector3f Scale = InstanceBounds.Scale.GetAbs();
		const float MinScale = Scale.GetMin();
		const float MaxScale = Scale.GetMax();
		const float ScaleMargin = MaxScale * INSTANCE_CULLING_SCALE_EPSILON;
		const FVector2f MinMaxInstanceScale(FMath::Max(0.0f, MinScale - ScaleMargin), MaxScale + ScaleMargin);

		// Compress consecutive same-location instances into ranges
		bool bSameLoc = CurrentItem.NumInstances > 0 && CurrentItem.Location == SortBuilder.SortedInstances[Index].InstanceLoc;
		if (bSameLoc)
		{
			CurrentItem.NumInstances += 1;
			CurrentItem.ExplicitBounds += FRenderBounds(CellRelInstanceSphere);
			CurrentItem.MinMaxInstanceScale.X = FMath::Min(CurrentItem.MinMaxInstanceScale.X, MinMaxInstanceScale.X);
			CurrentItem.MinMaxInstanceScale.Y = FMath::Max(CurrentItem.MinMaxInstanceScale.Y, MinMaxInstanceScale.Y);
		}
		else
		{
			if (CurrentItem.NumInstances > 0)
			{
				Result.SpatialHashes.Add(CurrentItem);
			}
			CurrentItem.Location = SortBuilder.SortedInstances[Index].InstanceLoc;
			CurrentItem.NumInstances = 1;
			CurrentItem.ExplicitBounds = FRenderBounds(CellRelInstanceSphere);
			CurrentItem.MinMaxInstanceScale = MinMaxInstanceScale;
		}
	}
	if (CurrentItem.NumInstances > 0)
	{
		Result.SpatialHashes.Add(CurrentItem);
	}

	// Don't store a 1:1 mapping
	if (bIsIdentityIndexMap)
	{
		Result.ReorderTable.Reset();
	}

	return Result;
}

#endif