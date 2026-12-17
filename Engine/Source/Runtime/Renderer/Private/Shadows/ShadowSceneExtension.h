// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "ShadowDepthCaptureView.h"
#include "SceneManagement.h"
#include "SceneRendering.h"
#include "SceneExtensions.h"
#include "TextureLayout.h"
#include "Visualization/ShadowFrustumsVisualization.h"

class FProjectedShadowInfo;
class FScene;
struct FLightSceneChangeSet;
class FScenePreUpdateChangeSet;
class FScenePostUpdateChangeSet;
class FSceneUniformBuffer;

// Layout generation counter, atomic and callable from any thread. FCSMDepthReuse::StateIndex records it at capture and IsCaptureResourceStale compares.
// Nothing bumps it for scene-content changes, so in validity mode a new static caster can stay missing unless MaxReuseFrames is set.
extern int32 GetCSMDepthReuseStateIndex();
extern void BumpCSMDepthReuseStateIndex();

// CSM shadow depth reuse CVars (defined in ShadowSceneExtension.cpp)
extern TAutoConsoleVariable<bool> CVarCSMShadowDepthReuse;
extern TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseSeparateDynamic;
extern TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseDynamicCascadeMask;
extern TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseInterval;
extern TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseDynamicInterval;
extern TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseFarInterval;
extern TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseValidityMode;
extern TAutoConsoleVariable<float> CVarCSMShadowDepthReuseFrustumExpansion;
extern TAutoConsoleVariable<float> CVarCSMShadowDepthReuseFarFrustumExpansion;
extern TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseMaxReuseFrames;
extern TAutoConsoleVariable<float> CVarCSMShadowDepthReuseLightMoveThreshold;

/**
 * Cached shadow map data for whole-scene shadows (CSM, point, spot).
 */
class FCachedShadowMapData
{
public:
	FWholeSceneProjectedShadowInitializer Initializer;
	FShadowMapRenderTargetsRefCounted ShadowMap;
	float LastUsedTime;
	bool bCachedShadowMapHasPrimitives;
	bool bCachedShadowMapHasNaniteGeometry;

	/**
	 * The static meshes cast shadow on this cached csm
	 */
	TBitArray<> StaticShadowSubjectPersistentPrimitiveIdMap;

	FIntPoint ShadowBufferResolution;
	FVector PreShadowTranslation;
	float MaxSubjectZ;
	float MinSubjectZ;

	/**
	 * The extra static meshes cast shadow in last frame, if it exceeds the r.Shadow.MaxCSMScrollingStaticShadowSubjects, the cached csm should be rebuilt.
	 */
	int32 LastFrameExtraStaticShadowSubjects;

	void InvalidateCachedShadow()
	{
		ShadowMap.Release();
		StaticShadowSubjectPersistentPrimitiveIdMap.SetRange(0, StaticShadowSubjectPersistentPrimitiveIdMap.Num(), false);
	}

	FCachedShadowMapData(const FWholeSceneProjectedShadowInitializer& InInitializer, float InLastUsedTime);
};

/**
 * Captured-view freeze state for the CSM shadow-depth capture flow. One entry per directional
 * light that has an active capture (or has had one and is now in the frozen reuse phase).
 *
 * Lifecycle:
 *   SetCapturedView    : CapturedView.IsSet() == true,  bShadowDepthFrozen = false  (capture queued)
 *   NotifyCSMDepthRendered (called by ShadowDepthRendering after a successful CSM atlas write):
 *                        CapturedView retained,         bShadowDepthFrozen = true   (now frozen)
 *   ClearCapturedView  : entry removed
 *
 * Note: CapturedView is deliberately retained past the frozen transition. 
 */
class FShadowDepthCaptureState
{
public:
	TOptional<FShadowDepthCaptureView> CapturedView;
	bool bShadowDepthFrozen = false;
};

/**
 * This frame's cascade state, supplied by the caller so FCSMDepthReuse can judge its own capture without reading back from FProjectedShadowInfo.
 */
struct FCSMDepthReuseFrameState
{
	const IPooledRenderTarget* AtlasDepthTarget = nullptr;
	FVector ViewOrigin = FVector::ZeroVector;
	FVector LightDirection = FVector::ZeroVector;
	FVector PreShadowTranslation = FVector::ZeroVector;
	double NeededRadius = 0.0;
	uint32 CurrentFrameNumber = 0;
	uint32 ViewKey = 0;
	uint32 X = 0;
	uint32 Y = 0;
	uint32 ResolutionX = 0;
	uint32 ResolutionY = 0;
	uint32 BorderSize = 0;
	int32 ShadowSplitIndex = INDEX_NONE;
	bool bHasDependentView = false;
	bool bShadowDepthFrozen = false;
	bool bValidityEligible = false;
	bool bIsDynamicOnly = false;
	bool bFarShadowCascade = false;
};

/**
 * Per-cascade depth reuse data for CSM shadow depth amortization.
 */
class FCSMDepthReuse
{
public:
	bool bHasEverRendered;
	uint32 PreviousRenderDepthFrameNumber;
	FShadowMapRenderTargetsRefCounted PreviousAtlas;
	FMatrix44f TranslatedWorldToClipInnerMatrix;
	FMatrix44f TranslatedWorldToClipOuterMatrix;
	float MaxSubjectZ;
	float MinSubjectZ;
	FVector PreShadowTranslation;
	uint32 X;
	uint32 Y;
	// Part of the UV mapping the frozen depth was rasterized with, so a change invalidates the capture.
	uint32 ResolutionX;
	uint32 ResolutionY;
	uint32 BorderSize;
	float FrozenSplitFar;
	float FrozenSplitNear;
	float FrozenFadePlaneOffset;
	float FrozenFadePlaneLength;
	FVector FrozenViewOrigin;
	FVector FrozenViewForward;
	float FrozenRenderedRadius;
	// Needed (unexpanded) footprint radius at capture; follows the camera FOV.
	float FrozenNeededRadius;
	FVector FrozenLightDirection;
	int32 StateIndex;
	// Real time this slot last had a cascade's depth pass mapped to it; drives the LRU release of slots the layout has orphaned.
	float LastUsedTime;
	// Capturing view's FSceneView::GetViewKey() - stable, unlike a pointer, since this struct outlives per-frame FViewInfos. 0 = no view state.
	// Slots are keyed by cascade, not view, so split-screen views alternate on one slot and invalidate each other: reuse is off there.
	uint32 FrozenViewKey;

	FCSMDepthReuse()
		: bHasEverRendered(false)
		, PreviousRenderDepthFrameNumber(0)
		, TranslatedWorldToClipInnerMatrix(FMatrix44f::Identity)
		, TranslatedWorldToClipOuterMatrix(FMatrix44f::Identity)
		, MaxSubjectZ(0.0f)
		, MinSubjectZ(0.0f)
		, PreShadowTranslation(FVector::ZeroVector)
		, X(0)
		, Y(0)
		, ResolutionX(0)
		, ResolutionY(0)
		, BorderSize(0)
		, FrozenSplitFar(0.0f)
		, FrozenSplitNear(0.0f)
		, FrozenFadePlaneOffset(0.0f)
		, FrozenFadePlaneLength(0.0f)
		, FrozenViewOrigin(FVector::ZeroVector)
		, FrozenViewForward(FVector::ZeroVector)
		, FrozenRenderedRadius(0.0f)
		, FrozenNeededRadius(0.0f)
		, FrozenLightDirection(FVector::ZeroVector)
		, StateIndex(0)
		, LastUsedTime(0.0f)
		, FrozenViewKey(0)
	{}

	/** True when the atlas tile holding this slot's depth no longer matches this frame. False when the slot has never rendered. */
	bool IsCaptureResourceStale(const FCSMDepthReuseFrameState& Current) const;

	/** True when this frame's view is not the view that rendered this slot's depth. False when the slot has never rendered. */
	bool IsCaptureViewStale(const FCSMDepthReuseFrameState& Current) const;

	/** Only valid before RenderDepth overwrites the capture this decision reads. */
	bool ShouldRenderDepthThisFrame(const FCSMDepthReuseFrameState& Current) const;
};

struct FPersistentShadowStateKey
{
	int32 AtlasIndex = -1;
	int32 ProjectionId = -1;
	int32 SubjectPrimitiveComponentIndex = -1;
};

inline uint32 GetTypeHash(const FPersistentShadowStateKey& Key)
{
	return HashCombine(HashCombine((uint32)Key.AtlasIndex, (uint32)Key.ProjectionId), (uint32)Key.SubjectPrimitiveComponentIndex);
}

inline bool operator==(const FPersistentShadowStateKey& A, const FPersistentShadowStateKey& B)
{
	return A.AtlasIndex == B.AtlasIndex && A.ProjectionId == B.ProjectionId && A.SubjectPrimitiveComponentIndex == B.SubjectPrimitiveComponentIndex;
}

class FPersistentShadowState
{
public:
	FViewMatrices						ViewMatrices;

	FIntRect							HZBTestViewRect;
	TRefCountPtr<IPooledRenderTarget>	HZB;				// Direct HZB. nullptr for Atlas rendering.
};

/** A light's shadow views and HZBs for HZB occlusion culling: Prev from the last render, Current from this one. */
struct FPersistentShadowHistory
{
	TMap<FPersistentShadowStateKey, FPersistentShadowState> Prev;
	TMap<FPersistentShadowStateKey, FPersistentShadowState> Current;
};

/**
 * Persistent state of non-virtual shadow maps: whole-scene shadow caches, CSM depth reuse, captured views and cached preshadows.
 * Virtual shadow maps keep theirs in FVirtualShadowScene. The renderer holds the per-frame shadow state common to all shadow techniques.
 */
class FShadowSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FShadowSceneExtension);

public:
	/** Only created for the frames that need it. */
	class FRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FShadowSceneExtension);

	public:
		explicit FRenderer(FSceneRenderer& InSceneRenderer);

		virtual void PostRender(FRDGBuilder& GraphBuilder) override;

		FSceneRenderer& SceneRenderer;

		/** Mutable: gathered lazily, including by the authoring overlay, which only has a const scene renderer. */
		mutable UE::Renderer::ShadowFrustums::FFrameCache ShadowFrustumsCache;
	};

	using ISceneExtension::ISceneExtension;

	// Defined out of line: FProjectedShadowInfo is incomplete in this header.
	virtual ~FShadowSceneExtension();

	//~ ISceneExtension interface
	virtual void InitExtension(FScene& InScene) override;
	virtual ISceneExtensionUpdater* CreateUpdater() override;
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;

	/**
	 * Remove cached shadow map entries that haven't been used recently and report stats.
	 */
	void RemoveExpiredCacheEntries(float CurrentRealTime);

	/** Drops directional-light cached shadow maps after a CSM layout-cvar change. Call before this frame's cache mode decisions. */
	void InvalidateCachesForCSMLayoutChange();

	/**
	 * Get the total memory used by all cached shadow maps.
	 */
	int64 GetCachedWholeSceneShadowMapsSize() const;

	/** Pooled render-target memory pinned by depth-reuse atlases, deduped by target. Reported separately from the static shadow cache. */
	int64 GetCSMDepthReuseAtlasesSize() const;

	/**
	 * Cached shadow map accessors. All const-qualified since the underlying data is mutable cache state.
	 */
	TArray<FCachedShadowMapData>* GetCachedShadowMapDatas(SceneData::FLightId SceneLightId) const;
	FCachedShadowMapData& GetCachedShadowMapDataRef(SceneData::FLightId SceneLightId, int32 ShadowMapIndex = 0) const;
	const FCachedShadowMapData* GetCachedShadowMapData(SceneData::FLightId SceneLightId, int32 ShadowMapIndex = 0) const;
	TMap<SceneData::FLightId, TArray<FCachedShadowMapData>>& GetAllCachedShadowMaps() const { return CachedShadowMaps; }

	/**
	 * CSM depth reuse accessors. All const-qualified since the underlying data is mutable cache state.
	 */
	TArray<FCSMDepthReuse>* GetCSMDepthReuseData(SceneData::FLightId SceneLightId) const;
	FCSMDepthReuse& GetCSMDepthReuseRef(SceneData::FLightId SceneLightId, int32 ShadowMapIndex = 0) const;
	const FCSMDepthReuse* GetCSMDepthReuse(SceneData::FLightId SceneLightId, int32 ShadowMapIndex = 0) const;
	TMap<SceneData::FLightId, TArray<FCSMDepthReuse>>& GetAllCSMDepthReuseData() const { return CSMDepthReuseData; }

	const FShadowDepthCaptureView* GetCapturedView(SceneData::FLightId SceneLightId) const;
	bool IsShadowDepthFrozen(SceneData::FLightId SceneLightId) const;
	void SetCapturedView(SceneData::FLightId SceneLightId, const FShadowDepthCaptureView& View) const;
	void ClearCapturedView(SceneData::FLightId SceneLightId) const;
	void NotifyCSMDepthRendered(SceneData::FLightId SceneLightId) const;

	/** Moves the cached preshadows with a world origin shift. */
	void ApplyWorldOffset(const FVector& Offset);

	/** Drops the cached preshadow at CachedPreshadowIndex and frees its rectangle in PreshadowCacheLayout. The index must be valid. */
	void ReleaseCachedPreshadow(int32 CachedPreshadowIndex);

	/** The light's HZB shadow history. The slot exists from the light's add to its removal: render tasks never resize the array. */
	FPersistentShadowHistory& GetPersistentShadowHistory(SceneData::FLightId SceneLightId) const { return PersistentShadowHistories[SceneLightId]; }
	bool HasPersistentShadowHistory(SceneData::FLightId SceneLightId) const { return PersistentShadowHistories.IsValidIndex(SceneLightId); }

	/** Makes every light's Current history its Prev one, and empties Current. Once per render, after the shadow depths. */
	void AdvancePersistentShadowHistories();

	/** Atlas HZB textures from the previous render. */
	TArray<TRefCountPtr<IPooledRenderTarget>> PrevAtlasHZBs;

	TRefCountPtr<IPooledRenderTarget> PreShadowCacheDepthZ;

	/** Preshadows that are currently cached in the PreshadowCache render target. */
	TArray<TRefCountPtr<FProjectedShadowInfo>> CachedPreshadows;

	/** Texture layout that tracks current allocations in the PreshadowCache render target. */
	FTextureLayout PreshadowCacheLayout = FTextureLayout(0, 0, 0, 0);

private:
	class FUpdater : public ISceneExtensionUpdater
	{
	public:
		DECLARE_SCENE_EXTENSION_UPDATER(FUpdater, FShadowSceneExtension);

		FUpdater(FShadowSceneExtension& InShadowSceneExtension) : ShadowSceneExtension(InShadowSceneExtension) {}

		virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override;
		virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override;
		virtual void PostLightsUpdate(FRDGBuilder& GraphBuilder, const FLightSceneChangeSet& LightSceneChangeSet) override;

		FShadowSceneExtension& ShadowSceneExtension;
	};

	friend class FUpdater;

	/** Map from light id to the cached shadowmap data for that light. Mutable as this is cache state modified during rendering. */
	mutable TMap<SceneData::FLightId, TArray<FCachedShadowMapData>> CachedShadowMaps;

	/** Map from light id to per-cascade depth reuse data. Mutable as this is cache state modified during rendering. */
	mutable TMap<SceneData::FLightId, TArray<FCSMDepthReuse>> CSMDepthReuseData;

	/** Mutable: render-thread accessors mutate cache state through const member functions. */
	mutable TMap<SceneData::FLightId, FShadowDepthCaptureState> CapturedViewStatePerLight;

	/** Mutable: the shadow depth tasks write their light's history through the const accessor. */
	mutable TLightSparseArray<FPersistentShadowHistory> PersistentShadowHistories;

	/** StateIndex seen at the last layout check, so a layout-cvar change drops cached maps once rather than per light. */
	mutable int32 LastSweptStateIndex = 0;
};
