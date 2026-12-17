// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DirectionalLightSceneExtension.h"

#include "LightSceneInfo.h"
#include "Lights/LightSceneProxy.h"
#include "LogRenderer.h"
#include "RenderUtils.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"

extern bool MobileCachedMeshDrawCommandsDependOnForwardLights(const FStaticShaderPlatform Platform);

IMPLEMENT_SCENE_EXTENSION(FDirectionalLightSceneExtension);

static void GetDefaultDirectionalLightSceneParameters(FDirectionalLightSceneParameters& OutParameters, FRDGBuilder& GraphBuilder)
{
	OutParameters = FDirectionalLightSceneExtension::GetSceneParameters(nullptr);
}

IMPLEMENT_SCENE_UB_STRUCT(FDirectionalLightSceneParameters, DirectionalLight, GetDefaultDirectionalLightSceneParameters);

ISceneExtensionRenderer* FDirectionalLightSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	return new FRenderer(InSceneRenderer);
}

FDirectionalLightSceneParameters FDirectionalLightSceneExtension::GetSceneParameters(const FScene* InScene)
{
	FDirectionalLightSceneParameters Parameters;
	Parameters.Direction = FVector3f::ZeroVector;
	if (!InScene)
	{
		Parameters.Color = FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
		return Parameters;
	}

	const FLightSceneInfo* SimpleDirectionalLight = InScene->GetExtension<FDirectionalLightSceneExtension>().SimpleDirectionalLight;
	if (SimpleDirectionalLight)
	{
		Parameters.Color = SimpleDirectionalLight->Proxy->GetAtmosphereTransmittanceTowardSun() * SimpleDirectionalLight->Proxy->GetColor() / PI;
		Parameters.Direction = -(FVector3f)SimpleDirectionalLight->Proxy->GetDirection();
	}
	else
	{
		Parameters.Color = FLinearColor::Black;
	}

	return Parameters;
}

void FDirectionalLightSceneExtension::FRenderer::UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniforms)
{
	SceneUniforms.Set(SceneUB::DirectionalLight, GetSceneParameters(&Scene));
}

bool FDirectionalLightSceneExtension::AddLight(FLightSceneInfo* LightSceneInfo)
{
	bool bNeedsStaticMeshUpdate = false;

	// Set SimpleDirectionalLight
	if(!SimpleDirectionalLight)
	{
		SimpleDirectionalLight = LightSceneInfo;
	}

	if(GetFeatureLevelShadingPath(Scene.GetFeatureLevel()) == EShadingPath::Mobile)
	{
		const bool bUseCSMForDynamicObjects = LightSceneInfo->Proxy->UseCSMForDynamicObjects();
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
		// these are tracked for disabled shader permutation warnings
		if (bUseCSMForDynamicObjects)
		{
			NumMobileStaticAndCSMLights_RenderThread++;
		}
#endif
		// Set MobileDirectionalLights entry
		int32 FirstLightingChannel = GetFirstLightingChannelFromMask(LightSceneInfo->Proxy->GetLightingChannelMask());
		if (FirstLightingChannel >= 0 && MobileDirectionalLights[FirstLightingChannel] == nullptr)
		{
			MobileDirectionalLights[FirstLightingChannel] = LightSceneInfo;

			// if this light is a dynamic shadowcast then we need to update the static draw lists to pick a new lighting policy:
			const bool bUsesDirectionalLightForLighmapPolicySelection = IsStaticLightingAllowed() && MobileCachedMeshDrawCommandsDependOnForwardLights(Scene.GetShaderPlatform());
			if (bUsesDirectionalLightForLighmapPolicySelection && (!LightSceneInfo->Proxy->HasStaticShadowing() || bUseCSMForDynamicObjects))
			{
				bNeedsStaticMeshUpdate = true;
				UE_CLOGF(!GIsEditor, LogRenderer, Log, "Forcing update for all mesh draw commands: Add directional light");
			}
		}
	}

	return bNeedsStaticMeshUpdate;
}

bool FDirectionalLightSceneExtension::RemoveLight(FLightSceneInfo* LightSceneInfo)
{
	bool bNeedsStaticMeshUpdate = false;

	// check SimpleDirectionalLight
	if (LightSceneInfo == SimpleDirectionalLight)
	{
		SimpleDirectionalLight = nullptr;
	}

	if(GetFeatureLevelShadingPath(Scene.GetFeatureLevel()) == EShadingPath::Mobile)
	{
		const bool bUseCSMForDynamicObjects = LightSceneInfo->Proxy->UseCSMForDynamicObjects();

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
		// Tracked for disabled shader permutation warnings.
		// Condition must match that in AddLightSceneInfo_RenderThread
		if (LightSceneInfo->Proxy->GetLightType() == LightType_Directional && !LightSceneInfo->Proxy->HasStaticLighting())
		{
			if (bUseCSMForDynamicObjects)
			{
				NumMobileStaticAndCSMLights_RenderThread--;
			}
		}
#endif

		// check MobileDirectionalLights
		for (int32 LightChannelIdx = 0; LightChannelIdx < UE_ARRAY_COUNT(MobileDirectionalLights); LightChannelIdx++)
		{
			if (LightSceneInfo == MobileDirectionalLights[LightChannelIdx])
			{
				MobileDirectionalLights[LightChannelIdx] = nullptr;

				// find another light that could be the new MobileDirectionalLight for this channel
				for (const FLightSceneInfoCompact& OtherLight : Scene.LightSceneData.LightSceneInfoCompact)
				{
					if (OtherLight.LightSceneInfo != LightSceneInfo &&
						OtherLight.LightType == LightType_Directional &&
						!OtherLight.bStaticLighting &&
						GetFirstLightingChannelFromMask(OtherLight.LightSceneInfo->Proxy->GetLightingChannelMask()) == LightChannelIdx)
					{
						MobileDirectionalLights[LightChannelIdx] = OtherLight.LightSceneInfo;
						break;
					}
				}

				// if this light or its replacement is a dynamic shadowcast then we need to update the static draw lists to pick a new lightingpolicy
				const FLightSceneInfo* ReplacementLight = MobileDirectionalLights[LightChannelIdx];
				const bool bReplacementIsDynamicShadowcast = ReplacementLight && (!ReplacementLight->Proxy->HasStaticShadowing() || ReplacementLight->Proxy->UseCSMForDynamicObjects());
				const bool bUsesDirectionalLightForLighmapPolicySelection = IsStaticLightingAllowed() && MobileCachedMeshDrawCommandsDependOnForwardLights(Scene.GetShaderPlatform());
				if (bUsesDirectionalLightForLighmapPolicySelection && (!LightSceneInfo->Proxy->HasStaticShadowing() || bUseCSMForDynamicObjects || bReplacementIsDynamicShadowcast))
				{
					bNeedsStaticMeshUpdate = true;
					UE_CLOGF(!GIsEditor, LogRenderer, Log, "Forcing update for all mesh draw commands: Remove directional light");
				}
				break;
			}
		}
	}

	return bNeedsStaticMeshUpdate;
}

FLightSceneInfo* FDirectionalLightSceneExtension::GetMobileDirectionalLightForView(int32 ChannelIdx, const FViewInfo& View) const
{
	// TODO:  Should this call "ShouldRenderLight(View)" instead of just checking the view lighting channel mask?  Main
	// difference is that ShouldRenderLight filters out dynamic lights when the view is set to render static only, typically
	// for sky and reflection captures.  The immediate goal of this function is to make the view lighting channel mask work
	// on mobile, and otherwise avoid changes to existing behavior, so we'll err on the side of caution for now.  If this
	// gets changed, the other view lighting channel mask checks in FMobileSceneRenderer::InitDynamicShadows and
	// FMobileSceneRenderer::BuildCSMVisibilityState should also be updated to use "ShouldRenderLight"!
	if (MobileDirectionalLights[ChannelIdx] &&
		MobileDirectionalLights[ChannelIdx]->Proxy &&
		(MobileDirectionalLights[ChannelIdx]->Proxy->GetViewLightingChannelMask() & View.ViewLightingChannelMask))
	{
		return MobileDirectionalLights[ChannelIdx];
	}
	return nullptr;
}