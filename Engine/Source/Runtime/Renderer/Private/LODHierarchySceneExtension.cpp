// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LODHierarchySceneExtension.h"

#include "PrimitiveSceneInfo.h"
#include "ScenePrivate.h"
#include "ScenePrimitiveDataRenderer.h"
#include "SceneRendering.h"
#include "SceneVisibilityPrivate.h"
#include "Shadows/LightPrimitivePairSceneExtension.h"
#include "StaticMeshes/StaticMeshSceneExtension.h"
#include "CachedSystemScalabilityCVars.h"

IMPLEMENT_SCENE_EXTENSION(FLODHierarchySceneExtension);

FLODHierarchySceneExtension::FLODHierarchySceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
{
}

void FLODHierarchySceneExtension::AddChildNode(const FPrimitiveComponentId ParentId, FPrimitiveSceneInfo* ChildSceneInfo)
{
	if (ParentId.IsValid() && ChildSceneInfo)
	{
		FLODSceneNode* Parent = SceneNodes.Find(ParentId);

		// If parent SceneNode hasn't been created yet (possible, depending on the order actors are added to the scene)
		if (!Parent)
		{
			// Create parent SceneNode, assign correct SceneInfo
			Parent = &SceneNodes.Add(ParentId, FLODSceneNode());

			FPrimitiveSceneInfo* ParentSceneInfo = Scene.GetPrimitiveSceneInfo(ParentId);
			if (ParentSceneInfo)
			{
				Parent->SceneInfo = ParentSceneInfo;
				check(Parent->SceneInfo->PrimitiveComponentId == ParentId);
			}
		}

		Parent->AddChild(ChildSceneInfo);
	}
}

void FLODHierarchySceneExtension::RemoveChildNode(const FPrimitiveComponentId ParentId, FPrimitiveSceneInfo* ChildSceneInfo)
{
	if (ParentId.IsValid() && ChildSceneInfo)
	{
		if (FLODSceneNode* Parent = SceneNodes.Find(ParentId))
		{
			Parent->RemoveChild(ChildSceneInfo);

			// Delete from scene if no children remain
			if (Parent->ChildrenSceneInfos.Num() == 0)
			{
				SceneNodes.Remove(ParentId);
			}
		}
	}
}

void FLODHierarchySceneExtension::UpdateNodeSceneInfo(FPrimitiveComponentId NodeId, FPrimitiveSceneInfo* SceneInfo)
{
	if (FLODSceneNode* Node = SceneNodes.Find(NodeId))
	{
		Node->SceneInfo = SceneInfo;
	}
}

void FLODHierarchySceneExtensionRenderer::ClearVisibilityState(FViewInfo& View)
{
	if (FSceneViewState* ViewState = GetSceneViewState(View))
	{
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
		// Skip update logic when frozen
		if (ViewState->bIsFrozen)
		{
			return;
		}
#endif
		FHLODVisibilityState& HLODState = ViewState->HLODVisibilityState;

		if(HLODState.IsValidIndex(SceneData::FPrimitiveId{ 0 }))
		{
			HLODState.PrimitiveFadingLODMap.Empty(0);
			HLODState.PrimitiveFadingOutLODMap.Empty(0);
			HLODState.ForcedVisiblePrimitiveMap.Empty(0);
			HLODState.ForcedHiddenPrimitiveMap.Empty(0);
		}

		TMap<FPrimitiveComponentId, FHLODSceneNodeVisibilityState>& VisibilityStates = ViewState->HLODSceneNodeVisibilityStates;

		if(VisibilityStates.Num() > 0)
		{
			VisibilityStates.Empty(0);
		}
	}
}

void FLODHierarchySceneExtensionRenderer::UpdateVisibilityStates(FViewInfo& View, int32 ViewIndex)
{
	TMap<FPrimitiveComponentId, FLODSceneNode>& SceneNodes = Extension.SceneNodes;

	if (FSceneViewState* ViewState = GetSceneViewState(View))
	{
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
		// Skip update logic when frozen
		if (ViewState->bIsFrozen)
		{
			return;
		}
#endif
		QUICK_SCOPE_CYCLE_COUNTER(STAT_ViewVisibilityTime_HLODUpdate);

		// Per-frame initialization
		FHLODVisibilityState& HLODState = ViewState->HLODVisibilityState;
		TMap<FPrimitiveComponentId, FHLODSceneNodeVisibilityState>& VisibilityStates = ViewState->HLODSceneNodeVisibilityStates;

		const int32 MaxPersistentIndex = Scene.GetMaxPersistentPrimitiveIndex();
		HLODState.PrimitiveFadingLODMap.Init(false, MaxPersistentIndex);
		HLODState.PrimitiveFadingOutLODMap.Init(false, MaxPersistentIndex);
		HLODState.ForcedVisiblePrimitiveMap.Init(false, MaxPersistentIndex);
		HLODState.ForcedHiddenPrimitiveMap.Init(false, MaxPersistentIndex);

		if (HLODState.PrimitiveFadingLODMap.Num() != MaxPersistentIndex)
		{
			checkf(0, TEXT("HLOD update incorrectly allocated primitive maps"));
			return;
		}

		int32 UpdateCount = ++HLODState.UpdateCount;

		// Update persistent state on temporal dither sync frames
		const FTemporalLODState& LODState = ViewState->GetTemporalLODState();
		bool bSyncFrame = false;

		if (HLODState.TemporalLODSyncTime != LODState.TemporalLODTime[0])
		{
			HLODState.TemporalLODSyncTime = LODState.TemporalLODTime[0];
			bSyncFrame = true;

			// Only update our scaling on sync frames else we might end up changing transition direction mid-fade
			const FCachedSystemScalabilityCVars& ScalabilityCVars = GetCachedScalabilityCVars();
			if (ScalabilityCVars.FieldOfViewAffectsHLOD)
			{
				HLODState.FOVDistanceScaleSq = ScalabilityCVars.CalculateFieldOfViewDistanceScale(View.DesiredFOV);
				HLODState.FOVDistanceScaleSq *= HLODState.FOVDistanceScaleSq;
			}
			else
			{
				HLODState.FOVDistanceScaleSq = 1.f;
			}
		}

		const auto PrimitiveBounds = Scene.PrimitiveData.PrimitiveBounds.GetReadView();
		const FStaticMeshSceneExtension& StaticMeshExtension = Scene.GetExtension<FStaticMeshSceneExtension>();
		const auto StaticMeshesView = StaticMeshExtension.GetStaticMeshes().GetReadView();

		for (auto Iter = SceneNodes.CreateIterator(); Iter; ++Iter)
		{
			FLODSceneNode& Node = Iter.Value();
			FPrimitiveSceneInfo* SceneInfo = Node.SceneInfo;

			if (!SceneInfo || !SceneInfo->PrimitiveComponentId.IsValid() || !SceneInfo->IsIndexValid())
			{
				continue;
			}

			FHLODSceneNodeVisibilityState& NodeVisibility = VisibilityStates.FindOrAdd(SceneInfo->PrimitiveComponentId);
			const SceneData::FPrimitiveId ScenePrimitiveId = SceneInfo->GetSceneDataId();
			const TArray<FStaticMeshBatchRelevance>& NodeMeshRelevances = StaticMeshesView[ScenePrimitiveId].Relevances;

			// Ignore already updated nodes, or those that we can't work with
			if (NodeVisibility.UpdateCount == UpdateCount || !NodeMeshRelevances.IsValidIndex(0))
			{
				continue;
			}

			if (!PrimitiveBounds.IsValidId(ScenePrimitiveId))
			{
				checkf(0, TEXT("A HLOD Node's PrimitiveSceneInfo ScenePrimitiveId was not a valid ID!"));
				continue;
			}

			const FPrimitiveBounds& Bounds = PrimitiveBounds[ScenePrimitiveId];
			const bool bForcedIntoView = FMath::IsNearlyZero(Bounds.MinDrawDistance);

			// Update visibility states of this node and owned children
			float ClosestDistSquared, FurthestDistSquared;

			if (GDistanceCullToSphereEdge)
			{
				ComputeDistances(Bounds, View.ViewMatrices.GetViewOrigin(), ClosestDistSquared, FurthestDistSquared);
			}
			else
			{
				ClosestDistSquared = FurthestDistSquared = Bounds.BoxSphereBounds.ComputeSquaredDistanceFromBoxToPoint(View.ViewMatrices.GetViewOrigin());
			}

			const bool bNearCulled = FurthestDistSquared  < FMath::Square(Bounds.MinDrawDistance) * HLODState.FOVDistanceScaleSq;
			const bool bFarCulled = ClosestDistSquared > Bounds.MaxDrawDistance * Bounds.MaxDrawDistance * HLODState.FOVDistanceScaleSq;

			const bool bIsInDrawRange = !bNearCulled && !bFarCulled;

			const bool bWasFadingPreUpdate = !!NodeVisibility.bIsFading;
			const bool bIsDitheredTransition = NodeMeshRelevances[0].bDitheredLODTransition;

			if (bIsDitheredTransition && !bForcedIntoView)
			{
				// Update fading state with syncs
				if (bSyncFrame)
				{
					// Fade when HLODs change threshold
					const bool bChangedRange = bIsInDrawRange != !!NodeVisibility.bWasVisible;

					if (NodeVisibility.bIsFading)
					{
						NodeVisibility.bIsFading = false;
					}
					else if (bChangedRange)
					{
						NodeVisibility.bIsFading = true;
					}

					NodeVisibility.bWasVisible = NodeVisibility.bIsVisible;
					NodeVisibility.bIsVisible = bIsInDrawRange;
				}
			}
			else
			{
				// Instant transitions without dithering
				NodeVisibility.bWasVisible = NodeVisibility.bIsVisible;
				NodeVisibility.bIsVisible = bIsInDrawRange || bForcedIntoView;
				NodeVisibility.bIsFading = false;
			}

			// Flush cached lighting data when changing visible contents
			if (NodeVisibility.bIsVisible != NodeVisibility.bWasVisible || bWasFadingPreUpdate || NodeVisibility.bIsFading)
			{
				FlushPrimitivesPerView[ViewIndex].Set(ScenePrimitiveId);
			}

			// Force fully disabled view relevance so shadows don't attempt to recompute
			if (!NodeVisibility.bIsVisible)
			{
				if (View.PrimitiveViewRelevanceMap.IsValidIndex(ScenePrimitiveId))
				{
					FPrimitiveViewRelevance& ViewRelevance = View.PrimitiveViewRelevanceMap[ScenePrimitiveId];
					FMemory::Memzero(&ViewRelevance, sizeof(FPrimitiveViewRelevance));
					ViewRelevance.bInitializedThisFrame = true;
				}
				else
				{
					checkf(0, TEXT("A HLOD Node's ScenePrimitiveId was out of View.Relevancy bounds!"));
				}
			}

			// NOTE: We update our children last as HideNodeChildren can add new visibility
			// states, potentially invalidating our cached reference above, NodeVisibility
			if (NodeVisibility.bIsFading)
			{
				// Fade until state back in sync
				HLODState.PrimitiveFadingLODMap[ScenePrimitiveId] = true;
				HLODState.PrimitiveFadingOutLODMap[ScenePrimitiveId] = !NodeVisibility.bIsVisible;
				HLODState.ForcedVisiblePrimitiveMap[ScenePrimitiveId] = true;
				ApplyNodeFadingToChildren(ViewState, Node, NodeVisibility, true, !!NodeVisibility.bIsVisible);
			}
			else if (NodeVisibility.bIsVisible)
			{
				// If stable and visible, override hierarchy visibility
				HLODState.ForcedVisiblePrimitiveMap[ScenePrimitiveId] = true;
				HideNodeChildren(ViewState, Node);
			}
			else
			{
				// Not visible and waiting for a transition to fade, keep HLOD hidden
				HLODState.ForcedHiddenPrimitiveMap[ScenePrimitiveId] = true;

				// Also hide children when performing far culling
				if (bFarCulled)
				{
					HideNodeChildren(ViewState, Node);
				}
			}
		}
	}
}

void FLODHierarchySceneExtensionRenderer::ApplyNodeFadingToChildren(FSceneViewState* ViewState, FLODSceneNode& Node, FHLODSceneNodeVisibilityState& NodeVisibility, const bool bIsFading, const bool bIsFadingOut)
{
	checkSlow(ViewState);
	if (Node.SceneInfo)
	{
		FHLODVisibilityState& HLODState = ViewState->HLODVisibilityState;
		NodeVisibility.UpdateCount = HLODState.UpdateCount;

		// Force visibility during fades
		for (const auto Child : Node.ChildrenSceneInfos)
		{
			if (!Child || !Child->PrimitiveComponentId.IsValid() || !Child->IsIndexValid())
			{
				continue;
			}

			const SceneData::FPrimitiveId ChildScenePrimitiveId = Child->GetSceneDataId();

			if (!HLODState.PrimitiveFadingLODMap.IsValidIndex(ChildScenePrimitiveId))
			{
				checkf(0, TEXT("A HLOD Child's ScenePrimitiveId was out of FadingMap's bounds!"));
				continue;
			}

			HLODState.PrimitiveFadingLODMap[ChildScenePrimitiveId] = bIsFading;
			HLODState.PrimitiveFadingOutLODMap[ChildScenePrimitiveId] = bIsFadingOut;
			HLODState.ForcedHiddenPrimitiveMap[ChildScenePrimitiveId] = false;

			if (bIsFading)
			{
				HLODState.ForcedVisiblePrimitiveMap[ChildScenePrimitiveId] = true;
			}

			// Fading only occurs at the adjacent hierarchy level, below should be hidden
			if (FLODSceneNode* ChildNode = Extension.SceneNodes.Find(Child->PrimitiveComponentId))
			{
				HideNodeChildren(ViewState, *ChildNode);
			}
		}
	}
}

void FLODHierarchySceneExtensionRenderer::HideNodeChildren(FSceneViewState* ViewState, FLODSceneNode& Node)
{
	checkSlow(ViewState);
	if (Node.SceneInfo)
	{
		FHLODVisibilityState& HLODState = ViewState->HLODVisibilityState;
		TMap<FPrimitiveComponentId, FHLODSceneNodeVisibilityState>& VisibilityStates = ViewState->HLODSceneNodeVisibilityStates;
		FHLODSceneNodeVisibilityState& NodeVisibility = VisibilityStates.FindOrAdd(Node.SceneInfo->PrimitiveComponentId);

		if (NodeVisibility.UpdateCount != HLODState.UpdateCount)
		{
			NodeVisibility.UpdateCount = HLODState.UpdateCount;

			for (const auto Child : Node.ChildrenSceneInfos)
			{
				if (!Child || !Child->PrimitiveComponentId.IsValid() || !Child->IsIndexValid())
				{
					continue;
				}

				const SceneData::FPrimitiveId ChildScenePrimitiveId = Child->GetSceneDataId();

				if (!HLODState.ForcedHiddenPrimitiveMap.IsValidIndex(ChildScenePrimitiveId))
				{
					checkf(0, TEXT("A HLOD Child's ScenePrimitiveId was out of ForcedHidden's bounds!"));
					continue;
				}

				HLODState.ForcedHiddenPrimitiveMap[ChildScenePrimitiveId] = true;

				// Clear the force visible flag in case the child was processed before it's parent
				HLODState.ForcedVisiblePrimitiveMap[ChildScenePrimitiveId] = false;

				if (FLODSceneNode* ChildNode = Extension.SceneNodes.Find(Child->PrimitiveComponentId))
				{
					HideNodeChildren(ViewState, *ChildNode);
				}
			}
		}
	}
}

/**
 * Drives the hierarchy lifecycle from the scene change sets: PreSceneUpdate unlinks removed primitives;
 * PostSceneUpdate links added primitives and registers their node scene infos.
 */
class FLODHierarchySceneExtensionUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FLODHierarchySceneExtensionUpdater, FLODHierarchySceneExtension);

public:
	FLODHierarchySceneExtensionUpdater(FLODHierarchySceneExtension& InExtension)
		: Extension(InExtension)
	{
	}

	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override
	{
		for (FPrimitiveSceneInfo* PrimitiveSceneInfo : ChangeSet.RemovedPrimitiveSceneInfos)
		{
			// clear it up, parent is getting removed
			Extension.UpdateNodeSceneInfo(PrimitiveSceneInfo->PrimitiveComponentId, nullptr);
		}

		for (FPrimitiveSceneInfo* PrimitiveSceneInfo : ChangeSet.RemovedPrimitiveSceneInfos)
		{
			if (PrimitiveSceneInfo->LODParentComponentId.IsValid())
			{
				Extension.RemoveChildNode(PrimitiveSceneInfo->LODParentComponentId, PrimitiveSceneInfo);
			}
		}
	}

	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override
	{
		for (FPrimitiveSceneInfo* PrimitiveSceneInfo : ChangeSet.AddedPrimitiveSceneInfos)
		{
			// Set LOD parent information if valid
			if (PrimitiveSceneInfo->LODParentComponentId.IsValid())
			{
				Extension.AddChildNode(PrimitiveSceneInfo->LODParentComponentId, PrimitiveSceneInfo);
			}

			// Update scene LOD tree
			Extension.UpdateNodeSceneInfo(PrimitiveSceneInfo->PrimitiveComponentId, PrimitiveSceneInfo);
		}
	}

private:
	FLODHierarchySceneExtension& Extension;
};

ISceneExtensionUpdater* FLODHierarchySceneExtension::CreateUpdater()
{
	return new FLODHierarchySceneExtensionUpdater(*this);
}

ISceneExtensionRenderer* FLODHierarchySceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	return new FLODHierarchySceneExtensionRenderer(InSceneRenderer, *this);
}

void FLODHierarchySceneExtensionRenderer::PreVisibilityTasks(FRDGBuilder& GraphBuilder)
{
	if (!IsActive())
	{
		return;
	}

	// Indexed by the visibility packet's view index, which runs over the family's AllViews (custom render pass views included), not the renderer's Views.
	FlushPrimitivesPerView.SetNum(ViewFamily->AllViews.Num());
	for (FScenePrimitiveDirtyArray& FlushPrimitives : FlushPrimitivesPerView)
	{
		FlushPrimitives.PadToNum(Scene.GetMaxPersistentPrimitiveIndex());
	}
}

void FLODHierarchySceneExtensionRenderer::FlushCachedShadowMaps()
{
	if (FlushPrimitivesPerView.IsEmpty())
	{
		return;
	}

	FScenePrimitiveDataRenderer& PrimitiveData = Scene.PrimitiveData;

	// One pass over the union of the views' marks, without merging the masks first.
	auto Filter = PrimitiveData.MakeFilter();
	for (const FScenePrimitiveDirtyArray& FlushPrimitives : FlushPrimitivesPerView)
	{
		Filter.Any(FlushPrimitives.GetDirtyMask());
	}

	const auto FlushIds = PrimitiveData.GetIdView(Filter);
	if (FlushIds.GetUpperBoundCount() == 0)
	{
		FlushPrimitivesPerView.Reset();
		return;
	}

	Scene.GetLightPrimitivePairTask().Wait();

	UE::Shadow::FLightPrimitivePairSceneExtension& LightPrimitivePairs = Scene.GetExtension<UE::Shadow::FLightPrimitivePairSceneExtension>();
	const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();
	for (SceneData::FPrimitiveId ScenePrimitiveId : FlushIds)
	{
		LightPrimitivePairs.InvalidatePrimitive(*SceneInfos[ScenePrimitiveId]);
	}

	FlushPrimitivesPerView.Reset();
}

void FLODHierarchySceneExtensionRenderer::PostRender(FRDGBuilder& GraphBuilder)
{
	FlushCachedShadowMaps();
}
