// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SlateRHIRenderingPolicy.h"
#include "UniformBuffer.h"
#include "Shader.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/App.h"
#include "EngineGlobals.h"
#include "RHIStaticStates.h"
#include "RHIUtilities.h"
#include "GlobalRenderResources.h"
#include "Interfaces/SlateRHIRenderingPolicyInterface.h"
#include "SceneView.h"
#include "SceneUtils.h"
#include "ShaderCodeLibrary.h"
#include "Engine/Engine.h"
#include "Engine/RendererSettings.h"
#include "SlateShaders.h"
#include "Rendering/SlateRenderer.h"
#include "SlateRHIRenderer.h"
#include "SlateMaterialShader.h"
#include "SlateUTextureResource.h"
#include "SlateMaterialResource.h"
#include "SlateUpdatableBuffer.h"
#include "SlatePostProcessor.h"
#include "SlateRHISceneDraw.h"
#include "Materials/MaterialRenderProxy.h"
#include "Modules/ModuleManager.h"
#include "PipelineStateCache.h"
#include "ClearQuad.h"
#include "Math/RandomStream.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Types/SlateConstants.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"
#include "RenderGraphUtils.h"
#include "SceneRenderTargetParameters.h"
#include "SceneInterface.h"
#include "Containers/StaticArray.h"
#include "Containers/StaticBitArray.h"
#include "MeshPassProcessor.h"
#include "PSOPrecacheValidation.h"
#include "PSOPrecacheSettings.h"
#include "PSOPrecacheComponent.h"
#include "VT/VirtualTextureFeedbackResource.h"
#include "SceneUniformBuffer.h"
#include "Algo/AnyOf.h"

extern void UpdateNoiseTextureParameters(FViewUniformShaderParameters& ViewUniformShaderParameters);

DECLARE_CYCLE_STAT(TEXT("Update Buffers RT"), STAT_SlateUpdateBufferRTTime, STATGROUP_Slate);
DECLARE_CYCLE_STAT(TEXT("Update Buffers RT"), STAT_SlateUpdateBufferRTTimeLambda, STATGROUP_Slate);

DECLARE_DWORD_COUNTER_STAT(TEXT("Num Layers"), STAT_SlateNumLayers, STATGROUP_Slate);
DECLARE_DWORD_COUNTER_STAT(TEXT("Num Batches"), STAT_SlateNumBatches, STATGROUP_Slate);
DECLARE_DWORD_COUNTER_STAT(TEXT("Num Vertices"), STAT_SlateVertexCount, STATGROUP_Slate);

DECLARE_DWORD_COUNTER_STAT(TEXT("Clips (Scissor)"), STAT_SlateScissorClips, STATGROUP_Slate);
DECLARE_DWORD_COUNTER_STAT(TEXT("Clips (Stencil)"), STAT_SlateStencilClips, STATGROUP_Slate);

static TAutoConsoleVariable<int32> CVarSlateMaterialShaderMode(
	TEXT("slate.MaterialShaderMode"),
	0,
	TEXT("Whether to compile fully specialized slate material shaders or use dynamic branches. Changing this variable affects which shaders are compiled during a cook and are available at runtime.")
	TEXT(" 0: Fully static specialized shaders (best GPU performance, default)\n")
	TEXT(" 1: Hybrid approach, with specialization for Default shader type and dynamic branch for the rest (balance between performance and shader count)\n")
	TEXT(" 2: Only use dynamic branch version of the shaders (lowest shader count)\n"),
	ECVF_ReadOnly);

static TAutoConsoleVariable<int32> CVarSlateMobileMaterialShaderMode(
	TEXT("slate.Mobile.MaterialShaderMode"),
	-1,
	TEXT("Mobile renderer specific override for slate.MaterialShaderMode.")
	TEXT(" -1: No mobile override. Uses value from slate.MaterialShaderMode (default).\n")
	TEXT(" [0-2]: See mode descriptions from slate.MaterialShaderMode.\n"),
	ECVF_ReadOnly);

static TAutoConsoleVariable<int32> CVarSlateSceneTintBatching(
	TEXT("r.HDR.UI.SceneTintBatching"),
	1,
	TEXT("Batch consecutive Modulate/Additive UI materials that blend against the HDR scene into one compose, material and write-back pass per run. 0 processes each material on its own."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<bool> CVarSlateMaterialRequireShaders(
	TEXT("slate.MaterialShaderRequired"),
	true,
	TEXT("Slate RHI will request shaders with bIsRequired flag."),
	ECVF_RenderThreadSafe);

static int32 GetSlateMaterialShaderMode(EShaderPlatform ShaderPlatform)
{
	static FShaderPlatformCachedIniValue<int32> PerPlatformCVar(TEXT("slate.MaterialShaderMode"));
	const int32 Mode = PerPlatformCVar.Get(ShaderPlatform);
	static FShaderPlatformCachedIniValue<int32> MobilePerPlatformCVar(TEXT("slate.Mobile.MaterialShaderMode"));
	const int32 MobileMode = MobilePerPlatformCVar.Get(ShaderPlatform);

	const bool bIsMobile = IsMobilePlatform(ShaderPlatform);
	return bIsMobile && MobileMode >= 0 ? MobileMode : Mode;
}

bool IsValidSlateMaterialShaderType(ESlateShader ShaderType, EShaderPlatform ShaderPlatform)
{
	const int32 SlateMaterialShaderMode = GetSlateMaterialShaderMode(ShaderPlatform);
	switch (ESlateMaterialShaderMode(SlateMaterialShaderMode))
	{
	case ESlateMaterialShaderMode::Static:
		return ShaderType != ESlateShader::Dynamic;
	case ESlateMaterialShaderMode::Hybrid:
		return  ShaderType == ESlateShader::Default
			 || ShaderType == ESlateShader::Dynamic;
	case ESlateMaterialShaderMode::Dynamic:
		return ShaderType == ESlateShader::Dynamic;
	default:
		return true;
	}
}

static const TCHAR* SlateGlobalPSOCollectorName = TEXT("SlateGlobalPSOCollector");
static const TCHAR* SlateMaterialPSOCollectorName = TEXT("SlateMaterialPSOCollector");

#if WITH_SLATE_DEBUGGING
static int32 GSlateEnableDrawEvents = 1;
#else
static int32 GSlateEnableDrawEvents = 0;
#endif
static FAutoConsoleVariableRef CVarGSlateEnableDrawEvents(TEXT("Slate.EnableDrawEvents"), GSlateEnableDrawEvents, TEXT("."), ECVF_Default);

#define WITH_SLATE_DRAW_EVENTS !(UE_BUILD_SHIPPING || UE_BUILD_TEST)

#if WITH_SLATE_DRAW_EVENTS
	#define SLATE_DRAW_EVENT( RHICmdList, EventName             ) SCOPED_CONDITIONAL_DRAW_EVENT( RHICmdList, EventName, (GSlateEnableDrawEvents != 0));
	#define SLATE_DRAW_EVENTF(RHICmdList, EventName, Format, ...) SCOPED_CONDITIONAL_DRAW_EVENTF(RHICmdList, EventName, (GSlateEnableDrawEvents != 0), Format, ##__VA_ARGS__);
#else
	#define SLATE_DRAW_EVENT( RHICmdList, EventName             )
	#define SLATE_DRAW_EVENTF(RHICmdList, EventName, Format, ...)
#endif

#if WITH_SLATE_VISUALIZERS
extern TAutoConsoleVariable<int32> CVarShowSlateOverdraw;
extern TAutoConsoleVariable<int32> CVarShowSlateBatching;
#endif

//////////////////////////////////////////////////////////////////////////

FSlateRHIRenderingPolicy::FSlateRHIRenderingPolicy(TSharedRef<FSlateFontServices> InSlateFontServices, TSharedRef<FSlateRHIResourceManager> InResourceManager)
	: FSlateRenderingPolicy(InSlateFontServices, 0)
	, ResourceManager(InResourceManager)
{}

void FSlateRHIRenderingPolicy::AddSceneAt(FSceneInterface* Scene, int32 Index)
{
	ResourceManager->AddSceneAt(Scene, Index);
}

void FSlateRHIRenderingPolicy::ClearScenes()
{
	ResourceManager->ClearScenes();
}

//////////////////////////////////////////////////////////////////////////

TConstArrayView<FTextureLODGroup> GetTextureLODGroups()
{
	if (UDeviceProfileManager::DeviceProfileManagerSingleton)
	{
		if (UDeviceProfileManager::DeviceProfileManagerSingleton->GetActiveProfile())
		{
			return UTextureLODSettings::GetActive()->TextureLODGroups;
		}
	}
	return {};
}

ETextureSamplerFilter GetSamplerFilter(TConstArrayView<FTextureLODGroup> TextureLODGroups, const UTexture* Texture)
{
	// Default to point filtering.
	ETextureSamplerFilter Filter = ETextureSamplerFilter::Point;

	switch (Texture->Filter)
	{
	case TF_Nearest: 
		Filter = ETextureSamplerFilter::Point; 
		break;
	case TF_Bilinear:
		Filter = ETextureSamplerFilter::Bilinear; 
		break;
	case TF_Trilinear: 
		Filter = ETextureSamplerFilter::Trilinear; 
		break;

		// TF_Default
	default:
		// Use LOD group value to find proper filter setting.
		if (Texture->LODGroup < TextureLODGroups.Num())
		{
			Filter = TextureLODGroups[Texture->LODGroup].Filter;
		}
	}

	return Filter;
}

FRHISamplerState* GetSamplerState(ESlateBatchDrawFlag DrawFlags, ETextureSamplerFilter Filter)
{
	FRHISamplerState* SamplerState = nullptr;

	if (EnumHasAllFlags(DrawFlags, (ESlateBatchDrawFlag::TileU | ESlateBatchDrawFlag::TileV)))
	{
		switch (Filter)
		{
		case ETextureSamplerFilter::Point:
			SamplerState = TStaticSamplerState<SF_Point, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicPoint:
			SamplerState = TStaticSamplerState<SF_AnisotropicPoint, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::Trilinear:
			SamplerState = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicLinear:
			SamplerState = TStaticSamplerState<SF_AnisotropicLinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		default:
			SamplerState = TStaticSamplerState<SF_Bilinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		}
	}
	else if (EnumHasAllFlags(DrawFlags, ESlateBatchDrawFlag::TileU))
	{
		switch (Filter)
		{
		case ETextureSamplerFilter::Point:
			SamplerState = TStaticSamplerState<SF_Point, AM_Wrap, AM_Clamp, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicPoint:
			SamplerState = TStaticSamplerState<SF_AnisotropicPoint, AM_Wrap, AM_Clamp, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::Trilinear:
			SamplerState = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Clamp, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicLinear:
			SamplerState = TStaticSamplerState<SF_AnisotropicLinear, AM_Wrap, AM_Clamp, AM_Wrap>::GetRHI();
			break;
		default:
			SamplerState = TStaticSamplerState<SF_Bilinear, AM_Wrap, AM_Clamp, AM_Wrap>::GetRHI();
			break;
		}
	}
	else if (EnumHasAllFlags(DrawFlags, ESlateBatchDrawFlag::TileV))
	{
		switch (Filter)
		{
		case ETextureSamplerFilter::Point:
			SamplerState = TStaticSamplerState<SF_Point, AM_Clamp, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicPoint:
			SamplerState = TStaticSamplerState<SF_AnisotropicPoint, AM_Clamp, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::Trilinear:
			SamplerState = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicLinear:
			SamplerState = TStaticSamplerState<SF_AnisotropicLinear, AM_Clamp, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		default:
			SamplerState = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Wrap, AM_Wrap>::GetRHI();
			break;
		}
	}
	else
	{
		switch (Filter)
		{
		case ETextureSamplerFilter::Point:
			SamplerState = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicPoint:
			SamplerState = TStaticSamplerState<SF_AnisotropicPoint, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
			break;
		case ETextureSamplerFilter::Trilinear:
			SamplerState = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
			break;
		case ETextureSamplerFilter::AnisotropicLinear:
			SamplerState = TStaticSamplerState<SF_AnisotropicLinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
			break;
		default:
			SamplerState = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
			break;
		}
	}

	return SamplerState;
}

/** Returns the pixel shader that should be used for the specified ShaderType and DrawEffects */
TShaderRef<FSlateElementPS> GetTexturePixelShader(FGlobalShaderMap* ShaderMap, ESlateShader ShaderType, ESlateDrawEffect DrawEffects, bool bUseTextureGrayscale, bool bIsVirtualTexture)
{
	TShaderRef<FSlateElementPS> PixelShader;

#if WITH_SLATE_VISUALIZERS
	if (CVarShowSlateOverdraw.GetValueOnAnyThread() != 0)
	{
		PixelShader = TShaderMapRef<FSlateDebugOverdrawPS>(ShaderMap);
	}
	else
#endif
	{
	const bool bDrawDisabled = EnumHasAllFlags( DrawEffects, ESlateDrawEffect::DisabledEffect );
	const bool bUseTextureAlpha = !EnumHasAllFlags( DrawEffects, ESlateDrawEffect::IgnoreTextureAlpha );

	if (bDrawDisabled)
	{
		switch (ShaderType)
		{
		default:
		case ESlateShader::Default:
			if (bUseTextureAlpha)
			{
				if (bIsVirtualTexture)
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, true, true, true> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, true, false, true> >(ShaderMap);
					}
				}
				else
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, true, true, false> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, true, false, false> >(ShaderMap);
					}
				}
			}
			else
			{
				if (bIsVirtualTexture)
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, false, true, true> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, false, false, true> >(ShaderMap);
					}
				}
				else
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, false, true, false> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, true, false, false, false> >(ShaderMap);
					}
				}
			}
			break;
		case ESlateShader::Border:
			if ( bUseTextureAlpha )
			{
				PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Border, true, true> >(ShaderMap);
			}
			else
			{
				PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Border, true, false> >(ShaderMap);
			}
			break;
		case ESlateShader::GrayscaleFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::GrayscaleFont, true> >(ShaderMap);
			break;
		case ESlateShader::ColorFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::ColorFont, true> >(ShaderMap);
			break;
		case ESlateShader::LineSegment:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::LineSegment, true> >(ShaderMap);
			break;
		case ESlateShader::RoundedBox:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::RoundedBox, true> >(ShaderMap);
			break;
		case ESlateShader::SdfFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::SdfFont, true> >(ShaderMap);
			break;
		case ESlateShader::MsdfFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::MsdfFont, true> >(ShaderMap);
			break;
		}
	}
	else
	{
		switch (ShaderType)
		{
		default:
		case ESlateShader::Default:
			if (bUseTextureAlpha)
			{
				if (bIsVirtualTexture)
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, true, true, true> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, true, false, true> >(ShaderMap);
					}
				}
				else
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, true, true, false> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, true, false, false> >(ShaderMap);
					}
				}
			}
			else
			{
				if (bIsVirtualTexture)
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, false, true, true> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, false, false, true> >(ShaderMap);
					}
				}
				else
				{
					if (bUseTextureGrayscale)
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, false, true, false> >(ShaderMap);
					}
					else
					{
						PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Default, false, false, false, false> >(ShaderMap);
					}
				}
			}
			break;
		case ESlateShader::Border:
			if (bUseTextureAlpha)
			{
				PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Border, false, true> >(ShaderMap);
			}
			else
			{
				PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::Border, false, false> >(ShaderMap);
			}
			break;
		case ESlateShader::GrayscaleFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::GrayscaleFont, false> >(ShaderMap);
			break;
		case ESlateShader::ColorFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::ColorFont, false> >(ShaderMap);
			break;
		case ESlateShader::LineSegment:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::LineSegment, false> >(ShaderMap);
			break;
		case ESlateShader::RoundedBox:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::RoundedBox, false> >(ShaderMap);
			break;
		case ESlateShader::SdfFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::SdfFont, false> >(ShaderMap);
			break;
		case ESlateShader::MsdfFont:
			PixelShader = TShaderMapRef<TSlateElementPS<ESlateShader::MsdfFont, false> >(ShaderMap);
			break;
		}
	}
	}

	return PixelShader;
}

bool ChooseMaterialShaderTypes(ESlateShader ShaderType, EShaderPlatform ShaderPlatform, bool bUseInstancing, FMaterialShaderTypes& OutShaderTypes)
{
	const int32 SlateMaterialShaderMode = GetSlateMaterialShaderMode(ShaderPlatform);
	switch (ESlateMaterialShaderMode(SlateMaterialShaderMode))
	{
	case ESlateMaterialShaderMode::Static:
		switch (ShaderType)
		{
		case ESlateShader::Default:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::Default>>();
			break;
		case ESlateShader::Border:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::Border>>();
			break;
		case ESlateShader::GrayscaleFont:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::GrayscaleFont>>();
			break;
		case ESlateShader::ColorFont:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::ColorFont>>();
			break;
		case ESlateShader::Custom:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::Custom>>();
			break;
		case ESlateShader::RoundedBox:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::RoundedBox>>();
			break;
		case ESlateShader::SdfFont:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::SdfFont>>();
			break;
		case ESlateShader::MsdfFont:
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::MsdfFont>>();
			break;
		default:
			return false;
		}
		break;
	case ESlateMaterialShaderMode::Hybrid:
		if (ShaderType == ESlateShader::Default)
		{
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::Default>>();
		}
		else
		{
			OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::Dynamic>>();
		}
		break;
	case ESlateMaterialShaderMode::Dynamic:
		OutShaderTypes.AddShaderType<TSlateMaterialShaderPS<ESlateShader::Dynamic>>();
		break;
	default:
		return false;
	}

	if (bUseInstancing)
	{
		OutShaderTypes.AddShaderType<TSlateMaterialShaderVS<true>>();
	}
	else
	{
		OutShaderTypes.AddShaderType<TSlateMaterialShaderVS<false>>();
	}

	return true;
}

EPrimitiveType GetRHIPrimitiveType(ESlateDrawPrimitive SlateType)
{
	switch(SlateType)
	{
	case ESlateDrawPrimitive::LineList:
		return PT_LineList;
	case ESlateDrawPrimitive::TriangleList:
	default:
		return PT_TriangleList;
	}
};

FRHIBlendState* GetMaterialBlendState(FSlateShaderResource* TextureMaskResource, const FMaterial* Material)
{
	if (TextureMaskResource && IsOpaqueOrMaskedBlendMode(*Material))
	{
		// Font materials require some form of translucent blending
		return TStaticBlendState<CW_RGBA, BO_Add, BF_SourceAlpha, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI();
	}
	else
	{
		switch (Material->GetBlendMode())
		{
		default:
		case BLEND_Opaque:
			return TStaticBlendState<>::GetRHI();
		case BLEND_Masked:
			return TStaticBlendState<>::GetRHI();
		case BLEND_Translucent:
			return TStaticBlendState<CW_RGBA, BO_Add, BF_SourceAlpha, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI();
		case BLEND_Additive:
			// Add to the existing scene color
			return TStaticBlendState<CW_RGBA, BO_Add, BF_One, BF_One, BO_Add, BF_One, BF_One>::GetRHI();
		case BLEND_Modulate:
			// Modulate with the existing scene color
			return TStaticBlendState<CW_RGB, BO_Add, BF_Zero, BF_SourceColor>::GetRHI();
		case BLEND_AlphaComposite:
			// Blend with existing scene color. New color is already pre-multiplied by alpha.
			return TStaticBlendState<CW_RGBA, BO_Add, BF_One, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI();
		case BLEND_AlphaHoldout:
			// Blend by holding out the matte shape of the source alpha
			return TStaticBlendState<CW_RGBA, BO_Add, BF_Zero, BF_InverseSourceAlpha, BO_Add, BF_Zero, BF_InverseSourceAlpha>::GetRHI();
		};
	}
}

//////////////////////////////////////////////////////////////////////////

FSlateElementsBuffers BuildSlateElementsBuffers(FRDGBuilder& GraphBuilder, FSlateBatchData& BatchData)
{
	FSlateElementsBuffers ElementsBuffers;

	if (BatchData.GetRenderBatches().IsEmpty())
	{
		return ElementsBuffers;
	}

	{
		const FSlateVertexArray& Data = BatchData.GetFinalVertexData();

		FRDGBufferDesc BufferDesc;
		BufferDesc.Usage = EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Volatile;
		BufferDesc.BytesPerElement = sizeof(Data[0]);
		BufferDesc.NumElements = BatchData.GetMaxNumFinalVertices();

		if (BufferDesc.NumElements > 0)
		{
			ElementsBuffers.VertexBuffer = GraphBuilder.CreateBuffer(BufferDesc, TEXT("SlateElementsVertexBuffer"));
			GraphBuilder.QueueBufferUpload(ElementsBuffers.VertexBuffer, Data.GetData(), Data.Num() * BufferDesc.BytesPerElement, ERDGInitialDataFlags::NoCopy);
		}
	}

	{
		const FSlateIndexArray& Data = BatchData.GetFinalIndexData();

		FRDGBufferDesc BufferDesc;
		BufferDesc.Usage = EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::Volatile;
		BufferDesc.BytesPerElement = sizeof(Data[0]);
		BufferDesc.NumElements = BatchData.GetMaxNumFinalIndices();

		if (BufferDesc.NumElements > 0)
		{
			ElementsBuffers.IndexBuffer = GraphBuilder.CreateBuffer(BufferDesc, TEXT("SlateElementIndexBuffer"));
			GraphBuilder.QueueBufferUpload(ElementsBuffers.IndexBuffer, Data.GetData(), Data.Num() * BufferDesc.BytesPerElement, ERDGInitialDataFlags::NoCopy);
		}
	}

	SET_DWORD_STAT(STAT_SlateNumLayers, BatchData.GetNumLayers());
	SET_DWORD_STAT(STAT_SlateNumBatches, BatchData.GetNumFinalBatches());
	SET_DWORD_STAT(STAT_SlateVertexCount, BatchData.GetFinalVertexData().Num());

	return ElementsBuffers;
}

//////////////////////////////////////////////////////////////////////////

BEGIN_UNIFORM_BUFFER_STRUCT(FSlateViewUniformParameters, )
	SHADER_PARAMETER(FMatrix44f, ViewProjection)
END_UNIFORM_BUFFER_STRUCT()

IMPLEMENT_STATIC_UNIFORM_BUFFER_SLOT(SlateView);
IMPLEMENT_STATIC_UNIFORM_BUFFER_STRUCT(FSlateViewUniformParameters, "SlateView", SlateView);

struct FSlateSceneViewAllocateInputs
{
	FIntPoint TextureExtent             = FIntPoint::ZeroValue;
	FIntRect ViewRect;
	FMatrix44f ViewProjectionMatrix     = FMatrix44f::Identity;
	FIntPoint CursorPosition            = FIntPoint::ZeroValue;
	FGameTime Time;
	float ViewportScaleUI               = 1.0f;
};

struct FSlateSceneView
{
	const FSceneInterface* Scene = nullptr;
	ERHIFeatureLevel::Type FeatureLevel = ERHIFeatureLevel::Num;
};

class FSlateSceneViewAllocator
{
	RDG_FRIEND_ALLOCATOR_FRIEND(FSlateSceneViewAllocator);
public:
	static FSlateSceneViewAllocator* Create(FRDGBuilder& GraphBuilder, FSlateRHIResourceManager& ResourceManager, const FSlateSceneViewAllocateInputs& Inputs)
	{
		return GraphBuilder.AllocObject<FSlateSceneViewAllocator>(ResourceManager, Inputs);
	}

	const TUniformBufferRef<FViewUniformShaderParameters>& GetViewUniformBuffer(const FSlateSceneView* View) const
	{
		return UniformBuffers[(int32)View->FeatureLevel];
	}

	/** A view over ViewRect of the elements texture, or all of it when ViewRect is empty, projected with ViewProjectionMatrix, for one scene item's materials. */
	TUniformBufferRef<FViewUniformShaderParameters> CreateSceneItemViewUniformBuffer(ERHIFeatureLevel::Type FeatureLevel, const FIntRect& ViewRect, const FMatrix44f& ViewProjectionMatrix) const
	{
		FSlateSceneViewAllocateInputs ItemInputs = AllocateInputs;
		if (!ViewRect.IsEmpty())
		{
			ItemInputs.ViewRect = ViewRect;
		}
		ItemInputs.ViewProjectionMatrix = ViewProjectionMatrix;
		return CreateUniformBuffer(FeatureLevel, ItemInputs);
	}

	ERHIFeatureLevel::Type GetFeatureLevel(int32 SceneViewIndex) const
	{
		return SceneViews[SceneViews.IsValidIndex(SceneViewIndex) ? SceneViewIndex : SceneViewWithNullSceneIndex].FeatureLevel;
	}

	const FSlateSceneView* BeginAllocateSceneView(FRDGBuilder& GraphBuilder, int32 SceneViewIndex)
	{
		if (!SceneViews.IsValidIndex(SceneViewIndex))
		{
			SceneViewIndex = SceneViewWithNullSceneIndex;
		}

		const FSlateSceneView& SceneView = SceneViews[SceneViewIndex];
		const ERHIFeatureLevel::Type FeatureLevel = SceneView.FeatureLevel;

		if (TUniformBufferRef<FViewUniformShaderParameters>& UniformBuffer = UniformBuffers[(int32)FeatureLevel]; !UniformBuffer)
		{
			UniformBuffer = CreateUniformBuffer(FeatureLevel, AllocateInputs);
		}

		return &SceneView;
	}

private:
	FSlateSceneViewAllocator(FSlateRHIResourceManager& ResourceManager, const FSlateSceneViewAllocateInputs& Inputs)
		: SceneViewWithNullSceneIndex(ResourceManager.GetSceneCount())
		, NumScenes(SceneViewWithNullSceneIndex + 1)
		, AllocateInputs(Inputs)
	{
		SceneViews.SetNum(NumScenes);
		SceneViews.Last().FeatureLevel = GMaxRHIFeatureLevel;

		for (int32 Index = 0; Index < SceneViewWithNullSceneIndex; ++Index)
		{
			const FSceneInterface* Scene = ResourceManager.GetSceneAt(Index);
			SceneViews[Index].Scene = Scene;
			SceneViews[Index].FeatureLevel = Scene->GetFeatureLevel();
		}
	}

	static TUniformBufferRef<FViewUniformShaderParameters> CreateUniformBuffer(ERHIFeatureLevel::Type FeatureLevel, const FSlateSceneViewAllocateInputs& Inputs)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSlateSceneViewAllocator::CreateUniformBuffer);

		FIntRect ViewRect = Inputs.ViewRect;

		// The window we are rendering to might not have a viewport, so use the full output instead.
		if (ViewRect.IsEmpty())
		{
			ViewRect.Max = Inputs.TextureExtent;
		}

		FViewMatrices::FMinimalInitializer Initializer;
		Initializer.ProjectionMatrix = FMatrix(Inputs.ViewProjectionMatrix);
		Initializer.ConstrainedViewRect = ViewRect;

		const FViewMatrices ViewMatrices(Initializer);

		const FSetupViewUniformParametersInputs SetupViewUniformParameterInputs =
		{
			  .UnscaledViewRect      = ViewRect
			, .WorldTimeSeconds      = Inputs.Time.GetWorldTimeSeconds()
			, .RealTimeSeconds       = Inputs.Time.GetRealTimeSeconds()
			, .DeltaWorldTimeSeconds = Inputs.Time.GetDeltaWorldTimeSeconds()
			, .DeltaRealTimeSeconds  = Inputs.Time.GetDeltaRealTimeSeconds()
			, .CursorPosition        = Inputs.CursorPosition
		};

		FViewUniformShaderParameters ViewUniformShaderParameters;

		SetupCommonViewUniformBufferParameters(ViewUniformShaderParameters, Inputs.TextureExtent, 1, ViewRect, ViewMatrices, ViewMatrices, SetupViewUniformParameterInputs);

		// Update Viewport Scale UI from any external sources (Material editor, UMG zoom scale / etc).
		ViewUniformShaderParameters.ViewportScaleUI = Inputs.ViewportScaleUI;

		// Always Update cursor position in realtime for slate
		ViewUniformShaderParameters.CursorPosition = Inputs.CursorPosition;

		// Slate materials need this scale to be positive, otherwise it can fail in querying scene textures (e.g., custom stencil)
		ViewUniformShaderParameters.BufferToSceneTextureScale = FVector2f(1.0f, 1.0f);

		ViewUniformShaderParameters.MobilePreviewMode = (FeatureLevel == ERHIFeatureLevel::ES3_1) && GMaxRHIFeatureLevel > ERHIFeatureLevel::ES3_1 ? 1.0f : 0.0f;

		UpdateNoiseTextureParameters(ViewUniformShaderParameters);

		VirtualTexture::FFeedbackShaderParams VirtualTextureFeedbackShaderParams;
		VirtualTexture::GetFeedbackShaderParams(VirtualTextureFeedbackShaderParams);
		VirtualTexture::UpdateViewUniformShaderParameters(VirtualTextureFeedbackShaderParams, ViewUniformShaderParameters);

		return TUniformBufferRef<FViewUniformShaderParameters>::CreateUniformBufferImmediate(ViewUniformShaderParameters, UniformBuffer_SingleFrame);
	}

	const int32 SceneViewWithNullSceneIndex;
	const int32 NumScenes;
	const FSlateSceneViewAllocateInputs AllocateInputs;
	TArray<FSlateSceneView, FRDGArrayAllocator> SceneViews;
	TStaticArray<TUniformBufferRef<FViewUniformShaderParameters>, (int32)ERHIFeatureLevel::Num> UniformBuffers;
};

//////////////////////////////////////////////////////////////////////////

bool GetSlateClippingPipelineState(const FSlateClippingOp* ClippingStateOp, FRHIDepthStencilState*& OutDepthStencilState, uint8& OutStencilRef)
{
	if (ClippingStateOp && ClippingStateOp->Method == EClippingMethod::Stencil)
	{
		// Setup the stenciling state to be read only now, disable depth writes, and restore the color buffer
		// because we're about to go back to rendering widgets "normally", but with the added effect that now
		// we have the stencil buffer bound with a bunch of clipping zones rendered into it.
		OutDepthStencilState = 
			TStaticDepthStencilState<
				/*bEnableDepthWrite*/ false
			, /*DepthTest*/ CF_Always
			, /*bEnableFrontFaceStencil*/ true
			, /*FrontFaceStencilTest*/ CF_Equal
			, /*FrontFaceStencilFailStencilOp*/ SO_Keep
			, /*FrontFaceDepthFailStencilOp*/ SO_Keep
			, /*FrontFacePassStencilOp*/ SO_Keep
			, /*bEnableBackFaceStencil*/ true
			, /*BackFaceStencilTest*/ CF_Equal
			, /*BackFaceStencilFailStencilOp*/ SO_Keep
			, /*BackFaceDepthFailStencilOp*/ SO_Keep
			, /*BackFacePassStencilOp*/ SO_Keep
			, /*StencilReadMask*/ 0xFF
			, /*StencilWriteMask*/ 0xFF>::GetRHI();

		// Set a StencilRef equal to the number of stenciling/clipping masks, so unless the pixel we're rendering
		// to is on top of a stencil pixel with the same number it's going to get rejected, thereby clipping
		// everything except for the cross-section of all the stenciling quads.
		OutStencilRef = ClippingStateOp->MaskingId + ClippingStateOp->Data_Stencil.Zones.Num();
		return true;
	}
	else
	{
		OutDepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();
		OutStencilRef = 0;
		return false;
	}
}

/** One item of a scene draw (UE::SlateRHI::FSceneDrawItem), as the batch and clipping ops see it. */
struct FSlateSceneItemOp
{
	FMatrix44f Projection;
	FIntRect ScissorRect;
	FIntRect MaterialViewRect;
	TUniformBufferRef<FSlateViewUniformParameters> SlateView;
	/** The view the item's material batches see, created for the first of them whose shaders read the view, at each feature level. Batch ops point at these until the pass executes. */
	TStaticArray<TUniformBufferRef<FViewUniformShaderParameters>, ERHIFeatureLevel::Num> MaterialViews;
};

void SetSlateClipping(FRHICommandList& RHICmdList, const FSlateClippingOp* ClippingStateOp, FIntRect ViewportRect)
{
	check(RHICmdList.IsInsideRenderPass());

	if (ClippingStateOp)
	{
		const FVector2f ElementOffset = ClippingStateOp->Offset;

		const auto ClampRectToViewport = [ElementOffset, ViewportRect] (FSlateRect ScissorRect)
		{
			ScissorRect.Left   = FMath::Clamp(ScissorRect.Left + ElementOffset.X, (float)ViewportRect.Min.X, (float)ViewportRect.Max.X);
			ScissorRect.Top    = FMath::Clamp(ScissorRect.Top  + ElementOffset.Y, (float)ViewportRect.Min.Y, (float)ViewportRect.Max.Y);
			ScissorRect.Right  = FMath::Clamp(ScissorRect.Right + ElementOffset.X,  ScissorRect.Left, (float)ViewportRect.Max.X);
			ScissorRect.Bottom = FMath::Clamp(ScissorRect.Bottom + ElementOffset.Y, ScissorRect.Top,  (float)ViewportRect.Max.Y);
			return ScissorRect;
		};

		if (ClippingStateOp->Method == EClippingMethod::Scissor)
		{
			const FSlateRect ScissorRect = ClampRectToViewport(ClippingStateOp->Data_Scissor.Rect);
			RHICmdList.SetScissorRect(true, ScissorRect.Left, ScissorRect.Top, ScissorRect.Right, ScissorRect.Bottom);
		}
		else
		{
			check(ClippingStateOp->Method == EClippingMethod::Stencil);

			const TConstArrayView<FSlateClippingZone> Zones = ClippingStateOp->Data_Stencil.Zones;
			check(Zones.Num() > 0);

			// There might be some large - useless stencils, especially in the first couple of stencils if large
			// widgets that clip also contain render targets, so, by setting the scissor to the AABB of the final
			// stencil, we can cut out a lot of work that can't possibly be useful. We also round it, because if we
			// don't it can over-eagerly slice off pixels it shouldn't.

			const FSlateSceneItemOp* SceneItem = ClippingStateOp->SceneItem;
			if (SceneItem)
			{
				// Zones are in the item's element space, not on screen: only the item's own rect bounds them
				const FIntRect& ItemRect = SceneItem->ScissorRect;
				RHICmdList.SetScissorRect(true, ItemRect.Min.X, ItemRect.Min.Y, ItemRect.Max.X, ItemRect.Max.Y);
			}
			else
			{
				const FSlateRect ScissorRect = ClampRectToViewport(Zones.Last().GetBoundingBox().Round());
				RHICmdList.SetScissorRect(true, ScissorRect.Left, ScissorRect.Top, ScissorRect.Right, ScissorRect.Bottom);
			}

			const uint8 MaskingId = ClippingStateOp->MaskingId;

			FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);
			TShaderMapRef<FSlateMaskingVS> VertexShader(ShaderMap);
			TShaderMapRef<FSlateMaskingPS> PixelShader(ShaderMap);

			// Start by setting up the stenciling states so that we can write representations of the clipping zones into the stencil buffer only.
			FGraphicsPipelineStateInitializer WriteMaskPSOInit;
			RHICmdList.ApplyCachedRenderTargets(WriteMaskPSOInit);
			WriteMaskPSOInit.BlendState = TStaticBlendStateWriteMask<CW_NONE, CW_NONE, CW_NONE, CW_NONE, CW_NONE, CW_NONE, CW_NONE, CW_NONE>::GetRHI();
			WriteMaskPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();
			WriteMaskPSOInit.DepthStencilState =
				TStaticDepthStencilState<
				  /*bEnableDepthWrite*/ false
				, /*DepthTest*/ CF_Always
				, /*bEnableFrontFaceStencil*/ true
				, /*FrontFaceStencilTest*/ CF_Always
				, /*FrontFaceStencilFailStencilOp*/ SO_Keep
				, /*FrontFaceDepthFailStencilOp*/ SO_Keep
				, /*FrontFacePassStencilOp*/ SO_Replace
				, /*bEnableBackFaceStencil*/ true
				, /*BackFaceStencilTest*/ CF_Always
				, /*BackFaceStencilFailStencilOp*/ SO_Keep
				, /*BackFaceDepthFailStencilOp*/ SO_Keep
				, /*BackFacePassStencilOp*/ SO_Replace
				, /*StencilReadMask*/ 0xFF
				, /*StencilWriteMask*/ 0xFF>::GetRHI();

			WriteMaskPSOInit.BoundShaderState.VertexDeclarationRHI = GSlateMaskingVertexDeclaration.VertexDeclarationRHI;
			WriteMaskPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
			WriteMaskPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
			WriteMaskPSOInit.PrimitiveType = PT_TriangleStrip;

			// Draw the first stencil using SO_Replace, so that we stomp any pixel with a MaskingID + 1.
			SetGraphicsPipelineState(RHICmdList, WriteMaskPSOInit, MaskingId + 1);

			// Simple 2D orthographic projection from screen space to NDC space.
			const FVector2f A
			(
				2.0f /  ViewportRect.Width(),
				2.0f / -ViewportRect.Height()
			);

			const FVector2f B
			(
				(ViewportRect.Min.X + ViewportRect.Max.X) / -ViewportRect.Width(),
				(ViewportRect.Min.Y + ViewportRect.Max.Y) /  ViewportRect.Height()
			);

			// The quads, as strips (TopLeft, TopRight, BottomLeft, BottomRight) in NDC, that together cover a zone once
			struct FMaskQuad
			{
				FVector4f Packed[2];
			};
			const auto GetMaskQuads = [A, B, ElementOffset, SceneItem](const FSlateClippingZone& Zone)
			{
				TArray<FMaskQuad, TInlineAllocator<2>> Quads;
				if (!SceneItem)
				{
					const auto ToNDC = [A, B, ElementOffset](FVector2f P) { return FVector2f((P.X + ElementOffset.X) * A.X + B.X, (P.Y + ElementOffset.Y) * A.Y + B.Y); };
					Quads.Add({ { FVector4f(ToNDC(Zone.TopLeft), ToNDC(Zone.TopRight)), FVector4f(ToNDC(Zone.BottomLeft), ToNDC(Zone.BottomRight)) } });
					return Quads;
				}

				// A zone lies in the elements' plane. Its part in front of the eye is convex on screen once cut at a plane just in front of the eye,
				// which leaves up to five corners; nothing the zone clips is drawn behind that plane.
				constexpr float NearW = 1.0e-2f;
				const FVector2f Corners[] = { Zone.TopLeft, Zone.TopRight, Zone.BottomRight, Zone.BottomLeft };
				FVector4f Clip[4];
				for (int32 Index = 0; Index < 4; ++Index)
				{
					Clip[Index] = SceneItem->Projection.TransformFVector4(FVector4f(Corners[Index].X + ElementOffset.X, Corners[Index].Y + ElementOffset.Y, 0.0f, 1.0f));
				}
				TArray<FVector2f, TInlineAllocator<5>> Polygon;
				for (int32 Index = 0; Index < 4; ++Index)
				{
					const FVector4f& Current = Clip[Index];
					const FVector4f& Next = Clip[(Index + 1) % 4];
					if (Current.W >= NearW)
					{
						Polygon.Add(FVector2f(Current.X / Current.W, Current.Y / Current.W));
					}
					if ((Current.W >= NearW) != (Next.W >= NearW))
					{
						const FVector4f Cut = Current + (Next - Current) * ((NearW - Current.W) / (Next.W - Current.W));
						Polygon.Add(FVector2f(Cut.X / NearW, Cut.Y / NearW));
					}
				}
				if (Polygon.Num() >= 3)
				{
					// A strip draws (TopLeft, TopRight, BottomLeft) and (TopRight, BottomLeft, BottomRight)
					const int32 Last = FMath::Min(Polygon.Num(), 4) - 1;
					Quads.Add({ { FVector4f(Polygon[0], Polygon[1]), FVector4f(Polygon[Last], Polygon[2]) } });
					if (Polygon.Num() == 5)
					{
						Quads.Add({ { FVector4f(Polygon[0], Polygon[3]), FVector4f(Polygon[4], Polygon[4]) } });
					}
				}
				return Quads;
			};

			const auto DrawZone = [&RHICmdList, VertexShader, GetMaskQuads](const FSlateClippingZone& Zone)
			{
				for (const FMaskQuad& Quad : GetMaskQuads(Zone))
				{
					FSlateMaskingVS::FParameters Parameters;
					Parameters.MaskRectPacked[0] = Quad.Packed[0];
					Parameters.MaskRectPacked[1] = Quad.Packed[1];
					FRHIBatchedShaderParameters& BatchedParameters = RHICmdList.GetScratchShaderParameters();
					SetShaderParameters(BatchedParameters, VertexShader, Parameters);
					RHICmdList.SetBatchedShaderParameters(VertexShader.GetVertexShader(), BatchedParameters);
					RHICmdList.SetStreamSource(0, GSlateStencilClipVertexBuffer.VertexBufferRHI, 0);
					RHICmdList.DrawPrimitive(0, 2, 1);
				}
			};

			DrawZone(Zones[0]);

			// Now setup the pipeline to use SO_SaturatedIncrement, since we've established the initial
			// stencil with SO_Replace, we can safely use SO_SaturatedIncrement, to build up the stencil
			// to the required mask of MaskingID + StencilQuads.Num(), thereby ensuring only the union of
			// all stencils will render pixels.
			WriteMaskPSOInit.DepthStencilState =
				TStaticDepthStencilState<
				/*bEnableDepthWrite*/ false
				, /*DepthTest*/ CF_Always
				, /*bEnableFrontFaceStencil*/ true
				, /*FrontFaceStencilTest*/ CF_Always
				, /*FrontFaceStencilFailStencilOp*/ SO_Keep
				, /*FrontFaceDepthFailStencilOp*/ SO_Keep
				, /*FrontFacePassStencilOp*/ SO_SaturatedIncrement
				, /*bEnableBackFaceStencil*/ true
				, /*BackFaceStencilTest*/ CF_Always
				, /*BackFaceStencilFailStencilOp*/ SO_Keep
				, /*BackFaceDepthFailStencilOp*/ SO_Keep
				, /*BackFacePassStencilOp*/ SO_SaturatedIncrement
				, /*StencilReadMask*/ 0xFF
				, /*StencilWriteMask*/ 0xFF>::GetRHI();

			SetGraphicsPipelineState(RHICmdList, WriteMaskPSOInit, 0);

			// Next write the number of quads representing the number of clipping zones have on top of each other.
			for (int32 MaskIndex = 1; MaskIndex < Zones.Num(); MaskIndex++)
			{
				DrawZone(Zones[MaskIndex]);
			}
		}
	}
	else
	{
		RHICmdList.SetScissorRect(false, 0.0f, 0.0f, 0.0f, 0.0f);
	}
}

enum class ESlateClippingStencilAction : uint8
{
	None,
	Write,
	Clear
};

struct FSlateClippingCreateContext
{
	uint32 NumStencils = 0;
	uint32 NumScissors = 0;
	uint32 MaskingId = 0;
	ESlateClippingStencilAction StencilAction = ESlateClippingStencilAction::None;
};

const FSlateClippingOp* CreateSlateClipping(FRDGBuilder& GraphBuilder, const FVector2f ElementsOffset, const FSlateClippingState* ClippingState, FSlateClippingCreateContext& Context, const FSlateSceneItemOp* SceneItem)
{
	Context.StencilAction = ESlateClippingStencilAction::None;

	if (ClippingState)
	{
		// A scissor rect projected into a 3D view isn't axis aligned, so it is drawn as a stencil quad
		if (ClippingState->GetClippingMethod() == EClippingMethod::Scissor && !SceneItem)
		{
			Context.NumScissors++;

			const FSlateClippingZone& ScissorRect = ClippingState->ScissorRect.GetValue();

			return FSlateClippingOp::Scissor(GraphBuilder, ElementsOffset, FSlateRect(ScissorRect.TopLeft.X, ScissorRect.TopLeft.Y, ScissorRect.BottomRight.X, ScissorRect.BottomRight.Y));
		}
		else
		{
			Context.NumStencils++;

			TConstArrayView<FSlateClippingZone> StencilQuads = ClippingState->GetClippingMethod() == EClippingMethod::Scissor
				? MakeArrayView(&ClippingState->ScissorRect.GetValue(), 1)
				: TConstArrayView<FSlateClippingZone>(ClippingState->StencilQuads);
			check(StencilQuads.Num() > 0);

			// Add a reference here to the clip state so that the rendering thread doesn't signal 
			// to the game thread that the clipping state is no longer needed. The rendering thread 
			// will do that now by allocating the shared ref and shallow copy it so the clipping state
			// can be kept alive till the rendering async task is done with it.
			if (ClippingState->DoesSharedInstanceExist())
			{
				GraphBuilder.AllocObject<TSharedRef<const FSlateClippingState, ESPMode::ThreadSafe>>(ClippingState->AsShared());
			}

			// Reset the masking ID back to zero if stencil is going to overflow.
			if (Context.MaskingId + StencilQuads.Num() > 255)
			{
				Context.MaskingId = 0;
			}

			// Mark stencil for clear when the masking id is 0.
			Context.StencilAction = Context.MaskingId == 0 ? ESlateClippingStencilAction::Clear : ESlateClippingStencilAction::Write;

			FSlateClippingOp* Op = FSlateClippingOp::Stencil(GraphBuilder, ElementsOffset, StencilQuads, Context.MaskingId);
			Op->SceneItem = SceneItem;
			Context.MaskingId += StencilQuads.Num();
			return Op;
		}
	}
	else if (SceneItem)
	{
		// Each item draws only inside its own rect, so its unclipped batches are scissored to it
		Context.NumScissors++;

		const FIntRect& ItemRect = SceneItem->ScissorRect;
		FSlateClippingOp* Op = FSlateClippingOp::Scissor(GraphBuilder, FVector2f::ZeroVector, FSlateRect(ItemRect.Min.X, ItemRect.Min.Y, ItemRect.Max.X, ItemRect.Max.Y));
		Op->SceneItem = SceneItem;
		return Op;
	}
	return nullptr;
}

//////////////////////////////////////////////////////////////////////////

enum class ESlateRenderBatchType
{
	CustomDrawer,
	PostProcess,
	// A Modulate/Additive-blend material batch that must be blended against the scene when the UI is drawn to a separate
	// texture (SDR/HDR composite modes). Only produced by the batch loop, never returned by GetSlateRenderBatchType.
	SceneTintComposite,
	// The window's scene viewport, drawn into the scene in SDR composite mode. Only produced by the batch loop, never
	// returned by GetSlateRenderBatchType.
	SceneViewport,
	Primitive,
	MAX
};

inline ESlateRenderBatchType GetSlateRenderBatchType(const FSlateRenderBatch& DrawBatch)
{
	if (DrawBatch.CustomDrawer != nullptr)
	{
		return ESlateRenderBatchType::CustomDrawer;
	}

	if (DrawBatch.ShaderType == ESlateShader::PostProcess)
	{
		return ESlateRenderBatchType::PostProcess;
	}

	return ESlateRenderBatchType::Primitive;
}

/** @return the material that will render this batch, or nullptr if the batch does not draw with a material. */
static const FMaterial* GetSlateRenderBatchMaterial(const FSlateRenderBatch& RenderBatch, ERHIFeatureLevel::Type SceneFeatureLevel)
{
	const FSlateShaderResource* ShaderResource = RenderBatch.GetShaderResource();
	if (ShaderResource == nullptr || ShaderResource->GetType() != ESlateShaderResource::Material)
	{
		return nullptr;
	}

	const FSlateMaterialResource* MaterialResource = static_cast<const FSlateMaterialResource*>(ShaderResource);
	const FMaterialRenderProxy* MaterialRenderProxy = MaterialResource->GetRenderProxy();
	if (MaterialRenderProxy == nullptr)
	{
		return nullptr;
	}

	FMaterialShaderTypes ShaderTypes;
	const bool bUseInstancing = RenderBatch.InstanceCount > 0 && RenderBatch.InstanceData != nullptr;
	if (!ChooseMaterialShaderTypes(RenderBatch.ShaderType, GetFeatureLevelShaderPlatform(SceneFeatureLevel), bUseInstancing, ShaderTypes))
	{
		return nullptr;
	}

	// Match the shader fallback used by CreateSlateRenderBatchOp.
	while (MaterialRenderProxy)
	{
		const FMaterial* Material = MaterialRenderProxy->GetMaterialNoFallback(SceneFeatureLevel);
		FMaterialShaders Shaders;
		if (Material && Material->TryGetShaders(ShaderTypes, nullptr, Shaders))
		{
			return Material;
		}

		MaterialRenderProxy = MaterialRenderProxy->GetFallback(SceneFeatureLevel);
	}

	return nullptr;
}

/** @return the scene-tint blend mode for this batch's material (Modulate/Additive), or None if it does not need the scene. */
static ESlateSceneTintMode GetSlateSceneTintBlendMode(const FSlateRenderBatch& RenderBatch, ERHIFeatureLevel::Type SceneFeatureLevel, bool& bOutTintIsCoverage)
{
	bOutTintIsCoverage = false;

	const FMaterial* Material = GetSlateRenderBatchMaterial(RenderBatch, SceneFeatureLevel);
	if (Material == nullptr)
	{
		return ESlateSceneTintMode::None;
	}

	switch (Material->GetBlendMode())
	{
	case BLEND_Modulate: return ESlateSceneTintMode::Modulate;
	case BLEND_Additive: return ESlateSceneTintMode::Additive;
	// A holdout scales the scene by 1 - alpha, which the tint captures as a Modulate factor.
	case BLEND_AlphaHoldout:
		bOutTintIsCoverage = true;
		return ESlateSceneTintMode::Modulate;
	default:             return ESlateSceneTintMode::None;
	}
}

/** Computes the screen-space bounding rect of a render batch's geometry (from the final vertex buffer), clamped to ClampRect. */
static FIntRect ComputeRenderBatchScreenRect(const FSlateRenderBatch& RenderBatch, ERHIFeatureLevel::Type SceneFeatureLevel, const FSlateVertexArray& FinalVertices, const FIntRect& ClampRect)
{
	// VertexOffset indexes the final (post-fill) vertex buffer - not RenderBatch.SourceVertices, whose offset was
	// overwritten during buffer fill. The final positions are already in draw space, so no DynamicOffset is applied.
	// ElementsOffset is not applied either: scene-tint batches only exist where a scene viewport texture is provided,
	// which is the main-window path with a zero offset. A caller with a non-zero offset would need it applied here and
	// throughout the tint pass chain (tint viewport, write-back clipping).
	const int32 VertexBegin = RenderBatch.VertexOffset;
	const int32 VertexEnd = VertexBegin + RenderBatch.NumVertices;

	// Instance data and material screen-position overrides move the geometry in the vertex shader, so only the whole
	// view bounds it.
	const bool bInstanced = RenderBatch.InstanceCount > 0 && RenderBatch.InstanceData != nullptr;
	const FMaterial* Material = GetSlateRenderBatchMaterial(RenderBatch, SceneFeatureLevel);
	const bool bMaterialMovesVertices = Material != nullptr && Material->HasVertexPositionOffsetConnected();
	if (bInstanced || bMaterialMovesVertices || RenderBatch.NumVertices == 0 || VertexBegin < 0 || VertexEnd > FinalVertices.Num())
	{
		return ClampRect;
	}

	FVector2f Min(TNumericLimits<float>::Max(), TNumericLimits<float>::Max());
	FVector2f Max(TNumericLimits<float>::Lowest(), TNumericLimits<float>::Lowest());

	for (int32 VertexIndex = VertexBegin; VertexIndex < VertexEnd; ++VertexIndex)
	{
		const FVector2f Position = FinalVertices[VertexIndex].Position;
		Min.X = FMath::Min(Min.X, Position.X);
		Min.Y = FMath::Min(Min.Y, Position.Y);
		Max.X = FMath::Max(Max.X, Position.X);
		Max.Y = FMath::Max(Max.Y, Position.Y);
	}

	FIntRect Rect(FMath::FloorToInt(Min.X), FMath::FloorToInt(Min.Y), FMath::CeilToInt(Max.X), FMath::CeilToInt(Max.Y));
	Rect.Clip(ClampRect);
	return Rect;
}

class FSlateDrawShaderBindings : public FMeshDrawSingleShaderBindings
{
	FSlateDrawShaderBindings(const TShaderRef<FShader>& InShader, const FMeshDrawShaderBindingsLayout& InLayout, uint8* InData)
		: FMeshDrawSingleShaderBindings(InLayout, InData)
		, Shader(InShader)
	{}

public:
	static FSlateDrawShaderBindings* Create(FRDGBuilder& GraphBuilder, const TShaderRef<FShader>& Shader)
	{
		const FMeshDrawShaderBindingsLayout Layout(Shader);
		const uint32 DataSize = Layout.GetDataSizeBytes();
		uint8* Data = (uint8*)GraphBuilder.Alloc(DataSize);
		FMemory::Memzero(Data, DataSize);
		return new (GraphBuilder.Alloc(sizeof(FSlateDrawShaderBindings))) FSlateDrawShaderBindings(Shader, Layout, Data);
	}

	void SetOnCommandList(FRHICommandList& RHICmdList) const
	{
		FRHIBatchedShaderParameters& BatchedParameters = RHICmdList.GetScratchShaderParameters();
		FReadOnlyMeshDrawSingleShaderBindings::SetShaderBindings(BatchedParameters, FReadOnlyMeshDrawSingleShaderBindings(*this));
		RHICmdList.SetBatchedShaderParameters(Shader.GetGraphicsShader(), BatchedParameters);
	}

	TShaderRef<FShader> Shader;
};

struct FSlateRenderBatchOp
{
	FSlateRenderBatchOp* Next;
	const FSlateRenderBatch* RenderBatch;
	const FSlateClippingOp* ClippingStateOp;
	FSlateDrawShaderBindings* VertexBindings;
	FSlateDrawShaderBindings* PixelBindings;
	FRHIBuffer* InstanceBuffer;
	FRHIBlendState* BlendState;
	ESlateShaderResource::Type ShaderResourceType;
#if WITH_SLATE_DRAW_EVENTS
	const FString* MaterialName;
#endif
};

//////////////////////////////////////////////////////////////////////////

struct FSlateRenderBatchCreateInputs
{
	FGlobalShaderMap* ShaderMap;
	FSlateSceneViewAllocator* SceneViewAllocator;
	TConstArrayView<FTextureLODGroup> TextureLODGroups;
	float DisplayGamma;
	float DisplayContrast;
	float EngineGamma;
	// Window-space origin of the render target the ops draw into.
	FIntPoint TargetOrigin = FIntPoint::ZeroValue;
	// The target is composited over a scene by its alpha, so a batch that overwrites it needs opaque alpha to overwrite that scene.
	bool bOverwriteNeedsOpaqueAlpha = false;
#if WITH_SLATE_VISUALIZERS
	FLinearColor BatchColor;
#endif
};

struct FSlateRenderBatchDrawState
{
	const FSlateClippingOp* LastClippingOp = nullptr;
	const FSlateSceneItemOp* LastSceneItem = nullptr;
	FGraphicsPipelineStateInitializer GraphicsPSOInit;
	uint8 StencilRef = 0;
};

FSlateRenderBatchOp* CreateSlateRenderBatchOp(
	FRDGBuilder& GraphBuilder,
	const FSlateRenderBatchCreateInputs& Inputs,
	const FSlateRenderBatch* RenderBatch,
	const FSlateClippingOp* ClippingStateOp,
	FSlateSceneItemOp* SceneItem)
{
	const FSlateShaderResource* ShaderResource   = RenderBatch->ShaderResource;
	const ESlateBatchDrawFlag DrawFlags          = RenderBatch->DrawFlags;
	const ESlateDrawEffect DrawEffects           = RenderBatch->DrawEffects;
	const ESlateShader ShaderType                = RenderBatch->ShaderType;
	const FShaderParams& ShaderParams            = RenderBatch->ShaderParams;

	check(ShaderResource == nullptr || !ShaderResource->Debug_IsDestroyed());
	const ESlateShaderResource::Type ResourceType = ShaderResource ? ShaderResource->GetType() : ESlateShaderResource::Invalid;

	const bool bUseInstancing = RenderBatch->InstanceCount > 0 && RenderBatch->InstanceData != nullptr;

	const float FinalGamma = EnumHasAnyFlags(DrawFlags, ESlateBatchDrawFlag::ReverseGamma) ? (1.0f / Inputs.EngineGamma) : EnumHasAnyFlags(DrawFlags, ESlateBatchDrawFlag::NoGamma) ? 1.0f : Inputs.DisplayGamma;
	const float FinalContrast = EnumHasAnyFlags(DrawFlags, ESlateBatchDrawFlag::NoGamma) ? 1 : Inputs.DisplayContrast;

	FRHIBlendState* BlendState = nullptr;
	FSlateDrawShaderBindings* PixelBindings = nullptr;
	FSlateDrawShaderBindings* VertexBindings = nullptr;

#if WITH_SLATE_DRAW_EVENTS
	const FString* MaterialName = nullptr;
#endif

	if (ResourceType == ESlateShaderResource::Material)
	{
		// Skip material render batches when the engine is not available.
		if (!GEngine)
		{
			return nullptr;
		}

		FSlateMaterialResource* MaterialShaderResource = (FSlateMaterialResource*)ShaderResource;
		MaterialShaderResource->CheckForStaleResources();

		const FMaterialRenderProxy* MaterialRenderProxy = MaterialShaderResource->GetRenderProxy();

		if (!MaterialRenderProxy)
		{
			return nullptr;
		}

		const FSlateSceneView* SceneView = Inputs.SceneViewAllocator->BeginAllocateSceneView(GraphBuilder, RenderBatch->SceneIndex);
		const ERHIFeatureLevel::Type SceneFeatureLevel = SceneView->FeatureLevel;
		const EShaderPlatform SceneShaderPlatform = GetFeatureLevelShaderPlatform(SceneFeatureLevel);
		const FSceneInterface* Scene = SceneView->Scene;

		TShaderRef<FSlateMaterialShaderVS> VertexShader;
		TShaderRef<FSlateMaterialShaderPS> PixelShader;

		FMaterialShaderTypes ShaderTypesToGet;
		if (!ChooseMaterialShaderTypes(ShaderType, SceneShaderPlatform, bUseInstancing, ShaderTypesToGet))
		{
			checkf(false, TEXT("Unsupported Slate shader type for use with materials"));
			return nullptr;
		}
		const FMaterial* EffectiveMaterial = nullptr;

		while (MaterialRenderProxy)
		{
			const FMaterial* Material = MaterialRenderProxy->UpdateUniformExpressionCacheIfNeeded(GraphBuilder.RHICmdList, SceneFeatureLevel);
			FMaterialShaders Shaders;
			if (Material && Material->TryGetShaders(ShaderTypesToGet, nullptr, Shaders))
			{
				EffectiveMaterial = Material;
				Shaders.TryGetVertexShader(VertexShader);
				Shaders.TryGetPixelShader(PixelShader);
				break;
			}

			MaterialRenderProxy = MaterialRenderProxy->GetFallback(SceneFeatureLevel);
		}

		if (!VertexShader.IsValid() || !PixelShader.IsValid())
		{
			return nullptr;
		}

		// An item's own view is only seen by shaders that read the view (screen-space nodes, time); setting one up costs more than the batch's other bindings
		bool bUseItemView = false;
		if (SceneItem)
		{
			bUseItemView = VertexShader->GetUniformBufferParameter<FViewUniformShaderParameters>().IsBound()
				|| PixelShader->GetUniformBufferParameter<FViewUniformShaderParameters>().IsBound();
			if (bUseItemView && !SceneItem->MaterialViews[SceneFeatureLevel])
			{
				SceneItem->MaterialViews[SceneFeatureLevel] = Inputs.SceneViewAllocator->CreateSceneItemViewUniformBuffer(SceneFeatureLevel, SceneItem->MaterialViewRect, SceneItem->Projection);
			}
		}
		const TUniformBufferRef<FViewUniformShaderParameters>& ViewUniformBuffer = SceneItem && bUseItemView
			? SceneItem->MaterialViews[SceneFeatureLevel]
			: Inputs.SceneViewAllocator->GetViewUniformBuffer(SceneView);

#if WITH_SLATE_DRAW_EVENTS
		MaterialName = &MaterialRenderProxy->GetMaterialName();
#endif

		VertexBindings = FSlateDrawShaderBindings::Create(GraphBuilder, VertexShader);
		VertexShader->SetMaterialShaderParameters(*VertexBindings, Scene, ViewUniformBuffer, MaterialRenderProxy, EffectiveMaterial);

		const bool bDrawDisabled = EnumHasAllFlags(RenderBatch->DrawEffects, ESlateDrawEffect::DisabledEffect);

		PixelBindings = FSlateDrawShaderBindings::Create(GraphBuilder, PixelShader);
		PixelShader->SetMaterialShaderParameters(*PixelBindings, Scene, ViewUniformBuffer, MaterialRenderProxy, EffectiveMaterial, ShaderParams, FVector2f(Inputs.TargetOrigin));
		PixelShader->SetDrawFlags(*PixelBindings, ShaderType, bDrawDisabled);

		auto* MaskResource = static_cast<TSlateTexture<FTextureRHIRef>*>(MaterialShaderResource->GetTextureMaskResource());

		const bool bOpaqueAlpha = Inputs.bOverwriteNeedsOpaqueAlpha && !MaskResource && IsOpaqueOrMaskedBlendMode(*EffectiveMaterial);
		PixelShader->SetDisplayGammaAndContrast(*PixelBindings, FinalGamma, FinalContrast, bOpaqueAlpha);

		if (MaskResource)
		{
			PixelShader->SetAdditionalTexture(*PixelBindings, MaskResource->GetTypedResource(), TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI());
		}
		else
		{
			PixelShader->SetAdditionalTexture(*PixelBindings, GBlackTexture->TextureRHI, TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI());
		}

		BlendState = GetMaterialBlendState(MaskResource, EffectiveMaterial);
	}
	else
	{
		check(!bUseInstancing);

		TShaderRef<FSlateElementPS> PixelShader;

#if WITH_SLATE_VISUALIZERS
		TShaderRef<FSlateDebugBatchingPS> BatchingPixelShader;
		if (CVarShowSlateBatching.GetValueOnRenderThread() != 0)
		{
			BatchingPixelShader = TShaderMapRef<FSlateDebugBatchingPS>(Inputs.ShaderMap);
			PixelShader = BatchingPixelShader;
		}
		else
#endif
		{
			bool bIsVirtualTexture = false;

			// check if texture is using BC4 compression and set shader to render grayscale
			// @todo Oodle : it seems strange to special-case only BC4/TC_Alpha here ; prefer calling ShouldUseGreyScaleEditorVisualization()
			bool bUseTextureGrayscale = false;

			if (ShaderResource != nullptr && ResourceType == ESlateShaderResource::TextureObject)
			{
				FSlateBaseUTextureResource* TextureObjectResource = const_cast<FSlateBaseUTextureResource*>(static_cast<const FSlateBaseUTextureResource*>(ShaderResource));

				if (UTexture* TextureObj = TextureObjectResource->GetTextureObject())
				{
					bIsVirtualTexture = TextureObj->IsCurrentlyVirtualTextured();

					if (TextureObj->CompressionSettings == TC_Alpha)
					{
						bUseTextureGrayscale = true;
					}
				}
			}

			PixelShader = GetTexturePixelShader(Inputs.ShaderMap, ShaderType, DrawEffects, bUseTextureGrayscale, bIsVirtualTexture);
		}

#if WITH_SLATE_VISUALIZERS
		if (BatchingPixelShader.IsValid())
		{
			BlendState = TStaticBlendState<CW_RGBA, BO_Add, BF_SourceAlpha, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI();
		}
		else if (CVarShowSlateOverdraw.GetValueOnRenderThread() != 0)
		{
			BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha>::GetRHI();
		}
		else
#endif
		{
			BlendState =
				EnumHasAllFlags(DrawFlags, ESlateBatchDrawFlag::NoBlending)
				? TStaticBlendState<>::GetRHI()
				: (EnumHasAllFlags(DrawFlags, ESlateBatchDrawFlag::PreMultipliedAlpha)
					? TStaticBlendState<CW_RGBA, BO_Add, BF_One, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI()
					: TStaticBlendState<CW_RGBA, BO_Add, BF_SourceAlpha, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI())
				;
		}

		FRHISamplerState* SamplerState = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		FRHITexture* TextureRHI = GWhiteTexture->TextureRHI;
		bool bIsVirtualTexture = false;
		FTextureResource* TextureResource = nullptr;

		if (ShaderResource)
		{
			ETextureSamplerFilter Filter = ETextureSamplerFilter::Bilinear;

			if (ResourceType == ESlateShaderResource::TextureObject)
			{
				FSlateBaseUTextureResource* TextureObjectResource = (FSlateBaseUTextureResource*)ShaderResource;
				if (UTexture* TextureObj = TextureObjectResource->GetTextureObject())
				{
					TextureObjectResource->CheckForStaleResources();

					TextureRHI = TextureObjectResource->AccessRHIResource();

					// This can upset some RHIs, so use transparent black texture until it's valid.
					// these can be temporarily invalid when recreating them / invalidating their streaming
					// state.
					if (TextureRHI == nullptr)
					{
						// We use transparent black here, because it's about to become valid - probably, and flashing white
						// wouldn't be ideal.
						TextureRHI = GTransparentBlackTexture->TextureRHI;
					}

					TextureResource = TextureObj->GetResource();

					Filter = GetSamplerFilter(Inputs.TextureLODGroups, TextureObj);
					bIsVirtualTexture = TextureObj->IsCurrentlyVirtualTextured();
				}
			}
			else
			{
				FRHITexture* NativeTextureRHI = ((TSlateTexture<FTextureRHIRef>*)ShaderResource)->GetTypedResource();
				// Atlas textures that have no content are never initialized but null textures are invalid on many platforms.
				TextureRHI = NativeTextureRHI ? NativeTextureRHI : (FRHITexture*)GWhiteTexture->TextureRHI;
			}

			SamplerState = GetSamplerState(DrawFlags, Filter);
		}

		PixelBindings = FSlateDrawShaderBindings::Create(GraphBuilder, PixelShader);

#if WITH_SLATE_VISUALIZERS
		if (BatchingPixelShader.IsValid())
		{
			BatchingPixelShader->SetBatchColor(*PixelBindings, Inputs.BatchColor);
		}
#endif

		if (bIsVirtualTexture && TextureResource != nullptr)
		{
			PixelShader->SetVirtualTextureParameters(*PixelBindings, static_cast<FVirtualTexture2DResource*>(TextureResource));
		}
		else
		{
			PixelShader->SetTexture(*PixelBindings, TextureRHI, SamplerState);
		}

		PixelShader->SetShaderParams(*PixelBindings, ShaderParams);
		// Holdouts need transparent alpha to expose the scene. Scene viewports draw into the scene, not the UI texture,
		// so they keep their own alpha.
		const bool bOpaqueAlpha = Inputs.bOverwriteNeedsOpaqueAlpha
			&& EnumHasAllFlags(DrawFlags, ESlateBatchDrawFlag::NoBlending)
			&& !EnumHasAnyFlags(DrawFlags, ESlateBatchDrawFlag::ViewportHoldout | ESlateBatchDrawFlag::SceneViewport);
		const ESlateElementAlphaMode AlphaMode = bOpaqueAlpha
			? ESlateElementAlphaMode::Opaque
			: EnumHasAllFlags(DrawEffects, ESlateDrawEffect::InvertAlpha) ? ESlateElementAlphaMode::Invert : ESlateElementAlphaMode::Keep;
		PixelShader->SetDisplayGammaAndAlphaModeAndContrast(*PixelBindings, FinalGamma, AlphaMode, FinalContrast);
	}

	FSlateRenderBatchOp* RenderBatchOp = GraphBuilder.AllocPOD<FSlateRenderBatchOp>();
	RenderBatchOp->RenderBatch        = RenderBatch;
	RenderBatchOp->ClippingStateOp    = ClippingStateOp;
	RenderBatchOp->ShaderResourceType = ResourceType;
	RenderBatchOp->VertexBindings     = VertexBindings;
	RenderBatchOp->PixelBindings      = PixelBindings;
	RenderBatchOp->InstanceBuffer     = bUseInstancing ? RenderBatch->InstanceData->GetRHI() : nullptr;
	RenderBatchOp->BlendState         = BlendState;
	RenderBatchOp->Next               = nullptr;
#if WITH_SLATE_DRAW_EVENTS
	RenderBatchOp->MaterialName       = MaterialName;
#endif
	return RenderBatchOp;
}

struct FSlateRenderBatchDrawInputs
{
	FGlobalShaderMap* ShaderMap;
	FSlateElementsBuffers ElementsBuffers;
	FIntRect ElementsViewRect;
	bool bWireframe;
	bool bAllowSkipDrawWhileShadersLoad;
};

// True when the shader can be created without waiting on I/O. Otherwise starts (or joins) the async read of its code,
// so the caller can skip the draw this frame instead of blocking on the read in GetVertexShader/GetPixelShader.
static bool IsShaderReadyOrPreload(const TShaderRef<FShader>& Shader)
{
	FShaderMapResource& Resource = Shader.GetResourceChecked();
	const int32 ShaderIndex = Shader->GetResourceIndex();
	// An orphaned resource lost its library; leave it to GetShader's existing error handling.
	if (Resource.HasShader(ShaderIndex) || Resource.IsOrphaned())
	{
		return true;
	}

	// Refused while GShaderWorkGate has RefuseOptional set (until EndShaderWorkMove): skip the draw, as PreloadShader would be refused too and GetShader would block on the read.
	const UE::ShaderLibrary::FShaderWorkAdmissionScope AdmissionScope(UE::ShaderLibrary::EShaderWorkAdmission::Optional);
	if (!AdmissionScope.IsAdmitted())
	{
		return false;
	}

	FGraphEventArray PreloadEvents;
	Resource.PreloadShader(ShaderIndex, PreloadEvents);
	for (const FGraphEventRef& PreloadEvent : PreloadEvents)
	{
		if (!PreloadEvent->IsComplete())
		{
			// Not required: raises the pending read to max priority and returns null instead of waiting on it.
			return Resource.GetShader(ShaderIndex, false) != nullptr;
		}
	}
	return true;
}

void DrawSlateRenderBatch(
	FRHICommandList& RHICmdList,
	FSlateRenderBatchDrawState& State,
	const FSlateRenderBatchDrawInputs& Inputs,
	const FSlateRenderBatchOp& RenderBatchOp)
{
	const FSlateClippingOp* ClippingStateOp = RenderBatchOp.ClippingStateOp;
	const FSlateRenderBatch& RenderBatch    = *RenderBatchOp.RenderBatch;

	const FSlateSceneItemOp* SceneItem = ClippingStateOp ? ClippingStateOp->SceneItem : nullptr;
	if (SceneItem && SceneItem != State.LastSceneItem)
	{
		// The pipeline state set below rebinds static uniform buffers
		RHICmdList.SetStaticUniformBuffer(FSlateViewUniformParameters::FTypeInfo::GetStructMetadata()->GetLayout().StaticSlot, SceneItem->SlateView);
	}
	State.LastSceneItem = SceneItem;

	if (State.LastClippingOp != ClippingStateOp)
	{
		GetSlateClippingPipelineState(ClippingStateOp, State.GraphicsPSOInit.DepthStencilState, State.StencilRef);
		SetSlateClipping(RHICmdList, ClippingStateOp, Inputs.ElementsViewRect);
		State.LastClippingOp = ClippingStateOp;
	}

	FRHIBuffer* ElementsVertexBuffer = Inputs.ElementsBuffers.VertexBuffer->GetRHI();
	FRHIBuffer* ElementsIndexBuffer  = Inputs.ElementsBuffers.IndexBuffer->GetRHI();

	State.GraphicsPSOInit.BlendState = RenderBatchOp.BlendState;

	if (EnumHasAllFlags(RenderBatch.DrawFlags, ESlateBatchDrawFlag::Wireframe))
	{
		State.GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Wireframe>::GetRHI();
	}
	else
	{
		State.GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Solid>::GetRHI();
	}

	check(RenderBatch.NumIndices > 0);
	const uint32 PrimitiveCount = RenderBatch.DrawPrimitiveType == ESlateDrawPrimitive::LineList ? RenderBatch.NumIndices / 2 : RenderBatch.NumIndices / 3;

	State.GraphicsPSOInit.StatePrecachePSOHash = 0;
	if (RenderBatchOp.ShaderResourceType == ESlateShaderResource::Material)
	{
		SLATE_DRAW_EVENTF(RHICmdList, MaterialBatch, TEXT("Slate Material: %s"), *RenderBatchOp.MaterialName);

		const bool bSkipDrawWhileNotReady = UPSOPrecacheSettingsManager::GetSettings().bSkipSlateMaterialDrawOnPSOStillCompiling && GetPSOPrecacheProxyCreationStrategy() != EPSOPrecacheProxyCreationStrategy::AlwaysCreate;
		if (bSkipDrawWhileNotReady && Inputs.bAllowSkipDrawWhileShadersLoad)
		{
			// Query both so both reads start in the same frame.
			const bool bVertexShaderReady = IsShaderReadyOrPreload(RenderBatchOp.VertexBindings->Shader);
			const bool bPixelShaderReady = IsShaderReadyOrPreload(RenderBatchOp.PixelBindings->Shader);
			if (!bVertexShaderReady || !bPixelShaderReady)
			{
				return;
			}
		}

		State.GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = RenderBatchOp.InstanceBuffer ? GSlateInstancedVertexDeclaration.VertexDeclarationRHI : GSlateVertexDeclaration.VertexDeclarationRHI;
		const bool bIsRequired = CVarSlateMaterialRequireShaders.GetValueOnRenderThread(); // Pixel and Vert shaders are required to render Slate UI.
		State.GraphicsPSOInit.BoundShaderState.VertexShaderRHI = RenderBatchOp.VertexBindings->Shader.GetVertexShader(bIsRequired);
		State.GraphicsPSOInit.BoundShaderState.PixelShaderRHI  = RenderBatchOp.PixelBindings->Shader.GetPixelShader(bIsRequired);
		State.GraphicsPSOInit.PrimitiveType = GetRHIPrimitiveType(RenderBatch.DrawPrimitiveType);
		
		if (!State.GraphicsPSOInit.BoundShaderState.VertexShaderRHI || !State.GraphicsPSOInit.BoundShaderState.PixelShaderRHI)
		{
			static bool bLoggedOnce = false;
			UE_CLOGF(!bLoggedOnce, LogSlate, Error, "Unable to create shaders to render a Slate material");
			bLoggedOnce = true;
			return;
		}

		if (bSkipDrawWhileNotReady)
		{
			if (!UPSOPrecacheSettingsManager::GetSettings().bSlateMaterials)
			{
				if (!PrecachePSO(State.GraphicsPSOInit, EPSOPrecachePriority::Critical))
				{
					return;
				}
			}
			// Material PSOs are only precached in PSO mode. In shader preload mode this would hash the PSO and look it up for every batch without ever skipping.
			else if (GetPSOPrecacheMode() == EPSOPrecacheMode::PSO)
			{
				// Early out draw when slate material PSO is still compiling from material precache - only need to boost here because already requested
				// (can be consolidated with above PrecachePSO but then boost to Critical can get lost)
				State.GraphicsPSOInit.StatePrecachePSOHash = RHIComputeStatePrecachePSOHash(State.GraphicsPSOInit);
				FGraphEventRef CompletionEvent;
				FPSOPrecacheRequestID PSOPrecacheRequestID;
				EPSOPrecacheResult PSOPrecacheResult = PipelineStateCache::CheckPipelineStateInCache(State.GraphicsPSOInit, CompletionEvent, PSOPrecacheRequestID);
				if (PSOPrecacheResult == EPSOPrecacheResult::Active)
				{
					PipelineStateCache::BoostPrecachePriority(EPSOPrecachePriority::Critical, PSOPrecacheRequestID);
					return;
				}
			}
		}

#if PSO_PRECACHING_VALIDATE
		if (PSOCollectorStats::IsFullPrecachingValidationEnabled() && UPSOPrecacheSettingsManager::GetSettings().bSlateMaterials)
		{
			static const int32 MaterialPSOCollectorIndex = FPSOCollectorCreateManager::GetIndex(GetFeatureLevelShadingPath(GMaxRHIFeatureLevel), SlateMaterialPSOCollectorName);
			// Material Render Proxy is not cached in the state, but could be done for better debugging if needed
			PSOCollectorStats::CheckFullPipelineStateInCache(State.GraphicsPSOInit, EPSOPrecacheResult::Unknown, (const FMaterial*)nullptr, nullptr, nullptr, MaterialPSOCollectorIndex);
		}
#endif // PSO_PRECACHING_VALIDATE

		SetGraphicsPipelineState(RHICmdList, State.GraphicsPSOInit, State.StencilRef);

		RenderBatchOp.VertexBindings->SetOnCommandList(RHICmdList);
		RenderBatchOp.PixelBindings->SetOnCommandList(RHICmdList);

		RHICmdList.SetStreamSource(0, ElementsVertexBuffer, RenderBatch.VertexOffset * sizeof(FSlateVertex));

		if (RenderBatchOp.InstanceBuffer)
		{
			RHICmdList.SetStreamSource(1, RenderBatchOp.InstanceBuffer, RenderBatch.InstanceOffset * sizeof(FSlateInstanceBufferData::ElementType));
			RHICmdList.DrawIndexedPrimitive(ElementsIndexBuffer, 0, 0, RenderBatch.NumVertices, RenderBatch.IndexOffset, PrimitiveCount, RenderBatch.InstanceCount);
		}
		else
		{
			RHICmdList.SetStreamSource(1, nullptr, 0);
			RHICmdList.DrawIndexedPrimitive(ElementsIndexBuffer, 0, 0, RenderBatch.NumVertices, RenderBatch.IndexOffset, PrimitiveCount, 1);
		}
	}
	else
	{
		if (EnumHasAllFlags(RenderBatch.DrawFlags, ESlateBatchDrawFlag::Wireframe) || Inputs.bWireframe)
		{
			State.GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Wireframe>::GetRHI();

			if (Inputs.bWireframe)
			{
				State.GraphicsPSOInit.BlendState = TStaticBlendState<>::GetRHI();
			}
		}
		else
		{
			State.GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Solid>::GetRHI();
		}

		TShaderMapRef<FSlateElementVS> GlobalVertexShader(Inputs.ShaderMap);

		State.GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GSlateVertexDeclaration.VertexDeclarationRHI;
		State.GraphicsPSOInit.BoundShaderState.VertexShaderRHI = GlobalVertexShader.GetVertexShader();
		State.GraphicsPSOInit.BoundShaderState.PixelShaderRHI = RenderBatchOp.PixelBindings->Shader.GetPixelShader();
		State.GraphicsPSOInit.PrimitiveType = GetRHIPrimitiveType(RenderBatch.DrawPrimitiveType);

#if PSO_PRECACHING_VALIDATE
		if (PSOCollectorStats::IsFullPrecachingValidationEnabled() && UPSOPrecacheSettingsManager::GetSettings().GlobalShaderMode > 0)
		{			
			static const int32 GlobalPSOCollectorIndex = FGlobalPSOCollectorManager::GetIndex(SlateGlobalPSOCollectorName);
			PSOCollectorStats::CheckGlobalGraphicsPipelineStateInCache(State.GraphicsPSOInit, GlobalPSOCollectorIndex);
		}
#endif // PSO_PRECACHING_VALIDATE

		SetGraphicsPipelineState(RHICmdList, State.GraphicsPSOInit, State.StencilRef);

		RenderBatchOp.PixelBindings->SetOnCommandList(RHICmdList);

		RHICmdList.SetStreamSource(0, ElementsVertexBuffer, RenderBatch.VertexOffset * sizeof(FSlateVertex));
		RHICmdList.DrawIndexedPrimitive(ElementsIndexBuffer, 0, 0, RenderBatch.NumVertices, RenderBatch.IndexOffset, PrimitiveCount, RenderBatch.InstanceCount);
	}
}

BEGIN_SHADER_PARAMETER_STRUCT(FSlateRenderBatchParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FSceneTextureExtractsParameters, SceneTextures)
	RDG_BUFFER_ACCESS(ElementsVertexBuffer, ERHIAccess::VertexOrIndexBuffer)
	RDG_BUFFER_ACCESS(ElementsIndexBuffer, ERHIAccess::VertexOrIndexBuffer)
	SHADER_PARAMETER_STRUCT_REF(FSlateViewUniformParameters, SlateView)
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

void AddSlateDrawElementsPass(
	FRDGBuilder& GraphBuilder,
	const FSlateRHIRenderingPolicy& RenderingPolicy,
	const FSlateDrawElementsPassInputs& Inputs,
	TConstArrayView<FSlateRenderBatch> RenderBatches,
	int32 FirstBatchIndex,
    TInterval<int32> LayerRange)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AddSlateDrawElements);
	
	const FIntPoint ElementsTextureExtent = Inputs.ElementsTexture->Desc.Extent;
	const FScreenPassTexture ElementsTexture(Inputs.ElementsTexture);

	const float EngineGamma  = GEngine ? GEngine->GetDisplayGamma() : 2.2f;
	// SlateElementPixelShader.usf applies gamma as 2.2 / DisplayGamma; 2.2 makes the adjustment neutral.
	const float SDRDisplayGamma = Inputs.bElementsTextureIsHDRComposite ? 2.2f : EngineGamma;
	const float DisplayGamma = Inputs.bAllowGammaCorrection && !Inputs.bElementsTextureIsHDRDisplay ? SDRDisplayGamma : 1.0f;

	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);

	FSlateRHIResourceManager& ResourceManager = RenderingPolicy.GetResourceManagerRHI();

	const FSlateSceneViewAllocateInputs SceneViewAllocateInputs =
	{
		  .TextureExtent        = ElementsTextureExtent
		, .ViewRect             = Inputs.MaterialViewRect.Width() > 0 && Inputs.MaterialViewRect.Height() > 0 ? Inputs.MaterialViewRect : Inputs.SceneViewRect
		, .ViewProjectionMatrix = Inputs.ElementsMatrix
		, .CursorPosition       = Inputs.CursorPosition
		, .Time                 = Inputs.Time
		, .ViewportScaleUI      = Inputs.ViewportScaleUI
	};

	FSlateSceneViewAllocator* SceneViewAllocator = FSlateSceneViewAllocator::Create(GraphBuilder, ResourceManager, SceneViewAllocateInputs);

	TArray<FSlateSceneItemOp*, FRDGArrayAllocator> SceneItemOps;
	SceneItemOps.Reserve(Inputs.SceneItems.Num());
	for (const UE::SlateRHI::FSceneDrawItem& Item : Inputs.SceneItems)
	{
		FSlateSceneItemOp* Op = GraphBuilder.AllocObject<FSlateSceneItemOp>();
		Op->Projection = Item.ElementsMatrix;
		Op->ScissorRect = Item.ScissorRect;
		Op->MaterialViewRect = Item.MaterialViewRect;
		FSlateViewUniformParameters UniformParameters;
		UniformParameters.ViewProjection = Item.ElementsMatrix;
		Op->SlateView = TUniformBufferRef<FSlateViewUniformParameters>::CreateUniformBufferImmediate(UniformParameters, UniformBuffer_SingleFrame);
		SceneItemOps.Add(Op);
	}
	int32 SceneItemIndex = 0;

#if WITH_SLATE_VISUALIZERS
	FRandomStream BatchColors(1337);
#endif

	FSlateRenderBatchCreateInputs RenderBatchCreateInputs
	{
		  .ShaderMap             = ShaderMap
		, .SceneViewAllocator    = SceneViewAllocator
		, .TextureLODGroups      = GetTextureLODGroups()
		, .DisplayGamma          = DisplayGamma
		, .DisplayContrast       = GSlateContrast
		, .EngineGamma           = EngineGamma
		, .bOverwriteNeedsOpaqueAlpha = Inputs.bElementsTextureIsSDRComposite || Inputs.bElementsTextureIsHDRComposite
#if WITH_SLATE_VISUALIZERS
		, .BatchColor            = FLinearColor(BatchColors.GetUnitVector())
#endif
	};

	// Draw inputs are passed into RDG lambdas and need to be allocated by RDG.
	FSlateRenderBatchDrawInputs* RenderBatchDrawInputs = GraphBuilder.AllocPOD<FSlateRenderBatchDrawInputs>();

	*RenderBatchDrawInputs =
	{
		  .ShaderMap             = ShaderMap
		, .ElementsBuffers       = Inputs.ElementsBuffers
		, .ElementsViewRect      = ElementsTexture.ViewRect
		, .bWireframe            = Inputs.bWireframe
		, .bAllowSkipDrawWhileShadersLoad = Inputs.bAllowSkipDrawWhileShadersLoad
	};

	ERenderTargetLoadAction ElementsLoadAction = Inputs.ElementsLoadAction;

	const auto ConsumeLoadAction = [] (ERenderTargetLoadAction& InOutLoadAction)
	{
		ERenderTargetLoadAction LoadAction = InOutLoadAction;
		InOutLoadAction = ERenderTargetLoadAction::ELoad;
		return LoadAction;
	};

	TUniformBufferRef<FSlateViewUniformParameters> SlateViewUniformBuffer;

	FSlateRenderBatchParameters* NoneStencilActionPassParameters = GraphBuilder.AllocParameters<FSlateRenderBatchParameters>();
	NoneStencilActionPassParameters->SceneTextures = GetSceneTextureExtracts().GetShaderParameters();
	NoneStencilActionPassParameters->ElementsVertexBuffer = Inputs.ElementsBuffers.VertexBuffer;
	NoneStencilActionPassParameters->ElementsIndexBuffer  = Inputs.ElementsBuffers.IndexBuffer;
	NoneStencilActionPassParameters->RenderTargets[0] = FRenderTargetBinding(Inputs.ElementsTexture, ERenderTargetLoadAction::ELoad);

	{
		FSlateViewUniformParameters UniformParameters;
		UniformParameters.ViewProjection = Inputs.ElementsMatrix;
		NoneStencilActionPassParameters->SlateView = TUniformBufferRef<FSlateViewUniformParameters>::CreateUniformBufferImmediate(UniformParameters, UniformBuffer_SingleFrame);
	}

	const bool bAnyMaterialBatch = Algo::AnyOf(RenderBatches, [](const FSlateRenderBatch& RenderBatch)
	{
		const FSlateShaderResource* ShaderResource = RenderBatch.GetShaderResource();
		return ShaderResource && ShaderResource->GetType() == ESlateShaderResource::Material;
	});
	if (bAnyMaterialBatch)
	{
		FSceneUniformBuffer SceneUniforms;
		NoneStencilActionPassParameters->Scene = SceneUniforms.GetBuffer(GraphBuilder);
	}

	FSlateRenderBatchParameters* ClearStencilActionPassParameters = nullptr;
	FSlateRenderBatchParameters* WriteStencilActionPassParameters = nullptr;

	if (Inputs.StencilTexture)
	{
		WriteStencilActionPassParameters = GraphBuilder.AllocParameters<FSlateRenderBatchParameters>(NoneStencilActionPassParameters);
		WriteStencilActionPassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(Inputs.StencilTexture, ERenderTargetLoadAction::ENoAction, ERenderTargetLoadAction::ELoad, FExclusiveDepthStencil::DepthNop_StencilWrite);

		ClearStencilActionPassParameters = GraphBuilder.AllocParameters<FSlateRenderBatchParameters>(WriteStencilActionPassParameters);
		ClearStencilActionPassParameters->RenderTargets.DepthStencil.SetStencilLoadAction(ERenderTargetLoadAction::EClear);
	}

	FSlateRenderBatchParameters* LastPassParameters  = NoneStencilActionPassParameters;
	const FSlateClippingState*   LastClippingState   = nullptr;
	const FSlateClippingOp*      LastClippingOp      = nullptr;
	const FSlateSceneItemOp*     LastClippingSceneItem = nullptr;

	FSlateClippingCreateContext ClippingCreateContext;

	FSlateRenderBatchOp* RenderBatchHeadOp = nullptr;
	FSlateRenderBatchOp* RenderBatchTailOp = nullptr;
	int32 NumRenderBatchOps = 0;

	const auto FlushDrawElementsPass = [&]
	{
		if (!NumRenderBatchOps)
		{
			return;
		}

		// Keep the cached parameters load-only so later flushes preserve previously drawn UI.
		FSlateRenderBatchParameters* PassParameters = LastPassParameters;
		if (ERenderTargetLoadAction LoadAction = ConsumeLoadAction(ElementsLoadAction); LoadAction != ERenderTargetLoadAction::ELoad)
		{
			PassParameters = GraphBuilder.AllocParameters<FSlateRenderBatchParameters>(LastPassParameters);
			PassParameters->RenderTargets[0].SetLoadAction(LoadAction);
		}

		FRDGPass* Pass = GraphBuilder.AddPass(RDG_EVENT_NAME("ElementBatch"), PassParameters, ERDGPassFlags::Raster, [Inputs = RenderBatchDrawInputs, RenderBatchHeadOp] (FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			RHICmdList.SetViewport(Inputs->ElementsViewRect.Min.X, Inputs->ElementsViewRect.Min.Y, 0.0f, Inputs->ElementsViewRect.Max.X, Inputs->ElementsViewRect.Max.Y, 1.0f);
			RHICmdList.SetScissorRect(false, 0, 0, 0, 0);

			FSlateRenderBatchDrawState DrawState;
			RHICmdList.ApplyCachedRenderTargets(DrawState.GraphicsPSOInit);
			DrawState.GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();

			const FSlateRenderBatchOp* RenderBatchOp = RenderBatchHeadOp;
			
			for (; RenderBatchOp != nullptr; RenderBatchOp = RenderBatchOp->Next)
			{
				DrawSlateRenderBatch(RHICmdList, DrawState, *Inputs, *RenderBatchOp);
			}
		});

		GraphBuilder.SetPassWorkload(Pass, NumRenderBatchOps);
		RenderBatchHeadOp = RenderBatchTailOp = nullptr;
		NumRenderBatchOps = 0;
	};

	// Flush before an overlapping UI draw; each tint must read only the UI beneath it.
	struct FPendingSceneTint
	{
		const FSlateRenderBatch* RenderBatch = nullptr;
		FSlateSceneTintRegion Region;
	};
	TArray<FPendingSceneTint, TInlineAllocator<8>> PendingSceneTints;
	// Bounds the per-run overlap checks, which are quadratic in run length.
	constexpr int32 MaxSceneTintRunLength = 16;
	ESlateSceneTintMode PendingSceneTintMode = ESlateSceneTintMode::None;
	bool bPendingSceneTintIsCoverage = false;
	FIntRect PendingSceneTintUnionRect;
	const FDepthStencilBinding* PendingSceneTintStencilBinding = nullptr;

	const auto IntersectsPendingSceneTint = [&PendingSceneTints](const FIntRect& Rect)
	{
		for (const FPendingSceneTint& Pending : PendingSceneTints)
		{
			if (Rect.Intersect(Pending.Region.Rect))
			{
				return true;
			}
		}
		return false;
	};

	// Overlaps require a shared clip and gamma-space Additive blending.
	// Other modes need per-tint conversion or peak clamping.
	const bool bGammaBlendSpace = Inputs.bElementsTextureIsSDRComposite || GetSlateHDRUICompositeBlend() == 0;
	const auto CanJoinPendingSceneTints = [&PendingSceneTints, bGammaBlendSpace](const FIntRect& Rect, const FSlateClippingOp* ClippingOp, ESlateSceneTintMode Mode)
	{
		const bool bAccumulatesExactly = bGammaBlendSpace && Mode == ESlateSceneTintMode::Additive;
		for (const FPendingSceneTint& Pending : PendingSceneTints)
		{
			if (Rect.Intersect(Pending.Region.Rect) && (!bAccumulatesExactly || Pending.Region.ClippingOp != ClippingOp))
			{
				return false;
			}
		}
		return true;
	};

	const auto FlushSceneTintRun = [&GraphBuilder, &Inputs, &ElementsTexture, &FlushDrawElementsPass, &ConsumeLoadAction, &ElementsLoadAction, &RenderBatchHeadOp, &LastPassParameters, &PendingSceneTints, &PendingSceneTintMode, &bPendingSceneTintIsCoverage, &PendingSceneTintUnionRect, &PendingSceneTintStencilBinding, &RenderBatchCreateInputs, RenderBatchDrawInputs, NoneStencilActionPassParameters, &LastClippingState, &LastClippingOp, &LastClippingSceneItem]
	{
		if (PendingSceneTints.IsEmpty())
		{
			return;
		}

		const FIntRect UnionRect = PendingSceneTintUnionRect;
		const ESlateSceneTintMode SceneTintMode = PendingSceneTintMode;
		const FDepthStencilBinding* StencilBinding = PendingSceneTintStencilBinding;
		const FVector2f UnionOffset(-(float)UnionRect.Min.X, -(float)UnionRect.Min.Y);

		// Tints that overlap within a run share a clip, which the write-back applies to their combined value.
		FSlateRenderBatchOp* TintHeadOp = nullptr;
		FSlateRenderBatchOp* TintTailOp = nullptr;
		// An SDR scene also captures what each blend does to alpha, which the write-back applies to the scene alpha.
		FRHIBlendState* TintBlendState = SceneTintMode != ESlateSceneTintMode::Additive
			? TStaticBlendState<CW_RGB, BO_Add, BF_Zero, BF_SourceColor>::GetRHI()
			: Inputs.bElementsTextureIsSDRComposite
				? TStaticBlendState<CW_RGBA, BO_Add, BF_One, BF_One, BO_Add, BF_One, BF_One>::GetRHI()
				: TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One>::GetRHI();

		TArray<FSlateSceneTintRegion, TInlineAllocator<8>> Regions;

		// The tint texture starts at UnionRect.Min; materials must still see window-space screen positions.
		FSlateRenderBatchCreateInputs TintCreateInputs = RenderBatchCreateInputs;
		TintCreateInputs.TargetOrigin = UnionRect.Min;

		for (const FPendingSceneTint& Pending : PendingSceneTints)
		{
			const FIntRect& Rect = Pending.Region.Rect;
			const FSlateRect RegionRect((float)Rect.Min.X, (float)Rect.Min.Y, (float)Rect.Max.X, (float)Rect.Max.Y);
			const FSlateClippingOp* TintClippingOp = FSlateClippingOp::Scissor(GraphBuilder, UnionOffset, RegionRect);
			if (FSlateRenderBatchOp* TintOp = CreateSlateRenderBatchOp(GraphBuilder, TintCreateInputs, Pending.RenderBatch, TintClippingOp, /*SceneItem*/ nullptr))
			{
				// The material that was resolved for the draw keeps its own holdout blend, which captures 1 - alpha.
				if (TintOp->BlendState != TStaticBlendState<CW_RGBA, BO_Add, BF_Zero, BF_InverseSourceAlpha, BO_Add, BF_Zero, BF_InverseSourceAlpha>::GetRHI())
				{
					TintOp->BlendState = TintBlendState;
				}
				if (!TintTailOp)
				{
					TintHeadOp = TintTailOp = TintOp;
				}
				else
				{
					TintTailOp->Next = TintOp;
					TintTailOp = TintOp;
				}
				Regions.Add(Pending.Region);
			}
		}

		PendingSceneTints.Reset();
		PendingSceneTintMode = ESlateSceneTintMode::None;
		PendingSceneTintStencilBinding = nullptr;

		if (!TintHeadOp)
		{
			return;
		}

		// Reuse the element pass's last stencil mask when preserved; rebuilding it can admit pixels outside the clip.
		const FSlateClippingOp* ElementsStencilOp = nullptr;
		for (const FSlateRenderBatchOp* ElementOp = RenderBatchHeadOp; ElementOp != nullptr; ElementOp = ElementOp->Next)
		{
			if (ElementOp->ClippingStateOp && ElementOp->ClippingStateOp->Method == EClippingMethod::Stencil)
			{
				ElementsStencilOp = ElementOp->ClippingStateOp;
			}
		}
		const FRDGTexture* ElementsStencilTexture = LastPassParameters->RenderTargets.DepthStencil.GetTexture();
		const bool bStencilPreserved = ElementsStencilOp != nullptr
			&& StencilBinding != nullptr
			&& StencilBinding->GetTexture() == ElementsStencilTexture
			&& StencilBinding->GetStencilLoadAction() == ERenderTargetLoadAction::ELoad;

		// The UI drawn so far must be committed to the elements texture (or it cleared) before the compose reads it.
		FlushDrawElementsPass();
		if (ConsumeLoadAction(ElementsLoadAction) == ERenderTargetLoadAction::EClear)
		{
			AddClearRenderTargetPass(GraphBuilder, Inputs.ElementsTexture);
		}

		FSlateSceneTintComposeInputs ComposeInputs;
		ComposeInputs.SceneTexture = Inputs.SceneViewportTexture;
		ComposeInputs.ElementsTexture = Inputs.ElementsTexture;
		ComposeInputs.Regions = Regions;
		ComposeInputs.UnionRect = UnionRect;
		ComposeInputs.HDRPaperWhiteInNits = Inputs.HDRPaperWhiteInNits;
		ComposeInputs.HDRMaximumLuminanceInNits = Inputs.HDRMaximumLuminanceInNits;
		ComposeInputs.bSceneIsSDR = Inputs.bElementsTextureIsSDRComposite;
		FRDGTexture* ComposeTexture = AddSlateSceneTintComposePass(GraphBuilder, ComposeInputs);

		// Identity fills under each region preserve uncovered pixels; nothing outside a region is read. Float storage
		// preserves additive values above 1. An SDR scene keeps the range a direct blend into it has: its own float format, or 8 bits per channel.
		const FLinearColor TintIdentity = SceneTintMode != ESlateSceneTintMode::Additive
			? FLinearColor::White
			: Inputs.bElementsTextureIsSDRComposite ? FLinearColor::Transparent : FLinearColor::Black;
		const EPixelFormat SceneFormat = Inputs.SceneViewportTexture->Desc.Format;
		const EPixelFormat TintFormat = !Inputs.bElementsTextureIsSDRComposite
			? PF_FloatR11G11B10
			: IsFloatFormat(SceneFormat) ? SceneFormat : PF_B8G8R8A8;
		FRDGTexture* TintTexture = GraphBuilder.CreateTexture(
			FRDGTextureDesc::Create2D(UnionRect.Size(), TintFormat, FClearValueBinding::None, GetSlateTransientRenderTargetFlags()),
			TEXT("SlateSceneTint"));

		FSlateRenderBatchParameters* MaterialPassParameters = GraphBuilder.AllocParameters<FSlateRenderBatchParameters>(NoneStencilActionPassParameters);
		MaterialPassParameters->RenderTargets[0] = FRenderTargetBinding(TintTexture, ERenderTargetLoadAction::ENoAction);

		GraphBuilder.AddPass(RDG_EVENT_NAME("SlateSceneTintMaterial"), MaterialPassParameters, ERDGPassFlags::Raster,
			[DrawInputs = RenderBatchDrawInputs, TintHeadOp, Regions, TintIdentity, UnionMin = UnionRect.Min, ViewRect = ElementsTexture.ViewRect](FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			// Offset the full-window viewport so window space lands at the tint texture's origin; the projection itself
			// is unchanged. Each op then sets its own (pre-shifted) scissor.
			RHICmdList.SetViewport(
				(float)(ViewRect.Min.X - UnionMin.X), (float)(ViewRect.Min.Y - UnionMin.Y), 0.0f,
				(float)(ViewRect.Max.X - UnionMin.X), (float)(ViewRect.Max.Y - UnionMin.Y), 1.0f);

			for (const FSlateSceneTintRegion& Region : Regions)
			{
				RHICmdList.SetScissorRect(true, Region.Rect.Min.X - UnionMin.X, Region.Rect.Min.Y - UnionMin.Y, Region.Rect.Max.X - UnionMin.X, Region.Rect.Max.Y - UnionMin.Y);
				DrawClearQuad(RHICmdList, TintIdentity);
			}

			FSlateRenderBatchDrawState DrawState;
			RHICmdList.ApplyCachedRenderTargets(DrawState.GraphicsPSOInit);
			DrawState.GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();

			for (const FSlateRenderBatchOp* TintOp = TintHeadOp; TintOp != nullptr; TintOp = TintOp->Next)
			{
				DrawSlateRenderBatch(RHICmdList, DrawState, *DrawInputs, *TintOp);
			}
		});

		FSlateSceneTintWriteBackInputs WriteBackInputs;
		WriteBackInputs.IntermediateTexture = ComposeTexture;
		WriteBackInputs.TintTexture = TintTexture;
		WriteBackInputs.OutputTexture = Inputs.SceneViewportTexture;
		WriteBackInputs.ElementsTexture = Inputs.ElementsTexture;
		WriteBackInputs.BlendMode = SceneTintMode;
		WriteBackInputs.bTintIsCoverage = bPendingSceneTintIsCoverage;
		WriteBackInputs.HDRPaperWhiteInNits = Inputs.HDRPaperWhiteInNits;
		WriteBackInputs.HDRMaximumLuminanceInNits = Inputs.HDRMaximumLuminanceInNits;
		WriteBackInputs.bSceneIsSDR = Inputs.bElementsTextureIsSDRComposite;
		WriteBackInputs.Regions = Regions;
		WriteBackInputs.UnionRect = UnionRect;
		WriteBackInputs.ClippingStencilBinding = StencilBinding;
		WriteBackInputs.PreservedStencilOp = bStencilPreserved ? ElementsStencilOp : nullptr;
		WriteBackInputs.ClippingElementsViewRect = RenderBatchDrawInputs->ElementsViewRect;
		AddSlateSceneTintWriteBackPass(GraphBuilder, WriteBackInputs);

		// Inserted passes invalidate the cached clipping state.
		LastClippingState = nullptr;
		LastClippingOp = nullptr;
		LastClippingSceneItem = nullptr;
	};

	int32 NextRenderBatchIndex = FirstBatchIndex;

	while (NextRenderBatchIndex != INDEX_NONE)
	{
		const int32 RenderBatchIndex = NextRenderBatchIndex;
		const FSlateRenderBatch& NextRenderBatch = RenderBatches[NextRenderBatchIndex];
		int32 NextRenderBatchLayer = NextRenderBatch.GetLayer();

		while (SceneItemIndex + 1 < SceneItemOps.Num() && RenderBatchIndex >= Inputs.SceneItems[SceneItemIndex].BatchEnd)
		{
			++SceneItemIndex;
		}
		FSlateSceneItemOp* SceneItem = SceneItemOps.IsEmpty() ? nullptr : SceneItemOps[SceneItemIndex];

		NextRenderBatchIndex = NextRenderBatch.NextBatchIndex;

		// An item clipped out of its target draws nothing, and a texture can turn virtual after its widget was routed to a scene draw.
		// What a batch's resources report can change on the game thread meanwhile, so each batch is judged once, here.
		if (SceneItem && (SceneItem->ScissorRect.Width() <= 0 || SceneItem->ScissorRect.Height() <= 0 || !UE::SlateRHI::CanSceneDrawBatch(NextRenderBatch)))
		{
			continue;
		}

		if(NextRenderBatchLayer < LayerRange.Min || (NextRenderBatchLayer >= LayerRange.Max && LayerRange.Max != std::numeric_limits<int32_t>::max()))
		{
			continue;
		}

		// The hole-punch quad under an HDR-composited viewport only erases UI drawn beneath the viewport; if nothing
		// has been drawn to the still-to-be-cleared elements texture yet, it is a fullscreen no-op. Skipping it also
		// keeps the render target write mask clean on platforms that use it to skip untouched pixels.
		if (EnumHasAnyFlags(NextRenderBatch.DrawFlags, ESlateBatchDrawFlag::ViewportHoldout)
			&& NumRenderBatchOps == 0
			&& ElementsLoadAction == ERenderTargetLoadAction::EClear)
		{
			continue;
		}

		FSlateRenderBatchParameters* NextPassParameters  = LastPassParameters;
		const FSlateClippingState*   NextClippingState   = NextRenderBatch.ClippingState;
		const FSlateClippingOp*      NextClippingOp      = LastClippingOp;

		// Each item projects its clip zones with its own matrix
		if (NextClippingState != LastClippingState || SceneItem != LastClippingSceneItem)
		{
			NextClippingOp = CreateSlateClipping(GraphBuilder, Inputs.ElementsOffset, NextClippingState, ClippingCreateContext, SceneItem);
			LastClippingSceneItem = SceneItem;

			switch (ClippingCreateContext.StencilAction)
			{
			case ESlateClippingStencilAction::Clear:
				NextPassParameters = ClearStencilActionPassParameters;
				break;

			case ESlateClippingStencilAction::Write:
				NextPassParameters = WriteStencilActionPassParameters;
				break;

			case ESlateClippingStencilAction::None:
				NextPassParameters = NoneStencilActionPassParameters;
				break;
			}

			LastClippingState = NextClippingState;
			LastClippingOp = NextClippingOp;
		}

		ESlateRenderBatchType NextRenderBatchType = GetSlateRenderBatchType(NextRenderBatch);

		// Modulate and Additive materials blend against their render target. In SDR/HDR composite modes the UI is drawn into a
		// separate SDR texture, so a direct draw would blend against the (near-empty) UI instead of the scene. Route
		// those through the same composite / hole-punch path the background blur uses.
		ESlateSceneTintMode SceneTintMode = ESlateSceneTintMode::None;
		bool bSceneTintIsCoverage = false;
		if (NextRenderBatchType == ESlateRenderBatchType::Primitive
			&& Inputs.SceneViewportTexture
			&& Inputs.SceneViewportTexture != Inputs.ElementsTexture)
		{
			SceneTintMode = GetSlateSceneTintBlendMode(NextRenderBatch, SceneViewAllocator->GetFeatureLevel(NextRenderBatch.SceneIndex), bSceneTintIsCoverage);
			if (SceneTintMode != ESlateSceneTintMode::None)
			{
				NextRenderBatchType = ESlateRenderBatchType::SceneTintComposite;
			}
		}

		// Drawn into the scene at its place in the batch order, so blurs and tints beneath the viewport don't modify it.
		if (NextRenderBatchType == ESlateRenderBatchType::Primitive
			&& Inputs.bElementsTextureIsSDRComposite
			&& Inputs.SceneViewportTexture
			&& Inputs.SceneViewportTexture != Inputs.ElementsTexture
			&& EnumHasAnyFlags(NextRenderBatch.DrawFlags, ESlateBatchDrawFlag::SceneViewport))
		{
			NextRenderBatchType = ESlateRenderBatchType::SceneViewport;
		}

		// A stencil clear restarts the masking ids, so pending tints must apply their masks before it. Pending tints
		// also read the scene that a scene viewport overwrites.
		if (NextRenderBatchType == ESlateRenderBatchType::CustomDrawer || NextRenderBatchType == ESlateRenderBatchType::PostProcess || NextRenderBatchType == ESlateRenderBatchType::SceneViewport || NextPassParameters == ClearStencilActionPassParameters)
		{
			FlushSceneTintRun();
		}

		// Flush all primitive render batches when we encounter one that can't be added. Deferred scene tints add nothing
		// to the elements pass, so they only force a flush when the pass parameters change under it.
		if ((NextRenderBatchType != ESlateRenderBatchType::Primitive && NextRenderBatchType != ESlateRenderBatchType::SceneTintComposite) || NextPassParameters != LastPassParameters)
		{
			FlushDrawElementsPass();
		}

		LastPassParameters = NextPassParameters;

		switch (NextRenderBatchType)
		{
		case ESlateRenderBatchType::CustomDrawer:
		{
			// Clear the color texture if we haven't done it yet.
			if (ConsumeLoadAction(ElementsLoadAction) == ERenderTargetLoadAction::EClear)
			{
				AddClearRenderTargetPass(GraphBuilder, Inputs.ElementsTexture);
			}

			ICustomSlateElement::FDrawPassInputs DrawInputs;
			DrawInputs.ElementsMatrix = Inputs.ElementsMatrix;
			DrawInputs.ElementsOffset = Inputs.ElementsOffset;
			DrawInputs.OutputTexture = ElementsTexture.Texture;
			DrawInputs.SceneViewportTexture = Inputs.SceneViewportTexture;
			DrawInputs.SceneViewRect = Inputs.SceneViewRect;
			DrawInputs.HDRDisplayColorGamut = Inputs.HDRDisplayColorGamut;
			DrawInputs.HDRPaperWhiteInNits = Inputs.HDRPaperWhiteInNits;
			DrawInputs.HDRMaximumLuminanceInNits = Inputs.HDRMaximumLuminanceInNits;
			DrawInputs.DisplayGamma = DisplayGamma;
			DrawInputs.UsedSlatePostBuffers = Inputs.UsedSlatePostBuffers;
			DrawInputs.bOutputIsHDRDisplay = Inputs.bElementsTextureIsHDRDisplay;
			DrawInputs.bSceneViewportIsSDR = Inputs.bElementsTextureIsSDRComposite;
			DrawInputs.bWireFrame = Inputs.bWireframe;

			NextRenderBatch.CustomDrawer->Draw_RenderThread(GraphBuilder, DrawInputs);

			// Reset cached clipping state since custom draws mutate render state.
			LastClippingState = nullptr;
			LastClippingOp = nullptr;
			LastClippingSceneItem = nullptr;
			break;
		}
		case ESlateRenderBatchType::PostProcess:
		{
			const FShaderParams& ShaderParams = NextRenderBatch.ShaderParams;

			FSlatePostProcessBlurPassInputs BlurInputs;

			if (Inputs.SceneViewportTexture && Inputs.SceneViewportTexture != Inputs.ElementsTexture)
			{
				// Blur uses the scene viewport texture output as blur input and composites UI separately.
				BlurInputs.InputTexture = Inputs.SceneViewportTexture;
				BlurInputs.bSceneIsSDR = Inputs.bElementsTextureIsSDRComposite;

				// An SDR scene applies the blur's shape against the composite, so a blur ahead of any UI composites the cleared UI.
				if (Inputs.bElementsTextureIsSDRComposite && ConsumeLoadAction(ElementsLoadAction) == ERenderTargetLoadAction::EClear)
				{
					AddClearRenderTargetPass(GraphBuilder, Inputs.ElementsTexture);
				}

				if (HasBeenProduced(Inputs.ElementsTexture))
				{
					BlurInputs.SDRCompositeUITexture = Inputs.ElementsTexture;
				}
			}
			else
			{
				// UI elements and scene are already composited together.
				BlurInputs.InputTexture = Inputs.ElementsTexture;
				BlurInputs.OutputLoadAction = ConsumeLoadAction(ElementsLoadAction);
			}

			BlurInputs.InputRect = FIntRect(ShaderParams.PixelParams.X + Inputs.ElementsOffset.X, ShaderParams.PixelParams.Y + Inputs.ElementsOffset.Y, ShaderParams.PixelParams.Z + Inputs.ElementsOffset.X, ShaderParams.PixelParams.W + Inputs.ElementsOffset.Y);
			BlurInputs.OutputTexture = Inputs.SceneViewportTexture ? Inputs.SceneViewportTexture : Inputs.ElementsTexture;
			BlurInputs.OutputRect = BlurInputs.InputRect;
			BlurInputs.ClippingOp = NextClippingOp;
			BlurInputs.ClippingStencilBinding = &NextPassParameters->RenderTargets.DepthStencil;
			BlurInputs.ClippingElementsViewRect = RenderBatchDrawInputs->ElementsViewRect;
			BlurInputs.KernelSize = ShaderParams.PixelParams2.X;
			BlurInputs.Strength = ShaderParams.PixelParams2.Y;
			BlurInputs.DownsampleAmount = ShaderParams.PixelParams2.Z;
			BlurInputs.CornerRadius = ShaderParams.PixelParams3;
			BlurInputs.HDRPaperWhiteInNits = Inputs.HDRPaperWhiteInNits;
			BlurInputs.HDRMaximumLuminanceInNits = Inputs.HDRMaximumLuminanceInNits;

			AddSlatePostProcessBlurPass(GraphBuilder, BlurInputs);
			break;
		}
		case ESlateRenderBatchType::SceneTintComposite:
		{
			const FIntRect TintRect = Inputs.FinalVertices
				? ComputeRenderBatchScreenRect(NextRenderBatch, SceneViewAllocator->GetFeatureLevel(NextRenderBatch.SceneIndex), *Inputs.FinalVertices, ElementsTexture.ViewRect)
				: ElementsTexture.ViewRect;

			if (!PendingSceneTints.IsEmpty() && (PendingSceneTintMode != SceneTintMode || bPendingSceneTintIsCoverage != bSceneTintIsCoverage || !CanJoinPendingSceneTints(TintRect, NextClippingOp, SceneTintMode)))
			{
				FlushSceneTintRun();
			}

			if (TintRect.Width() > 0 && TintRect.Height() > 0)
			{
				if (PendingSceneTints.IsEmpty())
				{
					PendingSceneTintMode = SceneTintMode;
					bPendingSceneTintIsCoverage = bSceneTintIsCoverage;
					PendingSceneTintUnionRect = TintRect;
				}
				else
				{
					PendingSceneTintUnionRect.Union(TintRect);
				}

				FPendingSceneTint& Pending = PendingSceneTints.AddDefaulted_GetRef();
				Pending.RenderBatch = &NextRenderBatch;
				Pending.Region.Rect = TintRect;
				Pending.Region.ClippingOp = NextClippingOp;

				if (NextClippingOp && NextClippingOp->Method == EClippingMethod::Stencil && !PendingSceneTintStencilBinding)
				{
					PendingSceneTintStencilBinding = &NextPassParameters->RenderTargets.DepthStencil;
				}

				// A tint that clears the stencil runs alone, so the clear keeps its place in the draw order.
				if (CVarSlateSceneTintBatching.GetValueOnRenderThread() == 0 || NextPassParameters == ClearStencilActionPassParameters || PendingSceneTints.Num() >= MaxSceneTintRunLength)
				{
					FlushSceneTintRun();
				}
			}
			break;
		}
		case ESlateRenderBatchType::SceneViewport:
		{
			if (FSlateRenderBatchOp* RenderBatchOp = CreateSlateRenderBatchOp(GraphBuilder, RenderBatchCreateInputs, &NextRenderBatch, NextClippingOp, /*SceneItem*/ nullptr))
			{
				FSlateRenderBatchParameters* ScenePassParameters = GraphBuilder.AllocParameters<FSlateRenderBatchParameters>(NextPassParameters);
				ScenePassParameters->RenderTargets[0] = FRenderTargetBinding(Inputs.SceneViewportTexture, ERenderTargetLoadAction::ELoad);

				GraphBuilder.AddPass(RDG_EVENT_NAME("SceneViewport"), ScenePassParameters, ERDGPassFlags::Raster, [Inputs = RenderBatchDrawInputs, RenderBatchOp] (FRDGAsyncTask, FRHICommandList& RHICmdList)
				{
					RHICmdList.SetViewport(Inputs->ElementsViewRect.Min.X, Inputs->ElementsViewRect.Min.Y, 0.0f, Inputs->ElementsViewRect.Max.X, Inputs->ElementsViewRect.Max.Y, 1.0f);
					RHICmdList.SetScissorRect(false, 0, 0, 0, 0);

					FSlateRenderBatchDrawState DrawState;
					RHICmdList.ApplyCachedRenderTargets(DrawState.GraphicsPSOInit);
					DrawState.GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();

					DrawSlateRenderBatch(RHICmdList, DrawState, *Inputs, *RenderBatchOp);
				});

				// Inserted passes invalidate the cached clipping state.
				LastClippingState = nullptr;
				LastClippingOp = nullptr;
			}
			break;
		}
		case ESlateRenderBatchType::Primitive:
		{
			// An element that overlaps a pending scene tint must draw after it (the tint reads the UI beneath it), so the
			// run is flushed first. Without final vertex data the element's extent is unknown, so assume it overlaps.
			if (!PendingSceneTints.IsEmpty())
			{
				if (!Inputs.FinalVertices || IntersectsPendingSceneTint(ComputeRenderBatchScreenRect(NextRenderBatch, SceneViewAllocator->GetFeatureLevel(NextRenderBatch.SceneIndex), *Inputs.FinalVertices, ElementsTexture.ViewRect)))
				{
					FlushSceneTintRun();
				}
			}

			if (FSlateRenderBatchOp* RenderBatchOp = CreateSlateRenderBatchOp(GraphBuilder, RenderBatchCreateInputs, &NextRenderBatch, NextClippingOp, SceneItem))
			{
				if (!RenderBatchTailOp)
				{
					RenderBatchHeadOp = RenderBatchTailOp = RenderBatchOp;
				}
				else
				{
					RenderBatchTailOp->Next = RenderBatchOp;
					RenderBatchTailOp = RenderBatchOp;
				}
				NumRenderBatchOps++;

#if WITH_SLATE_VISUALIZERS
				// Batch Color was used, move to new random color for next batch.
				RenderBatchCreateInputs.BatchColor = FLinearColor(BatchColors.GetUnitVector());
#endif
			}

			break;
		}
		default: checkNoEntry();
		}
	}

	FlushSceneTintRun();

	if (NumRenderBatchOps > 0)
	{
		FlushDrawElementsPass();
	}

	// If no batches were rendered at all, then we might need to just clear the render target.
	if (ConsumeLoadAction(ElementsLoadAction) == ERenderTargetLoadAction::EClear)
	{
		AddClearRenderTargetPass(GraphBuilder, Inputs.ElementsTexture);
	}
	else
	{
		// Don't do color correction on iOS or Android, we don't have the GPU overhead for it.
#if !(PLATFORM_IOS || PLATFORM_ANDROID)
		if (Inputs.bAllowColorDeficiencyCorrection && GSlateColorDeficiencyType != EColorVisionDeficiency::NormalVision && GSlateColorDeficiencySeverity > 0)
		{
			FSlatePostProcessColorDeficiencyPassInputs ColorDeficiencyInputs;
			ColorDeficiencyInputs.InputTexture = ElementsTexture;
			ColorDeficiencyInputs.OutputTexture = ElementsTexture;

			AddSlatePostProcessColorDeficiencyPass(GraphBuilder, ColorDeficiencyInputs);
		}
#endif
	}
	
	INC_DWORD_STAT_BY(STAT_SlateScissorClips, ClippingCreateContext.NumScissors);
	INC_DWORD_STAT_BY(STAT_SlateStencilClips, ClippingCreateContext.NumStencils);
}

TConstArrayView<ESlateShader> GetSlateShaderTypesToPrecache(EShaderPlatform ShaderPlatform)
{
	static const ESlateShader StaticShaderTypes[] =
	{
		ESlateShader::Default,
		ESlateShader::Border,
		ESlateShader::GrayscaleFont,
		ESlateShader::Custom,
		ESlateShader::RoundedBox
	};

	static const ESlateShader HybridShaderTypes[] =
	{
		ESlateShader::Default,
		ESlateShader::Dynamic
	};

	static const ESlateShader DynamicShaderTypes[] =
	{
		ESlateShader::Dynamic
	};

	const int32 SlateMaterialShaderMode = GetSlateMaterialShaderMode(ShaderPlatform);
	switch (ESlateMaterialShaderMode(SlateMaterialShaderMode))
	{
	case ESlateMaterialShaderMode::Static:
		return TConstArrayView<ESlateShader>(StaticShaderTypes);
	case ESlateMaterialShaderMode::Hybrid:
		return TConstArrayView<ESlateShader>(HybridShaderTypes);
	case ESlateMaterialShaderMode::Dynamic:
		return TConstArrayView<ESlateShader>(DynamicShaderTypes);
	default:
		return TConstArrayView<ESlateShader>();
	}
}

static EPixelFormat GetDefaultBackBufferPixelFormat()
{
	static const auto CVarDefaultBackBufferPixelFormat = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.DefaultBackBufferPixelFormat"));
	return EDefaultBackBufferPixelFormat::Convert2PixelFormat(EDefaultBackBufferPixelFormat::FromInt(CVarDefaultBackBufferPixelFormat->GetValueOnGameThread()));
}

void AddSlatePSOInitializer(
	FRHIBlendState* BlendState, 
	bool bInstanced, 
	ESlateDrawPrimitive DrawPrimitiveType, 
	FRHIVertexShader* VertexShaderRHI, 
	FRHIPixelShader* PixelShaderRHI,
	const FSceneTexturesConfig& SceneTexturesConfig, 
	int32 PSOCollectorIndex, 
	const FMaterial* Material,
	TArray<FPSOPrecacheData>& PSOInitializers)
{
	check(VertexShaderRHI && PixelShaderRHI);

	auto AddPSOInitializer = [&](EPixelFormat RenderTargetFormat)
	{
		FGraphicsPipelineStateInitializer GraphicsPSOInit;	

		GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();
		GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Solid>::GetRHI();
		GraphicsPSOInit.BlendState = BlendState;

		GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = bInstanced ? GSlateInstancedVertexDeclaration.VertexDeclarationRHI : GSlateVertexDeclaration.VertexDeclarationRHI;
		GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShaderRHI;
		GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShaderRHI;
		GraphicsPSOInit.PrimitiveType = GetRHIPrimitiveType(DrawPrimitiveType);

		FGraphicsPipelineRenderTargetsInfo RenderTargetsInfo;
		AddRenderTargetInfo(RenderTargetFormat, ETextureCreateFlags::RenderTargetable, RenderTargetsInfo);
		RenderTargetsInfo.NumSamples = 1;

		GraphicsPSOInit.StatePrecachePSOHash = RHIComputeStatePrecachePSOHash(GraphicsPSOInit);		
		ApplyTargetsInfo(GraphicsPSOInit, RenderTargetsInfo);

		FPSOPrecacheData PSOPrecacheData;
		PSOPrecacheData.bRequired = true;
		PSOPrecacheData.Priority = EPSOPrecachePriority::High;
		PSOPrecacheData.Type = FPSOPrecacheData::EType::Graphics;
		PSOPrecacheData.GraphicsPSOInitializer = GraphicsPSOInit;
		PSOPrecacheData.InMemoryMode = UPSOPrecacheSettingsManager::GetSettings().bKeepSlatePSOsInMemoryForActiveMaterials ? EPSOPrecacheInMemoryMode::Cached : EPSOPrecacheInMemoryMode::Uncached;
		#if PSO_PRECACHING_VALIDATE
		PSOPrecacheData.ResourceName = Material ? Material->GetAssetName() : FString(TEXT(""));
		PSOPrecacheData.PSOCollectorIndex = PSOCollectorIndex;
		PSOPrecacheData.VertexFactoryType = nullptr;
		#endif // PSO_PRECACHING_VALIDATE

		PSOInitializers.Add(MoveTemp(PSOPrecacheData));
	};

	AddPSOInitializer(GetDefaultBackBufferPixelFormat());
	AddPSOInitializer(PF_B8G8R8A8); //< For render to texture
}

void SlateGlobalPSOCollector(const FSceneTexturesConfig& SceneTexturesConfig, int32 GlobalPSOCollectorIndex, TArray<FPSOPrecacheData>& PSOInitializers)
{
	EShaderPlatform ShaderPlatform = SceneTexturesConfig.ShaderPlatform;
	FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(ShaderPlatform);

	bool bRequired = false;

	// Collect all possible permutations of the FSlateElementPS (out of 5K possible permutations only 10 unique Pixel shaders are found)	
	TSet<FRHIPixelShader*> SlateElementPixelShaders;
	for (int32 ShaderTypeIndex = 0; ShaderTypeIndex <= (int32)ESlateShader::Dynamic; ++ShaderTypeIndex)
	{
		ESlateShader ShaderType = (ESlateShader) ShaderTypeIndex;
		for (int32 DrawEffectsIndex = 0; DrawEffectsIndex <= (int32)ESlateDrawEffect::ReverseGamma; ++DrawEffectsIndex)
		{
			ESlateDrawEffect DrawEffects = (ESlateDrawEffect) DrawEffectsIndex;
			for (int32 UseTextureGreyScaleIndex = 0; UseTextureGreyScaleIndex < 2; ++UseTextureGreyScaleIndex)
			{
				bool bUseTextureGrayscale = UseTextureGreyScaleIndex > 0;
				for (int32 IsVirtualTextureIndex = 0; IsVirtualTextureIndex < 2; ++IsVirtualTextureIndex)
				{
					bool bIsVirtualTexture = IsVirtualTextureIndex > 0;

					TShaderRef<FSlateElementPS> SlateElementPS = GetTexturePixelShader(GlobalShaderMap, ShaderType, DrawEffects, bUseTextureGrayscale, bIsVirtualTexture);
					FRHIPixelShader* RHIPixelShader = static_cast<FRHIPixelShader*>(SlateElementPS.GetRHIShaderBase(SF_Pixel, bRequired));
					if (RHIPixelShader)
					{
						SlateElementPixelShaders.Add(RHIPixelShader);
					}
				}
			}
		}
	}

	TArray<FBlendStateRHIRef> SlateElementBlendStates;
	SlateElementBlendStates.Add(TStaticBlendState<>::GetRHI());
	SlateElementBlendStates.Add(TStaticBlendState<CW_RGBA, BO_Add, BF_One, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI());
	SlateElementBlendStates.Add(TStaticBlendState<CW_RGBA, BO_Add, BF_SourceAlpha, BF_InverseSourceAlpha, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI());

	TShaderMapRef<FSlateElementVS> SlateElementVertexShader(GlobalShaderMap);
	FRHIVertexShader* RHIVertexShader = static_cast<FRHIVertexShader*>(SlateElementVertexShader.GetRHIShaderBase(SF_Vertex));

	for (FRHIPixelShader* SlateElementPixelShader : SlateElementPixelShaders)
	{
		for (FBlendStateRHIRef& BlendState : SlateElementBlendStates)
		{
			bool bInstanced = false;
			AddSlatePSOInitializer(BlendState, bInstanced, ESlateDrawPrimitive::TriangleList, RHIVertexShader, SlateElementPixelShader, SceneTexturesConfig, GlobalPSOCollectorIndex, nullptr, PSOInitializers);
			AddSlatePSOInitializer(BlendState, bInstanced, ESlateDrawPrimitive::LineList, RHIVertexShader, SlateElementPixelShader, SceneTexturesConfig, GlobalPSOCollectorIndex, nullptr, PSOInitializers);
		}
	}
}

FRegisterGlobalPSOCollectorFunction RegisterSlateGlobalPSOCollector(&SlateGlobalPSOCollector, SlateGlobalPSOCollectorName);

class FSlateMaterialPSOCollector : public IPSOCollector
{
	ERHIFeatureLevel::Type FeatureLevel;

public:
	FSlateMaterialPSOCollector(ERHIFeatureLevel::Type InFeatureLevel) : 
		IPSOCollector(FPSOCollectorCreateManager::GetIndex(GetFeatureLevelShadingPath(InFeatureLevel), SlateMaterialPSOCollectorName)),
		FeatureLevel(InFeatureLevel)
	{
	}

	virtual void CollectPSOInitializers(
		const FSceneTexturesConfig& SceneTexturesConfig,
		const FMaterial& Material,
		const FPSOPrecacheVertexFactoryData& VertexFactoryData,
		const FPSOPrecacheParams& PreCacheParams,
		TArray<FPSOPrecacheData>& PSOInitializers
	) override final;
};

void FSlateMaterialPSOCollector::CollectPSOInitializers(
	const FSceneTexturesConfig& SceneTexturesConfig,
	const FMaterial& Material,
	const FPSOPrecacheVertexFactoryData& VertexFactoryData,
	const FPSOPrecacheParams& PreCacheParams,
	TArray<FPSOPrecacheData>& PSOInitializers
)
{
	if (!Material.IsUIMaterial() || !UPSOPrecacheSettingsManager::GetSettings().bSlateMaterials)
	{
		return;
	}

	const EShaderPlatform ShaderPlatform = GetFeatureLevelShaderPlatform(FeatureLevel);

	const bool bRequired = false;
	for (ESlateShader ShaderType : GetSlateShaderTypesToPrecache(ShaderPlatform))
	{
		int32 UseInstancingCount = ShaderType == ESlateShader::Custom ? 2 : 1;
		for (int32 UseInstancingIndex = 0; UseInstancingIndex < UseInstancingCount; ++UseInstancingIndex)
		{
			bool bUseInstancing = UseInstancingIndex > 0;

			FMaterialShaderTypes ShaderTypesToGet;
			if (!ChooseMaterialShaderTypes(ShaderType, ShaderPlatform, bUseInstancing, ShaderTypesToGet))
			{
				continue;
			}

			FMaterialShaders Shaders;
			if (!Material.TryGetShaders(ShaderTypesToGet, nullptr, Shaders))
			{
				continue;
			}			
			
			TShaderRef<FSlateMaterialShaderVS> VertexShader;
			TShaderRef<FSlateMaterialShaderPS> PixelShader;
			Shaders.TryGetVertexShader(VertexShader);
			Shaders.TryGetPixelShader(PixelShader);
			if (!VertexShader.IsValid() || !PixelShader.IsValid())
			{
				continue;
			}

			FRHIVertexShader* RHIVertexShader = VertexShader.GetVertexShader(bRequired);
			FRHIPixelShader* RHIPixelShader = PixelShader.GetPixelShader(bRequired);
			if (RHIVertexShader == nullptr || RHIPixelShader == nullptr)
			{
				continue;
			}

			// Don't know if mask resource will be used or not (also precache with blend mode required when mask resource is set?)
			FSlateShaderResource* MaskResource = nullptr;
			FRHIBlendState* BlendState = GetMaterialBlendState(MaskResource, &Material);

			// Only precache TriangleList
			AddSlatePSOInitializer(BlendState, bUseInstancing, ESlateDrawPrimitive::TriangleList, RHIVertexShader, RHIPixelShader, SceneTexturesConfig, PSOCollectorIndex, &Material, PSOInitializers);
		}
	}
}

IPSOCollector* CreateSlateMaterialPSOCollector(ERHIFeatureLevel::Type FeatureLevel)
{
	return new FSlateMaterialPSOCollector(FeatureLevel);
}
FRegisterPSOCollectorCreateFunction RegisterSlateMaterialPSOCollector(&CreateSlateMaterialPSOCollector, EShadingPath::Deferred, SlateMaterialPSOCollectorName);
FRegisterPSOCollectorCreateFunction RegisterMobileSlateMaterialPSOCollector(&CreateSlateMaterialPSOCollector, EShadingPath::Mobile, SlateMaterialPSOCollectorName);
