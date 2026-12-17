// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LightFunctionAtlas.h"
#include "ShowFlags/LightingShowFlags.h"
#include "Visualization/LightFunctionAtlasVisualization.h"
#include "Visualization/RenderTargetViewModeCompositor.h"

#include "Math/NumericLimits.h"
#include "Templates/UnrealTemplate.h"
#include "HAL/IConsoleManager.h"
#include "Lights/LightSceneProxy.h"
#include "LightSceneInfo.h"
#include "LightRendering.h"
#include "LogRenderer.h"
#include "SceneTypes.h"
#include <atomic>
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SystemTextures.h"
#include "PostProcess/PostProcessing.h"
#include "PostProcess/SceneFilterRendering.h"
#include "MegaLights/MegaLights.h"
#include "LumenPT/LumenPT.h"
#include "ShadowRendering.h"
#include "Containers/HashTable.h"
#include "RenderUtils.h"
#include "VolumetricFog.h"
#include "Lights/RectLightSceneProxy.h"
#include "ScenePrivate.h"

DECLARE_GPU_STAT(LightFunctionAtlasGeneration);

/*

This LightFunctionAtlas stores light functions as 2D sub region of a texture2D atlas for all the views of a scene.
Each material is stored only onces, de-duplicated based on its unique ID. Material instances and MID are correctly handled separately.
Each slot stores a texture for a material that then can be applied on any light type. This only works if
 - only Tex Coord are used to generate the light function
 - only light/view direction are used to generate light function for point light
Later, we could have atlas slot for a light/material pair if needed. That could automatically detected for instance when a material is reading instance data. Or if a material is reading view/light dir or world position.

To avoid allocating SRV when using the atlas we use a constant buffer to store all atlas slot and light mapping data:
	- A single SRV is used, being the atlas Texture2D.
	- Otherwise a single constant buffer entry is used for each view, storing: AtlasSlotIndex=>{SubUVs} read for a Light LightIndex=>{FadeParams, AtlasSlotIndex, TranslatedWorlViewProjectionMatrix}

How to use the Atlas:
 - Add FLightFunctionAtlasGlobalParameters to your shader
 - #include "LightFunctionAtlas/LightFunctionAtlasCommon.usf" 
 - Call GetLocalLightFunctionCommon(DerivedParams.TranslatedWorldPosition, LightData.LightFunctionAtlasLightIndex); where LightData is a FDeferredLightData recovered from uniform or the light grid.

 What is next:
 - Super sample CVAR
 - Convert systems:
    - Path tracer

*/

static TAutoConsoleVariable<int32> CVarLightFunctionAtlas(
	TEXT("r.LightFunctionAtlas"),
	1,
	TEXT("Enable the light function atlas generation at runtime. The atlas will only be generated if other systems are using it at runtime."),
	ECVF_RenderThreadSafe);

// We do not dynamically scale allocated slot resolution for now.
static TAutoConsoleVariable<int32> CVarLightFunctionAtlasSlotResolution(
	TEXT("r.LightFunctionAtlas.SlotResolution"),
	128,
	TEXT("Experimental: The resolution of each atlas slot. If the resolution is too large for the target platforms, it will be reduced to fit."),
	ECVF_RenderThreadSafe);

// We do not dynamically scale allocated slot resolution for now.
static TAutoConsoleVariable<int32> CVarLightFunctionAtlasSize(
	TEXT("r.LightFunctionAtlas.Size"),
	4,
	TEXT("Experimental: The default size (atlas slot count) for each dimension of the the 2D texture atlas. Maximum value is 16 since we only allow up to 16x16=256 light functions."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarLightFunctionAtlasMaxLightCount(
	TEXT("r.LightFunctionAtlas.MaxLightCount"),
	-1,
	TEXT("Experimental: Clamp the number of lights that can sample light function atlas. -1 uses the maximum count supported by the atlas light index. The count includes the reserved default light slot."),
	ECVF_RenderThreadSafe);



//////////////////////////////////////////////////////////////////////////

// The CVars here represent systems that can request the creation/sampling of the light function atlas.
// They do not require shader recompilation since they are handled via permutations

// Volumetric fog always generate a light function for the directional light.
// So this alias really only controls the use of the LightFunctionAtlas on the local lights.
int GVolumetricFogUsesLightFunctionAtlas = 1;
FAutoConsoleVariableRef CVarVolumetricFogLightFunction(
	TEXT("r.VolumetricFog.LightFunction"),
	GVolumetricFogUsesLightFunctionAtlas,
	TEXT("This is an alias, please use r.VolumetricFog.UsesLightFunctionAtlas."),
	ECVF_Scalability | ECVF_RenderThreadSafe
);
FAutoConsoleVariableRef CVarVolumetricFogUsesLightFunctionAtlas(
	TEXT("r.VolumetricFog.UsesLightFunctionAtlas"),
	GVolumetricFogUsesLightFunctionAtlas,
	TEXT("Whether the light function atlas is sampled when rendering local lights."),
	ECVF_Scalability | ECVF_RenderThreadSafe
);

// This deferred CVar includes deferred lights splatting (batched or not) as well as clustered lighting.
int GDeferredUsesLightFunctionAtlas = 1;
FAutoConsoleVariableRef CVarDeferredLightsUsesLightFunctionAtlas(
	TEXT("r.Deferred.UsesLightFunctionAtlas"),
	GDeferredUsesLightFunctionAtlas,
	TEXT("Whether the light function atlas is sampled when rendering local lights."),
	ECVF_RenderThreadSafe
);

int GLumenUsesLightFunctionAtlas = 1;
FAutoConsoleVariableRef CVarLumenUsesLightFunctionAtlas(
	TEXT("r.Lumen.UsesLightFunctionAtlas"),
	GLumenUsesLightFunctionAtlas,
	TEXT("Whether the light function atlas is sampled for lumen scene lighting."),
	ECVF_RenderThreadSafe
);

//////////////////////////////////////////////////////////////////////////

namespace LightFunctionAtlas
{

static FLightFunctionAtlasSetup GetLightFunctionAtlasSetup()
{

	// 16x16 is the maximum slot count of LIGHT_FUNCTION_ATLAS_MAX_LIGHT_FUNCTION_COUNT=256 we currently allow
	const uint32 MaxEdgeSize = 16;
	check((MaxEdgeSize * MaxEdgeSize) <= LIGHT_FUNCTION_ATLAS_MAX_LIGHT_FUNCTION_COUNT);

	uint32 RequestedEdgeSize = FMath::Clamp(CVarLightFunctionAtlasSize.GetValueOnRenderThread(), 2, MaxEdgeSize);
	uint32 RequestedSlotResolution = FMath::Max(CVarLightFunctionAtlasSlotResolution.GetValueOnRenderThread(), 32);

	// The atlas texture resolution should not be larger than the maximum resolution supported by the current platforms.
	const uint32 MaxAtlasResolution = 32 * 1024;
	const uint32 Max2DTextureDimension = GetMax2DTextureDimension();
	if ((RequestedEdgeSize * RequestedSlotResolution) > Max2DTextureDimension)
	{
		RequestedSlotResolution = Max2DTextureDimension / RequestedEdgeSize;
	}

	// Due to the way we pack AtlasSlot.MinU and MinV, we should allow resolution up to 32K only. (UVs are stored as uint16 so 64K but we need half texel precision).
	check((RequestedSlotResolution * RequestedEdgeSize) <= MaxAtlasResolution);

	FLightFunctionAtlasSetup AtlasSetup;
	AtlasSetup.EdgeSize = RequestedEdgeSize;
	AtlasSetup.SlotResolution = RequestedSlotResolution;
	return AtlasSetup;
}

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FLightFunctionAtlasGlobalParameters, "LightFunctionAtlas");

//////////////////////////////////////////////////////////////////////////

class FLightFunctionAtlasSlotPS : public FMaterialShader
{
	DECLARE_SHADER_TYPE(FLightFunctionAtlasSlotPS, Material);

	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(FVector4f, SvPositionToUVScaleBias)
		SHADER_PARAMETER(FVector2f, LightFunctionTexelSize)
		SHADER_PARAMETER_STRUCT_REF(FPrimitiveUniformShaderParameters, PrimitiveUniformBuffer)
	END_SHADER_PARAMETER_STRUCT()

	FLightFunctionAtlasSlotPS() {}

	FLightFunctionAtlasSlotPS(const ShaderMetaType::CompiledShaderInitializerType& Initializer)
		: FMaterialShader(Initializer)
	{
		Bindings.BindForLegacyShaderParameters(
			this,
			Initializer.PermutationId,
			Initializer.ParameterMap,
			*FParameters::FTypeInfo::GetStructMetadata(),
			// Don't require full bindings, we use FMaterialShader::SetParameters
			false);
	}

	static bool ShouldCompilePermutation(const FMaterialShaderPermutationParameters& Parameters)
	{
		return Parameters.MaterialParameters.MaterialDomain == MD_LightFunction;
	}

	static void ModifyCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FMaterialShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);

		OutEnvironment.SetDefine(TEXT("LIGHT_ATLAS"), 1);
	}

	void SetParameters(FRHIBatchedShaderParameters& BatchedParameters, const FSceneView& View, const FMaterialRenderProxy* MaterialProxy)
	{
		const FMaterial& Material = MaterialProxy->GetMaterialWithFallback(View.GetFeatureLevel(), MaterialProxy);
		FMaterialShader::SetParameters(BatchedParameters, MaterialProxy, Material, View.Family->Scene);
	}

	FParameters GetParameters(const FVector2f& LightFunctionTexelSize, const FVector4f& SvPositionToUVScaleBias)
	{
		FParameters PS;
		PS.SvPositionToUVScaleBias = SvPositionToUVScaleBias;
		PS.LightFunctionTexelSize  = LightFunctionTexelSize;
		PS.PrimitiveUniformBuffer = GIdentityPrimitiveUniformBuffer.GetUniformBufferRef();
		return PS;
	}
};

IMPLEMENT_MATERIAL_SHADER_TYPE(, FLightFunctionAtlasSlotPS, TEXT("/Engine/Private/LightFunctionAtlas/LightFunctionAtlasRender.usf"), TEXT("Main"), SF_Pixel);



//////////////////////////////////////////////////////////////////////////

FLightFunctionSlotKey::FLightFunctionSlotKey(FLightSceneInfo* InLightSceneInfo)
{
	const FMaterialRenderProxy* LightFunctionMaterial = InLightSceneInfo->Proxy->GetLightFunctionMaterial();
	if (LightFunctionMaterial != nullptr)
	{
		const UMaterialInterface* LightFunctionMaterialInterface = LightFunctionMaterial->GetMaterialInterface();
		LFMaterialUniqueID = LightFunctionMaterialInterface->GetUniqueID();
	}
	// else Default Key
}



//////////////////////////////////////////////////////////////////////////

FLightFunctionAtlas::FLightFunctionAtlas()
{
	RegisteredLights.Reserve(64); // Reserve a minimal amount to avoid multiple allocations
}

FLightFunctionAtlas::~FLightFunctionAtlas()
{
}

void FLightFunctionAtlas::UpdateRegisterLightSceneInfo(FLightSceneInfo* LightSceneInfo)
{
	if (LightSceneInfo->Proxy->GetLightFunctionMaterial() != nullptr && IsLightFunctionAtlasEnabled())
	{
	#if !UE_BUILD_SHIPPING
		check(!RegisteredLights.Contains(LightSceneInfo));
	#endif
		RegisteredLights.Push(LightSceneInfo);
	}
	else
	{
		FLightFunctionAtlasSceneExtension::SetLightIndex(*LightSceneInfo, 0);
	}
}

void FLightFunctionAtlas::ClearEmptySceneFrame(FViewInfo* View, uint32 ViewIndex, FLightFunctionAtlasSceneData* LightFunctionAtlasSceneData)
{
	RegisteredLights.Empty(64);
	DefaultLightFunctionAtlasGlobalParameters = nullptr;
	DefaultLightFunctionAtlasGlobalParametersUB = nullptr;
	ViewLightFunctionAtlasGlobalParametersArray.Empty(4);
	ViewLightFunctionAtlasGlobalParametersUBArray.Empty(4);

	bLightFunctionAtlasEnabled = false;
	if (LightFunctionAtlasSceneData)
	{
		LightFunctionAtlasSceneData->SetData(this, false);
		LightFunctionAtlasSceneData->ClearSystems();
	}

	if (View && LightFunctionAtlasSceneData)
	{
		View->LightFunctionAtlasViewData = FLightFunctionAtlasViewData(LightFunctionAtlasSceneData, ViewIndex);
	}
}

void FLightFunctionAtlas::BeginSceneFrame(const FViewFamilyInfo& ViewFamily, TArrayView<FViewInfo> Views, FLightFunctionAtlasSceneData& LightFunctionAtlasSceneData, bool bShouldRenderVolumetricFog)
{
	// Sync any pending RDG async tasks prior to modifying the atlas, since we issue async RDG tasks.
	FRDGBuilder::WaitForAsyncExecuteTask();

	ClearEmptySceneFrame(nullptr, 0, &LightFunctionAtlasSceneData);

	AtlasSetup = GetLightFunctionAtlasSetup();

	// Now lets check if we need to generate the atlas for this frame
	bLightFunctionAtlasEnabled = CVarLightFunctionAtlas.GetValueOnRenderThread() > 0 && ViewFamily.EngineShowFlags.As<FLightingShowFlags>().LightFunctions;
#if !UE_BUILD_SHIPPING
	LightCountSkippedDueToMissingAtlasSlot = 0;
	SkippedLightFunctionsSet.Empty();
#endif
#if WITH_EDITOR
	LightCountWithLFMaterialsNotSamplingAtlas = 0;
	NonCompatibleLightFunctionMaterials.Reset();
#endif

	// But only really enable the atlas generation if a system asks for it
	bool bVolumetricFogRequestsLF = false;
	bool bDeferredlightingRequestsLF = false;
	bool bMegaLightsRequestsLF = false;
	bool bLumenRequestsLF = false;
	bool bLumenPTRequestsLF = false;
	if (bLightFunctionAtlasEnabled && GetFeatureLevelShadingPath(ViewFamily.GetFeatureLevel()) == EShadingPath::Mobile)
	{
		// On mobile, only the deferred light passes sample the atlas.
		bDeferredlightingRequestsLF = GDeferredUsesLightFunctionAtlas > 0 && IsMobileDeferredShadingEnabled(ViewFamily.GetShaderPlatform());
		bLightFunctionAtlasEnabled = bDeferredlightingRequestsLF;
	}
	else if (bLightFunctionAtlasEnabled)
	{
		bVolumetricFogRequestsLF 	= bShouldRenderVolumetricFog && GVolumetricFogUsesLightFunctionAtlas > 0;
		bDeferredlightingRequestsLF	= GDeferredUsesLightFunctionAtlas > 0;
		bMegaLightsRequestsLF		= MegaLights::IsUsingLightFunctions(ViewFamily);
		bLumenRequestsLF 			= GLumenUsesLightFunctionAtlas > 0;// && IsLumenTranslucencyGIEnabled();// GLumenScene enabled ...;
		bLumenPTRequestsLF			= LumenPT::IsEnabled(ViewFamily);

		bLightFunctionAtlasEnabled = bLightFunctionAtlasEnabled && 
			(bVolumetricFogRequestsLF || 
			bDeferredlightingRequestsLF || 
			bMegaLightsRequestsLF ||
			bLumenRequestsLF ||
			bLumenPTRequestsLF ||
			GetSingleLayerWaterUsesLightFunctionAtlas() || 
			GetTranslucentUsesLightFunctionAtlas()); 
	}

	// We propagate bLightFunctionAtlasEnabled to all the views to ease later shader parameter decision and binding for lighting, shadow or volumetric fog for instance (avoid sending lots of parameters all over the place)
	LightFunctionAtlasSceneData.SetData(this, bLightFunctionAtlasEnabled);
	if (bLightFunctionAtlasEnabled)
	{
		if (bVolumetricFogRequestsLF) 		{ LightFunctionAtlasSceneData.AddSystem(ELightFunctionAtlasSystem::VolumetricFog); }
		if (bDeferredlightingRequestsLF)	{ LightFunctionAtlasSceneData.AddSystem(ELightFunctionAtlasSystem::DeferredLighting); }
		if (bMegaLightsRequestsLF)			{ LightFunctionAtlasSceneData.AddSystem(ELightFunctionAtlasSystem::MegaLights); }
		if (bLumenRequestsLF) 				{ LightFunctionAtlasSceneData.AddSystem(ELightFunctionAtlasSystem::Lumen); }
	}

	for (uint32 ViewIndex=0,ViewCount=Views.Num();ViewIndex<ViewCount;++ViewIndex)
	{
		Views[ViewIndex].LightFunctionAtlasViewData = FLightFunctionAtlasViewData(&LightFunctionAtlasSceneData, ViewIndex);
	}
}

void FLightFunctionAtlas::UpdateLightFunctionAtlas(TConstArrayView<FViewInfo> Views)
{
	if (!IsLightFunctionAtlasEnabled())
	{
		return;
	}

	AllocateAtlasSlots(Views);
}

void FLightFunctionAtlas::AllocateAtlasSlots(TConstArrayView<FViewInfo> Views)
{
	if (Views.Num() == 0)
	{
		return;
	}
	const FViewInfo& View = Views[0];
	ERHIFeatureLevel::Type FeatureLevel = View.GetFeatureLevel();

	//
	// Sort the list of lights registered as having light function in order to keep directional lights first, then each lights closer to each views
	//
	struct FSortedRegisteredLights
	{
		float MinDistanceToViews;
		uint32 RegisteredLightIndex;
		FORCEINLINE bool operator!=(FSortedRegisteredLights B) const
		{
			return MinDistanceToViews != B.MinDistanceToViews;
		}

		FORCEINLINE bool operator<(FSortedRegisteredLights B) const
		{
			return MinDistanceToViews < B.MinDistanceToViews;
		}
	};
	TArray<FSortedRegisteredLights> SortedRegisteredLights;
	const uint32 ViewCount = Views.Num();
	{
		SortedRegisteredLights.Reserve(RegisteredLights.Num());

		const FVector View0Pos = Views[0].ViewMatrices.GetViewOrigin();
		uint32 RegisteredLightCount = RegisteredLights.Num();
		for (uint32 RegisteredLightIndex = 0; RegisteredLightIndex < RegisteredLightCount; ++RegisteredLightIndex)
		{
			const FLightSceneInfo* LightSceneInfo = RegisteredLights[RegisteredLightIndex];
			FLightSceneProxy* Proxy = LightSceneInfo->Proxy;

			if (Proxy->GetLightType() == LightType_Directional)
			{
				// Directional light are considered at a 0 distance from each view
				SortedRegisteredLights.Push({ 0.0f, RegisteredLightIndex });
			}
			else
			{
				const FVector ProxyPos = FVector(Proxy->GetPosition());
				float MinDistanceToViews = (View0Pos - ProxyPos).SquaredLength();
				for (uint32 ViewId = 1; ViewId < ViewCount; ++ViewId)
				{
					FVector ViewXPos = Views[ViewId].ViewMatrices.GetViewOrigin();
					MinDistanceToViews = FMath::Min(MinDistanceToViews, (ViewXPos - Proxy->GetPosition()).SquaredLength());
				}
				SortedRegisteredLights.Push({ MinDistanceToViews, RegisteredLightIndex });
			}
		}

		// Now sort according to priority
		SortedRegisteredLights.Sort();
	}

	//
	// Allocate slots until we cannot anymore and set light function slot index on FLightSceneInfo to be send to the GPU later
	//
	const uint32 AtlasSlotResolution = AtlasSetup.SlotResolution;
	const float AtlasEdgeSize = AtlasSetup.EdgeSize;
	const float AtlasResolution = AtlasSlotResolution * AtlasEdgeSize;
	check(AtlasEdgeSize * AtlasEdgeSize <= LIGHT_FUNCTION_ATLAS_MAX_LIGHT_FUNCTION_COUNT);
	const uint32 AtlasMaxLightFunctionCount = AtlasEdgeSize * AtlasEdgeSize;

	EffectiveLightFunctionSlotArray.Reset();
	EffectiveLightFunctionSlotArray.Reserve(AtlasMaxLightFunctionCount);

	EffectiveLocalLightSlotArray.Reset();
	EffectiveLocalLightSlotArray.Reserve(SortedRegisteredLights.Num());

	LightFunctionsSet.Reset();
	LightFunctionsSet.Reserve(AtlasMaxLightFunctionCount);

	uint32 NextAtlasSlotX = 0;
	uint32 NextAtlasSlotY = 0;
	auto AddAtlasSlot = [&](FLightFunctionSlotKey Key, const FMaterialRenderProxy* LightFunctionMaterial)
	{
		check(uint32(LightFunctionsSet.Num()) < AtlasMaxLightFunctionCount);
		const uint32 NewSlotIndex = EffectiveLightFunctionSlotArray.Num();

		Key.EffectiveLightFunctionSlotIndex = NewSlotIndex;

		LightFunctionsSet.Add(Key);

		EffectiveLightFunctionSlot& NewAtlasSlot = EffectiveLightFunctionSlotArray.Emplace_GetRef();

		NewAtlasSlot.Min = FIntPoint(NextAtlasSlotX * AtlasSlotResolution, NextAtlasSlotY * AtlasSlotResolution);
		NewAtlasSlot.Max = NewAtlasSlot.Min + FIntPoint(AtlasSlotResolution, AtlasSlotResolution);
		NewAtlasSlot.MinU = (float(NewAtlasSlot.Min.X) + 0.5f) / AtlasResolution;
		NewAtlasSlot.MinV = (float(NewAtlasSlot.Min.Y) + 0.5f) / AtlasResolution;

		NewAtlasSlot.LightFunctionMaterial = LightFunctionMaterial;

		NextAtlasSlotX++;
		if (NextAtlasSlotX == AtlasEdgeSize)
		{
			NextAtlasSlotX = 0;
			NextAtlasSlotY++;
		}
		return NewSlotIndex;
	};

	uint32 LocalLightWithLightFunctionCount = 0;
	auto AddLightSlot = [&](FLightSceneInfo* LightSceneInfo, uint8 LightFunctionAtlasSlotIndex)
	{
		EffectiveLocalLightSlot& NewLightSlot = EffectiveLocalLightSlotArray.Emplace_GetRef();
		NewLightSlot.LightSceneInfo = LightSceneInfo;
		NewLightSlot.LightFunctionAtlasSlotIndex = LightFunctionAtlasSlotIndex;
		const uint32 LightSlotIndex = LocalLightWithLightFunctionCount;
		LocalLightWithLightFunctionCount++;
		return LightSlotIndex;
	};

	// Add the default invalid light slot at the beginning. This is done so that we always allocate buffer with at least one element.
	AddLightSlot(nullptr, 0);

	using FLightFunctionAtlasLightIndex = FLightFunctionAtlasSceneExtension::FLightIndex;
	// Slot zero is reserved, so the allocation count includes one more slot than the maximum valid light index.
	constexpr int32 MaxSupportedLightCount = int32(TNumericLimits<FLightFunctionAtlasLightIndex>::Max()) + 1;

	// The light index is also packed in the light extra data sent to the GPU (UnpackLightFunctionAtlasIndex in LightData.ush).
	// Widening the index type requires widening that bit field as well.
	constexpr int32 LightIndexPackedBitCount = LIGHT_EXTRA_DATA_BIT_OFFSET_AFFECT_TRANSLUCENT_LIGHTING - LIGHT_EXTRA_DATA_BIT_OFFSET_LIGHT_FUNCTION_ATLAS_LIGHT_INDEX;
	static_assert(MaxSupportedLightCount == (1 << LightIndexPackedBitCount), "Light function atlas light index type does not match its packed GPU bit field width.");

	const int32 RequestedMaxLightCount = CVarLightFunctionAtlasMaxLightCount.GetValueOnRenderThread();

	if (RequestedMaxLightCount > MaxSupportedLightCount)
	{
		// Warn once per requested value: this runs for every scene renderer each frame, possibly from concurrent tasks.
		static std::atomic<int32> LastWarnedMaxLightCount = -1;
		if (LastWarnedMaxLightCount.exchange(RequestedMaxLightCount) != RequestedMaxLightCount)
		{
			UE_LOGF(LogRenderer, Warning, "r.LightFunctionAtlas.MaxLightCount=%d exceeds the atlas light index capacity. Clamping the effective count to %d, including the reserved default light slot.", RequestedMaxLightCount, MaxSupportedLightCount);
		}
	}

	const int32 MaxLightCount = RequestedMaxLightCount < 0 ? MaxSupportedLightCount : FMath::Min(RequestedMaxLightCount, MaxSupportedLightCount);
	for (FSortedRegisteredLights& SortedRegisteredLight : SortedRegisteredLights)
	{
		FLightSceneInfo* LightSceneInfo = RegisteredLights[SortedRegisteredLight.RegisteredLightIndex];
		const FMaterialRenderProxy* LightFunctionMaterial = LightSceneInfo->Proxy->GetLightFunctionMaterial();

		if ((MaxLightCount >= 0 && int32(LocalLightWithLightFunctionCount) >= MaxLightCount) || LightFunctionMaterial == nullptr)
		{
			// We cannot register anymore light, so set them to no light function
			FLightFunctionAtlasSceneExtension::SetLightIndex(*LightSceneInfo, 0);
			continue;
		}

		if (LightFunctionMaterial != nullptr)
		{
			const FMaterial& Material = LightFunctionMaterial->GetIncompleteMaterialWithFallback(FeatureLevel);
			if (!Material.MaterialIsLightFunctionAtlasCompatible_RenderThread())
			{
			#if WITH_EDITOR
				const UMaterialInterface* LightFunctionMaterialInterface = LightFunctionMaterial->GetMaterialInterface();
				if (LightFunctionMaterialInterface)
				{
					NonCompatibleLightFunctionMaterials.Add(LightFunctionMaterialInterface->GetUniqueID(), LightFunctionMaterialInterface);
				}
				LightCountWithLFMaterialsNotSamplingAtlas++;
			#endif
				FLightFunctionAtlasSceneExtension::SetLightIndex(*LightSceneInfo, 0);
				continue;
			}
		}

		FLightFunctionSlotKey NewKey = FLightFunctionSlotKey(LightSceneInfo);

		FLightFunctionSlotKey* ExistingKey = LightFunctionsSet.Find(NewKey);

	#if !UE_BUILD_SHIPPING
		if (ExistingKey == nullptr && (uint32(LightFunctionsSet.Num()) >= AtlasMaxLightFunctionCount))
		{
			// We cannot account for this light's required light function
			LightCountSkippedDueToMissingAtlasSlot++;
			SkippedLightFunctionsSet.Add(NewKey);
		}
	#endif

		if (ExistingKey == nullptr && (uint32(LightFunctionsSet.Num()) < AtlasMaxLightFunctionCount))
		{
			// Allocate slots for the light and views
			FLightFunctionAtlasSceneExtension::SetLightIndex(*LightSceneInfo, AddLightSlot(LightSceneInfo, AddAtlasSlot(NewKey, LightFunctionMaterial)));

		}
		else if (ExistingKey != nullptr)
		{
			// The key already exist, make the light point to the existing light function slot
			FLightFunctionAtlasSceneExtension::SetLightIndex(*LightSceneInfo, AddLightSlot(LightSceneInfo, ExistingKey->EffectiveLightFunctionSlotIndex));
		}
		else
		{
			// The key does not exist, or there is no space to allocate a new slot. Disable light function on that light
			FLightFunctionAtlasSceneExtension::SetLightIndex(*LightSceneInfo, 0);
		}
	}

	// TODO we could do all the constant buffer setup inline above (done in RenderAtlasSlots right now) if we would send a GraphBuilder here.
}

FLightFunctionAtlasGlobalParameters* FLightFunctionAtlas::GetLightFunctionAtlasGlobalParametersStruct(FRDGBuilder& GraphBuilder, uint32 ViewIndex)
{
	if (IsLightFunctionAtlasEnabled())
	{
		const bool bViewIndexIsValid = ViewIndex < uint32(ViewLightFunctionAtlasGlobalParametersUBArray.Num());
		check(bViewIndexIsValid);
		if (bViewIndexIsValid)
		{
			return ViewLightFunctionAtlasGlobalParametersArray[ViewIndex];
		}
	}

	return GetDefaultLightFunctionAtlasGlobalParametersStruct(GraphBuilder);
}

TRDGUniformBufferRef<FLightFunctionAtlasGlobalParameters> FLightFunctionAtlas::GetLightFunctionAtlasGlobalParameters(FRDGBuilder& GraphBuilder, uint32 ViewIndex)
{
	if (IsLightFunctionAtlasEnabled())
	{
		const bool bViewIndexIsValid = ViewIndex < uint32(ViewLightFunctionAtlasGlobalParametersUBArray.Num());
		check(bViewIndexIsValid);
		if (bViewIndexIsValid)
		{
			return ViewLightFunctionAtlasGlobalParametersUBArray[ViewIndex];
		}
	}

	return GetDefaultLightFunctionAtlasGlobalParameters(GraphBuilder);
}

FLightFunctionAtlasGlobalParameters* FLightFunctionAtlas::GetDefaultLightFunctionAtlasGlobalParametersStruct(FRDGBuilder& GraphBuilder)
{
	FLightFunctionAtlasGlobalParameters* DefaultLightFunctionAtlasGlobalParameters = GraphBuilder.AllocParameters<FLightFunctionAtlasGlobalParameters>();
	DefaultLightFunctionAtlasGlobalParameters->LightFunctionAtlasTexture = GSystemTextures.GetWhiteDummy(GraphBuilder);
	DefaultLightFunctionAtlasGlobalParameters->LightFunctionAtlasSampler = TStaticSamplerState<SF_Bilinear>::GetRHI();
	DefaultLightFunctionAtlasGlobalParameters->LightInfoDataBuffer = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(FVector4f) * 1, 0.0f), PF_A32B32G32R32F);
	DefaultLightFunctionAtlasGlobalParameters->Slot_UVSize = 1.0f;
	return DefaultLightFunctionAtlasGlobalParameters;
}

TRDGUniformBufferRef<FLightFunctionAtlasGlobalParameters> FLightFunctionAtlas::GetDefaultLightFunctionAtlasGlobalParameters(FRDGBuilder& GraphBuilder)
{
	if (DefaultLightFunctionAtlasGlobalParametersUB == nullptr) // Only create the default buffer once per frame
	{
		FLightFunctionAtlasGlobalParameters* DefaultLightFunctionAtlasGlobalParametersStruct = GetDefaultLightFunctionAtlasGlobalParametersStruct(GraphBuilder);
		DefaultLightFunctionAtlasGlobalParametersUB = GraphBuilder.CreateUniformBuffer(DefaultLightFunctionAtlasGlobalParametersStruct);
	}
	return DefaultLightFunctionAtlasGlobalParametersUB;
}

static float GetLightFunctionTanOuterAngle(const FLightSceneProxy* Proxy)
{
	const uint8 LightType = Proxy->GetLightType();
	float TanOuterAngle = LightType == LightType_Spot ? FMath::Tan(Proxy->GetOuterConeAngle()) : -1.0f;
	if (LightType == LightType_Rect)
	{
		const FRectLightSceneProxy* RectLightProxy = (const FRectLightSceneProxy*)Proxy;
		if (RectLightProxy->LightFunctionConeAngleTangent > 0.0f)
		{
			TanOuterAngle = RectLightProxy->LightFunctionConeAngleTangent;
		}
	}
	return TanOuterAngle;
}

FVector4f FLightFunctionAtlas::GetLightSlotParameters(uint32 LightFunctionAtlasLightIndex) const
{
	if (!EffectiveLocalLightSlotArray.IsValidIndex(LightFunctionAtlasLightIndex))
	{
		return FVector4f(0.0f, 0.0f, -1.0f, 0.0f);
	}

	const EffectiveLocalLightSlot& LightSlot = EffectiveLocalLightSlotArray[LightFunctionAtlasLightIndex];
	const EffectiveLightFunctionSlot& AtlasSlot = EffectiveLightFunctionSlotArray[LightSlot.LightFunctionAtlasSlotIndex];
	const float TanOuterAngle = LightSlot.LightSceneInfo ? GetLightFunctionTanOuterAngle(LightSlot.LightSceneInfo->Proxy) : -1.0f;
	return FVector4f(AtlasSlot.MinU, AtlasSlot.MinV, TanOuterAngle, 0.0f);
}

void FLightFunctionAtlas::RenderLightFunctionAtlas(FRDGBuilder& GraphBuilder, TArray<FViewInfo>& Views)
{
	if (!IsLightFunctionAtlasEnabled())
	{
		return;
	}

	QUICK_SCOPE_CYCLE_COUNTER(RenderLightFunctionAtlas);

	//
	// Render the atlas
	//
	RenderAtlasSlots(GraphBuilder, Views);

	//
	// Allocate and fill up the global light function atlas UB
	//
	for (uint32 ViewIndex = 0; ViewIndex < uint32(Views.Num()); ++ViewIndex)
	{
		FViewInfo& View = Views[ViewIndex];

		FLightFunctionAtlasGlobalParameters* LightFunctionAtlasGlobalParameters = GraphBuilder.AllocParameters<FLightFunctionAtlasGlobalParameters>();

		check(RDGAtlasTexture2D != nullptr);
		LightFunctionAtlasGlobalParameters->LightFunctionAtlasTexture = RDGAtlasTexture2D;
		LightFunctionAtlasGlobalParameters->LightFunctionAtlasSampler = TStaticSamplerState<SF_Bilinear>::GetRHI();

		const uint32 AtlasSlotResolution = AtlasSetup.SlotResolution;
		const float AtlasEdgeSize = AtlasSetup.EdgeSize;
		float AtlasResolution = AtlasSlotResolution * AtlasEdgeSize;
		LightFunctionAtlasGlobalParameters->Slot_UVSize = (AtlasSlotResolution - 1.0f) / AtlasResolution; // -1.0 because we remove a bit more than half a texel at the border.

		const FIntPoint LightFunctionResolution = FIntPoint(AtlasSlotResolution, AtlasSlotResolution);

		// Write the light data needed to rotate and fade the light function in the world.
		// UVMinMax for pointed to atlas slot is also packed into the light structure.
		const uint32 InitialLightInfoDataLightCount = FMath::DivideAndRoundUp(uint32(EffectiveLocalLightSlotArray.Num()), 32u) * 32u;	// Allocated with 32 lights step to better reuse shared buffers pool
		const uint32 InitialLightInfoDataSize = InitialLightInfoDataLightCount * sizeof(FAtlasLightInfoData);
		FAtlasLightInfoData* LightInfoDataBufferPtr = (FAtlasLightInfoData*)GraphBuilder.Alloc(InitialLightInfoDataSize, 16);
		uint32 OutputBufferLightIndex = 0;
		for (EffectiveLocalLightSlot& LightSlot : EffectiveLocalLightSlotArray)
		{
			FLightSceneInfo* LightSceneInfo = LightSlot.LightSceneInfo;
			const bool bIsDefaultSlot = LightSceneInfo == nullptr;
			if (bIsDefaultSlot)
			{
				LightInfoDataBufferPtr[OutputBufferLightIndex].Parameters = FVector4f(1.0f, 1.0f, 1.0f, 0.0f);
				OutputBufferLightIndex++;
				continue;
			}

			const uint8 LightFunctionAtlasSlotIndex = LightSlot.LightFunctionAtlasSlotIndex;
			check(LightSceneInfo);
			const FLightSceneProxy* Proxy = LightSceneInfo->Proxy;

			float ShadowFadeFraction = 1.0f;

			FMatrix44f TranslatedWorldToLight;

			{
				const FVector Scale = Proxy->GetLightFunctionScale();
				// Switch x and z so that z of the user specified scale affects the distance along the light direction
				const FVector InverseScale = FVector(1.f / Scale.Z, 1.f / Scale.Y, 1.f / Scale.X);
				const FMatrix WorldToLight = Proxy->GetWorldToLight() * FScaleMatrix(FVector(InverseScale));
				TranslatedWorldToLight = FMatrix44f(FTranslationMatrix(-View.ViewMatrices.GetPreViewTranslation()) * WorldToLight);
			}

			LightInfoDataBufferPtr[OutputBufferLightIndex].Transform = TranslatedWorldToLight;

			uint8 LightType = Proxy->GetLightType();
			
			FFloat16 PackedDisabledBrightness(Proxy->GetLightFunctionDisabledBrightness());
			uint32 PackedLightInfoDataParams = uint32(LightType) | (uint32(PackedDisabledBrightness.Encoded) << 8);

			const EffectiveLightFunctionSlot& AtlasSlot = EffectiveLightFunctionSlotArray[LightFunctionAtlasSlotIndex];

			const uint32 PackedAtlasSlotMinU = uint32(round(AtlasSlot.MinU * 65536.0f));
			const uint32 PackedAtlasSlotMinV = uint32(round(AtlasSlot.MinV * 65536.0f));
			const uint32 PackedAtlasSlotMinUV = (PackedAtlasSlotMinU | (PackedAtlasSlotMinV << 16));

			const float IntegerUVTolerance = 0.5f / 65536.0f;
			ensure(FMath::IsNearlyEqual((PackedAtlasSlotMinUV & 0xFFFF) / 65536.0f, AtlasSlot.MinU, IntegerUVTolerance));
			ensure(FMath::IsNearlyEqual(((PackedAtlasSlotMinUV >> 16) & 0xFFFF) / 65536.0f, AtlasSlot.MinV, IntegerUVTolerance));

			const float TanOuterAngle = GetLightFunctionTanOuterAngle(Proxy);

			// ShadowFadeFraction is unused.
			LightInfoDataBufferPtr[OutputBufferLightIndex].Parameters = FVector4f(Proxy->GetLightFunctionFadeDistance(), FMath::AsFloat(PackedLightInfoDataParams), FMath::AsFloat(PackedAtlasSlotMinUV), TanOuterAngle);

			OutputBufferLightIndex++;
		}

		// Create the light instance data buffer SRV
		const uint32 Float4Count = sizeof(FAtlasLightInfoData) / sizeof(FVector4f);
		RDGLightInfoDataBuffer = CreateStructuredBuffer(
			GraphBuilder, TEXT("LightFunctionAtlasLightInfoData"), 
			sizeof(FVector4f), Float4Count * InitialLightInfoDataLightCount,
			reinterpret_cast<void*>(LightInfoDataBufferPtr), InitialLightInfoDataSize, ERDGInitialDataFlags::NoCopy);
		LightFunctionAtlasGlobalParameters->LightInfoDataBuffer = GraphBuilder.CreateSRV(RDGLightInfoDataBuffer, PF_A32B32G32R32F);

		ViewLightFunctionAtlasGlobalParametersArray.Add(LightFunctionAtlasGlobalParameters);
		ViewLightFunctionAtlasGlobalParametersUBArray.Add(GraphBuilder.CreateUniformBuffer(LightFunctionAtlasGlobalParameters));
	}
}

void FLightFunctionAtlas::AllocateTexture2DAtlas(FRDGBuilder& GraphBuilder)
{
	const uint32 AtlasSlotResolution = AtlasSetup.SlotResolution;
	const float AtlasEdgeSize = AtlasSetup.EdgeSize;
	uint32 AtlasResolution = AtlasSlotResolution * AtlasEdgeSize;
	const uint32 MipCount = 1;

	int32 LightFunctionAtlasFormat = GetLightFunctionAtlasFormat();

	RDGAtlasTexture2D = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(
		FIntPoint(AtlasResolution, AtlasResolution),
		LightFunctionAtlasFormat == 0 ? PF_R8 : PF_R8G8B8A8,
		FClearValueBinding::Black,
		ETextureCreateFlags::ShaderResource | ETextureCreateFlags::RenderTargetable,
		MipCount),
		TEXT("LightFunction.Atlas"),
		ERDGTextureFlags::MultiFrame);
}

BEGIN_SHADER_PARAMETER_STRUCT(FLightFunctionAtlasRenderParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FViewShaderParameters, View)
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

void FLightFunctionAtlas::RenderAtlasSlots(FRDGBuilder& GraphBuilder, const TArray<FViewInfo>& Views)
{
	AllocateTexture2DAtlas(GraphBuilder);

	SCOPED_NAMED_EVENT(LightFunctionAtlasGeneration, FColor::Emerald);
	RDG_EVENT_SCOPE_STAT(GraphBuilder, LightFunctionAtlasGeneration, "LightFunctionAtlasGeneration");
	RDG_CSV_STAT_EXCLUSIVE_SCOPE(GraphBuilder, LightFunctionAtlasGeneration);
	
	FLightFunctionAtlasRenderParameters* PassParameters = GraphBuilder.AllocParameters<FLightFunctionAtlasRenderParameters>();
	PassParameters->View = Views[0].GetShaderParameters();
	PassParameters->Scene = Views[0].GetSceneUniforms().GetBuffer(GraphBuilder);
	PassParameters->RenderTargets[0] = FRenderTargetBinding(RDGAtlasTexture2D, ERenderTargetLoadAction::ENoAction);
	GraphBuilder.AddPass(
		RDG_EVENT_NAME("LightFunctionAtlas Generation"),
		PassParameters,
		ERDGPassFlags::Raster,
		[PassParameters, &Views, this](FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			const uint32 AtlasSlotResolution = AtlasSetup.SlotResolution;
			const float AtlasEdgeSize = AtlasSetup.EdgeSize;
			uint32 AtlasResolution = AtlasSlotResolution * AtlasEdgeSize;

			// This always work because in this case we do not need anything from any view.
			const FViewInfo& View = Views[0];

			// Render all light functions and update light info
			for (EffectiveLightFunctionSlot& Slot : EffectiveLightFunctionSlotArray)
			{
				const FMaterialRenderProxy* MaterialProxyForRendering = Slot.LightFunctionMaterial;
				if (MaterialProxyForRendering == nullptr)
				{
					continue;	// This is to skip the unused slot at index 0 because index 0 disable the sampling from the light function atlas.
				}
				const FMaterial& Material = MaterialProxyForRendering->GetMaterialWithFallback(View.GetFeatureLevel(), MaterialProxyForRendering);

				RHICmdList.SetViewport(0.f, 0.f, 0.f, AtlasResolution, AtlasResolution, 1.f);

				FGraphicsPipelineStateInitializer GraphicsPSOInit;
				RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);
				GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
				GraphicsPSOInit.BlendState = TStaticBlendState<>::GetRHI();
				GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();
				GraphicsPSOInit.PrimitiveType = PT_TriangleList;

				const FMaterialShaderMap* MaterialShaderMap = Material.GetRenderingThreadShaderMap();
				TShaderMapRef<FPostProcessVS> VertexShader(View.ShaderMap); 

				FLightFunctionAtlasSlotPS::FPermutationDomain PermutationVector;
				TShaderRef<FLightFunctionAtlasSlotPS> PixelShader = MaterialShaderMap->GetShader<FLightFunctionAtlasSlotPS>(PermutationVector);

				GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
				GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
				GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();

				SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);

				FVector2f LightFunctionTexelSize  = FVector2f(1.0f / AtlasSlotResolution, 1.0f / AtlasSlotResolution);
				FVector4f SvPositionToUVScaleBias = FVector4f(
					1.0f / float(AtlasSlotResolution - 1), 1.0f / float(AtlasSlotResolution - 1),
					float(Slot.Min.X) + 0.5f, float(Slot.Min.Y) + 0.5f);

				FLightFunctionAtlasSlotPS::FParameters PS = PixelShader->GetParameters(LightFunctionTexelSize, SvPositionToUVScaleBias);

				ClearUnusedGraphResources(PixelShader, &PS);
				SetShaderParametersMixedPS(RHICmdList, PixelShader, PS, View, MaterialProxyForRendering);

				FIntPoint RectSize = FIntPoint(Slot.Max.X - Slot.Min.X, Slot.Max.Y - Slot.Min.Y);
				DrawRectangle(
					RHICmdList,
					Slot.Min.X, Slot.Min.Y,
					RectSize.X, RectSize.Y,
					Slot.Min.X, Slot.Min.Y,
					RectSize.X, RectSize.Y,
					AtlasResolution,
					AtlasSlotResolution,
					VertexShader);
			}
		}
	);
}

bool FLightFunctionAtlas::IsOutOfSlots() 
{
#if !UE_BUILD_SHIPPING
	return LightCountSkippedDueToMissingAtlasSlot > 0;
#else
	return false;
#endif
}

FString FLightFunctionAtlas::GetOutOfSlotWarningMessage()
{
#if !UE_BUILD_SHIPPING
	if (!IsLightFunctionAtlasEnabled() || !GAreScreenMessagesEnabled)
	{
		return FString();
	}

	// In case we became out of budget, let's notify the game developers.
	if (LightCountSkippedDueToMissingAtlasSlot > 0)
	{
		FString Text = FString::Printf(TEXT("Light Functions Atlas:\n"));
		Text += FString::Printf(TEXT("  - %d light(s) will skip light functions due to out of atlas slot (see r.LightFunctionAtlas.Size).\n"), LightCountSkippedDueToMissingAtlasSlot);
		Text += FString::Printf(TEXT("  - %d light function material(s) have been skipped.\n"), SkippedLightFunctionsSet.Num());

		return Text;
	}
#endif // !UE_BUILD_SHIPPING
	return FString();
}

#if UE_WITH_RENDER_VISUALIZATION
void FLightFunctionAtlas::RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View) const
{
	using namespace UE::Renderer::Requests;
	using namespace UE::Renderer::LightFunctionAtlas;
	static const FText Description = INVTEXT(
		"The light function atlas, with the light functions rendered this frame.\n"
		"Atlas: EdgeSize x EdgeSize slots of SlotResolution texels, in [0,1]: R8 grey scale, or R8G8B8A8 colored (rgb) with r.LightFunctionAtlas.Format 1.\n"
		"Texels outside the slots in Data are undefined.\n"
		"Data: each slot's texel region, material and light count. In the editor, also the materials that can't be stored in the atlas.");

	FBroker& Broker = FBroker::Get(View);
	const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = AtlasEndpoint, .PrimaryOutput = AtlasEndpointOutput, .Description = Description });
	if (Requests.IsEmpty())
	{
		return;
	}

	if (!IsLightFunctionAtlasEnabled() || !RDGAtlasTexture2D)
	{
		for (const FRequest* Request : Requests)
		{
			Broker.Fail(*Request, EResultCode::Unavailable, NSLOCTEXT("LightFunctionAtlas", "AtlasDisabled", "The light function atlas isn't used by this render."));
		}
		return;
	}

	FLightFunctionAtlasResponseData Data;
	Data.SlotResolution = AtlasSetup.SlotResolution;
	Data.EdgeSize = AtlasSetup.EdgeSize;
	// Minus one for the dummy light added to slot 0 with AddLightSlot(nullptr, 0).
	Data.LightCount = EffectiveLocalLightSlotArray.Num() - 1;
#if WITH_EDITOR
	Data.IncompatibleLightCount = LightCountWithLFMaterialsNotSamplingAtlas;
#endif

	for (int32 SlotIndex = 0; SlotIndex < EffectiveLightFunctionSlotArray.Num(); ++SlotIndex)
	{
		const EffectiveLightFunctionSlot& AtlasSlot = EffectiveLightFunctionSlotArray[SlotIndex];
		const FMaterialRenderProxy* LightFunctionMaterial = AtlasSlot.LightFunctionMaterial;
		check(LightFunctionMaterial);

		FLightFunctionAtlasSlotData& SlotData = Data.Slots.AddDefaulted_GetRef();
		SlotData.Min = AtlasSlot.Min;
		SlotData.Max = AtlasSlot.Max;
		SlotData.Material.Name = LightFunctionMaterial->GetMaterialName();
		if (const UMaterialInterface* MaterialInterface = LightFunctionMaterial->GetMaterialInterface())
		{
			SlotData.Material.UniqueID = MaterialInterface->GetUniqueID();
		}

		for (const EffectiveLocalLightSlot& LocalLight : EffectiveLocalLightSlotArray)
		{
			SlotData.LightCount += (LocalLight.LightSceneInfo != nullptr && LocalLight.LightFunctionAtlasSlotIndex == SlotIndex) ? 1 : 0;
		}

		SlotData.bDefaultMaterial = LightFunctionMaterial->GetFallback(View.GetFeatureLevel()) == nullptr;
		SlotData.bCompilationFailed = !SlotData.bDefaultMaterial && LightFunctionMaterial->GetIncompleteMaterialWithFallback(View.GetFeatureLevel()).IsDefaultMaterial();
	}

#if WITH_EDITOR
	for (const TPair<uint32, const UMaterialInterface*>& IncompatibleMaterial : NonCompatibleLightFunctionMaterials)
	{
		FLightFunctionAtlasMaterialData& MaterialData = Data.IncompatibleMaterials.AddDefaulted_GetRef();
		MaterialData.Name = IncompatibleMaterial.Value->GetRenderProxy()->GetMaterialName();
		MaterialData.UniqueID = IncompatibleMaterial.Value->GetUniqueID();
	}
#endif

	for (const FRequest* Request : Requests)
	{
		FResponseBuilder Response;
		Response.Textures.Add({ .Name = AtlasEndpointOutput, .Texture = FScreenPassTexture(RDGAtlasTexture2D) });
		Response.Data = FInstancedStruct::Make(Data);
		Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
	}
}
#endif // UE_WITH_RENDER_VISUALIZATION

bool IsEnabled(const FViewInfo& InView, ELightFunctionAtlasSystem In)
{
	return InView.LightFunctionAtlasViewData.UsesLightFunctionAtlas(In);
}

TRDGUniformBufferRef<FLightFunctionAtlasGlobalParameters> BindGlobalParameters(FRDGBuilder& GraphBuilder, const FViewInfo& InView)
{
	return InView.LightFunctionAtlasViewData.GetLightFunctionAtlas()->GetLightFunctionAtlasGlobalParameters(GraphBuilder, InView.LightFunctionAtlasViewData.GetViewIndex());
}

FLightFunctionAtlasGlobalParameters* GetGlobalParametersStruct(FRDGBuilder& GraphBuilder, const FViewInfo& InView)
{
	if (FLightFunctionAtlas* LightFunctionAtlas = InView.LightFunctionAtlasViewData.GetLightFunctionAtlas())
	{
		return LightFunctionAtlas->GetLightFunctionAtlasGlobalParametersStruct(GraphBuilder, InView.LightFunctionAtlasViewData.GetViewIndex());
	}
	else
	{
		return FLightFunctionAtlas::GetDefaultLightFunctionAtlasGlobalParametersStruct(GraphBuilder);
	}
}

} // namespace LightFunctionAtlas

IMPLEMENT_SCENE_EXTENSION(FLightFunctionAtlasSceneExtension);

ISceneExtensionUpdater* FLightFunctionAtlasSceneExtension::CreateUpdater()
{
	return new FUpdater(*this);
}

void FLightFunctionAtlasSceneExtension::FUpdater::PostLightsUpdate(FRDGBuilder& GraphBuilder, const FLightSceneChangeSet& LightSceneChangeSet)
{
	if (Extension.LightIndices.Num() < LightSceneChangeSet.PostUpdateMaxIndex)
	{
		Extension.LightIndices.SetNumZeroed(LightSceneChangeSet.PostUpdateMaxIndex);
	}
	// A reused id starts without an atlas slot, as a new proxy did.
	for (SceneData::FLightId SceneLightId : LightSceneChangeSet.AddedLightIds)
	{
		Extension.LightIndices[SceneLightId] = 0;
	}
}

FLightFunctionAtlasSceneExtension::FLightIndex FLightFunctionAtlasSceneExtension::GetLightIndex(const FLightSceneInfo* LightSceneInfo)
{
	if (LightSceneInfo)
	{
		const FLightFunctionAtlasSceneExtension& Extension = LightSceneInfo->Scene->GetExtension<FLightFunctionAtlasSceneExtension>();
		if (Extension.LightIndices.IsValidIndex(LightSceneInfo->Id))
		{
			return Extension.LightIndices[LightSceneInfo->Id];
		}
	}
	return 0;
}

void FLightFunctionAtlasSceneExtension::SetLightIndex(const FLightSceneInfo& LightSceneInfo, FLightIndex Index)
{
	LightSceneInfo.Scene->GetExtension<FLightFunctionAtlasSceneExtension>().LightIndices[LightSceneInfo.Id] = Index;
}

ISceneExtensionRenderer* FLightFunctionAtlasSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	// Every scene renderer (deferred, mobile, hit proxy) owned an atlas; the bare base renderer has no views to light.
	FSceneRenderer* SceneRenderer = InSceneRenderer.AsSceneRenderer();
	if (!SceneRenderer)
	{
		return nullptr;
	}
	return new FLightFunctionAtlasSceneRenderer(InSceneRenderer, SceneRenderer->GetRendererOutput() == FSceneRenderer::ERendererOutput::FinalSceneColor);
}

FLightFunctionAtlasSceneRenderer::FLightFunctionAtlasSceneRenderer(FSceneRendererBase& InSceneRenderer, bool bInRendersLighting)
	: ISceneExtensionRenderer(InSceneRenderer)
	, bRendersLighting(bInRendersLighting)
{
}

void FLightFunctionAtlasSceneRenderer::PreVisibilityTasks(FRDGBuilder& GraphBuilder)
{
	if (bRendersLighting)
	{
		LightFunctionAtlas.BeginSceneFrame(*ViewFamily, Views, LightFunctionAtlasSceneData, ShouldRenderVolumetricFog(&Scene, *ViewFamily));
	}
}

void FLightFunctionAtlasSceneRenderer::UpdateLightFunctionAtlasTaskFunction()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UpdateLightFunctionAtlas);
	SCOPED_NAMED_EVENT_TEXT("UpdateLightFunctionAtlas", FColor::Yellow);

	auto LightSceneInfosCompact = Scene.LightSceneData.LightSceneInfoCompact.GetReadView();
	for (const FLightSceneInfoCompact& LightSceneInfoCompact : LightSceneInfosCompact)
	{
		LightFunctionAtlas.UpdateRegisterLightSceneInfo(LightSceneInfoCompact.LightSceneInfo);
	}

	// Update the light function atlas according to registered lights and views
	LightFunctionAtlas.UpdateLightFunctionAtlas(Views);
}
