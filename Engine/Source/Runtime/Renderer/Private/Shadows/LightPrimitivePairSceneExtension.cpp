// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Shadows/LightPrimitivePairSceneExtension.h"
#include "Algo/Count.h"
#include "Lights/LightSceneProxy.h"
#include "LogRenderer.h"
#include "PrimitiveOctreeExtension.h"
#include "PrimitiveSceneProxy.h"
#include "RendererPrivateUtils.h"
#include "RenderCore.h"
#include "ScenePrivate.h"
#include "Shadows/ShadowSceneExtension.h"

extern bool DoesPlatformNeedLocalLightPrimitiveInteraction(EShaderPlatform ShaderPlatform);
extern bool MobileRequiresStaticMeshUpdateOnLocalLightChange(const FStaticShaderPlatform Platform);
extern int32 GUnbuiltPreviewShadowsInGame;

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
static TAutoConsoleVariable<int32> CVarLightPrimitivePairsAudit(
	TEXT("r.Shadow.LightPrimitivePairs.Audit"),
	0,
	TEXT("1: after every view family batch of renderers, check the light-primitive pairs (pair lists, handles, counters, local light array) and compare its pairs with brute force over the scene; log the counts (ShadowCasterAudit). Costs lights x primitives rule evaluations per batch: test maps."),
	ECVF_RenderThreadSafe);
#endif

namespace UE::Shadow
{

FCasterTraits MakeCasterTraits(const FPrimitiveSceneProxy& Proxy)
{
	FCasterTraits Traits;
	Traits.Shadows |= Proxy.CastsDynamicShadow() ? ECasterShadows::Dynamic : ECasterShadows::None;
	Traits.Shadows |= Proxy.CastsStaticShadow() ? ECasterShadows::Static : ECasterShadows::None;
	Traits.Shadows |= Proxy.CastsCinematicShadow() ? ECasterShadows::Cinematic : ECasterShadows::None;
	if (Proxy.IsNaniteMesh())
	{
		Traits.MeshPath = ECasterMeshPath::Nanite;
	}
	else if (Proxy.AllVertexFactoriesSupportGPUScene())
	{
		Traits.MeshPath = ECasterMeshPath::GPUScene;
	}

	Traits.bHasStaticLighting = Proxy.HasStaticLighting() ? 1 : 0;
	Traits.bOftenMoving = Proxy.IsMeshShapeOftenMoving() ? 1 : 0;
	Traits.bSelfShadowOnly = Proxy.CastsSelfShadowOnly() ? 1 : 0;
	return Traits;
}

/** Mobile counts the rect, point and spot lights that light a primitive per view independently (NumMobileDynamicLocalLights). */
static bool IsMobileDynamicLocalLight(const FScene& Scene, const FLightSceneInfo& Light)
{
	const uint8 LightType = Light.Proxy->GetLightType();
	const bool bLocalLightType = LightType == LightType_Rect || LightType == LightType_Point || LightType == LightType_Spot;
	return Scene.GetShadingPath() == EShadingPath::Mobile && Light.ShouldRenderLightViewIndependent() && bLocalLightType;
}

static EPairObjectShadows GetObjectShadows(const FLightSceneProxy& LightProxy, const FPrimitiveSceneProxy& PrimitiveProxy)
{
	EPairObjectShadows ObjectShadows = EPairObjectShadows::None;
	if (LightProxy.CastsTranslucentShadows() && PrimitiveProxy.CastsVolumetricTranslucentShadow())
	{
		ObjectShadows |= EPairObjectShadows::Translucent;
	}

	// Inset shadows are only supported on directional lights.
	if (LightProxy.GetLightType() == LightType_Directional && PrimitiveProxy.CastsInsetShadow())
	{
		ObjectShadows |= EPairObjectShadows::Inset;
	}

	return ObjectShadows;
}

/** Whether the light lights the primitive dynamically. bOutPrecomputedShadow: the light's shadowing for the primitive is in its precomputed shadow map. */
static bool DoesLightInteract(const FScene& Scene, const FLightSceneProxy& LightProxy, const FPrimitiveSceneProxy& PrimitiveProxy, bool& bOutPrecomputedShadow)
{
	bool bDynamic = true;
	bool bRelevant = false;
	bool bLightMapped = true;
	bool bShadowMapped = false;
	PrimitiveProxy.GetLightRelevance(&LightProxy, bDynamic, bRelevant, bLightMapped, bShadowMapped);

	// Mobile renders stationary and dynamic local lights as dynamic.
	const bool bMobileLocalLight = Scene.GetShadingPath() == EShadingPath::Mobile && LightProxy.IsLocalLight();
	bDynamic |= bMobileLocalLight && bShadowMapped;

	// Lights with static shadowing or lighting do not affect primitives that should use static lighting but have invalid settings
	// (lightmap resolution 0, ...), so that lighting does not stay unbuilt after a build.
	const bool bInvalidStaticLighting = LightProxy.HasStaticShadowing() && PrimitiveProxy.HasStaticLighting() && !PrimitiveProxy.HasValidSettingsForStaticLighting();
	if (!bRelevant || !bDynamic || bInvalidStaticLighting)
	{
		return false;
	}

	bOutPrecomputedShadow = bShadowMapped;

	// Movable directional lights decide shadow relevance per view and CSM settings; they interact only for per-object shadows.
	const bool bDirectional = LightProxy.GetLightType() == LightType_Directional;
	return !bDirectional || LightProxy.HasStaticShadowing() || GetObjectShadows(LightProxy, PrimitiveProxy) != EPairObjectShadows::None;
}

bool EvaluatePair(const FScene& Scene, const FLightSceneInfo& Light, const FPrimitiveSceneInfo& Primitive, FPairDecision& OutDecision)
{
	const FPrimitiveSceneProxy& PrimitiveProxy = *Primitive.Proxy;
	const FLightSceneProxy& LightProxy = *Light.Proxy;

	bool bPrecomputedShadow = false;
	if (!DoesLightInteract(Scene, LightProxy, PrimitiveProxy, bPrecomputedShadow))
	{
		return false;
	}

	EPairObjectShadows ObjectShadows = GetObjectShadows(LightProxy, PrimitiveProxy);
	EPairStatus Status = EPairStatus::None;

	bool bCastsShadow = LightProxy.CastsDynamicShadow() && PrimitiveProxy.CastsDynamicShadow();
	if (PrimitiveProxy.HasStaticLighting())
	{
		const bool bStaticShadow = LightProxy.HasStaticShadowing() && LightProxy.CastsStaticShadow() && PrimitiveProxy.CastsStaticShadow();
		const bool bDynamicShadow = !LightProxy.HasStaticLighting() && LightProxy.CastsDynamicShadow() && PrimitiveProxy.CastsDynamicShadow();
		bCastsShadow = bStaticShadow || bDynamicShadow;
	}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	// Uncached static lighting does not shadow in game unless previewed.
	// Movable primitives built with lightmaps that moved into a new light's influence (ForceSurface) are not unbuilt.
	const bool bBakedCaster = PrimitiveProxy.HasStaticLighting() && PrimitiveProxy.CastsStaticShadow() && PrimitiveProxy.GetLightmapType() != ELightmapType::ForceSurface;
	const bool bLightBakesShadow = LightProxy.HasStaticLighting() || (LightProxy.HasStaticShadowing() && !bPrecomputedShadow);
	if (bCastsShadow && bBakedCaster && bLightBakesShadow)
	{
		Status |= EPairStatus::UnbuiltShadow;
		bCastsShadow = GUnbuiltPreviewShadowsInGame || Scene.IsEditorScene();
	}
#endif

	if (IsMobileDynamicLocalLight(Scene, Light))
	{
		Status |= EPairStatus::MobileDynamicLocalLight;
	}

	// Mobile modulated shadows need the primitive's inset shadow.
	const bool bMobile = Scene.GetShadingPath() == EShadingPath::Mobile;
	const bool bModulatedInset = LightProxy.CastsModulatedShadows() && !LightProxy.UseCSMForDynamicObjects() && LightProxy.HasStaticShadowing();
	if (bMobile && Light.ShouldRenderLightViewIndependent() && bModulatedInset)
	{
		ObjectShadows |= EPairObjectShadows::Inset;
	}

	OutDecision = FPairDecision();
	OutDecision.Status = Status;
	if (bCastsShadow)
	{
		OutDecision.Casting = bPrecomputedShadow ? EPairCasting::DynamicWithPrecomputedShadow : EPairCasting::Dynamic;
		OutDecision.ObjectShadows = ObjectShadows;
	}

	return true;
}

IMPLEMENT_SCENE_EXTENSION(FLightPrimitivePairSceneExtension);

FLightPrimitivePairSceneExtension::FLightPrimitivePairSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
{
}

FCasterRef FLightPrimitivePairSceneExtension::MakeCasterRef(const FPrimitiveSceneInfo& Primitive)
{
	const FPrimitiveSceneProxy& Proxy = *Primitive.Proxy;
	return FCasterRef{ Primitive.GetSceneDataId(), MakeCasterTraits(Proxy), Proxy.GetLightingChannelMask() };
}

static FBox GetSphereBox(const FSphere& Sphere)
{
	return FBox(Sphere.Center - FVector(Sphere.W), Sphere.Center + FVector(Sphere.W));
}

// A moving light keeps its candidate list while its sphere stays inside a query box this much larger, relative to the radius.
static constexpr double CandidateMarginScale = 0.25;

// Distance the sphere box must stay inside the query box, absorbing the rounding difference between the octree's center/extent test and a min/max box test.
static constexpr double CandidateBoxSlack = 1.0;

// The list is rebuilt once it holds twice its built size plus this many primitives.
static constexpr int32 CandidateSlack = 64;

void FLightPrimitivePairSceneExtension::FCandidateList::Add(SceneData::FPrimitiveId Primitive)
{
	const int32 Index = Primitive.GetIndex();
	if (Listed.Num() <= Index)
	{
		Listed.PadToNum(Index + 1, false);
	}

	if (!Listed[Index])
	{
		Listed[Index] = true;
		Primitives.Add(Primitive);
	}
}

template <typename FunctionType>
void FLightPrimitivePairSceneExtension::ForEachLocalLight(SceneData::FPrimitiveId Primitive, const FCompactBoxSphereBounds& Bounds, FunctionType&& Function)
{
	const FBoxCenterAndExtent Box(Bounds.Origin, FVector(Bounds.BoxExtent));
	LocalLights.ForEachOverlapping(Box, [this, Primitive, &Bounds, &Function](const FLocalLightGrid::FLight& Light)
	{
		FLightState& State = Lights[Light.LightIndex];
		if (State.Candidates)
		{
			State.Candidates->Add(Primitive);
		}

		if (IntersectLightSphere(Light.Bounds, Bounds))
		{
			Function(State);
		}
	});
}

template <typename FunctionType>
void FLightPrimitivePairSceneExtension::ForEachCaster(const FLightState& State, const FSphere& LightBounds, FunctionType&& Function) const
{
	const FBoxCenterAndExtent Box(LightBounds.Center, FVector(LightBounds.W));
	const FPrimitiveOctree& PrimitiveOctree = *Scene.GetExtension<FPrimitiveOctreeExtension>().Octree.GetReadView();
	PrimitiveOctree.FindElementsWithBoundsTest(Box, [this, &State, &LightBounds, &Function](const FPrimitiveSceneInfoCompact& Element)
	{
		if (!HasPrimitive(Element.ScenePrimitiveId) || !IntersectLightSphere(LightBounds, Element.Bounds))
		{
			return;
		}

		const FCasterRef& Caster = Casters[Element.ScenePrimitiveId.GetIndex()];
		if (State.Filter.Passes(Caster))
		{
			Function(*Element.PrimitiveSceneInfo, Caster, Element.Bounds);
		}
	});
}

template <typename FunctionType>
void FLightPrimitivePairSceneExtension::ForEachCandidate(const FLightState& State, const FSphere& LightBounds, FunctionType&& Function) const
{
	const FScenePrimitiveDataRenderer& PrimitiveData = Scene.PrimitiveData;
	for (const SceneData::FPrimitiveId Primitive : State.Candidates->Primitives)
	{
		if (!HasPrimitive(Primitive))
		{
			continue;
		}

		const FCompactBoxSphereBounds& Bounds = MemberBounds[Primitive.GetIndex()];
		if (!IntersectLightSphere(LightBounds, Bounds))
		{
			continue;
		}

		const FCasterRef& Caster = Casters[Primitive.GetIndex()];
		if (State.Filter.Passes(Caster))
		{
			Function(*PrimitiveData.SceneInfos[Primitive], Caster, Bounds);
		}
	}
}

void FLightPrimitivePairSceneExtension::BuildCandidates(FLightState& State, const FBox& QueryBox)
{
	FCandidateList& List = State.Candidates ? *State.Candidates : State.Candidates.Emplace();
	List.Primitives.Reset();
	List.Listed.Init(false, Members.Num());

	const FPrimitiveOctree& PrimitiveOctree = *Scene.GetExtension<FPrimitiveOctreeExtension>().Octree.GetReadView();
	PrimitiveOctree.FindElementsWithBoundsTest(FBoxCenterAndExtent(QueryBox), [this, &List](const FPrimitiveSceneInfoCompact& Element)
	{
		if (HasPrimitive(Element.ScenePrimitiveId))
		{
			List.Add(Element.ScenePrimitiveId);
		}
	});

	// Walking the list in index order reads the scene's per-primitive arrays front to back.
	List.Primitives.Sort([](SceneData::FPrimitiveId A, SceneData::FPrimitiveId B) { return A.GetIndex() < B.GetIndex(); });

	List.NumAtBuild = List.Primitives.Num();
	bHasCandidateLists = true;
}

void FLightPrimitivePairSceneExtension::DropCandidateLists()
{
	if (!bHasCandidateLists)
	{
		return;
	}

	for (FLightState& State : Lights)
	{
		State.Candidates.Reset();
	}

	bHasCandidateLists = false;
}

const FSphere* FLightPrimitivePairSceneExtension::FindLocalLightBounds(SceneData::FLightId Light) const
{
	const FLocalLightGrid::FLight* LocalLight = LocalLights.Find(Light.GetIndex());
	return LocalLight ? &LocalLight->Bounds : nullptr;
}

FLightPrimitivePairSceneExtension::~FLightPrimitivePairSceneExtension()
{
#if STATS
	DEC_MEMORY_STAT_BY(STAT_LightInteractionMemory, ReportedMemorySize);
#endif
}

bool FLightPrimitivePairSceneExtension::ShouldRequestStaticMeshUpdates() const
{
	return MobileRequiresStaticMeshUpdateOnLocalLightChange(Scene.GetShaderPlatform());
}

bool FLightPrimitivePairSceneExtension::ShouldSkipPairs(const FCasterRef& Caster) const
{
	return Caster.Traits.MeshPath == ECasterMeshPath::Nanite && ShouldSkipNaniteLPIs(Scene.GetShaderPlatform());
}

bool FLightPrimitivePairSceneExtension::TestPair(const FLightState& State, const FPrimitiveSceneInfo& Primitive, const FCasterRef& Caster, const FCompactBoxSphereBounds& Bounds, FPairDecision& OutDecision) const
{
	if (!State.Filter.Passes(Caster) || !State.LightSceneInfo->Proxy->AffectsBounds(FBoxSphereBounds(Bounds)))
	{
		return false;
	}

	return EvaluatePair(Scene, *State.LightSceneInfo, Primitive, OutDecision);
}

void FLightPrimitivePairSceneExtension::TryAddPair(FLightState& State, FPrimitiveSceneInfo& Primitive, const FCasterRef& Caster, const FCompactBoxSphereBounds& Bounds)
{
	FPairDecision Decision;
	if (TestPair(State, Primitive, Caster, Bounds, Decision))
	{
		AddPair(State, Primitive, Caster, Decision);
	}
}

FLightPrimitivePairSceneExtension::EPairSpan FLightPrimitivePairSceneExtension::GetSpan(const FLightState& State, const FCasterTraits& Caster, FPairDecision Decision) const
{
	if (!Decision.CastsShadow())
	{
		return EPairSpan::NoShadow;
	}

	const bool bOutsideStaticShadowing = State.LightSceneInfo->Proxy->HasStaticShadowing() && (!Caster.bHasStaticLighting || Decision.Casting != EPairCasting::DynamicWithPrecomputedShadow);
	const bool bObjectShadowCaster = bOutsideStaticShadowing || Decision.ObjectShadows != EPairObjectShadows::None;
	if (bObjectShadowCaster)
	{
		return Caster.bOftenMoving ? EPairSpan::MovableObjectShadowCaster : EPairSpan::StaticObjectShadowCaster;
	}

	return Caster.bOftenMoving ? EPairSpan::MovableCaster : EPairSpan::StaticCaster;
}

void FLightPrimitivePairSceneExtension::InvalidateCachedShadowMaps(const FLightState& State)
{
	if (TArray<FCachedShadowMapData>* CachedShadowMapDatas = Scene.GetExtension<FShadowSceneExtension>().GetCachedShadowMapDatas(State.LightSceneInfo->Id))
	{
		for (FCachedShadowMapData& CachedShadowMapData : *CachedShadowMapDatas)
		{
			CachedShadowMapData.InvalidateCachedShadow();
		}
	}
}

void FLightPrimitivePairSceneExtension::AddMobileDynamicLocalLights(FPrimitiveSceneInfo& Primitive, int32 Delta)
{
	const bool bHadLights = Primitive.NumMobileDynamicLocalLights != 0;
	Primitive.NumMobileDynamicLocalLights += Delta;
	check(Primitive.NumMobileDynamicLocalLights >= 0);
	if (bHadLights != (Primitive.NumMobileDynamicLocalLights != 0) && ShouldRequestStaticMeshUpdates())
	{
		// The static meshes choose the shader permutation with or without local lights.
		Primitive.RequestStaticMeshUpdate();
	}
}

void FLightPrimitivePairSceneExtension::AddUnbuiltInteractions(FLightState& State, FPrimitiveSceneInfo& Primitive, int32 Delta)
{
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	State.LightSceneInfo->NumUnbuiltInteractions += Delta;
	FPlatformAtomics::InterlockedAdd(&Scene.NumUncachedStaticLightingInteractions, Delta);
#if WITH_EDITOR
	Primitive.Proxy->NumUncachedStaticLightingInteractions += Delta;
#endif
#endif
}

FLightPrimitivePairSceneExtension::FPairHandle::FPairHandle(int32 InLightIndex, FPairDecision Decision)
	: LightIndex(InLightIndex)
	, IndexInLight(0)
	, PackedDecision(uint32(Decision.Casting) | (uint32(Decision.ObjectShadows) << 2) | (uint32(Decision.Status) << 4))
{
}

FPairDecision FLightPrimitivePairSceneExtension::FPairHandle::GetDecision() const
{
	FPairDecision Decision;
	Decision.Casting = EPairCasting(PackedDecision & 3);
	Decision.ObjectShadows = EPairObjectShadows((PackedDecision >> 2) & 3);
	Decision.Status = EPairStatus(PackedDecision >> 4);
	return Decision;
}

void FLightPrimitivePairSceneExtension::PlacePair(FLightState& State, int32 Index, const FLightPrimitivePair& Pair)
{
	check(Index < FPairHandle::MaxPairsPerLight);
	State.Pairs[Index] = Pair;
	PrimitivePairs[Pair.Primitive.GetIndex()][Pair.HandleIndex].IndexInLight = uint32(Index);
}

void FLightPrimitivePairSceneExtension::AddPair(FLightState& State, FPrimitiveSceneInfo& Primitive, const FCasterRef& Caster, FPairDecision Decision)
{
	if (EnumHasAnyFlags(Decision.Status, EPairStatus::UnbuiltShadow))
	{
		AddUnbuiltInteractions(State, Primitive, 1);
	}

	if (EnumHasAnyFlags(Decision.Status, EPairStatus::MobileDynamicLocalLight))
	{
		AddMobileDynamicLocalLights(Primitive, 1);
	}

	if (EnumHasAnyFlags(Decision.ObjectShadows, EPairObjectShadows::Inset) && !Primitive.Proxy->bCastInsetShadow)
	{
		// Mobile modulated shadows force the inset shadow; the proxy keeps it until it is recreated.
		Primitive.Proxy->bCastInsetShadow = true;
	}

	if (Decision.CastsShadow() && !Caster.Traits.bOftenMoving)
	{
		InvalidateCachedShadowMaps(State);
	}

	const int32 LightIndex = State.LightSceneInfo->Id.GetIndex();
	const int32 HandleIndex = PrimitivePairs[Caster.Primitive.GetIndex()].Add(FPairHandle(LightIndex, Decision));

	// Open a slot at the end of the pair's span: the first pair of each later span moves to the end of its span.
	const int32 Span = int32(GetSpan(State, Caster.Traits, Decision));
	State.Pairs.AddUninitialized();
	int32 FreeIndex = State.Pairs.Num() - 1;
	for (int32 LaterSpan = int32(EPairSpan::Num) - 1; LaterSpan > Span; --LaterSpan)
	{
		const int32 Begin = State.GetSpanBegin(EPairSpan(LaterSpan));
		if (Begin != FreeIndex)
		{
			PlacePair(State, FreeIndex, State.Pairs[Begin]);
		}

		FreeIndex = Begin;
		++State.SpanEnds[LaterSpan];
	}

	++State.SpanEnds[Span];
	PlacePair(State, FreeIndex, FLightPrimitivePair{ Caster.Primitive, Decision, Caster.Traits, HandleIndex });
}

void FLightPrimitivePairSceneExtension::RemovePair(FLightState& State, int32 Index)
{
	const FLightPrimitivePair Removed = State.Pairs[Index];
	const FPairDecision Decision = Removed.Decision;
	FPrimitiveSceneInfo& Primitive = *Scene.GetPrimitiveSceneInfo(Removed.Primitive);

	if (EnumHasAnyFlags(Decision.Status, EPairStatus::UnbuiltShadow))
	{
		AddUnbuiltInteractions(State, Primitive, -1);
	}

	if (EnumHasAnyFlags(Decision.Status, EPairStatus::MobileDynamicLocalLight))
	{
		AddMobileDynamicLocalLights(Primitive, -1);
	}

	if (Decision.CastsShadow() && !Removed.Caster.bOftenMoving)
	{
		InvalidateCachedShadowMaps(State);
	}

	// Close the hole: the last pair of the span and of each later span moves down.
	int32 Span = 0;
	while (Index >= State.SpanEnds[Span])
	{
		++Span;
	}

	int32 HoleIndex = Index;
	for (; Span < int32(EPairSpan::Num); ++Span)
	{
		const int32 LastIndex = State.SpanEnds[Span] - 1;
		if (LastIndex != HoleIndex)
		{
			PlacePair(State, HoleIndex, State.Pairs[LastIndex]);
		}

		HoleIndex = LastIndex;
		--State.SpanEnds[Span];
	}

	State.Pairs.Pop(EAllowShrinking::No);

	TArray<FPairHandle>& Handles = PrimitivePairs[Removed.Primitive.GetIndex()];
	Handles.RemoveAtSwap(Removed.HandleIndex, EAllowShrinking::No);
	if (Handles.IsValidIndex(Removed.HandleIndex))
	{
		const FPairHandle& MovedHandle = Handles[Removed.HandleIndex];
		Lights[MovedHandle.LightIndex].Pairs[MovedHandle.IndexInLight].HandleIndex = Removed.HandleIndex;
	}
}

int32 FLightPrimitivePairSceneExtension::FindPair(int32 LightIndex, SceneData::FPrimitiveId Primitive) const
{
	if (!PrimitivePairs.IsValidIndex(Primitive.GetIndex()))
	{
		return INDEX_NONE;
	}

	for (const FPairHandle& Handle : PrimitivePairs[Primitive.GetIndex()])
	{
		if (Handle.LightIndex == LightIndex)
		{
			return Handle.IndexInLight;
		}
	}

	return INDEX_NONE;
}

void FLightPrimitivePairSceneExtension::AddPrimitive(FPrimitiveSceneInfo& Primitive)
{
	const FCasterRef Caster = MakeCasterRef(Primitive);
	check(Caster.LightingChannelMask != 0);

	const SceneData::FPrimitiveId Id = Caster.Primitive;
	const int32 Index = Id.GetIndex();
	if (PrimitivePairs.Num() <= Index)
	{
		PrimitivePairs.SetNum(Index + 1);
		Casters.SetNum(Index + 1);
		MemberBounds.SetNumZeroed(Index + 1);
		Members.PadToNum(Index + 1, false);
	}

	const FCompactBoxSphereBounds Bounds(Primitive.Proxy->GetBounds());
	check(!Members[Index]);
	Members[Index] = true;
	Casters[Index] = Caster;
	MemberBounds[Index] = Bounds;

	if (ShouldSkipPairs(Caster))
	{
		return;
	}

	// Local lights first, then directional lights in their list order.
	if (DoesPlatformNeedLocalLightPrimitiveInteraction(Scene.GetShaderPlatform()))
	{
		ForEachLocalLight(Id, Bounds, [this, &Primitive, &Caster, &Bounds](FLightState& State)
		{
			TryAddPair(State, Primitive, Caster, Bounds);
		});
	}
	else
	{
		DropCandidateLists();
	}

	for (const SceneData::FLightId Light : DirectionalLights)
	{
		TryAddPair(Lights[Light.GetIndex()], Primitive, Caster, Bounds);
	}
}

void FLightPrimitivePairSceneExtension::RemovePrimitive(FPrimitiveSceneInfo& Primitive)
{
	const SceneData::FPrimitiveId Id = Primitive.GetSceneDataId();
	if (!HasPrimitive(Id))
	{
		return;
	}

	RemovePrimitivePairs(Id);
	Members[Id.GetIndex()] = false;
}

void FLightPrimitivePairSceneExtension::RemovePrimitivePairs(SceneData::FPrimitiveId Primitive)
{
	TArray<FPairHandle>& Handles = PrimitivePairs[Primitive.GetIndex()];
	while (!Handles.IsEmpty())
	{
		const FPairHandle Handle = Handles.Last();
		RemovePair(Lights[Handle.LightIndex], Handle.IndexInLight);
	}
}

void FLightPrimitivePairSceneExtension::UpdatePrimitive(FPrimitiveSceneInfo& Primitive)
{
	const SceneData::FPrimitiveId Id = Primitive.GetSceneDataId();
	const FCompactBoxSphereBounds Bounds(Primitive.Proxy->GetBounds());
	const FCasterRef Caster = MakeCasterRef(Primitive);
	Casters[Id.GetIndex()] = Caster;
	MemberBounds[Id.GetIndex()] = Bounds;

	if (ShouldSkipPairs(Caster))
	{
		// A re-added skipped primitive keeps no pair; the ones a directional light made go.
		RemovePrimitivePairs(Id);
		return;
	}

	// A primitive has at most one pair per light and pair changes only reorder the pairs of their own light, so the copied indices of unvisited lights stay valid.
	TArray<FPairHandle, TInlineAllocator<16>> UnvisitedPairs(PrimitivePairs[Id.GetIndex()]);

	auto UpdatePair = [this, &Primitive, &Caster, &Bounds, &UnvisitedPairs](FLightState& State)
	{
		const int32 LightIndex = State.LightSceneInfo->Id.GetIndex();
		const int32 UnvisitedIndex = UnvisitedPairs.IndexOfByPredicate([LightIndex](const FPairHandle& Handle) { return Handle.LightIndex == LightIndex; });

		FPairDecision Decision;
		const bool bPaired = TestPair(State, Primitive, Caster, Bounds, Decision);
		if (UnvisitedIndex != INDEX_NONE)
		{
			const FPairHandle Kept = UnvisitedPairs[UnvisitedIndex];
			UnvisitedPairs.RemoveAtSwap(UnvisitedIndex, EAllowShrinking::No);

			if (bPaired && Kept.GetDecision() == Decision)
			{
				// A moved shadow caster changes the light's cached shadow maps like a removed and re-added pair would.
				if (Decision.CastsShadow() && !Caster.Traits.bOftenMoving)
				{
					InvalidateCachedShadowMaps(State);
				}

				return;
			}

			RemovePair(State, Kept.IndexInLight);
		}

		if (bPaired)
		{
			AddPair(State, Primitive, Caster, Decision);
		}
	};

	if (DoesPlatformNeedLocalLightPrimitiveInteraction(Scene.GetShaderPlatform()))
	{
		ForEachLocalLight(Id, Bounds, UpdatePair);
	}
	else
	{
		DropCandidateLists();
	}

	for (const SceneData::FLightId Light : DirectionalLights)
	{
		UpdatePair(Lights[Light.GetIndex()]);
	}

	for (const FPairHandle& Handle : UnvisitedPairs)
	{
		RemovePair(Lights[Handle.LightIndex], Handle.IndexInLight);
	}
}

void FLightPrimitivePairSceneExtension::InvalidatePrimitive(const FPrimitiveSceneInfo& Primitive)
{
	const SceneData::FPrimitiveId Id = Primitive.GetSceneDataId();
	if (!HasPrimitive(Id) || Primitive.Proxy->IsMeshShapeOftenMoving())
	{
		return;
	}

	for (const FPairHandle& Handle : PrimitivePairs[Id.GetIndex()])
	{
		if (Handle.GetDecision().CastsShadow())
		{
			InvalidateCachedShadowMaps(Lights[Handle.LightIndex]);
		}
	}
}

void FLightPrimitivePairSceneExtension::AddLight(FLightSceneInfo& Light)
{
	const FLightSceneProxy& Proxy = *Light.Proxy;

	// Only lights that cast shadows, bake, or light mobile primitives dynamically have pairs.
	const bool bHasPairs = Proxy.CastsDynamicShadow() || Proxy.CastsStaticShadow() || Proxy.HasStaticLighting() || IsMobileDynamicLocalLight(Scene, Light);
	if (!bHasPairs)
	{
		return;
	}

	const bool bDirectional = Proxy.GetLightType() == LightType_Directional;
	const SceneData::FLightId Id = Light.Id;
	Lights.EmplaceAt(Id.GetIndex());
	FLightState& State = Lights[Id.GetIndex()];
	State.LightSceneInfo = &Light;
	State.bDirectional = bDirectional;
	State.Filter.LightingChannelMask = Proxy.GetLightingChannelMask();
	State.Filter.RequiredShadows = Proxy.CastsShadowsFromCinematicObjectsOnly() ? ECasterShadows::Cinematic : ECasterShadows::None;
	if (!bDirectional && ShouldSkipNaniteLPIs(Scene.GetShaderPlatform()))
	{
		State.Filter.MeshPathMask = FCasterFilter::AllMeshPathsExcept(ECasterMeshPath::Nanite);
	}

	if (bDirectional)
	{
		// Every member, skipped Nanite primitives included.
		DirectionalLights.Add(Id);
		for (TConstSetBitIterator<> MemberIt(Members); MemberIt; ++MemberIt)
		{
			FPrimitiveSceneInfo& Primitive = *Scene.GetPrimitiveSceneInfo(SceneData::FPrimitiveId(MemberIt.GetIndex()));
			const FCompactBoxSphereBounds Bounds(Primitive.Proxy->GetBounds());
			TryAddPair(State, Primitive, Casters[MemberIt.GetIndex()], Bounds);
		}

		return;
	}

	const FSphere Sphere = Proxy.GetBoundingSphere();
	LocalLights.Set(Id.GetIndex(), Sphere, GetSphereBox(Sphere));
	ForEachCaster(State, Sphere, [this, &State](FPrimitiveSceneInfo& Primitive, const FCasterRef& Caster, const FCompactBoxSphereBounds& Bounds)
	{
		TryAddPair(State, Primitive, Caster, Bounds);
	});
}

void FLightPrimitivePairSceneExtension::UpdateLightTransform(FLightSceneInfo& Light, bool bTransformChanged)
{
	const SceneData::FLightId Id = Light.Id;
	if (!HasLight(Id) || !DoesPlatformNeedLocalLightPrimitiveInteraction(Scene.GetShaderPlatform()))
	{
		return;
	}

	// With an unchanged transform the sphere decides (a radius change).
	const FSphere Sphere = Light.Proxy->GetBoundingSphere();
	const FLocalLightGrid::FLight* Previous = LocalLights.Find(Id.GetIndex());
	if (!bTransformChanged && Previous && Previous->Bounds.Equals(Sphere, UE_KINDA_SMALL_NUMBER))
	{
		return;
	}

	const int32 LightIndex = Id.GetIndex();
	FLightState& State = Lights[LightIndex];

	// The candidate list stays while the sphere fits the query box with CandidateBoxSlack to spare and the list has not doubled.
	const FBox SphereBox = GetSphereBox(Sphere);
	FBox QueryBox = Previous ? Previous->QueryBounds.GetBox() : SphereBox;
	const FBox KeepBox = QueryBox.ExpandBy(-CandidateBoxSlack);
	const bool bFitsQueryBox = KeepBox.IsInsideOrOn(SphereBox.Min) && KeepBox.IsInsideOrOn(SphereBox.Max);
	const bool bKeepCandidates = State.Candidates && bFitsQueryBox && State.Candidates->Primitives.Num() <= 2 * State.Candidates->NumAtBuild + CandidateSlack;
	if (!bKeepCandidates)
	{
		QueryBox = SphereBox.ExpandBy(Sphere.W * CandidateMarginScale + CandidateBoxSlack);
		BuildCandidates(State, QueryBox);
	}

	LocalLights.Set(LightIndex, Sphere, QueryBox);

	// Pairs whose primitive the light still reaches keep their flags; the others are removed; reached primitives without a pair are tested.
	TBitArray<SceneRenderingBitArrayAllocator> Unreached(false, PrimitivePairs.Num());
	for (const FLightPrimitivePair& Pair : State.Pairs)
	{
		Unreached[Pair.Primitive.GetIndex()] = true;
	}

	struct FNewlyReached
	{
		FPrimitiveSceneInfo* Primitive;
		FCasterRef Caster;
		FCompactBoxSphereBounds Bounds;
	};

	TArray<FNewlyReached, SceneRenderingAllocator> NewlyReached;
	ForEachCandidate(State, Sphere, [&Unreached, &NewlyReached](FPrimitiveSceneInfo& Primitive, const FCasterRef& Caster, const FCompactBoxSphereBounds& Bounds)
	{
		FBitReference bUnreached = Unreached[Caster.Primitive.GetIndex()];
		if (bUnreached)
		{
			bUnreached = false;
		}
		else
		{
			NewlyReached.Add({ &Primitive, Caster, Bounds });
		}
	});

	// Removal fills a hole from higher indices only, so a descending walk visits every pair once.
	for (int32 PairIndex = State.Pairs.Num() - 1; PairIndex >= 0; --PairIndex)
	{
		if (Unreached[State.Pairs[PairIndex].Primitive.GetIndex()])
		{
			RemovePair(State, PairIndex);
		}
	}

	for (const FNewlyReached& Candidate : NewlyReached)
	{
		TryAddPair(State, *Candidate.Primitive, Candidate.Caster, Candidate.Bounds);
	}
}

void FLightPrimitivePairSceneExtension::RemoveLight(FLightSceneInfo& Light)
{
	const SceneData::FLightId Id = Light.Id;
	if (!HasLight(Id))
	{
		return;
	}

	FLightState& State = Lights[Id.GetIndex()];
	if (State.bDirectional)
	{
		DirectionalLights.RemoveSwap(Id);
	}
	else
	{
		LocalLights.Remove(Id.GetIndex());
	}

	while (!State.Pairs.IsEmpty())
	{
		RemovePair(State, State.Pairs.Num() - 1);
	}

	Lights.RemoveAt(Id.GetIndex());
}

void FLightPrimitivePairSceneExtension::ApplyWorldOffset(const FVector& Offset)
{
	LocalLights.ApplyWorldOffset(Offset);

	for (FCompactBoxSphereBounds& Bounds : MemberBounds)
	{
		Bounds.Origin += Offset;
	}
}

TConstArrayView<FLightPrimitivePair> FLightPrimitivePairSceneExtension::GetPairs(SceneData::FLightId Light, EPairSet Set) const
{
	if (!HasLight(Light))
	{
		return {};
	}

	const FLightState& State = Lights[Light.GetIndex()];
	EPairSpan FirstSpan = EPairSpan::StaticCaster;
	EPairSpan LastSpan = EPairSpan::NoShadow;
	switch (Set)
	{
	case EPairSet::StaticCasters:
		LastSpan = EPairSpan::StaticObjectShadowCaster;
		break;
	case EPairSet::ObjectShadowCasters:
		FirstSpan = EPairSpan::StaticObjectShadowCaster;
		LastSpan = EPairSpan::MovableObjectShadowCaster;
		break;
	case EPairSet::MovableCasters:
		FirstSpan = EPairSpan::MovableObjectShadowCaster;
		LastSpan = EPairSpan::MovableCaster;
		break;
	case EPairSet::All:
		break;
	}

	const int32 Begin = State.GetSpanBegin(FirstSpan);
	return TConstArrayView<FLightPrimitivePair>(State.Pairs).Slice(Begin, State.SpanEnds[int32(LastSpan)] - Begin);
}

void FLightPrimitivePairSceneExtension::ForEachInteractingLight(const FPrimitiveSceneInfo& Primitive, TFunctionRef<void(const FLightSceneInfo&)> Function) const
{
	const FCasterRef Caster = MakeCasterRef(Primitive);
	if (!ShouldSkipPairs(Caster))
	{
		if (HasPrimitive(Caster.Primitive))
		{
			for (const FPairHandle& Handle : PrimitivePairs[Caster.Primitive.GetIndex()])
			{
				Function(*Lights[Handle.LightIndex].LightSceneInfo);
			}
		}

		return;
	}

	if (Caster.LightingChannelMask == 0)
	{
		return;
	}

	const FPrimitiveSceneProxy& Proxy = *Primitive.Proxy;
	const FCompactBoxSphereBounds Bounds(Proxy.GetBounds());
	const bool bLocalLightPairs = DoesPlatformNeedLocalLightPrimitiveInteraction(Scene.GetShaderPlatform());
	for (const FLightState& State : Lights)
	{
		FCasterFilter Filter = State.Filter;
		Filter.MeshPathMask = FCasterFilter::AllMeshPaths;

		const FLightSceneProxy& LightProxy = *State.LightSceneInfo->Proxy;
		const bool bSpatiallyRelated = State.bDirectional || (bLocalLightPairs && IntersectLightSphere(LightProxy.GetBoundingSphere(), Bounds));
		if (!bSpatiallyRelated || !Filter.Passes(Caster) || !LightProxy.AffectsBounds(FBoxSphereBounds(Bounds)))
		{
			continue;
		}

		bool bPrecomputedShadow = false;
		if (DoesLightInteract(Scene, LightProxy, Proxy, bPrecomputedShadow))
		{
			Function(*State.LightSceneInfo);
		}
	}
}

void FLightPrimitivePairSceneExtension::RecordMemoryStats()
{
#if STATS
	// GetAllocatedSize walks every pair list: only while stats are collected.
	if (FThreadStats::IsCollectingData())
	{
		const SIZE_T Size = GetAllocatedSize();
		INC_MEMORY_STAT_BY(STAT_LightInteractionMemory, Size);
		DEC_MEMORY_STAT_BY(STAT_LightInteractionMemory, ReportedMemorySize);
		ReportedMemorySize = Size;
	}
#endif
}

SIZE_T FLightPrimitivePairSceneExtension::GetAllocatedSize() const
{
	SIZE_T Size = Lights.GetAllocatedSize() + LocalLights.GetAllocatedSize() + Members.GetAllocatedSize()
		+ Casters.GetAllocatedSize() + MemberBounds.GetAllocatedSize() + DirectionalLights.GetAllocatedSize() + PrimitivePairs.GetAllocatedSize();
	for (const FLightState& State : Lights)
	{
		Size += State.Pairs.GetAllocatedSize();
		if (State.Candidates)
		{
			Size += State.Candidates->Primitives.GetAllocatedSize() + State.Candidates->Listed.GetAllocatedSize();
		}
	}

	for (const TArray<FPairHandle>& Handles : PrimitivePairs)
	{
		Size += Handles.GetAllocatedSize();
	}

	return Size;
}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
void AuditLightPrimitivePairs(const FScene& Scene)
{
	if (CVarLightPrimitivePairsAudit.GetValueOnRenderThread() == 0)
	{
		return;
	}

	const FLightPrimitivePairSceneExtension::FAuditResult Result = Scene.GetExtension<FLightPrimitivePairSceneExtension>().Audit();
	if (Result.HasErrors())
	{
		UE_LOGF(LogRenderer, Error, "ShadowCasterAudit: FAILED pairs=%d structure_errors=%d counter_errors=%d missing_pairs=%d outdated_pairs=%d first: %ls",
			Result.NumPairs, Result.NumStructureErrors, Result.NumCounterErrors, Result.NumMissingPairs, Result.NumOutdatedPairs, *Result.FirstError);
	}
	else
	{
		UE_LOGF(LogRenderer, Log, "ShadowCasterAudit: OK pairs=%d outdated_pairs=%d", Result.NumPairs, Result.NumOutdatedPairs);
	}
}

FLightPrimitivePairSceneExtension::FAuditResult FLightPrimitivePairSceneExtension::Audit() const
{
	FAuditResult Result;
	auto Error = [&Result](int32& Counter, FString&& Message)
	{
		++Counter;
		if (Result.FirstError.IsEmpty())
		{
			Result.FirstError = MoveTemp(Message);
		}
	};

	// Local light array: exactly the local lights with state, each slot naming its light.
	int32 NumLocalLights = 0;
	for (int32 LightIndex = 0; LightIndex < Lights.GetMaxIndex(); ++LightIndex)
	{
		if (!Lights.IsAllocated(LightIndex) || Lights[LightIndex].bDirectional)
		{
			continue;
		}

		++NumLocalLights;
		const FLocalLightGrid::FLight* Element = LocalLights.Find(LightIndex);
		if (!Element || Element->LightIndex != LightIndex)
		{
			Error(Result.NumStructureErrors, FString::Printf(TEXT("local light %d is not in the local light array"), LightIndex));
		}
	}

	if (LocalLights.Num() != NumLocalLights)
	{
		Error(Result.NumStructureErrors, FString::Printf(TEXT("local light array holds %d lights, %d local lights have state"), LocalLights.Num(), NumLocalLights));
	}

	const FString GridError = LocalLights.CheckIntegrity();
	if (!GridError.IsEmpty())
	{
		Error(Result.NumStructureErrors, FString::Printf(TEXT("light grid: %s"), *GridError));
	}

	// Pair lists: span order, span placement and handles.
	for (int32 LightIndex = 0; LightIndex < Lights.GetMaxIndex(); ++LightIndex)
	{
		if (!Lights.IsAllocated(LightIndex))
		{
			continue;
		}

		const FLightState& State = Lights[LightIndex];
		const FString LightName = State.LightSceneInfo->Proxy->GetOwnerNameOrLabel();
		Result.NumPairs += State.Pairs.Num();
		if (State.SpanEnds[int32(EPairSpan::Num) - 1] != State.Pairs.Num())
		{
			Error(Result.NumStructureErrors, FString::Printf(TEXT("light %s span ends do not cover its %d pairs"), *LightName, State.Pairs.Num()));
			continue;
		}

		int32 Span = 0;
		int32 NumUnbuilt = 0;
		for (int32 Index = 0; Index < State.Pairs.Num(); ++Index)
		{
			while (Index >= State.SpanEnds[Span])
			{
				++Span;
			}

			const FLightPrimitivePair& Pair = State.Pairs[Index];
			NumUnbuilt += EnumHasAnyFlags(Pair.Decision.Status, EPairStatus::UnbuiltShadow) ? 1 : 0;
			const SceneData::FPrimitiveId Primitive = Pair.Primitive;
			if (!HasPrimitive(Primitive))
			{
				Error(Result.NumStructureErrors, FString::Printf(TEXT("light %s pairs primitive %d, which is not a member"), *LightName, Primitive.GetIndex()));
				continue;
			}

			if (int32(GetSpan(State, Pair.Caster, Pair.Decision)) != Span)
			{
				Error(Result.NumStructureErrors, FString::Printf(TEXT("light %s pair with primitive %d is in span %d"), *LightName, Primitive.GetIndex(), Span));
			}

			const TArray<FPairHandle>& Handles = PrimitivePairs[Primitive.GetIndex()];
			if (!Handles.IsValidIndex(Pair.HandleIndex) || Handles[Pair.HandleIndex].LightIndex != LightIndex || Handles[Pair.HandleIndex].IndexInLight != Index)
			{
				Error(Result.NumStructureErrors, FString::Printf(TEXT("light %s pair with primitive %d has a stale handle"), *LightName, Primitive.GetIndex()));
			}
		}

		if (NumUnbuilt != State.LightSceneInfo->NumUnbuiltInteractions)
		{
			Error(Result.NumCounterErrors, FString::Printf(TEXT("light %s counts %d unbuilt pairs, has %d"), *LightName, State.LightSceneInfo->NumUnbuiltInteractions, NumUnbuilt));
		}
	}

	// Handles: one per paired light, each pointing at its pair; the mobile counts.
	for (int32 PrimitiveIndex = 0; PrimitiveIndex < PrimitivePairs.Num(); ++PrimitiveIndex)
	{
		const TArray<FPairHandle>& Handles = PrimitivePairs[PrimitiveIndex];
		int32 NumMobileDynamicLocalLights = 0;
		for (int32 HandleIndex = 0; HandleIndex < Handles.Num(); ++HandleIndex)
		{
			const FPairHandle& Handle = Handles[HandleIndex];
			const bool bValid = Lights.IsValidIndex(Handle.LightIndex) && Lights[Handle.LightIndex].Pairs.IsValidIndex(Handle.IndexInLight);
			const FLightPrimitivePair* Pair = bValid ? &Lights[Handle.LightIndex].Pairs[Handle.IndexInLight] : nullptr;
			if (!Pair || Pair->Primitive.GetIndex() != PrimitiveIndex || Pair->HandleIndex != HandleIndex || !(Pair->Decision == Handle.GetDecision()))
			{
				Error(Result.NumStructureErrors, FString::Printf(TEXT("primitive %d handle %d does not point back"), PrimitiveIndex, HandleIndex));
				continue;
			}

			NumMobileDynamicLocalLights += EnumHasAnyFlags(Pair->Decision.Status, EPairStatus::MobileDynamicLocalLight) ? 1 : 0;
			for (int32 OtherIndex = 0; OtherIndex < HandleIndex; ++OtherIndex)
			{
				if (Handles[OtherIndex].LightIndex == Handle.LightIndex)
				{
					Error(Result.NumStructureErrors, FString::Printf(TEXT("primitive %d has two pairs with light %d"), PrimitiveIndex, Handle.LightIndex));
				}
			}
		}

		const SceneData::FPrimitiveId Primitive(PrimitiveIndex);
		const int32 Counted = HasPrimitive(Primitive) ? Scene.GetPrimitiveSceneInfo(Primitive)->NumMobileDynamicLocalLights : 0;
		if (Counted != NumMobileDynamicLocalLights)
		{
			Error(Result.NumCounterErrors, FString::Printf(TEXT("primitive %d counts %d mobile dynamic local lights, its pairs %d"), PrimitiveIndex, Counted, NumMobileDynamicLocalLights));
		}
	}

	// Brute force: the pairs the rule makes now against the stored ones.
	const bool bLocalLightPairs = DoesPlatformNeedLocalLightPrimitiveInteraction(Scene.GetShaderPlatform());
	for (int32 LightIndex = 0; LightIndex < Lights.GetMaxIndex(); ++LightIndex)
	{
		if (!Lights.IsAllocated(LightIndex))
		{
			continue;
		}

		const FLightState& State = Lights[LightIndex];
		const FSphere LightSphere = State.LightSceneInfo->Proxy->GetBoundingSphere();
		const bool bCheckMissing = State.bDirectional || bLocalLightPairs;
		for (TConstSetBitIterator<> MemberIt(Members); MemberIt; ++MemberIt)
		{
			const SceneData::FPrimitiveId MemberId(MemberIt.GetIndex());
			const FPrimitiveSceneInfo& PrimitiveSceneInfo = *Scene.GetPrimitiveSceneInfo(MemberId);
			const FCasterRef Caster = MakeCasterRef(PrimitiveSceneInfo);
			const FCompactBoxSphereBounds Bounds(PrimitiveSceneInfo.Proxy->GetBounds());
			const int32 PairIndex = FindPair(LightIndex, MemberId);
			const bool bSpatiallyRelated = State.bDirectional || IntersectLightSphere(LightSphere, Bounds);
			FPairDecision Expected;
			const bool bExpected = bSpatiallyRelated && TestPair(State, PrimitiveSceneInfo, Caster, Bounds, Expected);
			if (PairIndex == INDEX_NONE)
			{
				if (bExpected && bCheckMissing && !ShouldSkipPairs(Caster))
				{
					Error(Result.NumMissingPairs, FString::Printf(TEXT("light %s misses the pair with primitive %d"), *State.LightSceneInfo->Proxy->GetOwnerNameOrLabel(), MemberId.GetIndex()));
				}

				continue;
			}

			const bool bOutdated = !bExpected || !(State.Pairs[PairIndex].Decision == Expected);
			Result.NumOutdatedPairs += bOutdated ? 1 : 0;
		}
	}

	return Result;
}
#endif

}
