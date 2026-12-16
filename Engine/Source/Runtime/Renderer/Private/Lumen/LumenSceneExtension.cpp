// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Lumen/LumenSceneExtension.h"

#include "Lumen/LumenSceneRenderer.h"
#include "Lumen/LumenSceneData.h"
#include "PrimitiveSceneInfo.h"
#include "PrimitiveSceneProxy.h"
#include "ScenePrivate.h"
#include "SceneViewState.h"

IMPLEMENT_SCENE_EXTENSION(FLumenSceneExtension);

static TAutoConsoleVariable<int32> CVarLumenSceneSurfaceCacheAllowPersistOnVisibilityChange(
	TEXT("r.LumenScene.SurfaceCache.AllowPersistOnVisibilityChange"),
	1,
	TEXT("Whether to allow primitives that affect indirect lighting while hidden to persist their surface cache on visibility change."),
	ECVF_RenderThreadSafe
);

static bool AllowPersistSurfaceCacheOnVisibilityChange(const FPrimitiveSceneProxy* PrimitiveSceneProxy)
{
	return CVarLumenSceneSurfaceCacheAllowPersistOnVisibilityChange.GetValueOnRenderThread() != 0
		&& PrimitiveSceneProxy->AffectsIndirectLightingWhileHidden()
		// It doesn't seem useful to persist emissive light source surface cache as most lighting comes from the material
		// emissive property instead of bounce lighting
		&& !PrimitiveSceneProxy->IsEmissiveLightSource();
}

FLumenSceneExtension::FLumenSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, PrimitiveGroupIndices(InScene.PrimitiveData)
{
	DefaultLumenSceneData = new FLumenSceneData(InScene, InScene.GetShaderPlatform(), InScene.bIsEditorPreview, InScene.bAllowLumenPrimitiveTrackingInPreview);
}

FLumenSceneExtension::~FLumenSceneExtension()
{
	if (DefaultLumenSceneData)
	{
		delete DefaultLumenSceneData;
		DefaultLumenSceneData = nullptr;
	}

	for (FLumenSceneDataMap::TConstIterator LumenSceneData(PerViewOrGPULumenSceneData); LumenSceneData; ++LumenSceneData)
	{
		delete LumenSceneData.Value();
	}
	PerViewOrGPULumenSceneData.Empty();
}

FLumenSceneData* FLumenSceneExtension::FindLumenSceneData(uint32 ViewKey, uint32 GPUIndex) const
{
	// First search by ViewKey
	FLumenSceneDataKey ByViewKey = { ViewKey, (uint32)INDEX_NONE };
	FLumenSceneData* const* Found = PerViewOrGPULumenSceneData.Find(ByViewKey);
	if (Found)
	{
		return *Found;
	}

	// Then search by GPU
	FLumenSceneDataKey ByGPUIndex = { 0, GPUIndex };
	Found = PerViewOrGPULumenSceneData.Find(ByGPUIndex);
	if (Found)
	{
		return *Found;
	}

	// If both fail, return default
	return DefaultLumenSceneData;
}

void FLumenSceneExtension::RemoveViewLumenSceneData_RenderThread(FSceneViewState* ViewState)
{
	FLumenSceneDataKey ByViewKey = { ViewState->GetViewKey(), (uint32)INDEX_NONE };
	FLumenSceneData* const* Found = PerViewOrGPULumenSceneData.Find(ByViewKey);
	if (Found)
	{
		delete* Found;
		PerViewOrGPULumenSceneData.Remove(ByViewKey);
	}
}

class FLumenSceneExtension::FUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FUpdater, FLumenSceneExtension);

public:
	explicit FUpdater(FLumenSceneExtension& InExtension)
		: Extension(InExtension)
	{
	}

	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override
	{
		FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;
		const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();

		auto PrimitiveGroupIndicesRW = Extension.PrimitiveGroupIndices.GetWriteView();
		for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(PrimitiveData.MakeFilter().OnlyDeleted()))
		{
			Extension.RemovePrimitive(SceneInfos[ScenePrimitiveId], PrimitiveGroupIndicesRW);
		}
	}

	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override
	{
		FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;
		const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();
		auto PrimitiveGroupIndicesRW = Extension.PrimitiveGroupIndices.GetWriteView();

		{
			auto Filter = PrimitiveData.MakeFilter()
				.Dirty(PrimitiveData.IsDrawnChanged);

			// Visibility toggles: removal is deliberately not gated on live groups so a still-queued add is purged too.
			for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
			{
				if (PrimitiveData.DirtyState.IsAdded(ScenePrimitiveId))
				{
					continue;
				}

				FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneInfos[ScenePrimitiveId];
				const FPrimitiveSceneProxy* Proxy = PrimitiveSceneInfo->Proxy;

				if (Proxy->IsDrawnInGame())
				{
					// 5.6.1 Temporary Fix
					// IsDrawnInGame() is not sufficient to know if primitive wasn't already added in Lumen (see UpdateVisibleInLumenScene).
					// Validate that proxy was not already added.
					if (Proxy->IsVisibleInLumenScene() && Extension.GetPrimitiveGroupIndices(ScenePrimitiveId).IsEmpty())
					{
						Extension.AddPrimitive(PrimitiveSceneInfo);
					}
				}
				else if (!AllowPersistSurfaceCacheOnVisibilityChange(Proxy))
				{
					Extension.RemovePrimitive(PrimitiveSceneInfo, PrimitiveGroupIndicesRW);
				}
			}
		}
		{
			const auto Transforms = PrimitiveData.Transforms.GetReadView();
			const auto InstanceDataAllocations = PrimitiveData.InstanceDataAllocations.GetReadView();

			auto Filter = PrimitiveData.MakeFilter()
				.Dirty(PrimitiveData.Transforms)
				.Dirty(PrimitiveData.PendingAddToScene)
				.Dirty(PrimitiveData.InstanceDataAllocations)
				.IncludeAdded();

			for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
			{
				FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneInfos[ScenePrimitiveId];

				if (PrimitiveData.DirtyState.IsAdded(ScenePrimitiveId))
				{
					Extension.AddPrimitive(PrimitiveSceneInfo);
					continue;
				}

				// Lumen only depends on the scene data range, not the payload allocation.
				const FInstanceDataAllocation& Allocation = InstanceDataAllocations[ScenePrimitiveId];
				const FInstanceDataAllocation& PrevAllocation = InstanceDataAllocations.GetPreviousValue(ScenePrimitiveId);
				const bool bAllocationChanged = Allocation.InstanceSceneDataOffset != PrevAllocation.InstanceSceneDataOffset
					|| Allocation.NumInstanceSceneDataEntries != PrevAllocation.NumInstanceSceneDataEntries;

				if (bAllocationChanged)
				{
					// Rebuild the primitive's groups; AddPrimitive also queues the mesh cards instance data refresh.
					Extension.RemovePrimitive(PrimitiveSceneInfo, PrimitiveGroupIndicesRW);
					Extension.AddPrimitive(PrimitiveSceneInfo);
				}
				// PendingAddToScene is set for instance updates that do not change allocation as well.
				else if (PrimitiveData.PendingAddToScene.IsDirty(ScenePrimitiveId)
					// Skip update for identical transforms, 
					|| Transforms[ScenePrimitiveId] != Transforms.GetPreviousValue(ScenePrimitiveId))
				{
					Extension.UpdatePrimitive(PrimitiveSceneInfo);
				}
			}
		}
	}

private:
	FLumenSceneExtension& Extension;
};

ISceneExtensionUpdater* FLumenSceneExtension::CreateUpdater()
{
	return new FUpdater(*this);
}

void FLumenSceneExtension::InitExtension(FScene& InScene)
{
	// Previous values are needed for the change compares in PostSceneUpdate.
	InScene.PrimitiveData.Transforms.EnableCopyOnWrite();
	InScene.PrimitiveData.InstanceDataAllocations.EnableCopyOnWrite();
}

ISceneExtensionRenderer* FLumenSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	FSceneRenderer* SceneRenderer = InSceneRenderer.AsSceneRenderer();
	if (!SceneRenderer)
	{
		return nullptr;
	}
	if (GetFeatureLevelShadingPath(SceneRenderer->FeatureLevel) != EShadingPath::Deferred && !DoesPlatformSupportLumenGI(SceneRenderer->ShaderPlatform))
	{
		return nullptr;
	}

	return new FLumenSceneRenderer(*SceneRenderer);
}

FLumenSceneRenderer::FLumenSceneRenderer(FSceneRenderer& InSceneRenderer)
	: ISceneExtensionRenderer(InSceneRenderer)
	, SceneRenderer(InSceneRenderer)
{
}

FLumenSceneData& Lumen::GetLumenSceneData(const FScene& Scene, const FViewInfo& View)
{
	if (View.ViewLumenSceneData)
	{
		return *View.ViewLumenSceneData;
	}

	const uint32 ViewKey = View.ViewState ? View.ViewState->GetShareOriginViewKey() : 0;
	const uint32 GPUIndex = View.GPUMask.GetFirstIndex();

	return *Scene.GetExtension<FLumenSceneExtension>().FindLumenSceneData(ViewKey, GPUIndex);
}
