// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Stats/Stats.h"
#include "HAL/IConsoleManager.h"
#include "Async/ParallelFor.h"
#include "RHI.h"
#include "RenderResource.h"
#include "ShaderParameters.h"
#include "RendererInterface.h"
#include "Shader.h"
#include "SceneUtils.h"
#include "GlobalShader.h"
#include "DeferredShadingRenderer.h"
#include "ScenePrivate.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "DistanceField/DistanceFieldSceneExtension.h"
#include "ScenePrimitiveDataRenderer.h"
#include "SkyLightSceneProxy.h"
#include "DistanceFieldAtlas.h"
#include "DistanceFieldLightingShared.h"
#include "DistanceFieldAmbientOcclusion.h"
#include "ComponentRecreateRenderStateContext.h"
#include "GlobalDistanceField.h"
#include "HAL/LowLevelMemStats.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "CachedSystemScalabilityCVars.h"
#include "InstanceDataSceneProxy.h"
#include "Lumen/Lumen.h"
#include "Templates/Greater.h"

DECLARE_GPU_STAT(DistanceFields);

extern int32 GDistanceFieldOffsetDataStructure;

float GMeshDistanceFieldsMaxObjectBoundingRadius = 100000;
FAutoConsoleVariableRef CVarMeshDistanceFieldsMaxObjectBoundingRadius(
	TEXT("r.DistanceFields.MaxObjectBoundingRadius"),
	GMeshDistanceFieldsMaxObjectBoundingRadius,
	TEXT("Objects larger than this will not be included in the Mesh Distance Field scene, to improve performance."),
	ECVF_RenderThreadSafe
	);

int32 GDFParallelUpdate = 0;
FAutoConsoleVariableRef CVarDFParallelUpdate(
	TEXT("r.DistanceFields.ParallelUpdate"),
	GDFParallelUpdate,
	TEXT(""),
	ECVF_RenderThreadSafe
);

int32 GDFReverseAtlasAllocationOrder = 0;
FAutoConsoleVariableRef CVarDFReverseAtlasAllocationOrder(
	TEXT("r.DistanceFields.ReverseAtlasAllocationOrder"),
	GDFReverseAtlasAllocationOrder,
	TEXT(""),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* InVariable)
	{
		FGlobalComponentRecreateRenderStateContext Context;
	}),
	ECVF_RenderThreadSafe
);

float GMeshSDFSurfaceBiasExpand = .25f;
FAutoConsoleVariableRef CVarMeshSDFSurfaceBiasExpand(
	TEXT("r.DistanceFields.SurfaceBiasExpand"),
	GMeshSDFSurfaceBiasExpand,
	TEXT("Fraction of a Mesh SDF voxel to expand the surface during intersection.  Expanding the surface improves representation quality, at the cost of over-occlusion."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* InVariable)
	{
		FGlobalComponentRecreateRenderStateContext Context;
	}),
	ECVF_RenderThreadSafe
);

#if ENABLE_LOW_LEVEL_MEM_TRACKER
DECLARE_LLM_MEMORY_STAT(TEXT("DistanceFields"), STAT_DistanceFieldsLLM, STATGROUP_LLMFULL);
DECLARE_LLM_MEMORY_STAT(TEXT("DistanceFields"), STAT_DistanceFieldsSummaryLLM, STATGROUP_LLM);
LLM_DEFINE_TAG(DistanceFields, NAME_None, NAME_None, GET_STATFNAME(STAT_DistanceFieldsLLM), GET_STATFNAME(STAT_DistanceFieldsSummaryLLM));
#endif // ENABLE_LOW_LEVEL_MEM_TRACKER

FDistanceFieldObjectBufferParameters FDistanceFieldSceneExtension::SetupObjectBufferParameters(FRDGBuilder& GraphBuilder) const
{
	FDistanceFieldObjectBufferParameters ObjectBufferParameters;

	ObjectBufferParameters.NumSceneObjects = NumObjectsInBuffer;
	ObjectBufferParameters.NumSceneHeightfieldObjects = HeightFieldObjectBuffers ? NumHeightfieldObjectsInBuffer : 0;

	if (ObjectBufferParameters.NumSceneObjects > 0)
	{
		check(GetCurrentObjectBuffers());
		ObjectBufferParameters.SceneObjectBounds = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(GetCurrentObjectBuffers()->Bounds));
		ObjectBufferParameters.SceneObjectData = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(GetCurrentObjectBuffers()->Data));
	}
	else
	{
		ObjectBufferParameters.SceneObjectBounds = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(FVector4f)));
		ObjectBufferParameters.SceneObjectData = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(FVector4f)));
	}

	if (ObjectBufferParameters.NumSceneHeightfieldObjects > 0)
	{
		check(GetHeightFieldObjectBuffers());
		ObjectBufferParameters.SceneHeightfieldObjectBounds = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(GetHeightFieldObjectBuffers()->Bounds));
		ObjectBufferParameters.SceneHeightfieldObjectData = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(GetHeightFieldObjectBuffers()->Data));
	}
	else
	{
		ObjectBufferParameters.SceneHeightfieldObjectBounds = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(FVector4f)));
		ObjectBufferParameters.SceneHeightfieldObjectData = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(FVector4f)));
	}

	return ObjectBufferParameters;
}

FDistanceFieldAtlasParameters FDistanceFieldSceneExtension::SetupAtlasParameters(FRDGBuilder& GraphBuilder) const
{
	FDistanceFieldAtlasParameters SceneParameters;

	if (DistanceFieldBrickVolumeTexture)
	{
		SceneParameters.SceneDistanceFieldAssetData = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(AssetDataBuffer));

		if (GDistanceFieldOffsetDataStructure == 0 || GDistanceFieldOffsetDataStructure == 1)
		{
			if (IndirectionTable)
			{
				FRDGBufferRef IndirectionTableRDG = GraphBuilder.RegisterExternalBuffer(IndirectionTable);

				if (GDistanceFieldOffsetDataStructure == 0)
				{
					SceneParameters.DistanceFieldIndirectionTable = GraphBuilder.CreateSRV(IndirectionTableRDG);
				}
				else
				{
					SceneParameters.DistanceFieldIndirection2Table = GraphBuilder.CreateSRV(IndirectionTableRDG, PF_A2B10G10R10);
				}
			}
		}
		else if (IndirectionAtlas)
		{
			SceneParameters.DistanceFieldIndirectionAtlas = GraphBuilder.RegisterExternalTexture(IndirectionAtlas);
		}

		SceneParameters.DistanceFieldBrickTexture = GraphBuilder.RegisterExternalTexture(DistanceFieldBrickVolumeTexture);
		SceneParameters.DistanceFieldSampler = TStaticSamplerState<SF_Bilinear,AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();

		SceneParameters.DistanceFieldBrickSize = FVector3f(DistanceField::BrickSize);
		SceneParameters.DistanceFieldUniqueDataBrickSize = FVector3f(DistanceField::UniqueDataBrickSize);
		SceneParameters.DistanceFieldBrickAtlasSizeInBricks = BrickTextureDimensionsInBricks;
		SceneParameters.DistanceFieldBrickAtlasMask = BrickTextureDimensionsInBricks - FIntVector(1);
		SceneParameters.DistanceFieldBrickAtlasSizeLog2 = FIntVector(
			FMath::FloorLog2(BrickTextureDimensionsInBricks.X),
			FMath::FloorLog2(BrickTextureDimensionsInBricks.Y),
			FMath::FloorLog2(BrickTextureDimensionsInBricks.Z));
		SceneParameters.DistanceFieldBrickAtlasTexelSize = FVector3f(1.0f) / FVector3f(BrickTextureDimensionsInBricks * DistanceField::BrickSize);

		SceneParameters.DistanceFieldBrickAtlasHalfTexelSize = 0.5f * SceneParameters.DistanceFieldBrickAtlasTexelSize;
		SceneParameters.DistanceFieldUniqueDataBrickSizeInAtlasTexels = SceneParameters.DistanceFieldUniqueDataBrickSize * SceneParameters.DistanceFieldBrickAtlasTexelSize;

		SceneParameters.DistanceFieldBrickOffsetToAtlasUVScale = GDistanceFieldOffsetDataStructure == 0 ?
			SceneParameters.DistanceFieldBrickSize * SceneParameters.DistanceFieldBrickAtlasTexelSize :
			SceneParameters.DistanceFieldBrickSize * SceneParameters.DistanceFieldBrickAtlasTexelSize * (DistanceField::MaxIndirectionDimension - 1);
	}
	else
	{
		// Valid dummies rather than nullptrs to prevent crashes in e.g., capsule shadow CS when r.DistanceFields=0.
		SceneParameters.SceneDistanceFieldAssetData = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(FVector4f)));
		SceneParameters.DistanceFieldIndirectionTable = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(uint32)));
		SceneParameters.DistanceFieldIndirection2Table = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultBuffer(GraphBuilder, sizeof(FVector4f), FUintVector4(0, 0, 0, 0)), PF_A32B32G32R32F);
		SceneParameters.DistanceFieldIndirectionAtlas = GSystemTextures.GetVolumetricBlackDummy(GraphBuilder);
		SceneParameters.DistanceFieldBrickTexture = GSystemTextures.GetVolumetricBlackDummy(GraphBuilder);
		SceneParameters.DistanceFieldSampler = TStaticSamplerState<SF_Bilinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
	}

	return SceneParameters;
}

const uint32 UpdateObjectsGroupSize = 64;

struct FParallelUpdateRangeDFO
{
	int32 ItemStart;
	int32 ItemCount;
};

struct FParallelUpdateRangesDFO
{
	FParallelUpdateRangeDFO Range[4];
};

// TODO: Improve and move to shared utility location.
static int32 PartitionUpdateRangesDFO(FParallelUpdateRangesDFO& Ranges, int32 ItemCount, bool bAllowParallel)
{
	if (ItemCount < 256 || !bAllowParallel)
	{
		Ranges.Range[0].ItemStart = 0;
		Ranges.Range[0].ItemCount = ItemCount;
		return 1;
	}

	const int32 RangeCount = Align(ItemCount, 4) >> 2;

	Ranges.Range[0].ItemCount = RangeCount;
	Ranges.Range[1].ItemCount = RangeCount;
	Ranges.Range[2].ItemCount = RangeCount;

	Ranges.Range[0].ItemStart = 0;
	Ranges.Range[1].ItemStart = RangeCount;
	Ranges.Range[2].ItemStart = RangeCount * 2;
	Ranges.Range[3].ItemStart = RangeCount * 3;
	Ranges.Range[3].ItemCount = ItemCount - Ranges.Range[3].ItemStart;

	return Ranges.Range[3].ItemCount > 0 ? 4 : 3;
}

void AddModifiedBounds(FDistanceFieldSceneExtension& DistanceFieldSceneData, FGlobalDFCacheType CacheType, const FBox& Bounds)
{
	DistanceFieldSceneData.PrimitiveModifiedBounds[CacheType].Add(Bounds);
}

static void RemoveDistanceFieldInstance(int32 RemoveIndex, FDistanceFieldSceneExtension& DistanceFieldSceneData, FDistanceFieldSceneExtension::FRegistrationsWriteView& RegistrationsRW)
{
	const int32 MoveFromIndex = DistanceFieldSceneData.PrimitiveInstanceMapping.Num() - 1;

	if (RemoveIndex < MoveFromIndex)
	{
		FPrimitiveAndInstance& PrimitiveAndInstanceBeingMoved = DistanceFieldSceneData.PrimitiveInstanceMapping[MoveFromIndex];

		// Fixup indices of the primitive that is being moved
		check(PrimitiveAndInstanceBeingMoved.ScenePrimitiveId.IsValid());
		FDistanceFieldRegistration& MovedRegistration = RegistrationsRW[PrimitiveAndInstanceBeingMoved.ScenePrimitiveId];
		check(MovedRegistration.InstanceIndices.Num() > 0);
		MovedRegistration.InstanceIndices[PrimitiveAndInstanceBeingMoved.InstanceIndex] = RemoveIndex;
	}

	DistanceFieldSceneData.PrimitiveInstanceMapping.RemoveAtSwap(RemoveIndex, EAllowShrinking::No);

	if(!DistanceFieldSceneData.IndicesToUpdateInObjectBuffersSet.Contains(RemoveIndex))
	{
		DistanceFieldSceneData.IndicesToUpdateInObjectBuffers.Add(RemoveIndex);
		DistanceFieldSceneData.IndicesToUpdateInObjectBuffersSet.Add(RemoveIndex);
	}
}

void FDistanceFieldSceneExtension::ProcessDistanceFieldObjectRemoves(FRegistrationsWriteView& RegistrationsRW, const TArray<FPrimitiveRemoveInfo>& Removes, TArray<FSetElementId>& DistanceFieldAssetRemoves)
{
	if (Removes.Num() > 0)
	{
		TArray<int32, SceneRenderingAllocator> PendingRemoveInstanceIndices;
		TBitArray<SceneRenderingBitArrayAllocator> FreedAssetMask(false, AssetStateArray.GetMaxIndex());
		bool bAnyAssetFreed = false;

		for (int32 RemoveIndex = 0; RemoveIndex < Removes.Num(); RemoveIndex++)
		{
			const FPrimitiveRemoveInfo& PrimitiveRemoveInfo = Removes[RemoveIndex];

			FSetElementId AssetSetId = AssetStateArray.FindId(PrimitiveRemoveInfo.DistanceFieldDataId);
			check(AssetSetId.IsValidId());
			FDistanceFieldAssetState& AssetState = AssetStateArray[AssetSetId];
			AssetState.RefCount--;

			if (AssetState.RefCount == 0)
			{
				DistanceFieldAssetRemoves.Add(AssetSetId);
				FreedAssetMask[AssetSetId.AsInteger()] = true;
				bAnyAssetFreed = true;
			}
		}

		if (bAnyAssetFreed)
		{
			// Purge queued adds for the freed assets - the pending queues span scene updates, and a stale add would dereference freed built data.
			PendingAssetAdds.RemoveAll([&FreedAssetMask](const FDistanceFieldAssetMipId& MipId)
			{
				return FreedAssetMask[MipId.AssetId.AsInteger()];
			});
		}

		for (int32 RemoveIndex = 0; RemoveIndex < Removes.Num(); RemoveIndex++)
		{
			const FPrimitiveRemoveInfo& PrimitiveRemoveInfo = Removes[RemoveIndex];

			// Can't dereference the primitive here, it may have already been deleted
			const TArray<int32, TInlineAllocator<1>>& DistanceFieldInstanceIndices = PrimitiveRemoveInfo.DistanceFieldInstanceIndices;

			for (int32 RemoveInstanceIndex = 0; RemoveInstanceIndex < DistanceFieldInstanceIndices.Num(); RemoveInstanceIndex++)
			{
				const int32 InstanceIndex = DistanceFieldInstanceIndices[RemoveInstanceIndex];

				// InstanceIndex will be -1 with zero scale meshes
				if (InstanceIndex >= 0)
				{
					// Mark region covered by instance in global distance field as modified
					FGlobalDFCacheType CacheType = PrimitiveRemoveInfo.bOftenMoving ? GDF_Full : GDF_MostlyStatic;
					AddModifiedBounds(*this, CacheType, PrimitiveInstanceMapping[InstanceIndex].GetWorldBounds());

					// Add individual instances to temporary array for processing in the next pass
					PendingRemoveInstanceIndices.Add(InstanceIndex);
				}
			}
		}

		if (PendingRemoveInstanceIndices.Num() > 0)
		{
			check(PrimitiveInstanceMapping.Num() >= PendingRemoveInstanceIndices.Num());

			// Sort from largest to smallest so we can safely RemoveAtSwap without invalidating indices in this array
			PendingRemoveInstanceIndices.Sort(TGreater<int32>());

			for (int32 RemoveIndex : PendingRemoveInstanceIndices)
			{
				RemoveDistanceFieldInstance(RemoveIndex, *this, RegistrationsRW);
			}

			PendingRemoveInstanceIndices.Reset();
		}
	}
}

void LogDistanceFieldUpdate(FPrimitiveSceneInfo const* PrimitiveSceneInfo, float BoundingRadius, bool bIsAddOperation)
{
	extern int32 GGlobalDistanceFieldDebugLogModifiedPrimitives;

	if (GGlobalDistanceFieldDebugLogModifiedPrimitives == 1
		|| (GGlobalDistanceFieldDebugLogModifiedPrimitives == 2 && !PrimitiveSceneInfo->Proxy->IsOftenMoving()))
	{
		UE_LOGF(LogDistanceField, Log,
			"Global Distance Field %ls primitive %ls %ls %ls bounding radius %.1f",
			PrimitiveSceneInfo->Proxy->IsOftenMoving() ? TEXT("Movable") : TEXT("CACHED"),
			(bIsAddOperation ? TEXT("add") : TEXT("update")),
			*PrimitiveSceneInfo->Proxy->GetOwnerName().ToString(),
			*PrimitiveSceneInfo->Proxy->GetResourceName().ToString(),
			BoundingRadius);
	}
}

/** Gathers the information needed to represent a single object's distance field and appends it to the upload buffers. */
static void ProcessPrimitiveUpdate(
	bool bIsAddOperation,
	FDistanceFieldSceneExtension& DistanceFieldSceneData,
	FDistanceFieldSceneExtension::FRegistrationsWriteView& RegistrationsRW,
	SceneData::FPrimitiveId ScenePrimitiveId,
	FPrimitiveSceneInfo* PrimitiveSceneInfo,
	TArray<FMatrix>& InstanceLocalToWorldTmpStorage,
	TArray<FDistanceFieldAssetMipId>& DistanceFieldAssetAdds,
	TArray<FSetElementId>& DistanceFieldAssetRemoves)
{
	const FPrimitiveSceneProxy* Proxy = PrimitiveSceneInfo->Proxy;

	InstanceLocalToWorldTmpStorage.Reset();

	const FDistanceFieldVolumeData* DistanceFieldData = nullptr;
	float SelfShadowBias;
	Proxy->GetDistanceFieldAtlasData(DistanceFieldData, SelfShadowBias);

	TConstArrayView<FMatrix> InstanceLocalToWorldTransforms;
	const FInstanceSceneDataBuffers* InstanceData = PrimitiveSceneInfo->GetInstanceSceneDataBuffers();
	if (InstanceData)
	{
		// GPU-only instance data not currently supported - instances must be available on CPU.
		check(!InstanceData->IsInstanceDataGPUOnly());

		for (int32 InstanceIndex = 0; InstanceIndex < InstanceData->GetNumInstances(); ++InstanceIndex)
		{
			InstanceLocalToWorldTmpStorage.Add(InstanceData->GetInstanceToWorld(InstanceIndex));
		}
		InstanceLocalToWorldTransforms = InstanceLocalToWorldTmpStorage;
	}
	else
	{
		InstanceLocalToWorldTransforms = MakeArrayView(&Proxy->GetLocalToWorld(), 1);
	}

	if (DistanceFieldData && DistanceFieldData->IsValid() && InstanceLocalToWorldTransforms.Num() > 0)
	{
		const float BoundingRadius = Proxy->GetBounds().SphereRadius;
		const FGlobalDFCacheType CacheType = Proxy->IsOftenMoving() ? GDF_Full : GDF_MostlyStatic;

		// Proxy bounds are only useful if single instance
		if (InstanceLocalToWorldTransforms.Num() > 1 || BoundingRadius < GMeshDistanceFieldsMaxObjectBoundingRadius)
		{
			FDistanceFieldRegistration& Registration = RegistrationsRW[ScenePrimitiveId];

			if (bIsAddOperation)
			{
				Registration.InstanceIndices.Empty(InstanceLocalToWorldTransforms.Num());
				Registration.InstanceIndices.AddZeroed(InstanceLocalToWorldTransforms.Num());
				Registration.bSupportsDistanceFieldRepresentation = true;

				const uint64 DistanceFieldDataId = DistanceFieldData->GetId();
				Registration.DataId = DistanceFieldDataId;

				FSetElementId AddSetId = DistanceFieldSceneData.AssetStateArray.FindId(DistanceFieldDataId);

				if (AddSetId.IsValidId())
				{
					FDistanceFieldAssetState& AssetState = DistanceFieldSceneData.AssetStateArray[AddSetId];
					AssetState.RefCount++;

					if (AssetState.RefCount == 1)
					{
						DistanceFieldAssetRemoves.Remove(AddSetId);

						// Re-queue if the original add was dropped before it was atlas-processed.
						if (AssetState.ReversedMips.IsEmpty())
						{
							DistanceFieldAssetAdds.Add(FDistanceFieldAssetMipId(AddSetId));
						}
					}

					check(AssetState.BuiltDataId == DistanceFieldDataId);
				}
				else
				{
					FDistanceFieldAssetState NewAssetState;
					NewAssetState.RefCount = 1;
					NewAssetState.BuiltData = DistanceFieldData;
					NewAssetState.BuiltDataId = DistanceFieldDataId;
					FSetElementId AssetSetId = DistanceFieldSceneData.AssetStateArray.Add(NewAssetState);
					DistanceFieldAssetAdds.Add(FDistanceFieldAssetMipId(AssetSetId));
				}
			}

			// Instances keep their asset's id, so object uploads never look up AssetStateArray while the atlas update changes it.
			const FSetElementId InstanceAssetSetId = DistanceFieldSceneData.AssetStateArray.FindId(DistanceFieldData->GetId());
			check(InstanceAssetSetId.IsValidId());

			for (int32 TransformIndex = 0; TransformIndex < InstanceLocalToWorldTransforms.Num(); TransformIndex++)
			{
				const int32 bNewInstance = bIsAddOperation || (Registration.InstanceIndices[TransformIndex] == -1);

				const bool bInstanceCountOverflow = bNewInstance && (DistanceFieldSceneData.PrimitiveInstanceMapping.Num() + 1 > MAX_INSTANCE_ID);

				static bool bWarnOnce = true;
				if (bInstanceCountOverflow && bWarnOnce)
				{
					bWarnOnce = false;
					UE_LOGF(LogDistanceField, Warning, "Max instance count in Distance Field Scene reached. New instances might not be represented.");
				}

				const FMatrix LocalToWorld = InstanceLocalToWorldTransforms[TransformIndex];

				const FMatrix::FReal MinScale = LocalToWorld.GetMinimumAxisScale();

				// Don't include degenerate instances or when instance count limit is reached
				if (MinScale < 0.0001f || bInstanceCountOverflow)
				{
					if (!bNewInstance)
					{
						// remove existing instance
						const int32 RemoveIndex = Registration.InstanceIndices[TransformIndex];
						RemoveDistanceFieldInstance(RemoveIndex, DistanceFieldSceneData, RegistrationsRW);
					}

					Registration.InstanceIndices[TransformIndex] = -1;
					continue;
				}

				uint32 UploadIndex;

				if (bNewInstance)
				{
					UploadIndex = DistanceFieldSceneData.PrimitiveInstanceMapping.Num();
				}
				else
				{
					UploadIndex = Registration.InstanceIndices[TransformIndex];
				}

				if (!DistanceFieldSceneData.IndicesToUpdateInObjectBuffersSet.Contains(UploadIndex))
				{
					DistanceFieldSceneData.IndicesToUpdateInObjectBuffers.Add(UploadIndex);
					DistanceFieldSceneData.IndicesToUpdateInObjectBuffersSet.Add(UploadIndex);
				}

				const FBox WorldBounds = ((FBox)DistanceFieldData->LocalSpaceMeshBounds).TransformBy(LocalToWorld);

				if (bNewInstance)
				{
					const int32 MappingIndex = DistanceFieldSceneData.PrimitiveInstanceMapping.Add(FPrimitiveAndInstance(LocalToWorld, WorldBounds, ScenePrimitiveId, TransformIndex, InstanceAssetSetId));
					check(MappingIndex == (int32)UploadIndex);
					Registration.InstanceIndices[TransformIndex] = UploadIndex;

					AddModifiedBounds(DistanceFieldSceneData, CacheType, WorldBounds);
					LogDistanceFieldUpdate(PrimitiveSceneInfo, BoundingRadius, bIsAddOperation);
				}
				else
				{
					const int32 InstanceIndex = Registration.InstanceIndices[TransformIndex];
					check(InstanceIndex >= 0);

					FPrimitiveAndInstance& Mapping = DistanceFieldSceneData.PrimitiveInstanceMapping[InstanceIndex];
					Mapping.AssetSetId = InstanceAssetSetId;

					const FMatrix PrevLocalToWorld = Mapping.GetLocalToWorld();
					const FBox PrevWorldBounds = Mapping.GetWorldBounds();

					// Filter out global distance field updates which were too small
					if (!PrevWorldBounds.GetExtent().Equals(WorldBounds.GetExtent(), 0.01f)
						|| !PrevLocalToWorld.Equals(LocalToWorld, 0.01f))
					{
						// decide if we want to make a single global distance field update or two updates for large movement (teleport) case
						const FBox MergedBounds = PrevWorldBounds + WorldBounds;
						const FVector MergedExtentIncrease = MergedBounds.GetExtent() - PrevWorldBounds.GetExtent() - WorldBounds.GetExtent();
						if (MergedExtentIncrease.GetMax() < 100.0f)
						{
							AddModifiedBounds(DistanceFieldSceneData, CacheType, MergedBounds);
						}
						else
						{
							AddModifiedBounds(DistanceFieldSceneData, CacheType, PrevWorldBounds);
							AddModifiedBounds(DistanceFieldSceneData, CacheType, WorldBounds);
						}
						LogDistanceFieldUpdate(PrimitiveSceneInfo, BoundingRadius, bIsAddOperation);

						Mapping.SetTransformAndBounds(LocalToWorld, WorldBounds);
					}
				}
			}
		}
		else
		{
			UE_LOGF(LogDistanceField,Verbose,"Primitive %ls %ls excluded due to huge bounding radius %f", *Proxy->GetOwnerName().ToString(), *Proxy->GetResourceName().ToString(), BoundingRadius);
		}
	}
}

bool bVerifySceneIntegrity = false;

void FDistanceFieldSceneExtensionUpdater::ProcessPendingOperations()
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_ProcessDistanceFieldPendingOperations);

	FDistanceFieldSceneExtension& Ext = *Extension;
	FScene& Scene = Ext.Scene;

	{
		auto RegistrationsRW = Ext.Registrations.GetWriteView();
		const auto SceneInfos = Scene.PrimitiveData.SceneInfos.GetReadView();

		// Consume remove requests from the live registrations; deleted primitives were snapshotted in PreSceneUpdate.
		auto RemoveFilter = Scene.PrimitiveData.MakeFilter()
			.Dirty(Ext.PendingRemovePrimitives);

		for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(RemoveFilter))
		{
			FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneInfos[ScenePrimitiveId];

			if (!PrimitiveSceneInfo || !RegistrationsRW.Contains(ScenePrimitiveId))
			{
				continue;
			}

			FDistanceFieldRegistration& Registration = RegistrationsRW[ScenePrimitiveId];

			if (Registration.InstanceIndices.IsEmpty())
			{
				continue;
			}

			if (Registration.bSupportsDistanceFieldRepresentation)
			{
				PrimitiveRemoves.Add(FPrimitiveRemoveInfo(PrimitiveSceneInfo, Registration));
			}

			if (Registration.bSupportsHeightfieldRepresentation)
			{
				// Balances the allocation made when the registration was created.
				Ext.RemoveHeightFieldAtlasAllocations(PrimitiveSceneInfo);
				HeightFieldRemoves.Add(FHeightFieldPrimitiveRemoveInfo(PrimitiveSceneInfo, Registration));
			}

			Registration = FDistanceFieldRegistration();
		}

		// Process removes before adds, as the adds will overwrite primitive allocation info
		// This also prevents re-uploading distance fields on render state recreation
		Ext.ProcessDistanceFieldObjectRemoves(RegistrationsRW, PrimitiveRemoves, Ext.PendingAssetRemoves);

		TArray<FMatrix> InstanceLocalToPrimitiveTransforms;
		TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator> HeightFieldAdds;

		auto AddedFilter = Scene.PrimitiveData.MakeFilter()
			.IncludeAdded();

		for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(AddedFilter))
		{
			FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneInfos[ScenePrimitiveId];

			if (!PrimitiveSceneInfo || !FDistanceFieldSceneExtension::IncludePrimitiveInSceneData(Ext.bTrackAllPrimitives, PrimitiveSceneInfo->Proxy))
			{
				continue;
			}

			if (PrimitiveSceneInfo->Proxy->SupportsHeightfieldRepresentation())
			{
				HeightFieldAdds.Add(PrimitiveSceneInfo);
			}

			if (PrimitiveSceneInfo->Proxy->SupportsDistanceFieldRepresentation())
			{
				ProcessPrimitiveUpdate(
					true,
					Ext,
					RegistrationsRW,
					ScenePrimitiveId,
					PrimitiveSceneInfo,
					InstanceLocalToPrimitiveTransforms,
					Ext.PendingAssetAdds,
					Ext.PendingAssetRemoves);
			}
		}

		// Predicates are re-evaluated since dirty bits cannot be unmarked; requests without a live registration are re-adds, transform/bounds dirt only ever updates.
		auto UpdateFilter = Scene.PrimitiveData.MakeFilter()
			.Dirty(Ext.PendingUpdatePrimitives)
			.Dirty(Scene.PrimitiveData.Transforms)
			.Dirty(Scene.PrimitiveData.PrimitiveBounds);

		for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(UpdateFilter))
		{
			FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneInfos[ScenePrimitiveId];

			if (!PrimitiveSceneInfo || !FDistanceFieldSceneExtension::IncludePrimitiveInSceneData(Ext.bTrackAllPrimitives, PrimitiveSceneInfo->Proxy))
			{
				continue;
			}

			// Added primitives land in the Transforms mask via seeding; they were registered above.
			if (Scene.PrimitiveData.DirtyState.IsAdded(ScenePrimitiveId))
			{
				continue;
			}

			const bool bRegistered = RegistrationsRW.Contains(ScenePrimitiveId) && !RegistrationsRW[ScenePrimitiveId].InstanceIndices.IsEmpty();

			// Transform dirt on unregistered primitives (e.g. hidden movers) must not re-add.
			if (!bRegistered && !Ext.PendingUpdatePrimitives.IsDirty(ScenePrimitiveId))
			{
				continue;
			}

			if (PrimitiveSceneInfo->Proxy->SupportsHeightfieldRepresentation() && !bRegistered)
			{
				HeightFieldAdds.Add(PrimitiveSceneInfo);
			}

			// Registered primitives update what was registered; only re-adds consult the proxy.
			const bool bSupportsDistanceField = bRegistered
				? RegistrationsRW[ScenePrimitiveId].bSupportsDistanceFieldRepresentation
				// TODO: In the future all DF data should flow via state stream to scene data arrays, making this a dirty dependency as well
				: PrimitiveSceneInfo->Proxy->SupportsDistanceFieldRepresentation();

			if (bSupportsDistanceField)
			{
				ProcessPrimitiveUpdate(
					!bRegistered,
					Ext,
					RegistrationsRW,
					ScenePrimitiveId,
					PrimitiveSceneInfo,
					InstanceLocalToPrimitiveTransforms,
					Ext.PendingAssetAdds,
					Ext.PendingAssetRemoves);
			}
		}

		Ext.ProcessPendingHeightFieldPrimitiveAddAndRemoveOps(RegistrationsRW, HeightFieldRemoves, HeightFieldAdds);
	}

	if (bVerifySceneIntegrity)
	{
		QUICK_SCOPE_CYCLE_COUNTER(STAT_UpdateObjectData_VerifyIntegrity);
		Ext.VerifyIntegrity();
	}
}

void FDistanceFieldSceneExtension::UpdateDistanceFieldObjectBuffers(
	FRDGBuilder& GraphBuilder,
	TArray<FDistanceFieldAssetMipId>& DistanceFieldAssetAdds,
	TArray<FSetElementId>& DistanceFieldAssetRemoves)
{
	// Mask should be set in FSceneRenderer::PrepareDistanceFieldScene before calling this
	check(GraphBuilder.RHICmdList.GetGPUMask() == FRHIGPUMask::All());

	const bool bExecuteInParallel = GDFParallelUpdate != 0 && FApp::ShouldUseThreadingForPerformance();

	DistanceFieldAssetAdds = MoveTemp(PendingAssetAdds);
	DistanceFieldAssetRemoves = MoveTemp(PendingAssetRemoves);

	if (HasPendingUploads())
	{
		QUICK_SCOPE_CYCLE_COUNTER(STAT_UpdateDistanceFieldObjectBuffers);
		RDG_EVENT_SCOPE(GraphBuilder, "UpdateDistanceFieldObjectBuffers");

		if (ObjectBuffers == nullptr)
		{
			ObjectBuffers = new FDistanceFieldObjectBuffers();
		}

		// Upload buffer changes
		{
			QUICK_SCOPE_CYCLE_COUNTER(STAT_UploadDistanceFieldObjectDataAndBounds);

			// Upload DF object data and bounds
			check(PrimitiveInstanceMapping.Num() <= MAX_INSTANCE_ID);

			const uint32 NumDFObjectsRoundedUp = FMath::RoundUpToPowerOfTwo(PrimitiveInstanceMapping.Num());

			const uint32 DFObjectDataNumBytes = NumDFObjectsRoundedUp * GDistanceFieldObjectDataStride * sizeof(FVector4f);
			FRDGBuffer* DFObjectDataBuffer = ResizeStructuredBufferIfNeeded(GraphBuilder, ObjectBuffers->Data, DFObjectDataNumBytes, TEXT("DistanceFields.DFObjectData"));

			const uint32 DFObjectBoundsNumBytes = NumDFObjectsRoundedUp * GDistanceFieldObjectBoundsStride * sizeof(FVector4f);
			FRDGBuffer* DFObjectBoundsBuffer = ResizeStructuredBufferIfNeeded(GraphBuilder, ObjectBuffers->Bounds, DFObjectBoundsNumBytes, TEXT("DistanceFields.DFObjectBounds"));

			// Limit number of distance field object uploads per frame to 2M
			// The bottleneck is GetMaxUploadBufferElements() used by FRDGScatterUploadBuffer
			// This is not expected to be hit during gameplay.
			static const int32 MAX_NUM_DISTANCE_FIELD_OBJECT_UPLOADS = (2 << 20);

			check(IndicesToUpdateInObjectBuffers.Num() == IndicesToUpdateInObjectBuffersSet.Num());

			const int32 NumDFObjectUploads = FMath::Min(IndicesToUpdateInObjectBuffers.Num(), MAX_NUM_DISTANCE_FIELD_OBJECT_UPLOADS);

			static FCriticalSection DFUpdateCS;

			if (NumDFObjectUploads > 0)
			{
				FRDGScatterUploader* DataUploader = UploadDistanceFieldDataBuffer.Begin(GraphBuilder, DFObjectDataBuffer, NumDFObjectUploads, GDistanceFieldObjectDataStride * sizeof(FVector4f), TEXT("DistanceFields.DFObjectDataUploadBuffer"));
				FRDGScatterUploader* BoundsUploader = UploadDistanceFieldBoundsBuffer.Begin(GraphBuilder, DFObjectBoundsBuffer, NumDFObjectUploads, GDistanceFieldObjectBoundsStride * sizeof(FVector4f), TEXT("DistanceFields.DFObjectBoundsUploadBuffer"));

				TArray<int32> PendingIndices = MoveTemp(IndicesToUpdateInObjectBuffers);
				IndicesToUpdateInObjectBuffersSet.Reset();

				// Uploads over the limit stay queued for the next update.
				if (PendingIndices.Num() > NumDFObjectUploads)
				{
					IndicesToUpdateInObjectBuffers.Append(MakeArrayView(PendingIndices).RightChop(NumDFObjectUploads));

					for (int32 Index : IndicesToUpdateInObjectBuffers)
					{
						IndicesToUpdateInObjectBuffersSet.Add(Index);
					}
				}

				// The upload task reads copies of the instance mappings, so later scene updates can change the mappings while it runs.
				TArray<int32> UploadIndices;
				TArray<FPrimitiveAndInstance> UploadMappings;
				UploadIndices.Reserve(NumDFObjectUploads);
				UploadMappings.Reserve(NumDFObjectUploads);

				for (int32 Index : MakeArrayView(PendingIndices).Left(NumDFObjectUploads))
				{
					checkf(Index >= 0, TEXT("Invalid instances should've been skipped in ProcessPrimitiveUpdate(...)"));

					if (Index >= PrimitiveInstanceMapping.Num())
					{
						continue;
					}

					UploadIndices.Add(Index);
					UploadMappings.Add(PrimitiveInstanceMapping[Index]);
				}

				FParallelUpdateRangesDFO ParallelRanges;

				int32 RangeCount = PartitionUpdateRangesDFO(ParallelRanges, UploadIndices.Num(), bExecuteInParallel);

				auto WriteUploads =
					[ParallelRanges, UploadIndices = MoveTemp(UploadIndices), UploadMappings = MoveTemp(UploadMappings), DataUploader, BoundsUploader, RangeCount](int32 RangeIndex, const auto& PrimitiveBounds, const auto& InstanceDataAllocations, const auto& PrimitiveSceneProxies)
					{
						for (int32 ItemIndex = ParallelRanges.Range[RangeIndex].ItemStart; ItemIndex < ParallelRanges.Range[RangeIndex].ItemStart + ParallelRanges.Range[RangeIndex].ItemCount; ++ItemIndex)
						{
							const int32 Index = UploadIndices[ItemIndex];

							const FPrimitiveAndInstance& PrimAndInst = UploadMappings[ItemIndex];
							const FPrimitiveSceneProxy* PrimitiveSceneProxy = PrimitiveSceneProxies[PrimAndInst.ScenePrimitiveId];

							if (RangeCount > 1)
							{
								DFUpdateCS.Lock();
							}

							FVector4f* UploadObjectData = (FVector4f*)DataUploader->Add_GetRef(Index);
							FVector4f* UploadObjectBounds = (FVector4f*)BoundsUploader->Add_GetRef(Index);

							if (RangeCount > 1)
							{
								DFUpdateCS.Unlock();
							}

							const FDistanceFieldVolumeData* DistanceFieldData = nullptr;
							float SelfShadowBias;
							PrimitiveSceneProxy->GetDistanceFieldAtlasData(DistanceFieldData, SelfShadowBias);

							const FBox3f LocalSpaceMeshBounds = DistanceFieldData->LocalSpaceMeshBounds;

							// Uniformly scale our Volume space to lie within [-1, 1] at the max extent
							// This is mirrored in the SDF encoding
							const FBox3f::FReal LocalToVolumeScale = 1.0f / LocalSpaceMeshBounds.GetExtent().GetMax();

							const FDFVector3 WorldPosition(PrimAndInst.Origin + FVector(PrimAndInst.WorldBoundsRelativeToOrigin.GetCenter()));

							FMatrix44f LocalToRelativeWorld = FDFMatrix::MakeToRelativeWorldMatrix(WorldPosition.High, PrimAndInst.GetLocalToWorld()).M;
							FMatrix44f RelativeWorldToLocal = FMatrix44f(LocalToRelativeWorld.InverseFast());

							{
								const FPrimitiveBounds& PrimBounds = PrimitiveBounds[PrimAndInst.ScenePrimitiveId];
								float MinDrawDist2 = FMath::Square(PrimBounds.MinDrawDistance);
								// For IEEE compatible machines, float operations goes to inf if overflow
								// In this case, it will effectively disable max draw distance culling
								float MaxDrawDist = FMath::Max(PrimBounds.MaxCullDistance, 0.f) * GetCachedScalabilityCVars().ViewDistanceScale;

								UploadObjectBounds[0] = FVector4f(WorldPosition.High, MinDrawDist2);
								UploadObjectBounds[1] = FVector4f(WorldPosition.Low, 0.0f);
								// Bypass NaN checks in FVector4f ctor
								UploadObjectBounds[1].W = MaxDrawDist * MaxDrawDist;

								const FGlobalDFCacheType CacheType = PrimitiveSceneProxy->IsOftenMoving() ? GDF_Full : GDF_MostlyStatic;
								const bool bOftenMoving = CacheType == GDF_Full;
								const bool bCastShadow = PrimitiveSceneProxy->CastsDynamicShadow();
								const bool bIsNaniteMesh = PrimitiveSceneProxy->IsNaniteMesh();
								const bool bEmissiveLightSource = PrimitiveSceneProxy->IsEmissiveLightSource();
								const bool bVisible = PrimitiveSceneProxy->IsDrawnInGame(); // Distance field object can be invisible in main view, but cast shadows
								const bool bAffectIndirectLightingWhileHidden = PrimitiveSceneProxy->AffectsIndirectLightingWhileHidden();

								uint32 Flags = 0;
								Flags |= bOftenMoving ? 1u : 0;
								Flags |= bCastShadow ? 2u : 0;
								Flags |= bIsNaniteMesh ? 4u : 0;
								Flags |= bEmissiveLightSource ? 8u : 0;
								Flags |= bVisible ? 16u : 0;
								Flags |= bAffectIndirectLightingWhileHidden ? 32u : 0;

								const FVector3f BoundsExtent = PrimAndInst.WorldBoundsRelativeToOrigin.GetExtent();
								FVector4f ObjectWorldExtentAndFlags(BoundsExtent, 0.0f);
								ObjectWorldExtentAndFlags.W = *(const float*)&Flags;
								UploadObjectBounds[2] = ObjectWorldExtentAndFlags;
							}

							const FMatrix44f VolumeToRelativeWorld = FScaleMatrix44f(1.0f / LocalToVolumeScale) * FTranslationMatrix44f(LocalSpaceMeshBounds.GetCenter()) * LocalToRelativeWorld;
							const FMatrix44f RelativeWorldToVolume = RelativeWorldToLocal * FTranslationMatrix44f(-LocalSpaceMeshBounds.GetCenter()) * FScaleMatrix44f(LocalToVolumeScale);

							UploadObjectData[0] = WorldPosition.High;
							const FMatrix44f WorldToVolumeT = RelativeWorldToVolume.GetTransposed();
							// WorldToVolumeT
							UploadObjectData[1] = (*(FVector4f*)&WorldToVolumeT.M[0]);
							UploadObjectData[2] = (*(FVector4f*)&WorldToVolumeT.M[1]);
							UploadObjectData[3] = (*(FVector4f*)&WorldToVolumeT.M[2]);

							const FVector3f VolumePositionExtent = LocalSpaceMeshBounds.GetExtent() * LocalToVolumeScale;

							// Minimal surface bias which increases chance that ray hit will a surface located between two texels
							float ExpandSurfaceDistance = (GMeshSDFSurfaceBiasExpand * VolumePositionExtent / FVector3f(DistanceFieldData->Mips[0].IndirectionDimensions * DistanceField::UniqueDataBrickSize)).Size();

							const float WSign = DistanceFieldData->bMostlyTwoSided ? -1 : 1;
							UploadObjectData[4] = FVector4f(VolumePositionExtent, WSign * ExpandSurfaceDistance);

							const FInstanceDataAllocation& InstanceDataAllocation = InstanceDataAllocations[PrimAndInst.ScenePrimitiveId];
							check(PrimAndInst.InstanceIndex < InstanceDataAllocation.NumInstanceSceneDataEntries);
							const uint32 GPUSceneInstanceIndex = InstanceDataAllocation.InstanceSceneDataOffset + PrimAndInst.InstanceIndex;
							const FVector3f VolumeToWorldScale(VolumeToRelativeWorld.GetScaleVector());

							FVector4f Vector5;
							// MinWorldToVolumeScale
							Vector5.X = 1.0f / FMath::Max3(VolumeToWorldScale.X, VolumeToWorldScale.Y, VolumeToWorldScale.Z);
							// Unused
							Vector5.Y = 0.0f;
							// OneOverVolumeSelfShadowBias
							Vector5.Z = 1.0f / FMath::Max(SelfShadowBias * Vector5.X, UE_KINDA_SMALL_NUMBER);
							Vector5.W = *(const float*)&GPUSceneInstanceIndex;
							UploadObjectData[5] = Vector5;

							const FMatrix44f VolumeToWorldT = VolumeToRelativeWorld.GetTransposed();
							UploadObjectData[6] = *(FVector4f*)&VolumeToWorldT.M[0];
							UploadObjectData[7] = *(FVector4f*)&VolumeToWorldT.M[1];
							UploadObjectData[8] = *(FVector4f*)&VolumeToWorldT.M[2];

							FVector4f FloatVector9(VolumeToWorldScale, 0.0f);

							// Bypass NaN checks in FVector4f ctor
							const int32 AssetStateInt = PrimAndInst.AssetSetId.AsInteger();
							FloatVector9.W = *(const float*)&AssetStateInt;

							UploadObjectData[9] = FloatVector9;
						}
					};

				auto SceneDataParams = Scene.PrimitiveData.MakeParameters()
					.Read(Scene.PrimitiveData.PrimitiveBounds)
					.Read(Scene.PrimitiveData.InstanceDataAllocations)
					.Read(Scene.PrimitiveData.PrimitiveSceneProxies);

				UE::Tasks::FTaskEvent SceneDataReadsCompleteEvent{ UE_SOURCE_LOCATION };
				TArray<UE::Tasks::FTask> UploadPrerequisites;
				const bool bIsRunningAsync = true;
				const SceneData::FTaskAccessHandle SceneDataAccessHandle = SceneData::DeclareExternalTaskAccess(SceneDataParams, bIsRunningAsync, UploadPrerequisites, SceneDataReadsCompleteEvent, TEXT("DistanceFieldObjectUploads"));

				const UE::Tasks::FTask UploadTask = GraphBuilder.AddCommandListSetupTask(
					[this, WriteUploads = MoveTemp(WriteUploads), DataUploader, BoundsUploader, RangeCount, AccessHandle = SceneDataAccessHandle](FRHIComputeCommandList& RHICmdList)
				{
					SceneData::FTaskAccessScope AccessScope(AccessHandle);

					auto PrimitiveBounds = Scene.PrimitiveData.PrimitiveBounds.GetReadView();
					auto InstanceDataAllocations = Scene.PrimitiveData.InstanceDataAllocations.GetReadView();
					auto PrimitiveSceneProxies = Scene.PrimitiveData.PrimitiveSceneProxies.GetReadView();

					DataUploader->Lock(RHICmdList);
					BoundsUploader->Lock(RHICmdList);

					const bool bForceSingleThread = RangeCount == 1;

					ParallelFor(RangeCount, [&](int32 RangeIndex)
					{
						WriteUploads(RangeIndex, PrimitiveBounds, InstanceDataAllocations, PrimitiveSceneProxies);
					}, bForceSingleThread);

					DataUploader->Unlock(RHICmdList);
					BoundsUploader->Unlock(RHICmdList);
				}, UploadPrerequisites);

				if (UploadTask.IsValid())
				{
					SceneDataReadsCompleteEvent.AddPrerequisites(UploadTask);
				}

				SceneDataReadsCompleteEvent.Trigger();

				UploadDistanceFieldDataBuffer.End(GraphBuilder, DataUploader);
				UploadDistanceFieldBoundsBuffer.End(GraphBuilder, BoundsUploader);
			}
		}

		if (bVerifySceneIntegrity)
		{
			QUICK_SCOPE_CYCLE_COUNTER(STAT_UpdateObjectData_VerifyIntegrity);
			VerifyIntegrity();
		}
	}

	NumObjectsInBuffer = PrimitiveInstanceMapping.Num();
}

void FDistanceFieldSceneExtension::UpdateGlobalHeightFieldObjectBuffers(FRDGBuilder& GraphBuilder, const TArray<uint32>& IndicesToUpdateInHeightFieldObjectBuffers)
{
	FDistanceFieldSceneExtension& DistanceFieldSceneData = *this;

	// Mask should be set in FSceneRenderer::PrepareDistanceFieldScene before calling this
	check(GraphBuilder.RHICmdList.GetGPUMask() == FRHIGPUMask::All());

	bool bUpdateAllEntries = false;

	if (!DistanceFieldSceneData.HeightFieldObjectBuffers)
	{
		DistanceFieldSceneData.HeightFieldObjectBuffers = new FDistanceFieldObjectBuffers();

		bUpdateAllEntries = true;
	}

	if (DistanceFieldSceneData.HeightFieldAtlasGeneration != GHeightFieldTextureAtlas.GetGeneration()
		|| DistanceFieldSceneData.HFVisibilityAtlasGenerattion != GHFVisibilityTextureAtlas.GetGeneration())
	{
		DistanceFieldSceneData.HeightFieldAtlasGeneration = GHeightFieldTextureAtlas.GetGeneration();
		DistanceFieldSceneData.HFVisibilityAtlasGenerattion = GHFVisibilityTextureAtlas.GetGeneration();

		bUpdateAllEntries = true;
	}
	
	const uint32 NumHeightFieldObjects = DistanceFieldSceneData.HeightfieldPrimitives.Num();
	const uint32 NumHeightFieldObjectUploads = bUpdateAllEntries ? NumHeightFieldObjects : IndicesToUpdateInHeightFieldObjectBuffers.Num();
	check(NumHeightFieldObjectUploads <= NumHeightFieldObjects);

	if (NumHeightFieldObjectUploads > 0)
	{
		QUICK_SCOPE_CYCLE_COUNTER(STAT_UpdateHeightFieldSceneObjectData);
		RDG_EVENT_SCOPE(GraphBuilder, "UpdateHeightFieldSceneObjectData");

		// Upload height field object data and bounds

		FDistanceFieldObjectBuffers*& HFObjectBuffers = DistanceFieldSceneData.HeightFieldObjectBuffers;

		const uint32 HeighFieldObjectDataNumFloat4s = FMath::RoundUpToPowerOfTwo(NumHeightFieldObjects * GHeightFieldObjectDataStride);
		const uint32 HeighFieldObjectDataNumBytes = HeighFieldObjectDataNumFloat4s * sizeof(FVector4f);
		FRDGBuffer* HeightfieldObjectDataBuffer = ResizeStructuredBufferIfNeeded(GraphBuilder, HFObjectBuffers->Data, HeighFieldObjectDataNumBytes, TEXT("HeighFieldObjectData"));

		const uint32 HeighFieldObjectBoundsNumFloat4s = FMath::RoundUpToPowerOfTwo(NumHeightFieldObjects * GHeightFieldObjectBoundsStride);
		const uint32 HeighFieldObjectBoundsNumBytes = HeighFieldObjectBoundsNumFloat4s * sizeof(FVector4f);
		FRDGBuffer* HeightfieldObjectBoundsBuffer = ResizeStructuredBufferIfNeeded(GraphBuilder, HFObjectBuffers->Bounds, HeighFieldObjectBoundsNumBytes, TEXT("HeighFieldObjectBounds"));

		DistanceFieldSceneData.UploadHeightFieldDataBuffer.Init(GraphBuilder, NumHeightFieldObjectUploads, GHeightFieldObjectDataStride * sizeof(FVector4f), true, TEXT("HeighFieldObjectDataUploadBuffer"));
		DistanceFieldSceneData.UploadHeightFieldBoundsBuffer.Init(GraphBuilder, NumHeightFieldObjectUploads, GHeightFieldObjectBoundsStride * sizeof(FVector4f), true, TEXT("HeighFieldObjectBoundsUploadBuffer"));

		for (uint32 Index = 0; Index < NumHeightFieldObjectUploads; ++Index)
		{
			const uint32 PrimitiveIndex = bUpdateAllEntries ? Index : IndicesToUpdateInHeightFieldObjectBuffers[Index];
			check(PrimitiveIndex < (uint32)DistanceFieldSceneData.HeightfieldPrimitives.Num());

			FPrimitiveSceneInfo* Primitive = DistanceFieldSceneData.HeightfieldPrimitives[PrimitiveIndex];

			FVector4f* UploadObjectData = (FVector4f*)DistanceFieldSceneData.UploadHeightFieldDataBuffer.Add_GetRef(PrimitiveIndex);
			FVector4f* UploadObjectBounds = (FVector4f*)DistanceFieldSceneData.UploadHeightFieldBoundsBuffer.Add_GetRef(PrimitiveIndex);

			UTexture2D* HeightNormalTexture;
			UTexture2D* VisibilityTexture;
			FHeightfieldComponentDescription HeightFieldCompDesc(Primitive->Proxy->GetLocalToWorld(), Primitive->GetInstanceSceneDataOffset());
			Primitive->Proxy->GetHeightfieldRepresentation(HeightNormalTexture, VisibilityTexture, HeightFieldCompDesc);

			const bool bInAtlas = HeightNormalTexture && (GHeightFieldTextureAtlas.GetAllocationHandle(HeightNormalTexture) != INDEX_NONE);

			{
				const FBoxSphereBounds& Bounds = Primitive->Proxy->GetBounds();
				const FBox BoxBound = Bounds.GetBox();

				const FDFVector3 AbsoluteWorldPosition(BoxBound.GetCenter());

				const FVector4f ObjectBoundingSphere(AbsoluteWorldPosition.Low, Bounds.SphereRadius);

				uint32 Flags = 0;
				Flags |= bInAtlas ? 1u : 0;

				FVector4f BoxBoundExtentAndFlags((FVector3f)BoxBound.GetExtent(), 0.0f);
				BoxBoundExtentAndFlags.W = *(const float*)&Flags;

				UploadObjectBounds[0] = AbsoluteWorldPosition.High;
				UploadObjectBounds[1] = ObjectBoundingSphere;
				UploadObjectBounds[2] = BoxBoundExtentAndFlags;
			}

			const FMatrix& LocalToWorld = HeightFieldCompDesc.LocalToWorld;
			check(LocalToWorld.GetMaximumAxisScale() > 0.f);

			const FDFVector3 WorldPosition(LocalToWorld.GetOrigin());

			// Inverse on FMatrix44f can generate NaNs if the source matrix contains large scaling, so do it in double precision.
			FMatrix LocalToRelativeWorld = FDFMatrix::MakeToRelativeWorldMatrixDouble(FVector(WorldPosition.High), LocalToWorld);

			UploadObjectData[0] = WorldPosition.High;

			const FMatrix44f WorldToLocalT = FMatrix44f(LocalToRelativeWorld.Inverse().GetTransposed());
			UploadObjectData[1] = *(const FVector4f*)&WorldToLocalT.M[0];
			UploadObjectData[2] = *(const FVector4f*)&WorldToLocalT.M[1];
			UploadObjectData[3] = *(const FVector4f*)&WorldToLocalT.M[2];

			const FIntRect& HeightFieldRect = HeightFieldCompDesc.HeightfieldRect;
			const float WorldToLocalScale = FMath::Min3(
				WorldToLocalT.GetColumn(0).Size(),
				WorldToLocalT.GetColumn(1).Size(),
				WorldToLocalT.GetColumn(2).Size());
			UploadObjectData[4] = FVector4f(HeightFieldRect.Width(), HeightFieldRect.Height(), WorldToLocalScale, 0.f);

			FVector4f HeightUVScaleBias(ForceInitToZero);
			if (HeightNormalTexture)
			{
				const uint32 HeightNormalTextureHandle = GHeightFieldTextureAtlas.GetAllocationHandle(HeightNormalTexture);
				if (HeightNormalTextureHandle != INDEX_NONE)
				{
					const FVector4f HeightFieldScaleBias = HeightFieldCompDesc.HeightfieldScaleBias;
					check(HeightFieldScaleBias.Y >= 0.f && HeightFieldScaleBias.Z >= 0.f && HeightFieldScaleBias.W >= 0.f);

					const FVector4f ScaleBias = GHeightFieldTextureAtlas.GetAllocationScaleBias(HeightNormalTextureHandle);
					HeightUVScaleBias.Set(FMath::Abs(HeightFieldScaleBias.X) * ScaleBias.X,
						HeightFieldScaleBias.Y * ScaleBias.Y,
						HeightFieldScaleBias.Z * ScaleBias.X + ScaleBias.Z,
						HeightFieldScaleBias.W * ScaleBias.Y + ScaleBias.W);
				}
			}
			UploadObjectData[5] = HeightUVScaleBias;

			FVector4f VisUVScaleBias(ForceInitToZero);
			if (VisibilityTexture)
			{
				const uint32 VisHandle = GHFVisibilityTextureAtlas.GetAllocationHandle(VisibilityTexture);
				if (VisHandle != INDEX_NONE)
				{
					const FVector4f ScaleBias = GHFVisibilityTextureAtlas.GetAllocationScaleBias(VisHandle);
					VisUVScaleBias = FVector4f(1.f / HeightFieldRect.Width() * ScaleBias.X, 1.f / HeightFieldRect.Height() * ScaleBias.Y, ScaleBias.Z, ScaleBias.W);
				}
			}
			UploadObjectData[6] = VisUVScaleBias;
		}

		DistanceFieldSceneData.UploadHeightFieldDataBuffer.ResourceUploadTo(GraphBuilder, HeightfieldObjectDataBuffer);
		DistanceFieldSceneData.UploadHeightFieldBoundsBuffer.ResourceUploadTo(GraphBuilder, HeightfieldObjectBoundsBuffer);
	}

	DistanceFieldSceneData.NumHeightfieldObjectsInBuffer = DistanceFieldSceneData.HeightfieldPrimitives.Num();
}

void FDistanceFieldSceneExtension::ProcessPendingHeightFieldPrimitiveAddAndRemoveOps(FRegistrationsWriteView& RegistrationsRW, const TArray<FHeightFieldPrimitiveRemoveInfo>& Removes, TConstArrayView<FPrimitiveSceneInfo*> Adds)
{
	FDistanceFieldSceneExtension& SceneData = *this;

	if (SceneData.HeightFieldObjectBuffers)
	{
		// When using HeightFieldObjectBuffers we need to track the indices of primitives that need to be updated
		PendingHeightFieldIndicesToUpdate.Reserve(PendingHeightFieldIndicesToUpdate.Num() + Adds.Num() + Removes.Num());
	}

	check(Removes.Num() <= SceneData.HeightfieldPrimitives.Num());

	// First process removes

	// Need to gather indices that are pending removal since they need to be sorted to be able to use RemoveAtSwap
	TArray<int32, SceneRenderingAllocator> PendingRemoveIndices;
	for (int32 Idx = 0; Idx < Removes.Num(); ++Idx)
	{
		const FHeightFieldPrimitiveRemoveInfo& RemoveInfo = Removes[Idx];

		checkf(RemoveInfo.DistanceFieldInstanceIndices.Num() == 1, TEXT("Heightfield primitives should only have one distance field instance"));
		PendingRemoveIndices.Add(RemoveInfo.DistanceFieldInstanceIndices[0]);

		const FGlobalDFCacheType CacheType = RemoveInfo.bOftenMoving ? GDF_Full : GDF_MostlyStatic;
		AddModifiedBounds(SceneData, CacheType, RemoveInfo.WorldBounds);
	}

	// Sort in descending order to be able to use RemoveAtSwap
	PendingRemoveIndices.Sort(TGreater<int32>());

	const int32 HeightfieldPrimitivesSizeAfterRemoves = SceneData.HeightfieldPrimitives.Num() - PendingRemoveIndices.Num();
	check(HeightfieldPrimitivesSizeAfterRemoves >= 0);

	// Actually remove entries from SceneData.HeightfieldPrimitives
	for (int32 RemoveIndex : PendingRemoveIndices)
	{
		const int32 MoveFromIndex = SceneData.HeightfieldPrimitives.Num() - 1;
		FPrimitiveSceneInfo* PrimitiveBeingMoved = SceneData.HeightfieldPrimitives[MoveFromIndex];

		if (RemoveIndex != MoveFromIndex)
		{
			// Fixup indices of the primitive that is being moved
			check(PrimitiveBeingMoved);
			FDistanceFieldRegistration& MovedRegistration = RegistrationsRW[PrimitiveBeingMoved->GetSceneDataId()];
			checkf(MovedRegistration.InstanceIndices.Num() == 1, TEXT("Heightfield primitives should only have one distance field instance"));
			MovedRegistration.InstanceIndices[0] = RemoveIndex;

			// only add index to update entry if there's valid buffers and the index will be a valid entry after all removes are processed
			if (SceneData.HeightFieldObjectBuffers && RemoveIndex < HeightfieldPrimitivesSizeAfterRemoves)
			{
				PendingHeightFieldIndicesToUpdate.Add(RemoveIndex);
			}
		}

		SceneData.HeightfieldPrimitives.RemoveAtSwap(RemoveIndex);
	}

	PendingRemoveIndices.Reset();

	// After processing removes, we now process adds

	for (FPrimitiveSceneInfo* Primitive : Adds)
	{
		FDistanceFieldRegistration& Registration = RegistrationsRW[Primitive->GetSceneDataId()];

		// A primitive can reach the add list twice within one update; the first add registered it.
		if (!Registration.InstanceIndices.IsEmpty())
		{
			continue;
		}

		// Acquired here rather than at queue time so the atlas allocation is taken iff the registration is
		// created, pairing it exactly with the flag-gated releases.
		SceneData.AddHeightFieldAtlasAllocations(Primitive);

		const int32 AddIndex = SceneData.HeightfieldPrimitives.Add(Primitive);
		Registration.InstanceIndices.Add(AddIndex);
		Registration.bSupportsHeightfieldRepresentation = true;

		if (SceneData.HeightFieldObjectBuffers)
		{
			PendingHeightFieldIndicesToUpdate.Add(AddIndex);
		}

		const FGlobalDFCacheType CacheType = Primitive->Proxy->IsOftenMoving() ? GDF_Full : GDF_MostlyStatic;
		const FBoxSphereBounds& Bounds = Primitive->Proxy->GetBounds();
		AddModifiedBounds(SceneData, CacheType, Bounds.GetBox());
	}
}

void PrepareDistanceFieldScene(FRDGBuilder& GraphBuilder, FRDGExternalAccessQueue& ExternalAccessQueue, const FSceneRenderUpdateInputs& SceneUpdateInputs)
{
	RDG_CSV_STAT_EXCLUSIVE_SCOPE(GraphBuilder, PrepareDistanceFieldScene);
	TRACE_CPUPROFILER_EVENT_SCOPE(FSceneRenderer::PrepareDistanceFieldScene);
	QUICK_SCOPE_CYCLE_COUNTER(STAT_PrepareDistanceFieldScene);
	LLM_SCOPE_BYTAG(DistanceFields);
	RDG_GPU_MASK_SCOPE(GraphBuilder, FRHIGPUMask::All());
	RDG_RHI_EVENT_SCOPE_STAT(GraphBuilder, DistanceFields, "DistanceFields");

	extern bool ShouldPrepareDistanceFieldScene(const FSceneRenderUpdateInputs & SceneUpdateInputs);
	extern bool ShouldPrepareGlobalDistanceField(const FSceneRenderer*);
	extern bool ShouldPrepareHeightFieldScene(const FSceneRenderUpdateInputs& SceneUpdateInputs);

	const bool bShouldPrepareHeightFieldScene = ShouldPrepareHeightFieldScene(SceneUpdateInputs);
	const bool bShouldPrepareDistanceFieldScene = ShouldPrepareDistanceFieldScene(SceneUpdateInputs);

	if (!bShouldPrepareDistanceFieldScene && !bShouldPrepareHeightFieldScene)
	{
		return;
	}

	FScene* Scene = SceneUpdateInputs.Scene;
	FDistanceFieldSceneExtension& DistanceFieldSceneData = Scene->GetExtension<FDistanceFieldSceneExtension>();

	if (bShouldPrepareHeightFieldScene)
	{
		extern int32 GHFShadowQuality;
		if (GHFShadowQuality > 2)
		{
			GHFVisibilityTextureAtlas.UpdateAllocations(GraphBuilder, SceneUpdateInputs.ShaderPlatform);
		}
		GHeightFieldTextureAtlas.UpdateAllocations(GraphBuilder, SceneUpdateInputs.ShaderPlatform);

		// Drop entries invalidated by later removes and duplicates (the same slot can be queued repeatedly
		// across the scene updates since the last prep); the full-update path re-uploads everything anyway.
		TArray<uint32> IndicesToUpdateInHeightFieldObjectBuffers = MoveTemp(DistanceFieldSceneData.PendingHeightFieldIndicesToUpdate);
		TBitArray<SceneRenderingBitArrayAllocator> SeenIndices(false, DistanceFieldSceneData.HeightfieldPrimitives.Num());
		IndicesToUpdateInHeightFieldObjectBuffers.RemoveAll([&DistanceFieldSceneData, &SeenIndices](uint32 Index)
		{
			if (Index >= (uint32)DistanceFieldSceneData.HeightfieldPrimitives.Num() || SeenIndices[Index])
			{
				return true;
			}
			SeenIndices[Index] = true;
			return false;
		});

		DistanceFieldSceneData.UpdateGlobalHeightFieldObjectBuffers(GraphBuilder, IndicesToUpdateInHeightFieldObjectBuffers);
	}
	else if (DistanceFieldSceneData.HeightFieldObjectBuffers)
	{
		// if we don't need HeightFieldScene release the buffers
		delete DistanceFieldSceneData.HeightFieldObjectBuffers;
		DistanceFieldSceneData.HeightFieldObjectBuffers = nullptr;
		DistanceFieldSceneData.NumHeightfieldObjectsInBuffer = 0;
		DistanceFieldSceneData.HeightFieldAtlasGeneration = 0;
		DistanceFieldSceneData.HFVisibilityAtlasGenerattion = 0;
		DistanceFieldSceneData.PendingHeightFieldIndicesToUpdate.Reset();
	}

	if (bShouldPrepareDistanceFieldScene)
	{
		TArray<FDistanceFieldAssetMipId> DistanceFieldAssetAdds;
		TArray<FSetElementId> DistanceFieldAssetRemoves;
		DistanceFieldSceneData.UpdateDistanceFieldObjectBuffers(GraphBuilder, DistanceFieldAssetAdds, DistanceFieldAssetRemoves);

		DistanceFieldSceneData.UpdateDistanceFieldAtlas(GraphBuilder, SceneUpdateInputs, DistanceFieldAssetAdds, DistanceFieldAssetRemoves);

		const FSkyLightSceneProxy* SkyLight = Scene->GetExtension<FReflectionEnvironmentSceneExtension>().GetSkyLight();
		SceneUpdateInputs.ForEachView([&] (const FSceneRenderer* Renderer, FViewInfo& View)
		{
			if (ShouldPrepareGlobalDistanceField(Renderer))
			{
				RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);

				float OcclusionMaxDistance = DistanceFieldSceneData.GetDefaultMaxDistanceFieldOcclusionDistance();

				// Use the skylight's max distance if there is one
				if (SkyLight && SkyLight->bCastShadows && !SkyLight->bWantsStaticShadowing)
				{
					OcclusionMaxDistance = SkyLight->OcclusionMaxDistance;
				}

				const bool bUseLumenGlobalDistanceFieldSettings = Renderer->IsLumenEnabled(View) && Lumen::IsUsingGlobalSDF(*View.Family);

				UpdateGlobalDistanceFieldVolume(GraphBuilder, ExternalAccessQueue, View, Scene, OcclusionMaxDistance, bUseLumenGlobalDistanceFieldSettings, View.GlobalDistanceFieldInfo);
			}
			return true;
		});
	}
}