// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VT/RuntimeVirtualTextureSceneExtension.h"

#include "MaterialCache/MaterialCacheVirtualTextureRenderProxy.h"
#include "RenderUtils.h"
#include "ScenePrimitiveDataRenderer.h"
#include "ScenePrivate.h"
#include "StaticMeshes/StaticMeshSceneExtension.h"
#include "VT/RuntimeVirtualTextureSceneProxy.h"

IMPLEMENT_SCENE_EXTENSION(FRuntimeVirtualTextureSceneExtension);

/** Persistent scene data stored by the extension. */
struct FRuntimeVirtualTextureSceneExtensionData
{
	explicit FRuntimeVirtualTextureSceneExtensionData(FScene& InScene)
		: FlushRequests(InScene.PrimitiveData)
		, LodInfo(InScene.PrimitiveData)
	{
	}

	/** Map of runtime virtual texture id to the set of persistent primitive ids that write to it. */
	TMap<int32, FScenePrimitiveBitArray> RuntimeVirtualTextureMap;

	/** The runtime virtual textures in the scene. */
	TSparseArray<FRuntimeVirtualTextureSceneProxy*> Proxies;

	/** Determines whether primitives that draw to a runtime virtual texture should also be drawn in the main pass. */
	bool bHidePrimitivesInEditor = false;
	bool bHidePrimitivesInGame = false;

	/** Per-primitive pending flush requests, drained once per scene update. */
	FScenePrimitiveData::FDataArrayDirty FlushRequests;

	/** Per-primitive packed LOD info for primitives that write to a runtime virtual texture. */
	FScenePrimitiveData::TDataArraySparse<FPrimitiveRuntimeVirtualTextureLodInfo> LodInfo;
};

FRuntimeVirtualTextureSceneExtension::FRuntimeVirtualTextureSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, Data(new FRuntimeVirtualTextureSceneExtensionData(InScene))
{
}

bool FRuntimeVirtualTextureSceneExtension::ShouldCreateExtension(FScene& InScene)
{
	return UseVirtualTexturing(InScene.GetShaderPlatform());
}

const FScenePrimitiveBitArray* FRuntimeVirtualTextureSceneExtension::GetPrimitivesForRuntimeVirtualTexture(int32 InRuntimeVirtualTextureId) const
{
	return Data->RuntimeVirtualTextureMap.Find(InRuntimeVirtualTextureId);
}

void FRuntimeVirtualTextureSceneExtension::AddProxy(FRuntimeVirtualTextureSceneProxy* SceneProxy)
{
	SceneProxy->SceneIndex = Data->Proxies.Add(SceneProxy);

	UpdateHidePrimitiveFlags();
}

void FRuntimeVirtualTextureSceneExtension::UpdateProxy(FRuntimeVirtualTextureSceneProxy* SceneProxyToAdd, FRuntimeVirtualTextureSceneProxy* SceneProxyToRemove)
{
	Data->Proxies.RemoveAt(SceneProxyToRemove->SceneIndex);
	delete SceneProxyToRemove;

	SceneProxyToAdd->SceneIndex = Data->Proxies.Add(SceneProxyToAdd);

	UpdateHidePrimitiveFlags();
}

void FRuntimeVirtualTextureSceneExtension::RemoveProxy(FRuntimeVirtualTextureSceneProxy* SceneProxy)
{
	Data->Proxies.RemoveAt(SceneProxy->SceneIndex);
	delete SceneProxy;

	UpdateHidePrimitiveFlags();
}

void FRuntimeVirtualTextureSceneExtension::UpdateHidePrimitiveFlags()
{
	// Set the flag to hide when any one volume sets it.
	Data->bHidePrimitivesInEditor = false;
	Data->bHidePrimitivesInGame = false;
	for (TSparseArray<FRuntimeVirtualTextureSceneProxy*>::TConstIterator It(Data->Proxies); It && !Data->bHidePrimitivesInEditor && !Data->bHidePrimitivesInGame; ++It)
	{
		if ((*It)->RuntimeVirtualTextureId != -1)
		{
			Data->bHidePrimitivesInEditor |= (*It)->bHidePrimitivesInEditor;
			Data->bHidePrimitivesInGame |= (*It)->bHidePrimitivesInGame;
		}
	}
}

void FRuntimeVirtualTextureSceneExtension::GetHidePrimitiveMask(uint8& bOutHideMaskEditor, uint8& bOutHideMaskGame) const
{
	bOutHideMaskEditor = Data->bHidePrimitivesInEditor ? 0xff : 0;
	bOutHideMaskGame = Data->bHidePrimitivesInGame ? 0xff : 0;
}

void FRuntimeVirtualTextureSceneExtension::FlushDirtyPages()
{
	checkSlow(IsInRenderingThread());
	for (TSparseArray<FRuntimeVirtualTextureSceneProxy*>::TIterator It(Data->Proxies); It; ++It)
	{
		(*It)->FlushDirtyPages();
	}
}

void FRuntimeVirtualTextureSceneExtension::InvalidatePagesForPrimitive(const FPrimitiveSceneProxy* Proxy) const
{
	for (TSparseArray<FRuntimeVirtualTextureSceneProxy*>::TConstIterator It(Data->Proxies); It; ++It)
	{
		if (Proxy->GetRuntimeVirtualTextureIds().Contains((*It)->RuntimeVirtualTextureId))
		{
			(*It)->Dirty(Proxy->GetBounds(), EVTInvalidatePriority::Normal);
		}
	}
}

const FRuntimeVirtualTextureSceneProxy* FRuntimeVirtualTextureSceneExtension::FindWorldHeightProxy(const FVector& WorldPosition) const
{
	for (const FRuntimeVirtualTextureSceneProxy* SceneProxy : Data->Proxies)
	{
		if (SceneProxy
			&& SceneProxy->GetMaterialType() == ERuntimeVirtualTextureMaterialType::WorldHeight
			&& SceneProxy->GetBounds().IsInsideXY(WorldPosition))
		{
			return SceneProxy;
		}
	}

	return nullptr;
}

int32 FRuntimeVirtualTextureSceneExtension::FindSceneIndex(int32 RuntimeVirtualTextureId) const
{
	return Data->Proxies.IndexOfByPredicate([RuntimeVirtualTextureId] (FRuntimeVirtualTextureSceneProxy const* SceneProxy)
	{
		return SceneProxy->RuntimeVirtualTextureId == RuntimeVirtualTextureId;
	});
}

void FRuntimeVirtualTextureSceneExtension::RequestFlush(SceneData::FPrimitiveId ScenePrimitiveId)
{
	Data->FlushRequests.MarkDirty(ScenePrimitiveId);
}

static bool GetRuntimeVirtualTextureLODRange(TArray<FStaticMeshBatchRelevance> const& MeshRelevances, int8& OutMinLOD, int8& OutMaxLOD)
{
	OutMinLOD = MAX_int8;
	OutMaxLOD = 0;

	for (int32 MeshIndex = 0; MeshIndex < MeshRelevances.Num(); ++MeshIndex)
	{
		const FStaticMeshBatchRelevance& MeshRelevance = MeshRelevances[MeshIndex];
		if (MeshRelevance.bRenderToVirtualTexture)
		{
			OutMinLOD = FMath::Min(OutMinLOD, MeshRelevance.GetLODIndex());
			OutMaxLOD = FMath::Max(OutMaxLOD, MeshRelevance.GetLODIndex());
		}
	}

	return OutMinLOD <= OutMaxLOD;
}

void FRuntimeVirtualTextureSceneExtension::AddUpdateLodInfoTask(FRDGBuilder& GraphBuilder, const UE::Tasks::FTask& InAddStaticMeshesTask)
{
	const FStaticMeshSceneExtension& StaticMeshExtension = Scene.GetExtension<FStaticMeshSceneExtension>();

	auto Params = Scene.PrimitiveData.MakeParameters()
		.Read(Scene.PrimitiveData.SceneInfos)
		.Read(Scene.PrimitiveData.PendingAddStaticMeshes)
		.Read(StaticMeshExtension.GetStaticMeshes())
		.Write(Data->LodInfo);

	SceneData::AddSetupTask(GraphBuilder, Params, { .Prerequisites = { InAddStaticMeshesTask } }, [this, &StaticMeshExtension]
	{
		auto LodInfoRW = Data->LodInfo.GetWriteView();
		const auto SceneInfos = Scene.PrimitiveData.SceneInfos.GetReadView();
		const auto StaticMeshes = StaticMeshExtension.GetStaticMeshes().GetReadView();

		auto Filter = Scene.PrimitiveData.MakeFilter().Dirty(Scene.PrimitiveData.PendingAddStaticMeshes);
		for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(Filter))
		{
			const FPrimitiveSceneInfo& SceneInfo = *SceneInfos[ScenePrimitiveId];
			FPrimitiveSceneProxy* Proxy = SceneInfo.Proxy;
			if (!Proxy->WritesVirtualTexture())
			{
				continue;
			}

			FPrimitiveRuntimeVirtualTextureLodInfo LodInfo;

			int8 MinLod, MaxLod;
			if (GetRuntimeVirtualTextureLODRange(StaticMeshes[ScenePrimitiveId].Relevances, MinLod, MaxLod))
			{
				LodInfo.MinLod = FMath::Clamp((int32)MinLod, 0, 15);
				LodInfo.MaxLod = FMath::Clamp((int32)MaxLod, 0, 15);
				LodInfo.LodBias = FMath::Clamp(Proxy->GetVirtualTextureLodBias() + FPrimitiveRuntimeVirtualTextureLodInfo::LodBiasOffset, 0, 15);
				LodInfo.CullMethod = Proxy->GetVirtualTextureMinCoverage() == 0 ? 0 : 1;
				LodInfo.CullValue = LodInfo.CullMethod == 0 ? Proxy->GetVirtualTextureCullMips() : Proxy->GetVirtualTextureMinCoverage();
			}

			LodInfoRW[ScenePrimitiveId] = LodInfo;
		}
	});
}

FRuntimeVirtualTextureSceneExtension::FLodInfoReadView FRuntimeVirtualTextureSceneExtension::GetLodInfoReadView() const
{
	return Data->LodInfo.GetReadView();
}

FPrimitiveRuntimeVirtualTextureLodInfo FRuntimeVirtualTextureSceneExtension::GetLodInfo(const FLodInfoReadView& LodInfos, SceneData::FPrimitiveId ScenePrimitiveId)
{
	if (LodInfos.Contains(ScenePrimitiveId))
	{
		return LodInfos[ScenePrimitiveId];
	}

	return FPrimitiveRuntimeVirtualTextureLodInfo();
}

void FRuntimeVirtualTextureSceneExtension::AddPendingFlushTask(FRDGBuilder& GraphBuilder)
{
	auto Params = Scene.PrimitiveData.MakeParameters()
		.Read(Scene.PrimitiveData.PrimitiveBounds)
		.Read(Scene.PrimitiveData.PrimitiveSceneProxies)
		.Read(Data->FlushRequests);

	SceneData::AddSetupTask(GraphBuilder, Params, [this]
	{
		auto Filter = Scene.PrimitiveData.MakeFilter().Dirty(Data->FlushRequests);
		for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(Filter))
		{
			FlushPrimitive(ScenePrimitiveId);
		}
	});
}

void FRuntimeVirtualTextureSceneExtension::FlushPrimitive(SceneData::FPrimitiveId ScenePrimitiveId) const
{
	bool bWritesRuntimeVirtualTexture = false;

	const auto PrimitiveBounds = Scene.PrimitiveData.PrimitiveBounds.GetReadView();
	for (TSparseArray<FRuntimeVirtualTextureSceneProxy*>::TConstIterator It(Data->Proxies); It; ++It)
	{
		const FScenePrimitiveBitArray* Entry = Data->RuntimeVirtualTextureMap.Find((*It)->RuntimeVirtualTextureId);
		if (Entry && Entry->IsValidIndex(ScenePrimitiveId) && (*Entry)[ScenePrimitiveId])
		{
			bWritesRuntimeVirtualTexture = true;
			(*It)->Dirty(PrimitiveBounds[ScenePrimitiveId].BoxSphereBounds, EVTInvalidatePriority::Normal);
		}
	}

	if (bWritesRuntimeVirtualTexture)
	{
		// TODO: Material cache flushing still requires the primitive proxy.
		if (FPrimitiveSceneProxy* Proxy = Scene.PrimitiveData.PrimitiveSceneProxies[ScenePrimitiveId])
		{
			if (Proxy->SupportsMaterialCache())
			{
				for (FMaterialCacheVirtualTextureRenderProxy* MaterialCacheProxy : Proxy->MaterialCacheRenderProxies)
				{
					MaterialCacheProxy->Flush(&Scene);
				}
			}
		}
	}
}

class FRuntimeVirtualTextureSceneExtensionUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FRenderer, FRuntimeVirtualTextureSceneExtension);

public:
	FRuntimeVirtualTextureSceneExtensionUpdater(FRuntimeVirtualTextureSceneExtension& InExtension)
		: Extension(InExtension)
		, Data(*InExtension.Data)
	{
	}

	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override
	{
		auto& PrimitiveData = Extension.Scene.PrimitiveData;
		auto PrimitiveSceneProxies = PrimitiveData.PrimitiveSceneProxies.GetReadView();
		for (SceneData::FPrimitiveId Id : PrimitiveData.GetIdView(PrimitiveData.MakeFilter().OnlyDeleted()))
		{
			FPrimitiveSceneProxy* Proxy = PrimitiveSceneProxies[Id];
			if (Proxy->WritesVirtualTexture())
			{
				// Flush before unregistering, while the registration bits and scene bounds are still valid.
				Extension.FlushPrimitive(Id);

				for (int32 RuntimeVirtualTextureId : Proxy->GetRuntimeVirtualTextureIds())
				{
					FScenePrimitiveBitArray& Entry = Data.RuntimeVirtualTextureMap.FindChecked(RuntimeVirtualTextureId);
					ensure(Entry[Id] == true);
					Entry[Id] = false;
				}
			}
		}
	}

	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override
	{
		// Scoped so the write view closes before AddPendingFlushTask, which declares a read on FlushRequests.
		{
			auto& PrimitiveData = Extension.Scene.PrimitiveData;
			auto PrimitiveSceneProxies = PrimitiveData.PrimitiveSceneProxies.GetReadView();
			auto FlushRequestsRW = Data.FlushRequests.GetWriteView();
			for (SceneData::FPrimitiveId Id : PrimitiveData.GetIdView(PrimitiveData.MakeFilter().IncludeAdded()))
			{
				FPrimitiveSceneProxy* Proxy = PrimitiveSceneProxies[Id];
				if (Proxy->WritesVirtualTexture())
				{
					FlushRequestsRW.MarkDirty(Id);

					for (int32 RuntimeVirtualTextureId : Proxy->GetRuntimeVirtualTextureIds())
					{
						FScenePrimitiveBitArray& Entry = Data.RuntimeVirtualTextureMap.FindOrAdd(RuntimeVirtualTextureId);
						Entry.PadToId(Id);
						ensure(Entry[Id] == false);
						Entry[Id] = true;
					}
				}
			}
		}

		Extension.AddPendingFlushTask(GraphBuilder);
	}

private:
	FRuntimeVirtualTextureSceneExtension& Extension;
	/** Reference to the owner's extension data. */
	FRuntimeVirtualTextureSceneExtensionData& Data;
};

ISceneExtensionUpdater* FRuntimeVirtualTextureSceneExtension::CreateUpdater()
{
	return new FRuntimeVirtualTextureSceneExtensionUpdater(*this);
}
