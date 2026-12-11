// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PrimitiveOctreeExtension.h"

#include "WorldSizeDefines.h"
#include "PrimitiveSceneProxy.h"
#include "RendererPrivateUtils.h"
#include "ScenePrivate.h"

IMPLEMENT_SCENE_EXTENSION(FPrimitiveOctreeExtension);

struct FPrimitiveOctreeMutationContext
{
	FScenePrimitiveData::TWriteViewDirect<FOctreeElementId2>& ElementIds;
};

/** Installs the mutation context for the duration of an add/remove burst. */
struct FPrimitiveOctreeMutationContextScope
{
	FPrimitiveOctreeMutationContextScope(FPrimitiveOctree& InOctree, FPrimitiveOctreeMutationContext& InContext)
		: Octree(InOctree)
	{
		check(Octree.MutationContext == nullptr);
		Octree.MutationContext = &InContext;
	}

	~FPrimitiveOctreeMutationContextScope()
	{
		Octree.MutationContext = nullptr;
	}

	FPrimitiveOctree& Octree;
};

class FPrimitiveOctreeExtensionUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FPrimitiveOctreeExtensionUpdater, FPrimitiveOctreeExtension);

public:
	FPrimitiveOctreeExtensionUpdater(FPrimitiveOctreeExtension& InExtension)
		: Extension(InExtension)
	{
	}

	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override;
	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override;

private:
	FPrimitiveOctreeExtension& Extension;
};

FPrimitiveSceneInfoCompact::FPrimitiveSceneInfoCompact(const FScenePrimitiveDataRenderer& PrimitiveData, SceneData::FPrimitiveId InScenePrimitiveId)
	: PrimitiveSceneInfo(PrimitiveData.SceneInfos[InScenePrimitiveId])
	, Proxy(PrimitiveData.PrimitiveSceneProxies[InScenePrimitiveId])
	, ScenePrimitiveId(InScenePrimitiveId)
	, PrimitiveFlagsCompact(PrimitiveData.PrimitiveFlagsCompact[InScenePrimitiveId])
{
	const FPrimitiveBounds& PrimitiveBounds = PrimitiveData.PrimitiveBounds[InScenePrimitiveId];
	Bounds = FCompactBoxSphereBounds(PrimitiveBounds.BoxSphereBounds);
	MinDrawDistance = PrimitiveBounds.MinDrawDistance;
	MaxDrawDistance = PrimitiveBounds.MaxDrawDistance;
}

void FPrimitiveOctreeSemantics::SetElementId(FOctree& Octree, const FPrimitiveSceneInfoCompact& Element, FOctreeElementId2 Id)
{
	// Fired on add, remove-swap relocation and node collapse; any mutation path not routed through a scope asserts.
	check(Octree.MutationContext != nullptr);
	Octree.MutationContext->ElementIds[Element.ScenePrimitiveId] = Id;
}

FPrimitiveOctreeExtension::FPrimitiveOctreeExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, Octree(InScene.PrimitiveData.GetLifetimeDomain(), FVector::ZeroVector, UE_OLD_HALF_WORLD_MAX)
	, ElementIds(InScene.PrimitiveData)
{
}

ISceneExtensionUpdater* FPrimitiveOctreeExtension::CreateUpdater()
{
	return new FPrimitiveOctreeExtensionUpdater(*this);
}

void FPrimitiveOctreeExtension::ApplyWorldOffset(const FVector& InOffset)
{
	auto OctreeRW = Octree.GetWriteView();
	auto ElementIdsRW = ElementIds.GetWriteView();
	FPrimitiveOctreeMutationContext MutationContext{ ElementIdsRW };
	FPrimitiveOctreeMutationContextScope MutationScope(*OctreeRW, MutationContext);

	// ApplyOffset rebuilds the tree, re-adding every element, so it needs the mutation context installed.
	OctreeRW->ApplyOffset(InOffset, /*bGlobalOctree*/ true);
}

void FPrimitiveOctreeExtensionUpdater::PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet)
{
	FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;

	auto Filter = PrimitiveData.MakeFilter()
		.OnlyDeleted();

	auto OctreeRW = Extension.Octree.GetWriteView();
	auto ElementIdsRW = Extension.ElementIds.GetWriteView();
	FPrimitiveOctreeMutationContext MutationContext{ ElementIdsRW };
	FPrimitiveOctreeMutationContextScope MutationScope(*OctreeRW, MutationContext);

	const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();
	for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
	{
		const FOctreeElementId2 ElementId = ElementIdsRW[ScenePrimitiveId];
		if (ElementId.IsValidId())
		{
			check(OctreeRW->GetElementById(ElementId).PrimitiveSceneInfo == SceneInfos[ScenePrimitiveId]);
			OctreeRW->RemoveElement(ElementId);
		}
	}
}

void FPrimitiveOctreeExtensionUpdater::PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet)
{
	FScene& Scene = Extension.Scene;
	FScenePrimitiveDataRenderer& PrimitiveData = Scene.PrimitiveData;
	const bool bSkipNaniteInOctree = ShouldSkipNaniteLPIs(Scene.GetShaderPlatform());

	auto Params = PrimitiveData.MakeParameters()
		.Read(PrimitiveData.SceneInfos)
		.Read(PrimitiveData.PrimitiveSceneProxies)
		.Read(PrimitiveData.PrimitiveBounds)
		.Read(PrimitiveData.PrimitiveFlagsCompact)
		.Write(Extension.Octree)
		.Write(Extension.ElementIds);

	SceneData::AddProcessingTask(Params, [this, bSkipNaniteInOctree]
	{
		SCOPED_NAMED_EVENT(FPrimitiveOctreeExtension_Update, FColor::Red);

		FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;

		auto OctreeRW = Extension.Octree.GetWriteView();
		auto ElementIdsRW = Extension.ElementIds.GetWriteView();
		FPrimitiveOctreeMutationContext MutationContext{ ElementIdsRW };
		FPrimitiveOctreeMutationContextScope MutationScope(*OctreeRW, MutationContext);

		// (Re)insert everything whose bounds were written this update: added and re-added primitives, and
		// draw-distance-only changes, whose rebuilt element picks the new values up from the data arrays. The stale element (old bounds) is dropped first.
		const auto ScenePrimitiveFlagsCompact = PrimitiveData.PrimitiveFlagsCompact.GetReadView();
		auto Filter = PrimitiveData.MakeFilter()
			.Dirty(PrimitiveData.PrimitiveBounds);

		for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
		{
			const FOctreeElementId2 ElementId = ElementIdsRW[ScenePrimitiveId];
			if (ElementId.IsValidId())
			{
				OctreeRW->RemoveElement(ElementId);
				ElementIdsRW[ScenePrimitiveId] = FOctreeElementId2();
			}

			if (!bSkipNaniteInOctree || !ScenePrimitiveFlagsCompact[ScenePrimitiveId].bIsNaniteMesh)
			{
				OctreeRW->AddElement(FPrimitiveSceneInfoCompact(PrimitiveData, ScenePrimitiveId));
			}
		}
	});
}
