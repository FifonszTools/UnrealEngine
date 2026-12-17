// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "LightSceneInfo.h"
#include "Lights/LightSceneProxy.h"
#include "PrimitiveOctreeExtension.h"
#include "PrimitiveSceneInfo.h"
#include "PrimitiveSceneProxy.h"
#include "RendererPrivateUtils.h"
#include "ScenePrivate.h"
#include "Shadows/LightPrimitivePairSceneExtension.h"

extern int32 GUnbuiltPreviewShadowsInGame;

/**
 * Independent brute-force reference of the light-primitive pair rule (light participation, the box query against the light sphere's box,
 * FLightSceneInfoCompact::AffectsPrimitive, the relevance test and the pair flags), written from the proxies only, so it does not depend on
 * the code that keeps the pairs. Tests only.
 */
namespace UE::Shadow::CasterReference
{

/** Persistent primitive index -> pair decision. */
using FPairMap = TMap<int32, FPairDecision>;

inline FString DescribeDecision(FPairDecision Decision)
{
	TArray<const TCHAR*, TInlineAllocator<6>> Names;
	if (Decision.Casting == EPairCasting::Dynamic)
	{
		Names.Add(TEXT("Dynamic"));
	}

	if (Decision.Casting == EPairCasting::DynamicWithPrecomputedShadow)
	{
		Names.Add(TEXT("DynamicWithPrecomputedShadow"));
	}

	if (EnumHasAnyFlags(Decision.ObjectShadows, EPairObjectShadows::Translucent))
	{
		Names.Add(TEXT("TranslucentObjectShadow"));
	}

	if (EnumHasAnyFlags(Decision.ObjectShadows, EPairObjectShadows::Inset))
	{
		Names.Add(TEXT("InsetObjectShadow"));
	}

	if (EnumHasAnyFlags(Decision.Status, EPairStatus::UnbuiltShadow))
	{
		Names.Add(TEXT("Unbuilt"));
	}

	if (EnumHasAnyFlags(Decision.Status, EPairStatus::MobileDynamicLocalLight))
	{
		Names.Add(TEXT("MobileDynamicLocalLight"));
	}

	return FString::Join(Names, TEXT("|"));
}

/** The mobile shading path renders the light per primitive (dynamic, or static and unbuilt) and it is not black. */
inline bool IsMobileViewIndependent(const FScene& Scene, const FLightSceneInfo& Light)
{
	return Scene.GetShadingPath() == EShadingPath::Mobile && !Light.Proxy->GetColor().IsAlmostBlack()
		&& (!Light.Proxy->HasStaticLighting() || !Light.IsPrecomputedLightingValid());
}

/** The light counts towards NumMobileDynamicLocalLights of its paired primitives. */
inline bool IsMobileDynamicLocalLight(const FScene& Scene, const FLightSceneInfo& Light)
{
	const uint8 Type = Light.Proxy->GetLightType();
	return IsMobileViewIndependent(Scene, Light) && (Type == LightType_Rect || Type == LightType_Point || Type == LightType_Spot);
}

/** Lights that cast shadows, have static lighting or light mobile primitives dynamically. */
inline bool LightParticipates(const FScene& Scene, const FLightSceneInfo& Light)
{
	const FLightSceneProxy& Proxy = *Light.Proxy;
	return Proxy.CastsDynamicShadow() || Proxy.CastsStaticShadow() || Proxy.HasStaticLighting() || IsMobileDynamicLocalLight(Scene, Light);
}

/**
 * The light lights the primitive dynamically: spatial test, AffectsPrimitive, relevance, and for movable directional lights a per-object shadow.
 * Sets the per-object shadows the pair would request, and whether the light's shadowing for the primitive is in its precomputed shadow map.
 */
inline bool DoesLightInteract(const FScene& Scene, const FLightSceneInfo& Light, const FPrimitiveSceneInfo& Primitive, EPairObjectShadows& OutObjectShadows, bool& bOutPrecomputedShadow)
{
	const FPrimitiveSceneProxy& PrimitiveProxy = *Primitive.Proxy;
	const FLightSceneProxy& LightProxy = *Light.Proxy;
	const bool bSkippedNanite = ShouldSkipNaniteLPIs(Scene.GetShaderPlatform()) && PrimitiveProxy.IsNaniteMesh();
	if (PrimitiveProxy.GetLightingChannelMask() == 0 || bSkippedNanite)
	{
		return false;
	}

	// The box query: the primitive box against the box of the light's bounding sphere.
	const bool bDirectional = LightProxy.GetLightType() == LightType_Directional;
	const FPrimitiveSceneInfoCompact Compact(Scene.PrimitiveData, Primitive.GetSceneDataId());
	const FSphere LightSphere = LightProxy.GetBoundingSphere();
	if (!bDirectional && !Intersect(FBoxCenterAndExtent(Compact.Bounds), FBoxCenterAndExtent(LightSphere.Center, FVector(LightSphere.W))))
	{
		return false;
	}

	if (!Scene.LightSceneData.LightSceneInfoCompact[Light.Id].AffectsPrimitive(FBoxSphereBounds(Compact.Bounds), &PrimitiveProxy))
	{
		return false;
	}

	bool bDynamic = true;
	bool bRelevant = false;
	bool bLightMapped = true;
	bool bShadowMapped = false;
	PrimitiveProxy.GetLightRelevance(&LightProxy, bDynamic, bRelevant, bLightMapped, bShadowMapped);
	bDynamic |= Scene.GetShadingPath() == EShadingPath::Mobile && bShadowMapped && LightProxy.IsLocalLight();

	const bool bInvalidStaticLighting = LightProxy.HasStaticShadowing() && PrimitiveProxy.HasStaticLighting() && !PrimitiveProxy.HasValidSettingsForStaticLighting();
	if (!bRelevant || !bDynamic || bInvalidStaticLighting)
	{
		return false;
	}

	bOutPrecomputedShadow = bShadowMapped;

	const bool bTranslucent = LightProxy.CastsTranslucentShadows() && PrimitiveProxy.CastsVolumetricTranslucentShadow();
	const bool bInset = bDirectional && PrimitiveProxy.CastsInsetShadow();
	OutObjectShadows = (bTranslucent ? EPairObjectShadows::Translucent : EPairObjectShadows::None) | (bInset ? EPairObjectShadows::Inset : EPairObjectShadows::None);
	return !bDirectional || LightProxy.HasStaticShadowing() || bTranslucent || bInset;
}

/** Whether the light and the primitive are paired, and if so their decision. */
inline bool EvaluatePair(const FScene& Scene, const FLightSceneInfo& Light, const FPrimitiveSceneInfo& Primitive, FPairDecision& OutDecision)
{
	const FPrimitiveSceneProxy& PrimitiveProxy = *Primitive.Proxy;
	const FLightSceneProxy& LightProxy = *Light.Proxy;
	EPairObjectShadows ObjectShadows = EPairObjectShadows::None;
	bool bPrecomputedShadow = false;
	if (!DoesLightInteract(Scene, Light, Primitive, ObjectShadows, bPrecomputedShadow))
	{
		return false;
	}

	EPairStatus Status = EPairStatus::None;

	bool bCastsShadow = LightProxy.CastsDynamicShadow() && PrimitiveProxy.CastsDynamicShadow();
	if (PrimitiveProxy.HasStaticLighting())
	{
		const bool bStaticShadow = LightProxy.HasStaticShadowing() && LightProxy.CastsStaticShadow() && PrimitiveProxy.CastsStaticShadow();
		const bool bDynamicShadow = !LightProxy.HasStaticLighting() && LightProxy.CastsDynamicShadow() && PrimitiveProxy.CastsDynamicShadow();
		bCastsShadow = bStaticShadow || bDynamicShadow;
	}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	const bool bBakedCaster = PrimitiveProxy.HasStaticLighting() && PrimitiveProxy.CastsStaticShadow() && PrimitiveProxy.GetLightmapType() != ELightmapType::ForceSurface;
	const bool bLightBakesShadow = LightProxy.HasStaticLighting() || (LightProxy.HasStaticShadowing() && !bPrecomputedShadow);
	if (bCastsShadow && bBakedCaster && bLightBakesShadow)
	{
		Status |= EPairStatus::UnbuiltShadow;
		bCastsShadow = GUnbuiltPreviewShadowsInGame || Scene.IsEditorScene();
	}
#endif

	// Mobile modulated shadows force the pair's inset shadow, and the proxy's bCastInsetShadow with it.
	const bool bModulatedInset = LightProxy.CastsModulatedShadows() && !LightProxy.UseCSMForDynamicObjects() && LightProxy.HasStaticShadowing();
	if (IsMobileViewIndependent(Scene, Light) && bModulatedInset)
	{
		ObjectShadows |= EPairObjectShadows::Inset;
	}

	if (IsMobileDynamicLocalLight(Scene, Light))
	{
		Status |= EPairStatus::MobileDynamicLocalLight;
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

inline FPairMap GetReferencePairs(const FScene& Scene, const FLightSceneInfo& Light, TConstArrayView<const FPrimitiveSceneInfo*> Primitives)
{
	FPairMap Pairs;
	if (!LightParticipates(Scene, Light))
	{
		return Pairs;
	}

	for (const FPrimitiveSceneInfo* Primitive : Primitives)
	{
		FPairDecision Decision;
		if (CasterReference::EvaluatePair(Scene, Light, *Primitive, Decision))
		{
			Pairs.Add(Primitive->GetSceneDataId().GetIndex(), Decision);
		}
	}

	return Pairs;
}

/** A pair whose add or removal invalidates the light's cached shadow. */
inline bool IsFlushingPair(FPairDecision Decision, const FPrimitiveSceneInfo* Primitive)
{
	return Decision.CastsShadow() && Primitive && !Primitive->Proxy->IsMeshShapeOftenMoving();
}

/** Empty when equal, else a summary with the first difference. */
inline FString DescribePairDifference(const FPairMap& Actual, const FPairMap& Reference)
{
	int32 OnlyActual = 0;
	int32 OnlyReference = 0;
	int32 NumDecisionDiffs = 0;
	FString First;
	auto NoteFirst = [&First](FString&& Difference)
	{
		if (First.IsEmpty())
		{
			First = MoveTemp(Difference);
		}
	};

	for (const TPair<int32, FPairDecision>& Pair : Actual)
	{
		const FPairDecision* Other = Reference.Find(Pair.Key);
		if (!Other)
		{
			++OnlyActual;
			NoteFirst(FString::Printf(TEXT("primitive %d only in actual (%s)"), Pair.Key, *DescribeDecision(Pair.Value)));
		}
		else if (!(*Other == Pair.Value))
		{
			++NumDecisionDiffs;
			NoteFirst(FString::Printf(TEXT("primitive %d actual %s, reference %s"), Pair.Key, *DescribeDecision(Pair.Value), *DescribeDecision(*Other)));
		}
	}

	for (const TPair<int32, FPairDecision>& Pair : Reference)
	{
		if (!Actual.Contains(Pair.Key))
		{
			++OnlyReference;
			NoteFirst(FString::Printf(TEXT("primitive %d only in reference (%s)"), Pair.Key, *DescribeDecision(Pair.Value)));
		}
	}

	if (OnlyActual + OnlyReference + NumDecisionDiffs == 0)
	{
		return FString();
	}

	return FString::Printf(TEXT("%d only in actual, %d only in reference, %d decision differences; first: %s"), OnlyActual, OnlyReference, NumDecisionDiffs, *First);
}

/**
 * The cached shadow invalidation, modelled: a light whose pairs were Before is invalidated when a flushing pair was added or removed, or
 * recreated (its primitive was touched: added, removed or re-added). FlushingBefore holds the primitives of Before whose pair flushed at the time.
 */
inline bool ExpectFlush(const FScene& Scene, const FPairMap& Before, const TSet<int32>& FlushingBefore, const FPairMap& Now, const TSet<int32>& TouchedPrimitives)
{
	for (const int32 PrimitiveIndex : FlushingBefore)
	{
		const FPairDecision* NowDecision = Now.Find(PrimitiveIndex);
		if (TouchedPrimitives.Contains(PrimitiveIndex) || !NowDecision || !(*NowDecision == Before[PrimitiveIndex]))
		{
			return true;
		}
	}

	for (const TPair<int32, FPairDecision>& Pair : Now)
	{
		const bool bNewOrTouched = !Before.Contains(Pair.Key) || TouchedPrimitives.Contains(Pair.Key);
		if (bNewOrTouched && IsFlushingPair(Pair.Value, Scene.GetPrimitiveSceneInfo(SceneData::FPrimitiveId(Pair.Key))))
		{
			return true;
		}
	}

	return false;
}

inline TSet<int32> GetFlushingPrimitives(const FScene& Scene, const FPairMap& Pairs)
{
	TSet<int32> Flushing;
	for (const TPair<int32, FPairDecision>& Pair : Pairs)
	{
		if (IsFlushingPair(Pair.Value, Scene.GetPrimitiveSceneInfo(SceneData::FPrimitiveId(Pair.Key))))
		{
			Flushing.Add(Pair.Key);
		}
	}

	return Flushing;
}

}

#endif // WITH_DEV_AUTOMATION_TESTS
