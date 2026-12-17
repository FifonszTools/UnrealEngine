// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShadowSceneExtension.h"
#include "LightSceneExtension.h"
#include "ScenePrivate.h"
#include "ShadowRendering.h"
#include "ScenePrimitiveUpdates.h"
#include "HAL/IConsoleManager.h"
#include "RenderingThread.h"
#include "StateStream/StateStreamRenderInterface.h"

TAutoConsoleVariable<bool> CVarCSMShadowDepthReuse(
	TEXT("r.Shadow.CSMShadowDepthReuse"),
	false,
	TEXT("0: Call CSM RenderDepth every frame. (default)\n")
	TEXT("1: Enable CSM ShadowDepth Reuse. This is orthogonal to scrolling."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseInterval(
	TEXT("r.Shadow.CSMShadowDepthReuse.Interval"),
	1,
	TEXT("Interval for any given cascade to call RenderDepth if reuse is on."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseSeparateDynamic(
	TEXT("r.Shadow.CSMShadowDepthReuse.SeparateDynamic"),
	0,
	TEXT("0: Single atlas region per cascade (default)\n")
	TEXT("1: Separate static and dynamic atlas regions per cascade"),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseDynamicInterval(
	TEXT("r.Shadow.CSMShadowDepthReuse.DynamicInterval"),
	1,
	TEXT("Interval for any dynamic-only cascade to call RenderDepth if reuse is on."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseFarInterval(
	TEXT("r.Shadow.CSMShadowDepthReuse.FarInterval"),
	-1,
	TEXT("Override for far cascades interval to call RenderDepth if reuse is on. Far cascades never split, so this applies to the whole far pass\n")
	TEXT("-1: Inherit r.Shadow.CSMShadowDepthReuse.Interval (default - far cascades behave exactly as before)\n")
	TEXT(">=1: Use this interval to set and override the value set by via r.Shadow.CSMShadowDepthReuse.Interval\n"),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseDynamicCascadeMask(
	TEXT("r.Shadow.CSMShadowDepthReuse.DynamicCascadeMask"),
	0,
	TEXT("If splitting cascades for static and dynamic meshes, this is a bitmask of which cascades require split static and dynamic cascades.\n")
	TEXT("0x0: None (default - combined static and dynamic)\n")
	TEXT("0x1: Cascade 0 only\n")
	TEXT("0x2: Cascades 1 only\n")
	TEXT("etc. 0x(2^N) is cascade N only\n")
	TEXT("-1: All cascades\n"),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseValidityMode(
	TEXT("r.Shadow.CSMShadowDepthReuse.ValidityMode"),
	0,
	TEXT("How static/far cascade depth reuse is invalidated (requires r.Shadow.CSMShadowDepthReuse 1).\n")
	TEXT("0: Frame interval (default) - re-render on the .Interval/.FarInterval cadence.\n")
	TEXT("1: Validity - reuse until the light rotates or the cascade footprint leaves the frozen (expanded) footprint.\n")
	TEXT("   Applies to far cascades unconditionally, and to near cascades only when .SeparateDynamic=1 AND the cascade's bit is set in .DynamicCascadeMask (their static-split pass).\n")
	TEXT("   Near cascades without SeparateDynamic/mask, and all dynamic-only passes, stay on the frame-interval cadence."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarCSMShadowDepthReuseFrustumExpansion(
	TEXT("r.Shadow.CSMShadowDepthReuse.FrustumExpansion"),
	0.0f,
	TEXT("Near-cascade guard band as a fraction of cascade radius (e.g. 0.1 renders 10% larger) so validity reuse survives camera movement. 0 = no expansion (default)."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarCSMShadowDepthReuseFarFrustumExpansion(
	TEXT("r.Shadow.CSMShadowDepthReuse.FarFrustumExpansion"),
	0.0f,
	TEXT("Far-cascade guard band as a fraction of cascade radius. Far cascades tolerate more expansion for much longer reuse. 0 = no expansion (default)."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarCSMShadowDepthReuseMaxReuseFrames(
	TEXT("r.Shadow.CSMShadowDepthReuse.MaxReuseFrames"),
	0,
	TEXT("Safety cap on consecutive reused frames in ValidityMode before forcing a re-render. 0 = unlimited (default)."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarCSMShadowDepthReuseLightMoveThreshold(
	TEXT("r.Shadow.CSMShadowDepthReuse.LightMoveThreshold"),
	0.0001f,
	TEXT("Cosine tolerance for light-direction change in ValidityMode. Reuse invalidates when dot(currentLightDir, frozenLightDir) < 1 - threshold."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarCSMShadowDepthReuseFootprintRadiusTolerance(
	TEXT("r.Shadow.CSMShadowDepthReuse.FootprintRadiusTolerance"),
	0.05f,
	TEXT("ValidityMode: re-render when the cascade's needed footprint radius differs from the frozen one by more than this fraction.\n")
	TEXT("The radius follows the camera FOV (skydive, zoom, vehicles). Default 0.05."),
	ECVF_RenderThreadSafe);

// Bumped when a layout-affecting cvar changes; FCSMDepthReuse entries with a stale StateIndex are treated as invalid.
static FThreadSafeCounter GCSMDepthReuseStateIndex(1);
int32 GetCSMDepthReuseStateIndex() { return GCSMDepthReuseStateIndex.GetValue(); }
void BumpCSMDepthReuseStateIndex() { GCSMDepthReuseStateIndex.Increment(); }

// Global sink rather than per-cvar OnChanged callbacks, which would stomp handlers other TUs install on cvars we don't own.
// Compares cached values so StateIndex only bumps on a real change.
static void CSMDepthReuseCVarSinkFunction()
{
	struct FCachedValues
	{
		bool bEnabled = false;
		int32 ValidityMode = 0;
		int32 SeparateDynamic = 0;
		int32 DynamicCascadeMask = 0;
		float FrustumExpansion = 0.0f;
		float FarFrustumExpansion = 0.0f;
		int32 MaxShadowCascades = 0;
		int32 MaxNumFarShadowCascades = 0;
		float FarShadowMinBoundsRadius = 0.0f;
		bool bInitialised = false;

		bool operator!=(const FCachedValues& Other) const
		{
			return bEnabled != Other.bEnabled
				|| ValidityMode != Other.ValidityMode
				|| SeparateDynamic != Other.SeparateDynamic
				|| DynamicCascadeMask != Other.DynamicCascadeMask
				|| FrustumExpansion != Other.FrustumExpansion
				|| FarFrustumExpansion != Other.FarFrustumExpansion
				|| MaxShadowCascades != Other.MaxShadowCascades
				|| MaxNumFarShadowCascades != Other.MaxNumFarShadowCascades
				|| FarShadowMinBoundsRadius != Other.FarShadowMinBoundsRadius;
		}
	};
	static FCachedValues Cached;

	const IConsoleVariable* MaxShadowCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.CSM.MaxCascades"));
	const IConsoleVariable* MaxFarCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.MaxNumFarShadowCascades"));
	const IConsoleVariable* MinBoundsCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.FarShadow.MinBoundsRadius"));

	FCachedValues Current;
	// The enable cvar and ValidityMode both gate GetCSMReuseFootprintExpansion, so changing either changes the rasterized footprint.
	Current.bEnabled = CVarCSMShadowDepthReuse.GetValueOnGameThread();
	Current.ValidityMode = CVarCSMShadowDepthReuseValidityMode.GetValueOnGameThread();
	Current.SeparateDynamic = CVarCSMShadowDepthReuseSeparateDynamic.GetValueOnGameThread();
	Current.DynamicCascadeMask = CVarCSMShadowDepthReuseDynamicCascadeMask.GetValueOnGameThread();
	Current.FrustumExpansion = CVarCSMShadowDepthReuseFrustumExpansion.GetValueOnGameThread();
	Current.FarFrustumExpansion = CVarCSMShadowDepthReuseFarFrustumExpansion.GetValueOnGameThread();
	Current.MaxShadowCascades = MaxShadowCVar ? MaxShadowCVar->GetInt() : 0;
	Current.MaxNumFarShadowCascades = MaxFarCVar ? MaxFarCVar->GetInt() : 0;
	// Changes the far-cascade caster set, so a frozen far capture must be dropped when it changes.
	Current.FarShadowMinBoundsRadius = MinBoundsCVar ? MinBoundsCVar->GetFloat() : 0.0f;
	Current.bInitialised = true;

	if (!Cached.bInitialised)
	{
		Cached = Current;
		return;
	}

	const bool bChanged = (Cached != Current);
	Cached = Current;

	if (bChanged)
	{
		// Enqueued so the increment lands after the ECVF_RenderThreadSafe mirror of the cvar's new value.
		ENQUEUE_RENDER_COMMAND(CSMDepthReuseStateIndexInc)(
			[](FRHICommandListImmediate&)
			{
				BumpCSMDepthReuseStateIndex();
			});
	}
}

static FAutoConsoleVariableSink GCSMDepthReuseCVarSink(FConsoleCommandDelegate::CreateStatic(&CSMDepthReuseCVarSinkFunction));

FCachedShadowMapData::FCachedShadowMapData(const FWholeSceneProjectedShadowInitializer& InInitializer, float InLastUsedTime)
	: Initializer(InInitializer)
	, LastUsedTime(InLastUsedTime)
	, bCachedShadowMapHasPrimitives(true)
	, bCachedShadowMapHasNaniteGeometry(false)
	, LastFrameExtraStaticShadowSubjects(0)
{
}

bool FCSMDepthReuse::IsCaptureResourceStale(const FCSMDepthReuseFrameState& Current) const
{
	// Nothing captured, so nothing can be stale.
	if (!bHasEverRendered)
	{
		return false;
	}

	return StateIndex != GetCSMDepthReuseStateIndex()
		|| !PreviousAtlas.IsValid()
		|| (Current.AtlasDepthTarget != nullptr && (PreviousAtlas.DepthTarget.GetReference() != Current.AtlasDepthTarget || X != Current.X || Y != Current.Y))
		|| ResolutionX != Current.ResolutionX
		|| ResolutionY != Current.ResolutionY
		|| BorderSize != Current.BorderSize;
}

bool FCSMDepthReuse::IsCaptureViewStale(const FCSMDepthReuseFrameState& Current) const
{
	// Nothing captured, so nothing can be stale.
	if (!bHasEverRendered)
	{
		return false;
	}

	// FrozenViewKey 0 means the capturing view had no view state, so it can never match a later frame.
	return FrozenViewKey == 0 || FrozenViewKey != Current.ViewKey;
}

bool FCSMDepthReuse::ShouldRenderDepthThisFrame(const FCSMDepthReuseFrameState& Current) const
{
	// Ahead of the freeze: the atlas tile this slot's depth lives in is gone, so there is nothing to reuse.
	if (IsCaptureResourceStale(Current))
	{
		return true;
	}

	// Explicit-view freeze then takes priority over the view-identity test and the interval and validity
	// heuristics: a captured atlas is view-independent by construction, so keep reusing it across views.
	if (bHasEverRendered && Current.bShadowDepthFrozen)
	{
		return false;
	}

	// Automatic reuse reprojects against the capturing view, so another view has nothing it can reuse.
	if (IsCaptureViewStale(Current))
	{
		return true;
	}

	// Re-render before the reprojected range collapses far enough to stop covering anything.
	if (FrozenSplitFar > 0.0f && Current.bHasDependentView && !FrozenViewForward.IsNearlyZero())
	{
		const float DepthOffset = FVector::DotProduct(Current.ViewOrigin - FrozenViewOrigin, FrozenViewForward);
		if ((FrozenSplitFar - DepthOffset) < FrozenSplitFar * 0.25f)
		{
			return true;
		}
	}

	if (Current.bValidityEligible)
	{
		// Must render at least once to have anything to reuse.
		if (!bHasEverRendered)
		{
			return true;
		}

		// Safety cap. Strict > so N permits N consecutive reused frames as the cvar states.
		const uint32 MaxReuse = static_cast<uint32>(FMath::Max<int32>(CVarCSMShadowDepthReuseMaxReuseFrames.GetValueOnRenderThread(), 0));
		if (MaxReuse > 0 && (Current.CurrentFrameNumber - PreviousRenderDepthFrameNumber) > MaxReuse)
		{
			return true;
		}

		const float Tolerance = FMath::Clamp(CVarCSMShadowDepthReuseLightMoveThreshold.GetValueOnRenderThread(), 0.0f, 1.0f);
		if (FVector::DotProduct(Current.LightDirection, FrozenLightDirection) < 1.0f - Tolerance)
		{
			return true;
		}

		// Footprint radius follows the camera FOV: a capture made with a wide FOV would pass the containment test below long after its content stopped matching.
		// Per cascade, like the containment and depth tests of this function: each of them can already refresh one cascade while a neighbour stays
		// reused, so this test adds no new kind of coverage gap. The gap between a refreshed cascade's live splits and a reused neighbour's reprojected
		// frozen splits is a property of the reprojection, bounded by MaxReuseFrames when set.
		const float RadiusTolerance = FMath::Max(CVarCSMShadowDepthReuseFootprintRadiusTolerance.GetValueOnRenderThread(), 0.0f);
		if (FrozenNeededRadius > 0.0f && FMath::Abs(static_cast<float>(Current.NeededRadius) - FrozenNeededRadius) > FrozenNeededRadius * RadiusTolerance)
		{
			return true;
		}

		// Sphere-in-sphere containment. Both centres use texel-snapped PreShadowTranslation so the snap offset can't force a re-render every frame.
		if (FVector::Dist(-Current.PreShadowTranslation, -PreShadowTranslation) + Current.NeededRadius > FrozenRenderedRadius)
		{
			return true;
		}

		// Still valid - keep reusing the frozen depth.
		return false;
	}

	// Dynamic-only passes use DynamicInterval; far cascades use FarInterval when it is >=0; everything else uses the shared Interval.
	int32 IntervalValue;
	if (Current.bIsDynamicOnly)
	{
		IntervalValue = CVarCSMShadowDepthReuseDynamicInterval.GetValueOnRenderThread();
	}
	else if (Current.bFarShadowCascade && CVarCSMShadowDepthReuseFarInterval.GetValueOnRenderThread() >= 0)
	{
		IntervalValue = CVarCSMShadowDepthReuseFarInterval.GetValueOnRenderThread();
	}
	else
	{
		IntervalValue = CVarCSMShadowDepthReuseInterval.GetValueOnRenderThread();
	}
	const uint32 Interval = static_cast<uint32>(FMath::Max<int32>(IntervalValue, 1));

	if (Current.ShadowSplitIndex < 0)
	{
		return false;
	}

	const uint32 CascadeOffset = static_cast<uint32>(Current.ShadowSplitIndex) % Interval;
	if (!bHasEverRendered)
	{
		return (Current.CurrentFrameNumber % Interval) == CascadeOffset;
	}

	const uint32 FrameGap = Current.CurrentFrameNumber - PreviousRenderDepthFrameNumber;
	return (FrameGap >= Interval) && ((Current.CurrentFrameNumber % Interval) == CascadeOffset);
}

FShadowSceneExtension::~FShadowSceneExtension() = default;

void FShadowSceneExtension::ApplyWorldOffset(const FVector& Offset)
{
	for (const TRefCountPtr<FProjectedShadowInfo>& Preshadow : CachedPreshadows)
	{
		Preshadow->PreShadowTranslation -= Offset;
		Preshadow->ShadowBounds.Center += Offset;
	}
}

void FShadowSceneExtension::ReleaseCachedPreshadow(int32 CachedPreshadowIndex)
{
	const FProjectedShadowInfo& CachedShadow = *CachedPreshadows[CachedPreshadowIndex];
	verify(PreshadowCacheLayout.RemoveElement(
		CachedShadow.X,
		CachedShadow.Y,
		CachedShadow.ResolutionX + CachedShadow.BorderSize * 2,
		CachedShadow.ResolutionY + CachedShadow.BorderSize * 2));
	CachedPreshadows.RemoveAt(CachedPreshadowIndex);
}

void FShadowSceneExtension::InitExtension(FScene& InScene)
{
	// Prime so the first frame doesn't read as a layout change.
	LastSweptStateIndex = GetCSMDepthReuseStateIndex();
}

ISceneExtensionUpdater* FShadowSceneExtension::CreateUpdater()
{
	return new FUpdater(*this);
}

void FShadowSceneExtension::InvalidateCachesForCSMLayoutChange()
{
	const int32 CurrentStateIndex = GetCSMDepthReuseStateIndex();
	if (LastSweptStateIndex == CurrentStateIndex)
	{
		return;
	}
	LastSweptStateIndex = CurrentStateIndex;

	// A layout-cvar change alters which primitives a cascade gathers - IsCaptureResourceStale only covers depth-reuse captures.
	// Local-light caches don't depend on the CSM layout cvars, so they are kept.
	for (auto& Pair : CachedShadowMaps)
	{
		if (Scene.LightSceneData.LightSceneInfoCompact[Pair.Key].LightType != LightType_Directional)
		{
			continue;
		}

		for (FCachedShadowMapData& CachedData : Pair.Value)
		{
			CachedData.InvalidateCachedShadow();
		}
	}
}

void FShadowSceneExtension::RemoveExpiredCacheEntries(float CurrentRealTime)
{
	for (TMap<SceneData::FLightId, TArray<FCachedShadowMapData>>::TIterator CachedShadowMapIt(CachedShadowMaps); CachedShadowMapIt; ++CachedShadowMapIt)
	{
		TArray<FCachedShadowMapData>& ShadowMapDatas = CachedShadowMapIt.Value();

		for (auto& ShadowMapData : ShadowMapDatas)
		{
			if (ShadowMapData.ShadowMap.IsValid() && CurrentRealTime - ShadowMapData.LastUsedTime > 2.0f)
			{
				ShadowMapData.InvalidateCachedShadow();
			}
		}
	}

	// Same expiry for depth-reuse atlases: a slot the layout has orphaned would otherwise pin its pooled render target for the life of the light.
	// A light under an explicit capture-once freeze is exempt - its atlas is pinned deliberately, and releasing it drops the capture the freeze reuses.
	for (auto& Pair : CSMDepthReuseData)
	{
		if (IsShadowDepthFrozen(Pair.Key))
		{
			continue;
		}

		for (FCSMDepthReuse& DepthReuse : Pair.Value)
		{
			if (DepthReuse.PreviousAtlas.IsValid() && CurrentRealTime - DepthReuse.LastUsedTime > 2.0f)
			{
				DepthReuse.PreviousAtlas.Release();
				DepthReuse.bHasEverRendered = false;
			}
		}
	}

#if CSV_PROFILER_STATS
	// Guarded because the macro evaluates its argument unconditionally, and both sizes walk every light's arrays.
	if (FCsvProfiler::IsCapturing_Renderthread())
	{
		CSV_CUSTOM_STAT_GLOBAL(ShadowCacheUsageMB, (float(GetCachedWholeSceneShadowMapsSize()) / 1024) / 1024, ECsvCustomStatOp::Set);
		// Reported separately: pinned by depth reuse, not the static shadow cache, so deliberately outside the GWholeSceneShadowCacheMb budget.
		CSV_CUSTOM_STAT_GLOBAL(CSMDepthReuseUsageMB, (float(GetCSMDepthReuseAtlasesSize()) / 1024) / 1024, ECsvCustomStatOp::Set);
	}
#endif
}

int64 FShadowSceneExtension::GetCSMDepthReuseAtlasesSize() const
{
	// Slots of a split cascade reference the same atlas texture, so dedupe by target rather than summing per slot.
	TSet<const IPooledRenderTarget*> CountedTargets;
	int64 TotalSize = 0;

	for (const auto& Pair : CSMDepthReuseData)
	{
		for (const FCSMDepthReuse& DepthReuse : Pair.Value)
		{
			if (DepthReuse.PreviousAtlas.IsValid())
			{
				bool bAlreadyCounted = false;
				CountedTargets.Add(DepthReuse.PreviousAtlas.DepthTarget, &bAlreadyCounted);
				if (!bAlreadyCounted)
				{
					TotalSize += DepthReuse.PreviousAtlas.ComputeMemorySize();
				}
			}
		}
	}

	return TotalSize;
}

int64 FShadowSceneExtension::GetCachedWholeSceneShadowMapsSize() const
{
	int64 CachedShadowmapMemory = 0;

	for (TMap<SceneData::FLightId, TArray<FCachedShadowMapData>>::TConstIterator CachedShadowMapIt(CachedShadowMaps); CachedShadowMapIt; ++CachedShadowMapIt)
	{
		const TArray<FCachedShadowMapData>& ShadowMapDatas = CachedShadowMapIt.Value();

		for (const auto& ShadowMapData : ShadowMapDatas)
		{
			if (ShadowMapData.ShadowMap.IsValid())
			{
				CachedShadowmapMemory += ShadowMapData.ShadowMap.ComputeMemorySize();
			}
		}
	}

	return CachedShadowmapMemory;
}

TArray<FCachedShadowMapData>* FShadowSceneExtension::GetCachedShadowMapDatas(SceneData::FLightId SceneLightId) const
{
	return CachedShadowMaps.Find(SceneLightId);
}

FCachedShadowMapData& FShadowSceneExtension::GetCachedShadowMapDataRef(SceneData::FLightId SceneLightId, int32 ShadowMapIndex) const
{
	TArray<FCachedShadowMapData>& CachedShadowMapDatas = CachedShadowMaps.FindChecked(SceneLightId);
	checkSlow(ShadowMapIndex >= 0 && ShadowMapIndex < CachedShadowMapDatas.Num());
	return CachedShadowMapDatas[ShadowMapIndex];
}

const FCachedShadowMapData* FShadowSceneExtension::GetCachedShadowMapData(SceneData::FLightId SceneLightId, int32 ShadowMapIndex) const
{
	const TArray<FCachedShadowMapData>* CachedShadowMapDatas = CachedShadowMaps.Find(SceneLightId);
	if (CachedShadowMapDatas && ShadowMapIndex >= 0 && ShadowMapIndex < CachedShadowMapDatas->Num())
	{
		return &(*CachedShadowMapDatas)[ShadowMapIndex];
	}
	return nullptr;
}

TArray<FCSMDepthReuse>* FShadowSceneExtension::GetCSMDepthReuseData(SceneData::FLightId SceneLightId) const
{
	return CSMDepthReuseData.Find(SceneLightId);
}

FCSMDepthReuse& FShadowSceneExtension::GetCSMDepthReuseRef(SceneData::FLightId SceneLightId, int32 ShadowMapIndex) const
{
	TArray<FCSMDepthReuse>& CSMDepthReuseDatas = CSMDepthReuseData.FindChecked(SceneLightId);
	checkSlow(ShadowMapIndex >= 0 && ShadowMapIndex < CSMDepthReuseDatas.Num());
	return CSMDepthReuseDatas[ShadowMapIndex];
}

const FCSMDepthReuse* FShadowSceneExtension::GetCSMDepthReuse(SceneData::FLightId SceneLightId, int32 ShadowMapIndex) const
{
	const TArray<FCSMDepthReuse>* CSMDepthReuseDatas = CSMDepthReuseData.Find(SceneLightId);
	if (CSMDepthReuseDatas && ShadowMapIndex >= 0 && ShadowMapIndex < CSMDepthReuseDatas->Num())
	{
		return &(*CSMDepthReuseDatas)[ShadowMapIndex];
	}
	return nullptr;
}


const FShadowDepthCaptureView* FShadowSceneExtension::GetCapturedView(SceneData::FLightId SceneLightId) const
{
	if (const FShadowDepthCaptureState* State = CapturedViewStatePerLight.Find(SceneLightId))
	{
		return State->CapturedView.IsSet() ? &State->CapturedView.GetValue() : nullptr;
	}
	return nullptr;
}

bool FShadowSceneExtension::IsShadowDepthFrozen(SceneData::FLightId SceneLightId) const
{
	if (const FShadowDepthCaptureState* State = CapturedViewStatePerLight.Find(SceneLightId))
	{
		return State->bShadowDepthFrozen;
	}
	return false;
}

void FShadowSceneExtension::SetCapturedView(SceneData::FLightId SceneLightId, const FShadowDepthCaptureView& View) const
{
	FShadowDepthCaptureState& State = CapturedViewStatePerLight.FindOrAdd(SceneLightId);
	State.CapturedView = View;
	State.bShadowDepthFrozen = false;
}

void FShadowSceneExtension::ClearCapturedView(SceneData::FLightId SceneLightId) const
{
	CapturedViewStatePerLight.Remove(SceneLightId);
}

void FShadowSceneExtension::NotifyCSMDepthRendered(SceneData::FLightId SceneLightId) const
{
	if (FShadowDepthCaptureState* State = CapturedViewStatePerLight.Find(SceneLightId))
	{
		// CapturedView is retained rather than reset so the cascade math stays fitted to the requested view
		// A re-render forced after this point then re-bakes that pose instead of the live camera.
		if (State->CapturedView.IsSet())
		{
			State->bShadowDepthFrozen = true;
		}
	}
}

void FShadowSceneExtension::FUpdater::PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet)
{
	FScene* ScenePtr = static_cast<FScene*>(&ShadowSceneExtension.Scene);

	// Remove cached shadow maps, depth reuse data and cached preshadows for removed lights
	FScene::FLightSceneData& LightSceneData = ScenePtr->LightSceneData;
	const auto RemovedLights = LightSceneData.GetIdView(LightSceneData.MakeFilter().OnlyDeleted());
	if (RemovedLights.AreAnyValid())
	{
		for (SceneData::FLightId SceneLightId : RemovedLights)
		{
			ShadowSceneExtension.CachedShadowMaps.Remove(SceneLightId);
			ShadowSceneExtension.CSMDepthReuseData.Remove(SceneLightId);
			ShadowSceneExtension.CapturedViewStatePerLight.Remove(SceneLightId);
			ShadowSceneExtension.PersistentShadowHistories.RemoveAt(SceneLightId);
		}

		for (int32 CachedShadowIndex = ShadowSceneExtension.CachedPreshadows.Num() - 1; CachedShadowIndex >= 0; CachedShadowIndex--)
		{
			if (LightSceneData.DirtyState.IsDeleted(ShadowSceneExtension.CachedPreshadows[CachedShadowIndex]->GetLightSceneInfo().Id))
			{
				ShadowSceneExtension.ReleaseCachedPreshadow(CachedShadowIndex);
			}
		}
	}

	// Invalidate cached shadows when a shadow-casting primitive is removed. CSMDepthReuse is deliberately not invalidated here - see the StateIndex doc.
	// DirectionalLights still holds the lights removed this update; their cached shadow maps were dropped above.

	for (const FLightSceneInfo* LightSceneInfo : ScenePtr->DirectionalLights)
	{
		TArray<FCachedShadowMapData>* CachedShadowMapDatas = ShadowSceneExtension.GetCachedShadowMapDatas(LightSceneInfo->Id);

		if (CachedShadowMapDatas)
		{
			for (FCachedShadowMapData& CachedShadowMapData : *CachedShadowMapDatas)
			{
				const int32 BitmapNum = CachedShadowMapData.StaticShadowSubjectPersistentPrimitiveIdMap.Num();
				for (SceneData::FPrimitiveId ScenePrimitiveId : ChangeSet.RemovedPrimitiveIds)
				{
					// Only PostSceneUpdate sizes this bitmap, so a newer entry can be out of range; out-of-range means "not a static subject".
					if (ScenePrimitiveId.Index >= 0 && ScenePrimitiveId.Index < BitmapNum && CachedShadowMapData.StaticShadowSubjectPersistentPrimitiveIdMap[ScenePrimitiveId.Index] == true)
					{
						CachedShadowMapData.InvalidateCachedShadow();
						break;
					}
				}
			}
		}
	}
}

void FShadowSceneExtension::FUpdater::PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet)
{
	// Resize primitive tracking bitmaps to match new scene size
	FScene* ScenePtr = static_cast<FScene*>(&ShadowSceneExtension.Scene);
	const int32 MaxPersistentPrimitiveIndex = ScenePtr->GetMaxPersistentPrimitiveIndex();

	for (auto& Pair : ShadowSceneExtension.CachedShadowMaps)
	{
		for (FCachedShadowMapData& CachedShadowMapData : Pair.Value)
		{
			CachedShadowMapData.StaticShadowSubjectPersistentPrimitiveIdMap.SetNum(MaxPersistentPrimitiveIndex, false);
		}
	}
}

void FShadowSceneExtension::AdvancePersistentShadowHistories()
{
	for (FPersistentShadowHistory& History : PersistentShadowHistories)
	{
		Swap(History.Prev, History.Current);
		// Keep the allocations of a light that rendered shadows, free those of one that did not.
		if (History.Prev.IsEmpty())
		{
			History.Prev.Empty();
			History.Current.Empty();
		}
		else
		{
			History.Current.Reset();
		}
	}
}

void FShadowSceneExtension::FUpdater::PostLightsUpdate(FRDGBuilder& GraphBuilder, const FLightSceneChangeSet& LightSceneChangeSet)
{
	// PreSceneUpdate removed the slot of a deleted light, so a reused id starts with no history.
	for (SceneData::FLightId SceneLightId : LightSceneChangeSet.AddedLightIds)
	{
		ShadowSceneExtension.PersistentShadowHistories.EmplaceAt(SceneLightId, FPersistentShadowHistory());
	}

	// The captured views ride the light state stream entities, written with the light's id once FLightSceneExtension has bound it.
	if (UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&ShadowSceneExtension.Scene))
	{
		RenderConsumer->ForeachDirtyComponents(
			[&](const FShadowDepthCaptureView& View, const UE::StateStream::TRenderConsumerContext<UE::StateStream::Light::FEntity>& ConsumerContext)
		{
			const SceneData::FLightId SceneLightId = ConsumerContext.SceneDataId;
			if (View.IsValid())
			{
				// A request seen again (the component reported dirty without a new write) must not unfreeze its capture.
				const FShadowDepthCaptureView* CapturedView = ShadowSceneExtension.GetCapturedView(SceneLightId);
				if (!CapturedView || CapturedView->RequestId != View.RequestId)
				{
					ShadowSceneExtension.SetCapturedView(SceneLightId, View);
				}
			}
			else
			{
				ShadowSceneExtension.ClearCapturedView(SceneLightId);
			}
		});
	}
}

IMPLEMENT_SCENE_EXTENSION(FShadowSceneExtension);

ISceneExtensionRenderer* FShadowSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	FSceneRenderer* SceneRenderer = InSceneRenderer.AsSceneRenderer();
	return SceneRenderer ? new FRenderer(*SceneRenderer) : nullptr;
}

FShadowSceneExtension::FRenderer::FRenderer(FSceneRenderer& InSceneRenderer)
	: ISceneExtensionRenderer(InSceneRenderer)
	, SceneRenderer(InSceneRenderer)
{
}

void FShadowSceneExtension::FRenderer::PostRender(FRDGBuilder& GraphBuilder)
{
	UE::Renderer::ShadowFrustums::RespondToEndpointRequests(GraphBuilder, SceneRenderer, ShadowFrustumsCache);
}
