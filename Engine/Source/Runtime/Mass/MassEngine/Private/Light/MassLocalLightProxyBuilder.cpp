// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Light/MassLocalLightProxyBuilder.h"

#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/Scene.h"
#include "Light/MassEngineLightFragments.h"
#include "Light/MassEngineLightUtils.h"
#include "LightSceneDesc.h"
#include "SceneInterface.h"
#include "SceneProxies/LegacySceneProxyFactory.h"
#include "SceneTypes.h"

namespace UE::MassEngine::Light::Private
{
	FLightSceneProxy* CreateLegacySceneProxy(ILegacySceneProxyFactory& LegacyFactory, const FPointLightSceneProxyDesc& Desc)
	{
		return LegacyFactory.CreatePointLightSceneProxy(Desc);
	}

	FLightSceneProxy* CreateLegacySceneProxy(ILegacySceneProxyFactory& LegacyFactory, const FSpotLightSceneProxyDesc& Desc)
	{
		return LegacyFactory.CreateSpotLightSceneProxy(Desc);
	}

	FLightSceneProxy* CreateLegacySceneProxy(ILegacySceneProxyFactory& LegacyFactory, const FRectLightSceneProxyDesc& Desc)
	{
		return LegacyFactory.CreateRectLightSceneProxy(Desc);
	}
}

//----------------------------------------------------------------------//
// FMassLocalLightProxyBuilder
//----------------------------------------------------------------------//
bool FMassLocalLightProxyBuilder::RefreshFromFragments(const FMassLightFragment& LightFragment, const FMassLightRadianceFragment& RadianceFragment
	, const FMassLightInfluenceFragment& InfluenceFragment, const FMassLightAssetsFragment* AssetsFragment)
{
	RefreshDesc(LightFragment, RadianceFragment, InfluenceFragment, AssetsFragment);
	return ComputeShouldCreateRenderState(LightFragment, RadianceFragment, InfluenceFragment);
}

bool FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(const FMassLightFragment& LightFragment, const FMassLightRadianceFragment& RadianceFragment
	, const FMassLightInfluenceFragment& InfluenceFragment)
{
	// A zero or negative intensity leaves nothing to render, except under EV where zero is a valid stop.
	// ULightComponent applies the same gate and ignores an IES brightness override there,
	// so a Mass light with the same values is culled like a placed one.
	const bool bHasVisibleIntensity = RadianceFragment.Intensity > 0.0f || RadianceFragment.IntensityUnits == ELightUnits::EV;
	return LightFragment.bAffectsWorld && bHasVisibleIntensity && InfluenceFragment.AttenuationRadius > 0.0f;
}

bool FMassLocalLightProxyBuilder::TryBuildRadianceUpdate(FLightSceneProxy* LiveSceneProxy, const bool bCurrentCreateGate, const FMassLightFragment& LightFragment
	, const FMassLightRadianceFragment& RadianceFragment, const FMassLightInfluenceFragment& InfluenceFragment, const FMassLightAssetsFragment* AssetsFragment
	, FLightSceneColorDesc& OutUpdate)
{
	if (!LiveSceneProxy)
	{
		return false;
	}

	FLocalLightSceneProxyDesc& Desc = GetLocalLightSceneProxyDesc();
	const bool bNeedsRebuild = ComputeShouldCreateRenderState(LightFragment, RadianceFragment, InfluenceFragment) != bCurrentCreateGate
		|| Desc.SpecularScale != RadianceFragment.SpecularScale
		|| Desc.DiffuseScale != RadianceFragment.DiffuseScale;
	if (bNeedsRebuild)
	{
		return false;
	}

	// Mirrors what ULightComponent::UpdateColorAndBrightness pushes, and nothing else,
	// so the desc stays in step with the live proxy.
	const UTextureLightProfile* IESTexture = AssetsFragment ? AssetsFragment->IESTexture.Get() : nullptr;
	OutUpdate.SceneProxy = LiveSceneProxy;
	OutUpdate.ColoredBrightness = UE::MassEngine::Light::ComputeLightBrightness(LightFragment, RadianceFragment, IESTexture);
	OutUpdate.IndirectLightingScale = RadianceFragment.IndirectLightingScale;
	OutUpdate.VolumetricScatteringIntensity = FMath::Max(RadianceFragment.VolumetricScatteringIntensity, 0.0f);

	Desc.Color = OutUpdate.ColoredBrightness;
	Desc.IndirectLightingScale = OutUpdate.IndirectLightingScale;
	Desc.VolumetricScatteringIntensity = OutUpdate.VolumetricScatteringIntensity;
	return true;
}

//----------------------------------------------------------------------//
// TMassLocalLightProxyBuilder
//----------------------------------------------------------------------//
template <typename TComponent, typename TDesc, ELightComponentType InLightType>
TMassLocalLightProxyBuilder<TComponent, TDesc, InLightType>::TMassLocalLightProxyBuilder()
{
	// The class default object has no owner, world or scene,
	// and every BuildSceneProxyDesc overload guards those lookups.
	Desc = TComponent::BuildSceneProxyDesc(*GetDefault<TComponent>());
	checkf(static_cast<ELightComponentType>(Desc.LightType) == InLightType, TEXT("The component class must build the light type this builder drives"));

	// Identity and scene belong to the entity, not to the default object the values were read from.
	Desc.LightComponent = nullptr;
	Desc.LightComponentId = FLightComponentId();
	Desc.SceneInterface = nullptr;
#if ACTOR_HAS_LABELS
	Desc.OwnerNameOrLabel.Reset();
#endif
	Desc.ComponentName = NAME_None;
	Desc.LevelName = NAME_None;
	Desc.bSelected = false;
}

template <typename TComponent, typename TDesc, ELightComponentType InLightType>
FLightSceneProxy* TMassLocalLightProxyBuilder<TComponent, TDesc, InLightType>::CreateSceneProxy()
{
	checkf(Desc.SceneInterface && Desc.LightComponentId.IsValid(), TEXT("The create pass sets the scene and the light id before constructing a proxy"));
	Desc.ResolveRenderInputs();
	ILegacySceneProxyFactory* LegacyFactory = Desc.SceneInterface->GetLegacySceneProxyFactory();
	return LegacyFactory ? UE::MassEngine::Light::Private::CreateLegacySceneProxy(*LegacyFactory, Desc) : nullptr;
}

template <typename TComponent, typename TDesc, ELightComponentType InLightType>
void TMassLocalLightProxyBuilder<TComponent, TDesc, InLightType>::RefreshDesc(const FMassLightFragment& LightFragment
	, const FMassLightRadianceFragment& RadianceFragment, const FMassLightInfluenceFragment& InfluenceFragment, const FMassLightAssetsFragment* AssetsFragment)
{
	UE::MassEngine::Light::ApplyLightFragments(LightFragment, RadianceFragment, InfluenceFragment, AssetsFragment, Desc);
}

template struct TMassLocalLightProxyBuilder<UPointLightComponent, FPointLightSceneProxyDesc, LightType_Point>;
template struct TMassLocalLightProxyBuilder<USpotLightComponent, FSpotLightSceneProxyDesc, LightType_Spot>;
template struct TMassLocalLightProxyBuilder<URectLightComponent, FRectLightSceneProxyDesc, LightType_Rect>;

//----------------------------------------------------------------------//
// UE::MassEngine::Light
//----------------------------------------------------------------------//
namespace UE::MassEngine::Light
{
	TUniquePtr<FMassLocalLightProxyBuilder> CreateLocalLightProxyBuilder(const EMassLightType LightType)
	{
		switch (LightType)
		{
		case EMassLightType::Point:
			return MakeUnique<FMassPointLightProxyBuilder>();
		case EMassLightType::Spot:
			return MakeUnique<FMassSpotLightProxyBuilder>();
		case EMassLightType::Rect:
			return MakeUnique<FMassRectLightProxyBuilder>();
		default:
			return nullptr;
		}
	}
}
