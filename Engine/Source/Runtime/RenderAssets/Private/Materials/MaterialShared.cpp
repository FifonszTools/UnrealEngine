// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MaterialShared.cpp: Shared material implementation.
=============================================================================*/

#include "MaterialShared.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "MaterialCachedData.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/IMaterialHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialOnDemandShaders.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMapLayout.h"
#include "Materials/MaterialSharedInternal.h"
#include "Materials/MaterialTexturesSamplingCacheRefresh.h"
#include "MeshMaterialShaderType.h"
#include "Misc/ScopeRWLock.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "RHIStrings.h"
#include "RenderCore.h"
#include "RenderGraphBuilder.h"
#include "RenderTracing.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "Serialization/PropertyMetadata.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompilerCore.h"
#include "ShaderCompilerJobTypes.h"
#include "ShaderSerialization.h"
#include "Stats/StatsMisc.h"
#include "Stats/StatsTrace.h"
#include "SubstrateDefinitions.h"
#include "UObject/CoreObjectVersion.h"
#include "UObject/FrameworkObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "UObject/UObjectIterator.h"

#if WITH_EDITOR
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinarySerialization.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Templates/Atomic.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialShared)

#define LOCTEXT_NAMESPACE "MaterialShared"

namespace
{
struct FAllowCachingStaticParameterValues
{
#if WITH_EDITOR
	explicit FAllowCachingStaticParameterValues(FMaterial& InMaterial)
		: Material(InMaterial)
	{
		Material.BeginAllowCachingStaticParameterValues();
	}

	~FAllowCachingStaticParameterValues()
	{
		Material.EndAllowCachingStaticParameterValues();
	}

private:
	FMaterial& Material;
#else
	explicit FAllowCachingStaticParameterValues(FMaterial&) {}
#endif
};
}




static TAutoConsoleVariable<int32> CVarMaterialTranslatorDefaultProfile(
	TEXT("r.Material.Translator.DefaultProfile"),
	2,
	TEXT("Project-wide default material translator profile. Per-asset overrides take precedence.\n")
	TEXT(" 0: Standard - the material translator with its standard semantics\n")
	TEXT(" 1: Compatibility - like Standard, but reproduces the legacy translator's behavior where the two differ\n")
	TEXT(" 2: Legacy - translates with the legacy translator instead (default)"),
	ECVF_RenderThreadSafe | ECVF_ReadOnly | ECVF_GeneralShaderChange);

static TAutoConsoleVariable<bool> CVarMaterialTranslatorAllowLegacy(
	TEXT("r.Material.Translator.AllowLegacy"),
	true,
	TEXT("Whether materials can use the Legacy translator profile.\n")
	TEXT("When false, the profile is not offered in the editor, and loaded materials on it and a Legacy project default use Compatibility instead.\n")
	TEXT("Materials made in code can still use it, e.g. for tests."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly);

bool IsLegacyMaterialTranslatorAllowed()
{
	return CVarMaterialTranslatorAllowLegacy.GetValueOnAnyThread();
}

EMaterialTranslatorProfile GetDefaultMaterialTranslatorProfile()
{
	switch (CVarMaterialTranslatorDefaultProfile.GetValueOnAnyThread())
	{
		case 0:
			return EMaterialTranslatorProfile::Standard;
		case 1:
			return EMaterialTranslatorProfile::Compatibility;
		default:
			return IsLegacyMaterialTranslatorAllowed() ? EMaterialTranslatorProfile::Legacy : EMaterialTranslatorProfile::Compatibility;
	}
}

EMaterialTranslatorProfile UE::MaterialInterface::Private::ResolveTranslatorProfile(bool bOverridden, EMaterialTranslatorProfile Profile)
{
	return bOverridden ? Profile : GetDefaultMaterialTranslatorProfile();
}

bool IsHDRTexture(const UTexture* Texture)
{
	return Texture && Texture->IsHDRFormat();
}

static TAutoConsoleVariable<int32> CVarMaterialUseShaderCompilationParameters(
	TEXT("r.Material.UseShaderCompilationParameters"),
	1,
	TEXT("Controls whether the parameters used for determining which shaders to compile are based on translation output or conservative material data."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe);


IMPLEMENT_TYPE_LAYOUT(FUniformExpressionSet);

IMPLEMENT_TYPE_LAYOUT(FMaterialCompilationOutput);
IMPLEMENT_TYPE_LAYOUT(FMeshMaterialShaderMap);
IMPLEMENT_TYPE_LAYOUT(FMaterialProcessedSource);
IMPLEMENT_TYPE_LAYOUT(FMaterialShaderMapContent);
IMPLEMENT_TYPE_LAYOUT(FMaterialUniformParameterEvaluation);
IMPLEMENT_TYPE_LAYOUT(FMaterialUniformPreshaderHeader);
IMPLEMENT_TYPE_LAYOUT(FMaterialNumericParameterInfo);
IMPLEMENT_TYPE_LAYOUT(FMaterialTextureParameterInfo);
IMPLEMENT_TYPE_LAYOUT(FMaterialTextureCollectionParameterInfo);
IMPLEMENT_TYPE_LAYOUT(FMaterialExternalTextureParameterInfo);
IMPLEMENT_TYPE_LAYOUT(FMaterialVirtualTextureStack);
IMPLEMENT_TYPE_LAYOUT(FMaterialCacheTagStack);
IMPLEMENT_TYPE_LAYOUT(FMaterialCacheFieldStack);
IMPLEMENT_TYPE_LAYOUT(FCompactionMetaDataSegment);
IMPLEMENT_TYPE_LAYOUT(FCompactUniformExpressionSet);

static FAutoConsoleCommand GFlushMaterialUniforms(
	TEXT("r.FlushMaterialUniforms"),
	TEXT(""),
	FConsoleCommandDelegate::CreateStatic(
		[]()
{
	for (TObjectIterator<UMaterialInterface> It(/*AdditionalExclusionFlags = */RF_ClassDefaultObject, /*InInternalExclusionFlags = */EInternalObjectFlags::Garbage); It; ++It)
	{
		UMaterialInterface* Material = *It;
		FMaterialRenderProxy* MaterialProxy = Material->GetRenderProxy();
		if (MaterialProxy)
		{
			MaterialProxy->CacheUniformExpressions_GameThread(false);
		}
	}
})
);

// UE_DEPRECATED(5.7, "Please use AllowDitheredLODTransition with a EShaderPlatform argument")
bool AllowDitheredLODTransition(ERHIFeatureLevel::Type FeatureLevel)
{
	EShaderPlatform ShaderPlatform = GetFeatureLevelShaderPlatform(FeatureLevel);
	return AllowDitheredLODTransition(ShaderPlatform);
}

bool AllowDitheredLODTransition(EShaderPlatform ShaderPlatform)
{
	// On mobile support for 'Dithered LOD Transition' has to be explicitly enabled in projects settings
	if (IsMobilePlatform(ShaderPlatform) && !FReadOnlyCVARCache::MobileAllowDitheredLODTransition(ShaderPlatform))
	{
		return false;
	}
	return true;
}

FName MaterialQualityLevelNames[] = 
{
	FName("Low"),
	FName("High"),
	FName("Medium"),
	FName("Epic"),
	FName("Num")
};

static_assert(UE_ARRAY_COUNT(MaterialQualityLevelNames) == EMaterialQualityLevel::Num + 1, "Missing entry from material quality level names.");

void GetMaterialQualityLevelName(EMaterialQualityLevel::Type InQualityLevel, FString& OutName)
{
	check(InQualityLevel < UE_ARRAY_COUNT(MaterialQualityLevelNames));
	MaterialQualityLevelNames[(int32)InQualityLevel].ToString(OutName);
}

FName GetMaterialQualityLevelFName(EMaterialQualityLevel::Type InQualityLevel)
{
	check(InQualityLevel < UE_ARRAY_COUNT(MaterialQualityLevelNames));
	return MaterialQualityLevelNames[(int32)InQualityLevel];
}

#if WITH_EDITOR

/**
* What shader format should we explicitly cook for?
* @returns shader format name or NAME_None if the switch was not specified.
*
* @note: -CacheShaderFormat=
*/
FName GetCmdLineShaderFormatToCache()
{
	FString ShaderFormat;
	FParse::Value(FCommandLine::Get(), TEXT("-CacheShaderFormat="), ShaderFormat);
	return ShaderFormat.Len() ? FName(ShaderFormat) : NAME_None;
}

void GetCmdLineFilterShaderFormats(TArray<FName>& InOutShderFormats)
{
	// if we specified -CacheShaderFormat= on the cmd line we should only cook that format.
	static const FName CommandLineShaderFormat = GetCmdLineShaderFormatToCache();
	if (CommandLineShaderFormat != NAME_None)
	{
		// the format is only valid if it is a desired format for this platform.
		if (InOutShderFormats.Contains(CommandLineShaderFormat))
		{
			// only cache the format specified on the command line.
			InOutShderFormats.Reset(1);
			InOutShderFormats.Add(CommandLineShaderFormat);
		}
	}
}

int32 GetCmdLineMaterialQualityToCache()
{
	int32 MaterialQuality = INDEX_NONE;
	FParse::Value(FCommandLine::Get(), TEXT("-CacheMaterialQuality="), MaterialQuality);
	return MaterialQuality;
}
#endif


#if WITH_EDITOR
void CancelPendingMaterialCachesForEdit(const UObject& Object)
{
	UE::Materials::GetMaterialBuildHost().AsyncCache_CancelForEdit(Object);
}
#endif

void FMaterial::BuildShaderMapIdOverride(const FBuildShaderMapIdArgs& Args) const
{ 
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::BuildShaderMapIdOverride);
	FMaterialShaderMapId& OutId = *Args.OutId;
	if (bLoadedCookedShaderMapId)
	{
		if (GameThreadShaderMap && (IsInGameThread() || IsInAsyncLoadingThread()))
		{
			OutId = GameThreadShaderMap->GetShaderMapId();
		}
		else if (RenderingThreadShaderMap && IsInParallelRenderingThread())
		{
			OutId = RenderingThreadShaderMap->GetShaderMapId();
		}
		else
		{
			UE_LOGF(LogMaterial, Fatal, "Tried to access cooked shader map ID from unknown thread");
		}
	}
	else
	{
#if WITH_EDITOR
		OutId.LayoutParams.InitializeForPlatform(Args.TargetPlatform);

		TArray<FShaderType*> ShaderTypes;
		TArray<FVertexFactoryType*> VFTypes;
		TArray<const FShaderPipelineType*> ShaderPipelineTypes;

		if (EnumHasAnyFlags(Args.IncludeFlags, EMaterialKeyInclude::Globals))
		{
			GetDependentShaderAndVFTypes(OutId.LayoutParams, ShaderTypes, ShaderPipelineTypes, VFTypes);
		}

		OutId.BaseMaterialPathHash = FXxHash64::HashBuffer(*Args.BaseMaterialPath, Args.BaseMaterialPath.NumBytesWithoutNull()).Hash;
		OutId.Usage = GetShaderMapUsage();
		OutId.bUsingNewHLSLGenerator = IsUsingNewHLSLGenerator();
		OutId.PreferredShaderCodeFormat = FDataDrivenShaderPlatformInfo::GetPreferredShaderCodeFormat(Args.Platform);
		OutId.bSimplifiedRayTracingMaterial = IsRayTracingSimplifiedMaterialPlatform(Args.Platform);
		OutId.BaseMaterialId = GetMaterialId();
		OutId.QualityLevel = GetQualityLevel();
		OutId.FeatureLevel = GetFeatureLevel();
		OutId.SetShaderDependencies(ShaderTypes, ShaderPipelineTypes, VFTypes, Args.Platform);
		OutId.TextureReferencesHash = GetReferencedTexturesHash();
		OutId.ExpressionIncludesHash = GetExpressionIncludesHash();
		OutId.ExternalCodeReferencesHash = GetExternalCodeReferencesHash();

		OutId.SubstrateCompilationConfig = GetSubstrateCompilationConfig();

#else
		OutId.QualityLevel = GetQualityLevel();
		OutId.FeatureLevel = GetFeatureLevel();

		if (Args.TargetPlatform != nullptr)
		{
			UE_LOGF(LogMaterial, Error, "FMaterial::GetShaderMapId: TargetPlatform is not null, but a cooked executable cannot target platforms other than its own.");
		}
		OutId.LayoutParams.InitializeForCurrent();

		UE_LOGF(LogMaterial, Error, "Tried to access an uncooked shader map ID in a cooked application");
#endif
	}
}

#if WITH_EDITORONLY_DATA
// Deprecated 5.7
void FMaterial::GetStaticParameterSet(EShaderPlatform Platform, FStaticParameterSet& OutSet) const
{
	GetStaticParameterSet(OutSet);
}

void FMaterial::GetStaticParameterSet(FStaticParameterSet& OutSet) const
{
	// Clear the set in default implementation
	OutSet = FStaticParameterSet();
}
#endif // WITH_EDITORONLY_DATA

ERefractionMode FMaterial::GetRefractionMode() const 
{ 
	return RM_None;
}

const FMaterialCachedExpressionData& FMaterial::GetCachedExpressionData() const
{
	const UMaterialInterface* MaterialInterface = GetMaterialInterface();
	return MaterialInterface ? MaterialInterface->GetCachedExpressionData() : FMaterialCachedExpressionData::EmptyData;
}

bool FMaterial::IsRequiredComplete() const
{ 
	return IsDefaultMaterial() || IsSpecialEngineMaterial();
}


bool FMaterial::HasValidGameThreadShaderMap() const
{
	if(!GameThreadShaderMap || !GameThreadShaderMap->IsCompilationFinalized())
	{
		return false;
	}
	return true;
}

FName UE::Materials::GetSubsurfaceProfileParameterName()
{
	static const FName Name(TEXT("__SubsurfaceProfile"));
	return Name;
}

namespace UE::Materials::Private
{
	inline bool IsSubstrateEnabledForBlendMode()
	{
		static bool bSubstrateEnabled = Substrate::IsSubstrateEnabled();
		return bSubstrateEnabled;
	}
}

#define IsGenericBlendMode_Conversion0(Name, LegacyCondition) \
	bool Is##Name##BlendMode(EBlendMode BlendMode)									{ return LegacyCondition; } \
	bool Is##Name##BlendMode(const FMaterial& In)									{ return Is##Name##BlendMode(In.GetBlendMode()); } \
	bool Is##Name##BlendMode(const UMaterialInterface& In)							{ return Is##Name##BlendMode(In.GetBlendMode()); } \
	bool Is##Name##BlendMode(const FMaterialShaderParameters& In)					{ return Is##Name##BlendMode(In.BlendMode); }

#define IsGenericBlendMode_Conversion1(Name, LegacyCondition, SubstrateCondition) \
	bool Is##Name##BlendMode(EBlendMode BlendMode)									{ return UE::Materials::Private::IsSubstrateEnabledForBlendMode() ? (SubstrateCondition) : (LegacyCondition); } \
	bool Is##Name##BlendMode(const FMaterial& In)									{ return Is##Name##BlendMode(In.GetBlendMode()); } \
	bool Is##Name##BlendMode(const UMaterialInterface& In)							{ return Is##Name##BlendMode(In.GetBlendMode()); } \
	bool Is##Name##BlendMode(const FMaterialShaderParameters& In)					{ return Is##Name##BlendMode(In.BlendMode); }

IsGenericBlendMode_Conversion0(Opaque,			BlendMode == BLEND_Opaque)
IsGenericBlendMode_Conversion0(Masked,			BlendMode == BLEND_Masked)
IsGenericBlendMode_Conversion0(OpaqueOrMasked,	BlendMode == BLEND_Opaque || BlendMode == BLEND_Masked)
IsGenericBlendMode_Conversion0(Translucent,		BlendMode != BLEND_Opaque && BlendMode != BLEND_Masked)
IsGenericBlendMode_Conversion1(TranslucentOnly, BlendMode == BLEND_Translucent, BlendMode == BLEND_TranslucentColoredTransmittance || BlendMode == BLEND_TranslucentGreyTransmittance)
IsGenericBlendMode_Conversion0(AlphaHoldout,	BlendMode == BLEND_AlphaHoldout)
IsGenericBlendMode_Conversion1(Modulate,		BlendMode == BLEND_Modulate, BlendMode == BLEND_ColoredTransmittanceOnly)
IsGenericBlendMode_Conversion0(Additive,		BlendMode == BLEND_Additive)
IsGenericBlendMode_Conversion0(AlphaComposite,	BlendMode == BLEND_AlphaComposite)

#undef IsGenericBlendMode_Conversion0
#undef IsGenericBlendMode_Conversion1

EBlendMode ConvertLegacyBlendMode(EBlendMode InBlendMode, FMaterialShadingModelField InShadingModels)
{
	if (InShadingModels.CountShadingModels() == 1 && InShadingModels.GetFirstShadingModel() == EMaterialShadingModel::MSM_ThinTranslucent)
	{
		return BLEND_TranslucentColoredTransmittance;
	}
	else if (InBlendMode == BLEND_Translucent)
	{
		return BLEND_TranslucentGreyTransmittance;
	}
	return InBlendMode;
}

const FMaterialShaderMap* FMaterial::GetShaderMapForCurrentThread() const
{
	const FMaterialShaderMap* ShaderMapToUse = NULL;

	if (!IsInAnyRenderingThread())
	{
		// If we are accessing uniform texture expressions on the game thread, use results from a shader map whose compile is in flight that matches this material
		// This allows querying what textures a material uses even when it is being asynchronously compiled
		ShaderMapToUse = GameThreadShaderMap;

#if WITH_EDITOR
		if (!ShaderMapToUse && GameThreadCompilingShaderMapId != 0u)
		{
			ShaderMapToUse = FMaterialShaderMap::FindCompilingShaderMap(GameThreadCompilingShaderMapId);
		}
#endif // WITH_EDITOR

		checkf(!ShaderMapToUse || ShaderMapToUse->GetNumRefs() > 0, TEXT("NumRefs %i, GameThreadShaderMap 0x%08" PTRINT_x_FMT), ShaderMapToUse->GetNumRefs(), GetGameThreadShaderMap());
	}
	else 
	{
		ShaderMapToUse = GetRenderingThreadShaderMap();
	}

	return ShaderMapToUse;
}

const FUniformExpressionSet& FMaterial::GetUniformExpressions() const
{ 
	static const FUniformExpressionSet EmptyExpressions;

#if WITH_EDITOR
	UE::Materials::IMaterialBuildHost& BuildHost = UE::Materials::GetMaterialBuildHost();

	// A pending resource has no shader map yet, finish it rather than return empty expressions.
	if (BuildHost.AsyncCache_IsPending(*this))
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::GetUniformExpressions_FinishPending);
		FinishCacheShaders();
	}
	// The parallel game thread cannot finish it, and the game thread can install its shader map meanwhile (e.g. by finishing it from
	// GetUsedTextures), so do not read it.
	else if (IsInParallelGameThread() && !IsInGameThread())
	{
		const UMaterialInterface* Owner = GetMaterialInterface();
		if (Owner && BuildHost.AsyncCache_HasPendingDependency(*Owner))
		{
			return EmptyExpressions;
		}
	}
#endif

	const FMaterialShaderMap* ShaderMapToUse = GetShaderMapForCurrentThread();
	if (ShaderMapToUse)
	{
		return ShaderMapToUse->GetUniformExpressionSet();
	}

	return EmptyExpressions;
}

FMaterialUniformView FMaterial::GetUniforms() const
{
	const FMaterialShaderMap* ShaderMapToUse = GetShaderMapForCurrentThread();
	if (ShaderMapToUse)
	{
		return ShaderMapToUse->GetUniforms();
	}

	static const FMaterialCompilationOutput EmptyCompilationOutput;
	return FMaterialUniformView(EmptyCompilationOutput);
}

TArrayView<const FMaterialTextureParameterInfo> FMaterial::GetUniformTextureExpressions(EMaterialTextureParameterType Type) const
{
	return GetUniforms().GetTextureParameters(Type);
}

TConstArrayView<FMaterialTextureCollectionParameterInfo> FMaterial::GetUniformTextureCollectionExpressions() const
{
	return GetUniforms().GetTextureCollectionParameters();
}

TArrayView<const FMaterialNumericParameterInfo> FMaterial::GetUniformNumericParameterExpressions() const
{
	return GetUniforms().GetNumericParameters();
}

bool FMaterial::RequiresSceneColorCopy_GameThread() const
{
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->RequiresSceneColorCopy() : false; 
}

bool FMaterial::RequiresSceneColorCopy_RenderThread() const
{
	check(IsInParallelRenderingThread());
	if (RenderingThreadShaderMap)
	{
		return RenderingThreadShaderMap->RequiresSceneColorCopy();
	}
	return false;
}

bool FMaterial::NeedsSceneTextures() const 
{
	check(IsInParallelRenderingThread());

	if (RenderingThreadShaderMap)
	{
		return RenderingThreadShaderMap->NeedsSceneTextures();
	}
	
	return false;
}

bool FMaterial::NeedsGBuffer() const
{
	check(IsInParallelRenderingThread());

	if ((IsOpenGLPlatform(GMaxRHIShaderPlatform) || FDataDrivenShaderPlatformInfo::GetOverrideFMaterial_NeedsGBufferEnabled(GMaxRHIShaderPlatform)) // @todo: TTP #341211 
		&& !IsMobilePlatform(GMaxRHIShaderPlatform)) 
	{
		return true;
	}

	if (RenderingThreadShaderMap)
	{
		return RenderingThreadShaderMap->NeedsGBuffer();
	}

	return false;
}


bool FMaterial::UsesEyeAdaptation() const 
{
	check(IsInParallelRenderingThread());

	if (RenderingThreadShaderMap)
	{
		return RenderingThreadShaderMap->UsesEyeAdaptation();
	}

	return false;
}

bool FMaterial::UsesGlobalDistanceField_GameThread() const 
{ 
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->UsesGlobalDistanceField() : false; 
}

bool FMaterial::MaterialUsesWorldPositionOffset_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->UsesWorldPositionOffset() : false;
}

bool FMaterial::MaterialUsesWorldPositionOffset_GameThread() const
{ 
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->UsesWorldPositionOffset() : false; 
}

bool FMaterial::MaterialUsesDisplacement_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->UsesDisplacement() : false;
}

bool FMaterial::MaterialUsesDisplacement_GameThread() const
{
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->UsesDisplacement() : false;
}

bool FMaterial::MaterialModifiesMeshPosition_RenderThread() const
{ 
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->ModifiesMeshPosition() : false;
}

bool FMaterial::MaterialModifiesMeshPosition_GameThread() const
{
	FMaterialShaderMap* ShaderMap = GameThreadShaderMap.GetReference();
	return ShaderMap ? ShaderMap->ModifiesMeshPosition() : false;
}

bool FMaterial::MaterialMayModifyMeshPosition() const
{
	// Conservative estimate based on expressions present in graph.
	// This function is only intended to be used for DDC Key/Iterative Cooking
	return HasVertexPositionOffsetConnected() || HasPixelDepthOffsetConnected() || HasDisplacementConnected() || HasFirstPersonOutput();
}

bool FMaterial::MaterialUsesPixelDepthOffset_GameThread() const
{
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->UsesPixelDepthOffset() : false;
}

bool FMaterial::MaterialUsesPixelDepthOffset_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->UsesPixelDepthOffset() : false;
}

bool FMaterial::MaterialUsesTemporalResponsiveness_GameThread() const
{
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->UsesTemporalResponsiveness() : false;
}

bool FMaterial::MaterialUsesTemporalResponsiveness_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->UsesTemporalResponsiveness() : false;
}

bool FMaterial::MaterialUsesMotionVectorWorldOffset_GameThread() const
{
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->UsesMotionVectorWorldOffset() : false;
}

bool FMaterial::MaterialUsesMotionVectorWorldOffset_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->UsesMotionVectorWorldOffset() : false;
}

bool FMaterial::MaterialUsesDistanceCullFade_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->UsesDistanceCullFade() : false;
}

bool FMaterial::MaterialUsesSceneDepthLookup_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->UsesSceneDepthLookup() : false;
}

bool FMaterial::MaterialUsesSceneDepthLookup_GameThread() const
{
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->UsesSceneDepthLookup() : false;
}

uint8 FMaterial::GetCustomDepthStencilUsageMask_GameThread() const
{
	uint8 CustomDepthStencilUsageMask = 0;
	if (GameThreadShaderMap.GetReference())
	{
		CustomDepthStencilUsageMask |= GameThreadShaderMap->UsesSceneTexture(PPI_CustomDepth) ? 1 : 0;
		CustomDepthStencilUsageMask |= GameThreadShaderMap->UsesSceneTexture(PPI_CustomStencil) ? 1 << 1 : 0;
	}
	return CustomDepthStencilUsageMask;
}

uint8 FMaterial::GetRuntimeVirtualTextureOutputAttibuteMask_GameThread() const
{
	return GameThreadShaderMap.GetReference() ? GameThreadShaderMap->GetRuntimeVirtualTextureOutputAttributeMask() : 0;
}

uint8 FMaterial::GetRuntimeVirtualTextureOutputAttibuteMask_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->GetRuntimeVirtualTextureOutputAttributeMask() : 0;
}

bool FMaterial::MaterialUsesAnisotropy_GameThread() const
{
	return GameThreadShaderMap ? (GameThreadShaderMap->UsesAnisotropy() || EnumHasAnyFlags(GameThreadShaderMap->GetSubstrateMaterialBsdfFeatures(), ESubstrateBsdfFeature::Anisotropy)) : false;
}

bool FMaterial::MaterialUsesAnisotropy_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? (RenderingThreadShaderMap->UsesAnisotropy() || EnumHasAnyFlags(RenderingThreadShaderMap->GetSubstrateMaterialBsdfFeatures(), ESubstrateBsdfFeature::Anisotropy)) : false;
}

bool FMaterial::MaterialWritesAnisotropyUAVFromBasePass(EShaderPlatform InPlatform, bool bIsSubstrateMaterial, bool bMaterialUsesAnisotropy, const FMaterialShadingModelField& InShadingModels)
{
	// This logic should agree with SUBSTRATE_OUTPUT_ANISOTROPY_UAV in MaterialTemplate.ush.
	// Only for Substrate materials (FrontMaterial connected => bIsSubstrateMaterial=true).
	// Legacy materials plugged into the root node keep using the anisotropy pass for backward compatibility.
	return bIsSubstrateMaterial
		&& bMaterialUsesAnisotropy
		&& Substrate::IsBlendableGBufferAnisotropyUAVEnabled(InPlatform);
}

bool FMaterial::MaterialWritesAnisotropyUAVFromBasePass_GameThread() const
{
	const bool bIsOpaqueOrMaskedBlendMode = IsOpaqueOrMaskedBlendMode(GetBlendMode());
	return MaterialWritesAnisotropyUAVFromBasePass(GetShaderPlatform(), IsSubstrateMaterial(), MaterialUsesAnisotropy_GameThread(), GetShadingModels()) && bIsOpaqueOrMaskedBlendMode;
}

bool FMaterial::MaterialWritesAnisotropyUAVFromBasePass_RenderThread() const
{
	const bool bIsOpaqueOrMaskedBlendMode = IsOpaqueOrMaskedBlendMode(GetBlendMode());
	return MaterialWritesAnisotropyUAVFromBasePass(GetShaderPlatform(), IsSubstrateMaterial(), MaterialUsesAnisotropy_RenderThread(), GetShadingModels()) && bIsOpaqueOrMaskedBlendMode;
}

bool FMaterial::MaterialUsesVertexInterpolator_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->UsesVertexInterpolator() : false;
}

bool FMaterial::MaterialUsesVertexInterpolator_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->UsesVertexInterpolator() : false;
}


bool FMaterial::MaterialIsLightFunctionAtlasCompatible_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->IsLightFunctionAtlasCompatible() : false;
}

bool FMaterial::MaterialIsLightFunctionAtlasCompatible_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->IsLightFunctionAtlasCompatible() : false;
}

uint8 FMaterial::MaterialGetSubstrateMaterialType_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->GetSubstrateMaterialType() : false;
}

uint8 FMaterial::MaterialGetSubstrateMaterialType_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->GetSubstrateMaterialType() : false;
}

uint8 FMaterial::MaterialGetSubstrateClosureCount_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->GetSubstrateClosureCount() : false;
}

uint8 FMaterial::MaterialGetSubstrateClosureCount_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->GetSubstrateClosureCount() : false;
}

uint8 FMaterial::MaterialGetSubstrateUintPerPixel_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->GetSubstrateUintPerPixel() : false;
}

uint8 FMaterial::MaterialGetSubstrateUintPerPixel_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->GetSubstrateUintPerPixel() : false;
}

ESubstrateTileType FMaterial::MaterialGetSubstrateTileType_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->GetSubstrateTileType() : ESubstrateTileType::ECount;
}

ESubstrateTileType FMaterial::MaterialGetSubstrateTileType_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->GetSubstrateTileType() : ESubstrateTileType::ECount;
}

ESubstrateBsdfFeature FMaterial::MaterialGetSubstrateMaterialBsdfFeatures_GameThread() const
{
	return GameThreadShaderMap ? GameThreadShaderMap->GetSubstrateMaterialBsdfFeatures() : ESubstrateBsdfFeature::None;
}

ESubstrateBsdfFeature FMaterial::MaterialGetSubstrateMaterialBsdfFeatures_RenderThread() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadShaderMap ? RenderingThreadShaderMap->GetSubstrateMaterialBsdfFeatures() : ESubstrateBsdfFeature::None;
}

void FMaterial::SetGameThreadShaderMap(FMaterialShaderMap* InMaterialShaderMap)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::SetGameThreadShaderMap);
	checkSlow(IsInGameThread() || IsInAsyncLoadingThread() || IsInParallelLoadingThread());

	bool bAssumeShaderMapIsComplete = false;
#if UE_BUILD_SHIPPING || UE_BUILD_TEST
	bAssumeShaderMapIsComplete = FPlatformProperties::RequiresCookedData();
#endif
	const bool bIsComplete = bAssumeShaderMapIsComplete || (InMaterialShaderMap ? InMaterialShaderMap->IsComplete(this, true) : false);
	GameThreadShaderMap = InMaterialShaderMap;
	if (LIKELY(GameThreadShaderMap))
	{
		GameThreadShaderMap->GetResource()->SetOwnerName(GetOwnerFName());
	}
	bGameThreadShaderMapIsComplete.store(bIsComplete, std::memory_order_relaxed);

	if (bIsComplete)
	{
		// A texture sampling cache built before this shader map was available may be stale (see MaterialTexturesSamplingCacheRefresh.h).
		UE::MaterialInterface::Private::BumpTexturesSamplingCacheInputsGeneration();
	}

	TRefCountPtr<FMaterial> Material = this;
	TRefCountPtr<FMaterialShaderMap> ShaderMap = InMaterialShaderMap;
	const EBlendMode BlendMode = GetBlendMode();
	ENQUEUE_RENDER_COMMAND(SetGameThreadShaderMap)([Material = MoveTemp(Material), ShaderMap = MoveTemp(ShaderMap), BlendMode, bIsComplete](FRHICommandListImmediate& RHICmdList) mutable
	{
		Material->RenderingThreadShaderMap = MoveTemp(ShaderMap);
		Material->RenderingThreadBlendMode = BlendMode;
		Material->bRenderingThreadShaderMapIsComplete = bIsComplete;
		Material->bRenderingThreadShaderMapAssigned = true;
	});
}


void FMaterial::UpdateInlineShaderMapIsComplete()
{
	checkSlow(IsInGameThread() || IsInAsyncLoadingThread() || IsInParallelLoadingThread());
	check(bContainsInlineShaders);
	// We expect inline shader maps to be complete, so we want to log missing shaders here
	bool bSilent = false;
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	// The secondary platform legitimately loads partial maps (see the mitigation in CacheShaders), so its missing shaders are not worth a warning.
	bSilent = AllowRuntimeFeatureLevelSwitch() && GetShaderPlatform() != GMaxRHIShaderPlatform;
#endif

	bool bAssumeShaderMapIsComplete = false;
#if UE_BUILD_SHIPPING || UE_BUILD_TEST
	bAssumeShaderMapIsComplete = FPlatformProperties::RequiresCookedData();
#endif
	const bool bIsComplete = bAssumeShaderMapIsComplete || GameThreadShaderMap->IsComplete(this, bSilent);

	bGameThreadShaderMapIsComplete.store(bIsComplete, std::memory_order_relaxed);
	TRefCountPtr<FMaterial> Material = this;
	ENQUEUE_RENDER_COMMAND(UpdateGameThreadShaderMapIsComplete)([Material = MoveTemp(Material), bIsComplete](FRHICommandListImmediate& RHICmdList) mutable
	{
		Material->bRenderingThreadShaderMapIsComplete.store(bIsComplete, std::memory_order_relaxed);
	});
}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
bool FMaterial::TryUpdateInlineShaderMapIsComplete()
{
	if (!bContainsInlineShaders || !GameThreadShaderMap)
	{
		return false;
	}
	UpdateInlineShaderMapIsComplete();
	return IsGameThreadShaderMapComplete();
}
#endif

void FMaterial::SetInlineShaderMap(FMaterialShaderMap* InMaterialShaderMap)
{
	checkSlow(IsInGameThread() || IsInAsyncLoadingThread() || IsInParallelLoadingThread());
	check(InMaterialShaderMap);

	GameThreadShaderMap = InMaterialShaderMap;
	GameThreadShaderMap->GetResource()->SetOwnerName(GetOwnerFName());
	bContainsInlineShaders = true;
	bLoadedCookedShaderMapId = true;

	// SetInlineShaderMap is called during PostLoad(), before given UMaterial(Instance) is fully initialized
	// Can't check for completeness yet
	bGameThreadShaderMapIsComplete.store(false, std::memory_order_relaxed);
	GameThreadShaderMapSubmittedPriority = EShaderCompileJobPriority::None;

	TRefCountPtr<FMaterial> Material = this;
	TRefCountPtr<FMaterialShaderMap> ShaderMap = InMaterialShaderMap;
	ENQUEUE_RENDER_COMMAND(SetInlineShaderMap)([Material = MoveTemp(Material), ShaderMap = MoveTemp(ShaderMap)](FRHICommandListImmediate& RHICmdList) mutable
	{
		Material->RenderingThreadShaderMap = MoveTemp(ShaderMap);
		Material->RenderingThreadBlendMode.Reset();
		Material->bRenderingThreadShaderMapIsComplete = false;
		Material->bRenderingThreadShaderMapAssigned = true;
		Material->RenderingThreadShaderMapSubmittedPriority = -1;
	});
}


void FMaterial::ReleaseRenderThreadCompilingShaderMap()
{
	checkSlow(IsInGameThread());

	TRefCountPtr<FMaterial> Material = this;
	ENQUEUE_RENDER_COMMAND(DeferredDestroyMaterial)([Material = MoveTemp(Material)](FRHICommandListImmediate& RHICmdList) mutable
	{
		Material->PrepareDestroy_RenderThread();
	});
}

FMaterialShaderMap* FMaterial::GetRenderingThreadShaderMap() const
{
	check(IsInParallelRenderingThread());
#if WITH_EDITOR
	checkf(!IsUsedForMaterialStats(), TEXT("FMaterial::GetRenderingThreadShaderMap() called on an FMaterialResourceStats.  Shader stats are never intended to be rendered with."));
#endif
	return RenderingThreadShaderMap;
}

TOptional<EBlendMode> FMaterial::GetRenderingThreadBlendMode() const
{
	check(IsInParallelRenderingThread());
	return RenderingThreadBlendMode;
}

void FMaterial::SetRenderingThreadShaderMap(TRefCountPtr<FMaterialShaderMap>& InMaterialShaderMap)
{
	check(IsInRenderingThread());
	RenderingThreadShaderMap = MoveTemp(InMaterialShaderMap);
	bRenderingThreadShaderMapIsComplete = RenderingThreadShaderMap ? RenderingThreadShaderMap->IsComplete(this, true) : false;
	bRenderingThreadShaderMapAssigned = true;
	// if SM isn't complete, it is perhaps a partial update incorporating results from the already submitted compile jobs.
	// Only reset the priority if the SM is complete, as otherwise we risk resubmitting the same jobs over and over again 
	// as FMaterialRenderProxy::GetMaterialWithFallback will queue job submissions any time it sees an incomplete SM.
	if (bRenderingThreadShaderMapIsComplete)
	{
		RenderingThreadShaderMapSubmittedPriority = -1;
	}
}

void FMaterial::AddReferencedObjects(FReferenceCollector& Collector)
{
#if WITH_EDITOR
	Collector.AddStableReferenceArray(&ErrorExpressions);
#endif
}

struct FLegacyTextureLookup
{
	void Serialize(FArchive& Ar)
	{
		Ar << TexCoordIndex;
		Ar << TextureIndex;
		Ar << UScale;
		Ar << VScale;
	}

	int32 TexCoordIndex;
	int32 TextureIndex;	

	float UScale;
	float VScale;
};

FArchive& operator<<(FArchive& Ar, FLegacyTextureLookup& Ref)
{
	Ref.Serialize( Ar );
	return Ar;
}

void FMaterial::LegacySerialize(FArchive& Ar)
{
	if (Ar.UEVer() < VER_UE4_PURGED_FMATERIAL_COMPILE_OUTPUTS)
	{
		TArray<FString> LegacyStrings;
		Ar << LegacyStrings;

		TMap<UObject*,int32> LegacyMap;
		Ar << LegacyMap;
		int32 LegacyInt;
		Ar << LegacyInt;

		FeatureLevel = ERHIFeatureLevel::SM4_REMOVED;
		QualityLevel = EMaterialQualityLevel::High;

#if !WITH_EDITOR
		FGuid Id_DEPRECATED;
		UE_LOGF(LogMaterial, Error, "Attempted to serialize legacy material data at runtime, this content should be re-saved and re-cooked");
#endif	
		Ar << Id_DEPRECATED;

		TArray<UTexture*> LegacyTextures;
		Ar << LegacyTextures;

		bool bTemp2;
		Ar << bTemp2;

		bool bTemp;
		Ar << bTemp;

		TArray<FLegacyTextureLookup> LegacyLookups;
		Ar << LegacyLookups;

		uint32 DummyDroppedFallbackComponents = 0;
		Ar << DummyDroppedFallbackComponents;
	}

	SerializeInlineShaderMap(Ar);
}

void FMaterial::SerializeInlineShaderMap(FArchive& Ar, const FName& SerializingAsset)
{
	bool bCooked = Ar.IsCooking();
	Ar << bCooked;

	if (FPlatformProperties::RequiresCookedData() && !bCooked && Ar.IsLoading())
	{
		UE_LOGF(LogShaders, Fatal, "This platform requires cooked packages, and shaders were not cooked into this material %ls.", *GetFriendlyName());
	}

	if (bCooked)
	{
		if (Ar.IsCooking())
		{
#if WITH_EDITOR
			FinishCompilation();

			// A cook that skips material shader compilation leaves an empty shader map behind.
			const bool bCookEmptyShaderMap = UE::Materials::GetMaterialBuildHost().IsShaderCompilationSkipped() && !IsRequiredComplete();
			bool bValid = GameThreadShaderMap != nullptr && GameThreadShaderMap->CompiledSuccessfully() && (GameThreadShaderMap->GetShaderNum() > 0 || bCookEmptyShaderMap);
			
			Ar << bValid;

			if (bValid)
			{
				FShaderSerializeContext Ctx{ Ar };
				// Read by FShaderMapBase::Serialize to attribute this package to the (possibly shared) shadermap it emits.
				Ctx.SerializingAsset = GetAssetPath();
				GameThreadShaderMap->Serialize(Ctx);
			}
			else
			{
				bool bShouldWarn = true;
				FString InvalidShadermapReason;
				
				if (!GameThreadShaderMap)
				{
					InvalidShadermapReason += TEXT("Shadermap pointer is null.");
				}
				else
				{
					if (!GameThreadShaderMap->CompiledSuccessfully())
					{
						InvalidShadermapReason += TEXT("Shadermap exists but wasn't compiled successfully (yet?)");
					}
					else
					{
						if (HasAnyUsage())
						{
							InvalidShadermapReason += TEXT("Shadermap exists, has usage flags but has no shaders");
						}
						else
						{
							UE_LOGF(LogMaterial, Log, "Material resource (in %ls hierarchy) has no usage flags and will have an empty ShaderMap.",
								*GetFriendlyName());
							bShouldWarn = false;
						}
					}

				}

				if (bShouldWarn)
				{
					UE_LOGF(LogMaterial, Warning, "Cooking a material resource (in %ls hierarchy) that doesn't have a valid ShaderMap! %ls",
						*GetFriendlyName(), *InvalidShadermapReason);
				}
			}
#else
			UE_LOGF(LogMaterial, Fatal, "Internal error: cooking outside the editor is not possible.");
			// unreachable
#endif
		}
		else
		{
			bool bValid = false;
			Ar << bValid;

			if (bValid)
			{
				TRefCountPtr<FMaterialShaderMap> LoadedShaderMap = new FMaterialShaderMap();
				FShaderSerializeContext Ctx(Ar);
				Ctx.bLoadingCooked = bCooked && Ar.IsLoading();
				Ctx.SerializingAsset = SerializingAsset;
				if (LoadedShaderMap->Serialize(Ctx))
				{
					GameThreadShaderMap = MoveTemp(LoadedShaderMap);
#if WITH_EDITOR
					GameThreadShaderMap->AssociateWithAsset(GetAssetPath());
#endif
				}
			}
			else
			{
				UE_LOGF(LogMaterial, Error, "Loading a material resource %ls with an invalid ShaderMap!", *GetFriendlyName());
			}
		}
	}
}

void FMaterial::RegisterInlineShaderMap(bool bLoadingCooked)
{
	if (GameThreadShaderMap)
	{
		// Toss the loaded shader data if this is a server only instance
		//@todo - don't cook it in the first place
		if (FApp::CanEverRender())
		{
			RenderingThreadShaderMap = GameThreadShaderMap;
			RenderingThreadBlendMode.Reset();
			bRenderingThreadShaderMapIsComplete = GameThreadShaderMap->IsValidForRendering();
			bRenderingThreadShaderMapAssigned = true;
		}
	}
}

FName FMaterial::GetOwnerFName() const
{
	UMaterialInterface* Owner = GetMaterialInterface();
	return Owner ? Owner->GetOutermost()->GetFName() : NAME_None;
}

void FMaterialResource::LegacySerialize(FArchive& Ar)
{
	FMaterial::LegacySerialize(Ar);

	if (Ar.UEVer() < VER_UE4_PURGED_FMATERIAL_COMPILE_OUTPUTS)
	{
		int32 BlendModeOverrideValueTemp = 0;
		Ar << BlendModeOverrideValueTemp;
		bool bDummyBool = false;
		Ar << bDummyBool;
		Ar << bDummyBool;
	}
}

TObjectPtr<UObject> FMaterialResource::GetMatDefaultTextureAtIdx(const int32 InIdx) const
{
	if (MaterialInstance)
	{
		TObjectPtr<UObject> Texture =  MaterialInstance->GetDefaultTextureAtIdx(InIdx);
		if (Texture)
		{
			return Texture;
		}
	}

	if (Material)
	{
		return Material->GetDefaultTextureAtIdx(InIdx);
	}

	return UMaterial::GetDefaultMaterial(MD_Surface)->GetDefaultTextureAtIdx(InIdx);
}

#if WITH_EDITOR
int32 FMaterialResource::GetMatDefaultTextureIdx(TObjectPtr<UObject> InTexture) const
{
	if (MaterialInstance)
	{
		const int32 Idx = MaterialInstance->GetDefaultTextureIdx(InTexture);
		if (Idx != INDEX_NONE)
		{
			return Idx;
		}
	}

	if (Material)
	{
		return Material->GetDefaultTextureIdx(InTexture);
	}

	return UMaterial::GetDefaultMaterial(MD_Surface)->GetDefaultTextureIdx(InTexture);
}

const TArray<TObjectPtr<UObject>>& FMaterialResource::GetMatDefaultTextures() const
{
	if (MaterialInstance)
	{
		const TArray<TObjectPtr<UObject>>& Textures = MaterialInstance->GetDefaultTextures();
		if (Textures.Num() > 0)
		{
			return Textures;
		}
	}

	if (Material)
	{
		return Material->GetDefaultTextures();
	}

	return UMaterial::GetDefaultMaterial(MD_Surface)->GetDefaultTextures();
}
#endif // WITH_EDITOR

TArrayView<const TObjectPtr<UObject>> FMaterialResource::GetReferencedTextures() const
{
	if (MaterialInstance)
	{
		const TArrayView<const TObjectPtr<UObject>> Textures = MaterialInstance->GetReferencedTextures();
		if (Textures.Num())
		{
			return Textures;
		}
	}
	
	if (Material)
	{
		return Material->GetReferencedTextures();
	}

	return UMaterial::GetDefaultMaterial(MD_Surface)->GetReferencedTextures();
}

TConstArrayView<TObjectPtr<UTextureCollection>> FMaterialResource::GetReferencedTextureCollections() const
{
	if (MaterialInstance)
	{
		TConstArrayView<TObjectPtr<UTextureCollection>> TextureCollections = MaterialInstance->GetReferencedTextureCollections();
		if (TextureCollections.Num())
		{
			return TextureCollections;
		}
	}

	if (Material)
	{
		return Material->GetReferencedTextureCollections();
	}

	return UMaterial::GetDefaultMaterial(MD_Surface)->GetReferencedTextureCollections();
}

void FMaterialResource::FeedbackMaterialLayersInstancedGraphFromCompilation(const FMaterialLayersFunctions* InLayers)
{
	if (InLayers)
	{
		MaterialLayersFunctions = *(InLayers);
	}
}

const FMaterialLayersFunctions* FMaterialResource::GetMaterialLayers() const
{
	return &MaterialLayersFunctions;
}

void FMaterialResource::AddReferencedObjects(FReferenceCollector& Collector)
{
	FMaterial::AddReferencedObjects(Collector);

	UMaterial* OldMaterial = Material;
	UMaterialInstance* OldMaterialInstance = MaterialInstance;

	Collector.AddStableReference(&Material);
	Collector.AddStableReference(&MaterialInstance);

#if WITH_EDITOR
	// ObjectTools::ForceReplaceReferences runs an FArchiveReplaceObjectRef variant that mutates the pointers above
	// in place before the per-object PostEditChangeProperty pass. If we are still listed in CompilingMaterialDependencies,
	// the next shader-compile pump (e.g. triggered by a co-deleted UStaticMesh's PostEditChange) would dereference
	// a dead pointer. Detach here, instead of waiting for UMaterial::PrepareDestroy_GameThread which runs too late.
	const bool bReplaced =
		(OldMaterial != nullptr && OldMaterial != Material) ||
		(OldMaterialInstance != nullptr && OldMaterialInstance != MaterialInstance);
	if (bReplaced)
	{
		check(IsInGameThread());
		ReleaseGameThreadCompilingShaderMap();
		ReleaseRenderThreadCompilingShaderMap();

		// Same reason: a pending cache would later be finished against the replaced pointers.
		if (IsCachingShaders())
		{
			CancelCompilation();
		}
	}
#endif // WITH_EDITOR
}

bool FMaterialResource::GetAllowDevelopmentShaderCompile()const
{
	return Material->bAllowDevelopmentShaderCompile;
}

void FMaterial::ReleaseShaderMap()
{
	UE_CLOGF(IsOwnerBeginDestroyed(), LogMaterial, Error, "ReleaseShaderMap called on FMaterial %ls, owner is BeginDestroyed", *GetDebugName());

	if (GameThreadShaderMap)
	{
		GameThreadShaderMap = nullptr;
		
		TRefCountPtr<FMaterial> Material = this;
		ENQUEUE_RENDER_COMMAND(ReleaseShaderMap)(
		[Material = MoveTemp(Material)](FRHICommandList& RHICmdList)
		{
			Material->RenderingThreadShaderMap = nullptr;
			Material->bRenderingThreadShaderMapIsComplete = false;
			Material->bRenderingThreadShaderMapAssigned = true;
		});
	}
}

void FMaterial::DiscardShaderMap()
{
	check(RenderingThreadShaderMap == nullptr);
	if (GameThreadShaderMap)
	{
		GameThreadShaderMap = nullptr;
	}
}

EMaterialDomain FMaterialResource::GetMaterialDomain() const { return Material->MaterialDomain; }
bool FMaterialResource::IsTangentSpaceNormal() const { return Material->bTangentSpaceNormal; }
bool FMaterialResource::ShouldGenerateSphericalParticleNormals() const { return Material->bGenerateSphericalParticleNormals; }
bool FMaterialResource::ShouldDisableDepthTest() const { return Material->bDisableDepthTest; }
bool FMaterialResource::ShouldWriteOnlyAlpha() const { return Material->bWriteOnlyAlpha; }
bool FMaterialResource::ShouldEnableResponsiveAA() const { return Material->bEnableResponsiveAA; }
EMaterialOITWeights FMaterialResource::GetOITWeights() const { return Material->OITWeights; }
bool FMaterialResource::ShouldDoSSR() const { return Material->bScreenSpaceReflections; }
bool FMaterialResource::ShouldDoContactShadows() const { return Material->bContactShadows; }
bool FMaterialResource::HasPixelAnimation() const { return (MaterialInstance ? MaterialInstance->HasPixelAnimation() : Material->HasPixelAnimation()) && GetMaterialDomain() == MD_Surface && IsOpaqueOrMaskedBlendMode(GetBlendMode()); }
bool FMaterialResource::UsesTemporalResponsiveness() const { return GetCachedExpressionData().bUsesTemporalResponsiveness;}
bool FMaterialResource::UsesMotionVectorWorldOffset() const { return GetCachedExpressionData().bUsesMotionVectorWorldOffset;}
bool FMaterialResource::IsWireframe() const { return Material->Wireframe; }
bool FMaterialResource::IsUIMaterial() const { return Material->MaterialDomain == MD_UI; }
bool FMaterialResource::IsPostProcessMaterial() const { return Material->MaterialDomain == MD_PostProcess; }
bool FMaterialResource::IsLightFunction() const { return Material->MaterialDomain == MD_LightFunction; }
bool FMaterialResource::IsDeferredDecal() const { return Material->MaterialDomain == MD_DeferredDecal; }
bool FMaterialResource::IsVolumetricPrimitive() const { return Material->MaterialDomain == MD_Volume; }
bool FMaterialResource::IsSpecialEngineMaterial() const { return Material->bUsedAsSpecialEngineMaterial; }
bool FMaterialResource::HasVertexPositionOffsetConnected() const { return GetCachedExpressionData().IsPropertyConnected(MP_WorldPositionOffset); }
bool FMaterialResource::HasPixelDepthOffsetConnected() const { return GetCachedExpressionData().IsPropertyConnected(MP_PixelDepthOffset); }
EMaterialShadingRate FMaterialResource::GetShadingRate() const { return Material->ShadingRate; }
bool FMaterialResource::IsVariableRateShadingAllowed() const { return Material->bAllowVariableRateShading; }
FString FMaterialResource::GetBaseMaterialPathName() const { return Material->GetPathName(); }
FString FMaterialResource::GetDebugName() const
{
	if (MaterialInstance)
	{
		return FString::Printf(TEXT("%s (MI:%s)"), *GetBaseMaterialPathName(), *MaterialInstance->GetPathName());
	}

	return GetBaseMaterialPathName();
}

bool FMaterialResource::IsUsedWithEditorCompositing() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_EditorCompositing) : Material->GetUsageByFlag(MATUSAGE_EditorCompositing);
}

bool FMaterialResource::IsUsedWithSkeletalMesh() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_SkeletalMesh) : Material->GetUsageByFlag(MATUSAGE_SkeletalMesh);
}

bool FMaterialResource::IsUsedWithGeometryCache() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_GeometryCache) : Material->GetUsageByFlag(MATUSAGE_GeometryCache);
}

bool FMaterialResource::IsUsedWithWater() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_Water) : Material->GetUsageByFlag(MATUSAGE_Water);
}

bool FMaterialResource::IsUsedWithHairStrands() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_HairStrands) : Material->GetUsageByFlag(MATUSAGE_HairStrands);
}

bool FMaterialResource::IsUsedWithLidarPointCloud() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_LidarPointCloud) : Material->GetUsageByFlag(MATUSAGE_LidarPointCloud);
}

bool FMaterialResource::IsUsedWithVirtualHeightfieldMesh() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_VirtualHeightfieldMesh) : Material->GetUsageByFlag(MATUSAGE_VirtualHeightfieldMesh);
}

bool FMaterialResource::IsUsedWithNeuralNetworks() const
{
	if (!Material->IsPostProcessMaterial())
	{
		return false;
	}
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_NeuralNetworks) : Material->GetUsageByFlag(MATUSAGE_NeuralNetworks);
}

bool FMaterialResource::IsUsedWithMeshDeformer() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_MeshDeformer) : Material->GetUsageByFlag(MATUSAGE_MeshDeformer);
}

bool FMaterialResource::IsUsedWithInstancedSkinnedMesh() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_InstancedSkinnedMesh) : Material->GetUsageByFlag(MATUSAGE_InstancedSkinnedMesh);
}

bool FMaterialResource::IsUsedWithLandscape() const
{
	return false;
}

bool FMaterialResource::IsUsedWithParticleSystem() const
{
	return MaterialInstance 
		? MaterialInstance->GetUsageByFlag(MATUSAGE_ParticleSprites) || MaterialInstance->GetUsageByFlag(MATUSAGE_BeamTrails)
		: Material->GetUsageByFlag(MATUSAGE_ParticleSprites) || Material->GetUsageByFlag(MATUSAGE_BeamTrails);
}

bool FMaterialResource::IsUsedWithParticleSprites() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_ParticleSprites) : Material->GetUsageByFlag(MATUSAGE_ParticleSprites);
}

bool FMaterialResource::IsUsedWithBeamTrails() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_BeamTrails) : Material->GetUsageByFlag(MATUSAGE_BeamTrails);
}

bool FMaterialResource::IsUsedWithMeshParticles() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_MeshParticles) : Material->GetUsageByFlag(MATUSAGE_MeshParticles);
}

bool FMaterialResource::IsUsedWithNiagaraSprites() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_NiagaraSprites) : Material->GetUsageByFlag(MATUSAGE_NiagaraSprites);
}

bool FMaterialResource::IsUsedWithNiagaraRibbons() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_NiagaraRibbons) : Material->GetUsageByFlag(MATUSAGE_NiagaraRibbons);
}

bool FMaterialResource::IsUsedWithNiagaraMeshParticles() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_NiagaraMeshParticles) : Material->GetUsageByFlag(MATUSAGE_NiagaraMeshParticles);
}

bool FMaterialResource::IsUsedWithStaticLighting() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_StaticLighting) : Material->GetUsageByFlag(MATUSAGE_StaticLighting);
}

bool FMaterialResource::IsUsedWithMorphTargets() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_MorphTargets) : Material->GetUsageByFlag(MATUSAGE_MorphTargets);
}

bool FMaterialResource::IsUsedWithSplineMeshes() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_SplineMesh) : Material->GetUsageByFlag(MATUSAGE_SplineMesh);
}

bool FMaterialResource::IsUsedWithInstancedStaticMeshes() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_InstancedStaticMeshes) : Material->GetUsageByFlag(MATUSAGE_InstancedStaticMeshes);
}

bool FMaterialResource::IsUsedWithGeometryCollections() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_GeometryCollections) : Material->GetUsageByFlag(MATUSAGE_GeometryCollections);
}

bool FMaterialResource::IsUsedWithAPEXCloth() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_Clothing) : Material->GetUsageByFlag(MATUSAGE_Clothing);
}

bool FMaterialResource::IsUsedWithNanite() const
{
	const bool bUsedWithNanite = MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_Nanite) : Material->GetUsageByFlag(MATUSAGE_Nanite);
	if (bUsedWithNanite)
	{
		return true;
	}

	static const auto NaniteForceEnableMeshesCvar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.Nanite.ForceEnableMeshes"));
	static const bool bNaniteForceEnableMeshes = NaniteForceEnableMeshesCvar && NaniteForceEnableMeshesCvar->GetValueOnAnyThread() != 0;

	if (bNaniteForceEnableMeshes)
	{
		const bool bIsInGameThread = (IsInGameThread() || IsInParallelGameThread());
		const FMaterialShaderMap* ShaderMap = bIsInGameThread ? GetGameThreadShaderMap() : GetRenderingThreadShaderMap();

		bool bIsCookedMaterial = (ShaderMap && ShaderMap->GetShaderMapId().IsCookedId());
		if (bIsCookedMaterial)
		{
			return Material->GetUsageByFlag(MATUSAGE_Nanite);
		}

		return true;
	}

	return false;
}

bool FMaterialResource::IsUsedWithVoxels() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_Voxels) : Material->GetUsageByFlag(MATUSAGE_Voxels);
}

bool FMaterialResource::IsUsedWithCurves() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_Curves) : Material->GetUsageByFlag(MATUSAGE_Curves);
}

bool FMaterialResource::IsUsedWithNaniteAssemblies() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_NaniteAssemblies) : Material->GetUsageByFlag(MATUSAGE_NaniteAssemblies);
}

bool FMaterialResource::IsUsedWithGridSampleGrass() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_GridSampleGrass) : Material->GetUsageByFlag(MATUSAGE_GridSampleGrass);
}

bool FMaterialResource::IsUsedWithVolumetricCloud() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_VolumetricCloud) : Material->GetUsageByFlag(MATUSAGE_VolumetricCloud);
}

bool FMaterialResource::IsUsedWithHeterogeneousVolumes() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_HeterogeneousVolumes) : Material->GetUsageByFlag(MATUSAGE_HeterogeneousVolumes);
}

bool FMaterialResource::IsUsedWithStaticMesh() const
{
	return MaterialInstance ? MaterialInstance->GetUsageByFlag(MATUSAGE_StaticMesh) : Material->GetUsageByFlag(MATUSAGE_StaticMesh);
}

bool FMaterialResource::HasAnyUsage() const
{
	return MaterialInstance ? (MaterialInstance->GetUsageFlags() != 0) : (Material->GetUsageFlags() != 0);
}

bool FMaterialResource::SamplesMaterialCache() const
{
	return Material->GetCachedExpressionData().bSamplesMaterialCache;
}

bool FMaterialResource::HasMaterialCacheOutput() const
{
	return Material->GetCachedExpressionData().bHasMaterialCacheOutput;
}

bool FMaterialResource::IsTranslucencyAfterDOFEnabled() const 
{ 
	return Material->TranslucencyPass == MTP_AfterDOF
		&& !IsUIMaterial()
		&& !IsDeferredDecal();
}

bool FMaterialResource::IsTranslucencyAfterMotionBlurEnabled() const 
{ 
	return Material->TranslucencyPass == MTP_AfterMotionBlur
		&& !IsUIMaterial()
		&& !IsDeferredDecal();
}

bool FMaterialResource::IsDualBlendingEnabled() const
{
	bool bMaterialRequestsDualSourceBlending = Material->ShadingModel == MSM_ThinTranslucent;
	if (IsSubstrateMaterial())
	{
		bMaterialRequestsDualSourceBlending = GetBlendMode() == EBlendMode::BLEND_TranslucentColoredTransmittance;
	}
	const bool bIsPlatformSupported = RHISupportsDualSourceBlending(GetShaderPlatform()) || IsMobilePlatform(GetShaderPlatform()); // Mobile renderer has runtime fallbacks
	return bMaterialRequestsDualSourceBlending && bIsPlatformSupported;
}

bool FMaterialResource::IsMobileSeparateTranslucencyEnabled() const
{
	return Material->IsMobileSeparateTranslucencyEnabled();
}

bool FMaterialResource::IsFullyRough() const
{
	return Material->bFullyRough;
}

bool FMaterialResource::GetForceCompatibleWithLightFunctionAtlas() const
{
	return Material->bForceCompatibleWithLightFunctionAtlas;
}

bool FMaterialResource::UseNormalCurvatureToRoughness() const
{
	return Material->bNormalCurvatureToRoughness;
}

EMaterialFloatPrecisionMode FMaterialResource::GetMaterialFloatPrecisionMode() const
{
	return Material->FloatPrecisionMode;
}

bool FMaterialResource::IsUsingAlphaToCoverage() const
{
	return Material->bUseAlphaToCoverage && Material->MaterialDomain == EMaterialDomain::MD_Surface && IsMaskedBlendMode(*Material) && !WritesEveryPixel();
}

bool FMaterialResource::IsUsingPreintegratedGFForSimpleIBL() const
{
	return Material->bForwardRenderUsePreintegratedGFForSimpleIBL;
}

bool FMaterialResource::IsUsingHQForwardReflections() const
{
	return Material->bUseHQForwardReflections;
}

bool FMaterialResource::GetForwardBlendsSkyLightCubemaps() const
{
	return Material->bForwardBlendsSkyLightCubemaps;
}

bool FMaterialResource::IsUsingPlanarForwardReflections() const
{
	return Material->bUsePlanarForwardReflections;
}

bool FMaterialResource::IsNonmetal() const
{
	return (!Material->IsPropertyConnected(MP_Metallic) && !Material->IsPropertyConnected(MP_Specular));
}

bool FMaterialResource::UseLmDirectionality() const
{
	return Material->bUseLightmapDirectionality;
}

/**
 * Should shaders compiled for this material be saved to disk?
 */
bool FMaterialResource::IsPersistent() const { return true; }

FGuid FMaterialResource::GetMaterialId() const
{
	// It's possible for Material to become null due to AddReferencedObjects
	return Material ? Material->StateId : FGuid();
}

ETranslucencyLightingMode FMaterialResource::GetTranslucencyLightingMode() const
{
	return MaterialInstance ? MaterialInstance->GetTranslucencyLightingMode() : (ETranslucencyLightingMode)Material->TranslucencyLightingMode;
}

float FMaterialResource::GetOpacityMaskClipValue() const 
{
	return MaterialInstance ? MaterialInstance->GetOpacityMaskClipValue() : Material->GetOpacityMaskClipValue();
}

bool FMaterialResource::GetCastDynamicShadowAsMasked() const
{
	return MaterialInstance ? MaterialInstance->GetCastDynamicShadowAsMasked() : Material->GetCastDynamicShadowAsMasked();
}

EBlendMode FMaterialResource::GetBlendMode() const 
{
	// The owner's blend mode changes on the game thread before the shader map compiled for it reaches the rendering thread.
	if (IsInAnyRenderingThread())
	{
		const TOptional<EBlendMode> ShaderMapBlendMode = GetRenderingThreadBlendMode();
		if (ShaderMapBlendMode.IsSet())
		{
			return ShaderMapBlendMode.GetValue();
		}
	}
	return MaterialInstance ? MaterialInstance->GetBlendMode() : Material->GetBlendMode();
}

ERefractionMode FMaterialResource::GetRefractionMode() const
{
	return Material->RefractionMethod;
}

FMaterialShadingModelField FMaterialResource::GetShadingModels() const 
{
	return MaterialInstance ? MaterialInstance->GetShadingModels() : Material->GetShadingModels();
}

bool FMaterialResource::IsShadingModelFromMaterialExpression() const 
{
	return MaterialInstance ? MaterialInstance->IsShadingModelFromMaterialExpression() : Material->IsShadingModelFromMaterialExpression(); 
}

bool FMaterialResource::IsTwoSided() const 
{
	return MaterialInstance ? MaterialInstance->IsTwoSided() : Material->IsTwoSided();
}

bool FMaterialResource::IsThinSurface() const
{
	return MaterialInstance ? MaterialInstance->IsThinSurface() : Material->IsThinSurface();
}

bool FMaterialResource::IsDitheredLODTransition() const 
{
	if (!AllowDitheredLODTransition(GetShaderPlatform()))
	{
		return false;
	}

	return MaterialInstance ? MaterialInstance->IsDitheredLODTransition() : Material->IsDitheredLODTransition();
}

bool FMaterialResource::IsTranslucencyWritingCustomDepth() const
{
	// We cannot call UMaterial::IsTranslucencyWritingCustomDepth because we need to check the instance potentially overriden blend mode.
	return Material->AllowTranslucentCustomDepthWrites != 0 && IsTranslucentBlendMode(GetBlendMode());
}

bool FMaterialResource::IsTranslucencyWritingVelocity() const
{
	return MaterialInstance ? MaterialInstance->IsTranslucencyWritingVelocity() : Material->IsTranslucencyWritingVelocity();
}

bool FMaterialResource::IsTranslucencyVelocityFromDepth() const
{
	return MaterialInstance ? MaterialInstance->IsTranslucencyVelocityFromDepth() : Material->IsTranslucencyVelocityFromDepth();
}

bool FMaterialResource::IsTranslucencyWritingFrontLayerTransparency() const
{
	// We cannot call UMaterial::IsTranslucencyWritingFrontLayerTransparency because we need to check the instance potentially overriden blend mode and translucency lighting mode.
	const ETranslucencyLightingMode LightingMode = GetTranslucencyLightingMode();
	return IsTranslucentBlendMode(GetBlendMode())
		&& (LightingMode == TLM_Surface || LightingMode == TLM_SurfacePerPixelLighting)
		&& Material->bAllowFrontLayerTranslucency;
}

bool FMaterialResource::IsMasked() const 
{
	return MaterialInstance ? MaterialInstance->IsMasked() : Material->IsMasked();
}

bool FMaterialResource::IsDitherMasked() const 
{
	return Material->DitherOpacityMask && IsMasked();
}

bool FMaterialResource::AllowNegativeEmissiveColor() const 
{
	return Material->bAllowNegativeEmissiveColor;
}

bool FMaterialResource::IsDistorted() const { return Material->bUsesDistortion && IsTranslucentBlendMode(GetBlendMode()); }
ERefractionCoverageMode FMaterialResource::GetRefractionCoverageMode() const { return Material->RefractionCoverageMode; }
EPixelDepthOffsetMode FMaterialResource::GetPixelDepthOffsetMode() const { return Material->PixelDepthOffsetMode; }
float FMaterialResource::GetTranslucencyDirectionalLightingIntensity() const { return Material->TranslucencyDirectionalLightingIntensity; }
float FMaterialResource::GetTranslucentShadowDensityScale() const { return Material->TranslucentShadowDensityScale; }
float FMaterialResource::GetTranslucentSelfShadowDensityScale() const { return Material->TranslucentSelfShadowDensityScale; }
float FMaterialResource::GetTranslucentSelfShadowSecondDensityScale() const { return Material->TranslucentSelfShadowSecondDensityScale; }
float FMaterialResource::GetTranslucentSelfShadowSecondOpacity() const { return Material->TranslucentSelfShadowSecondOpacity; }
float FMaterialResource::GetTranslucentBackscatteringExponent() const { return Material->TranslucentBackscatteringExponent; }
FLinearColor FMaterialResource::GetTranslucentMultipleScatteringExtinction() const { return Material->TranslucentMultipleScatteringExtinction; }
float FMaterialResource::GetTranslucentShadowStartOffset() const { return Material->TranslucentShadowStartOffset; }
float FMaterialResource::GetRefractionDepthBiasValue() const { return Material->RefractionDepthBias; }
bool FMaterialResource::ShouldApplyFogging() const { return Material->bUseTranslucencyVertexFog; }
bool FMaterialResource::ShouldApplyCloudFogging() const { return Material->bApplyCloudFogging; }
bool FMaterialResource::ShouldAlwaysEvaluateWorldPositionOffset() const { return Material->bAlwaysEvaluateWorldPositionOffset; }
bool FMaterialResource::IsSky() const { return Material->bIsSky; }
bool FMaterialResource::AllowTranslucentLocalLightShadow() const { return Material->bAllowTranslucentLocalLightShadow; }
float FMaterialResource::GetTranslucentLocalLightShadowQuality() const { return Material->TranslucentLocalLightShadowQuality; }
float FMaterialResource::GetTranslucentDirectionalLightShadowQuality() const { return Material->TranslucentDirectionalLightShadowQuality; }
bool FMaterialResource::ComputeFogPerPixel() const {return Material->bComputeFogPerPixel;}
FString FMaterialResource::GetFriendlyName() const { return GetNameSafe(Material); } //avoid using the material instance name here, we want materials that share a shadermap to also share a friendly name.
FString FMaterialResource::GetAssetName() const { return MaterialInstance ? GetNameSafe(MaterialInstance) : GetNameSafe(Material); }

FDisplacementScaling FMaterialResource::GetDisplacementScaling() const
{
	return GetMaterialInterface()->GetDisplacementScaling();
}

bool FMaterialResource::IsDisplacementFadeEnabled() const
{
	return GetMaterialInterface()->IsDisplacementFadeEnabled();
}

FDisplacementFadeRange FMaterialResource::GetDisplacementFadeRange() const
{
	return GetMaterialInterface()->GetDisplacementFadeRange();
}

uint32 FMaterialResource::GetMaterialDecalResponse() const
{
	return Material->GetMaterialDecalResponse();
}

bool FMaterialResource::HasBaseColorConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_BaseColor);
}

bool FMaterialResource::HasNormalConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_Normal);
}

bool FMaterialResource::HasRoughnessConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_Roughness);
}

bool FMaterialResource::HasSpecularConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_Specular);
}

bool FMaterialResource::HasMetallicConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_Metallic);
}

bool FMaterialResource::HasEmissiveColorConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_EmissiveColor);
}

bool FMaterialResource::HasAnisotropyConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_Anisotropy);
}

bool FMaterialResource::HasAmbientOcclusionConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_AmbientOcclusion);
}

bool FMaterialResource::HasDisplacementConnected() const
{
	return GetCachedExpressionData().IsPropertyConnected(MP_Displacement);
}

bool FMaterialResource::IsSubstrateMaterial() const
{
	const bool bSubstrateEnabled						= Substrate::IsSubstrateEnabled();
	const bool bSubstrateHiddenMaterialAssetConversion	= Substrate::IsHiddenMaterialAssetConversionEnabled();
	const bool bIsSubstrateBlendableGBufferEnabled		= Substrate::IsSubstrateBlendableGBufferEnabled(GetShaderPlatform());

	// Material not using Substrate code must be reported as non-substrate because the translucent blend mode needs to be different. Must match bSubstrateMaterialUsesLegacyMaterialCompilation from HLSLMaterialTranslator.
	const bool bIsSubstrateMaterialCompiledAsLegacy		= bSubstrateEnabled && bSubstrateHiddenMaterialAssetConversion && bIsSubstrateBlendableGBufferEnabled && !HasMaterialPropertyConnected(MP_FrontMaterial);

	return bSubstrateEnabled && !bIsSubstrateMaterialCompiledAsLegacy;
}

bool FMaterialResource::HasMaterialPropertyConnected(EMaterialProperty In) const
{
	// SUBSTRATE_TODO: temporary validation until we have converted all domains
	const bool bIsSubstrateSupportedDomain = 
		Material->MaterialDomain == MD_PostProcess || 
		Material->MaterialDomain == MD_LightFunction ||
		Material->MaterialDomain == MD_DeferredDecal || 
		Material->MaterialDomain == MD_Surface ||
		Material->MaterialDomain == MD_Volume ||
		Material->MaterialDomain == MD_UI;

	if (Substrate::IsSubstrateEnabled() && bIsSubstrateSupportedDomain)
	{
		if (In == MP_AmbientOcclusion)
		{
			// AO is specified on the root node so use the regular accessor.
			return Material->HasAmbientOcclusionConnected();
		}
		// Substrate material traversal is cached as this is an expensive operation
		return Material->IsPropertyConnected(In);
	}
	else
	{
		switch (In)
		{
		case MP_EmissiveColor: 		return Material->HasEmissiveColorConnected();
		case MP_Opacity: 			return Material->HasEmissiveColorConnected();
		case MP_BaseColor: 			return Material->HasBaseColorConnected();
		case MP_Normal: 			return Material->HasNormalConnected();
		case MP_Roughness: 			return Material->HasRoughnessConnected();
		case MP_Specular: 			return Material->HasSpecularConnected();
		case MP_Metallic: 			return Material->HasMetallicConnected();
		case MP_Anisotropy: 		return Material->HasAnisotropyConnected();
		case MP_AmbientOcclusion: 	return Material->HasAmbientOcclusionConnected();
		}
	}
	return false;
}

bool FMaterialResource::RequiresSynchronousCompilation() const
{
	return Material->IsDefaultMaterial();
}

bool FMaterialResource::IsDefaultMaterial() const
{
	return Material->IsDefaultMaterial();
}

int32 FMaterialResource::GetNumCustomizedUVs() const
{
	return Material->NumCustomizedUVs;
}

int32 FMaterialResource::GetNumMaterialCacheTags() const
{
	return GetUniforms().GetMaterialCacheTagStacks().Num();
}

int32 FMaterialResource::GetBlendableLocation() const
{
	return Material->BlendableLocation;
}

int32 FMaterialResource::GetBlendablePriority() const
{
	return Material->BlendablePriority;
}

bool FMaterialResource::GetBlendableOutputAlpha() const
{
	return Material->IsPostProcessMaterialOutputingAlpha();
}

bool FMaterialResource::GetDisablePreExposureScale() const
{
	return GetMaterialDomain() == MD_PostProcess && Material->bDisablePreExposureScale;
}

bool FMaterialResource::IsStencilTestEnabled() const
{
	return GetMaterialDomain() == MD_PostProcess && Material->bEnableStencilTest;
}

uint32 FMaterialResource::GetStencilRefValue() const
{
	return GetMaterialDomain() == MD_PostProcess ? Material->StencilRefValue : 0;
}

int32 FMaterialResource::GetNeuralProfileId() const
{ 
	return GetMaterialDomain() == MD_PostProcess ? Material->NeuralProfileId : INDEX_NONE;
}

bool FMaterialResource::HasSubstrateRoughnessTracking() const
{ 
	return Material->HasSubstrateRoughnessTracking();
}

uint32 FMaterialResource::GetStencilCompare() const
{
	return GetMaterialDomain() == MD_PostProcess ? uint32(Material->StencilCompare.GetValue()) : 0;
}

bool FMaterialResource::HasPerInstanceCustomData() const
{
	return GetCachedExpressionData().bHasPerInstanceCustomData;
}

bool FMaterialResource::HasPerInstanceRandom() const
{
	return GetCachedExpressionData().bHasPerInstanceRandom;
}

bool FMaterialResource::HasVertexInterpolator() const
{
	return GetCachedExpressionData().bHasVertexInterpolator;
}

bool FMaterialResource::HasRuntimeVirtualTextureOutput() const
{
	return GetCachedExpressionData().bHasRuntimeVirtualTextureOutput;
}

bool FMaterialResource::HasFirstPersonOutput() const
{
	return GetCachedExpressionData().bHasFirstPersonOutput;
}

bool FMaterialResource::CastsRayTracedShadows() const
{
	return Material->bCastRayTracedShadows;
}

bool FMaterialResource::IsTessellationEnabled() const
{
	return GetMaterialInterface()->IsTessellationEnabled();
}

bool FMaterialResource::HasRenderTracePhysicalMaterialOutputs() const
{
	return UE::Materials::GetMaterialHost().HasRenderTracePhysicalMaterialOutputs(*Material);
}

uint16 FMaterialResource::GetPreshaderGap() const
{
	return Material->PreshaderGap;
}

UMaterialInterface* FMaterialResource::GetMaterialInterface() const 
{ 
	return MaterialInstance ? (UMaterialInterface*)MaterialInstance : (UMaterialInterface*)Material;
}

#if WITH_EDITOR
void FMaterialResource::GetShaderTags(TArray<FName>& OutShaderTags) const
{
	const FMaterialCachedExpressionData& CachedExpressionData = GetMaterialInterface()->GetCachedExpressionData();
	OutShaderTags.Append(CachedExpressionData.EditorOnlyData->ShaderTags);
}

EMaterialTranslateValidationFlags FMaterialResource::GetMaterialTranslateValidationFlags() const
{
	return UE::Materials::GetMaterialBuildHost().FMaterialResource_GetMaterialTranslateValidationFlags(*this);
}

void FMaterialResource::NotifyCompilationFinished()
{
	UMaterial::NotifyCompilationFinished(MaterialInstance ? (UMaterialInterface*)MaterialInstance : (UMaterialInterface*)Material);
}

FName FMaterialResource::GetAssetPath() const
{
	FName OutermostName;
	if (MaterialInstance)
	{
		OutermostName = MaterialInstance->GetOutermost()->GetFName();
	}
	else if (Material)
	{
		OutermostName = Material->GetOutermost()->GetFName();
	}
	else
	{
		// neither is known
		return NAME_None;
	}

	return OutermostName;
}

bool FMaterialResource::IsUsingNewHLSLGenerator() const
{
	if (Material)
	{
		return Material->IsUsingNewHLSLGenerator();
	}
	return false;
}

bool FMaterialResource::CheckInValidStateForCompilation(FMaterialCompiler* Compiler) const
{
	return UE::Materials::GetMaterialBuildHost().FMaterialResource_CheckInValidStateForCompilation(*this, Compiler);
}

void FMaterial::AppendCompileStateDebugInfo(FStringBuilderBase& OutDebugInfo) const
{
	UE::Materials::GetMaterialBuildHost().FMaterial_AppendCompileStateDebugInfo(*this, OutDebugInfo);
}

#endif

FString FMaterialResource::GetFullPath() const
{
	if (MaterialInstance)
	{
		return MaterialInstance->GetPathName();
	}
	if (Material)
	{
		return Material->GetPathName();
	}

	return FString();
}

void FMaterialResource::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	TSet<const FMaterialShaderMap*> UniqueShaderMaps;
	UniqueShaderMaps.Add(GetGameThreadShaderMap());

	for (TSet<const FMaterialShaderMap*>::TConstIterator It(UniqueShaderMaps); It; ++It)
	{
		const FMaterialShaderMap* MaterialShaderMap = *It;
		if (MaterialShaderMap)
		{
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(MaterialShaderMap->GetFrozenContentSize());

			const FShaderMapResource* Resource = MaterialShaderMap->GetResource();
			if (Resource)
			{
				CumulativeResourceSize.AddDedicatedSystemMemoryBytes(Resource->GetSizeBytes());
			}
		}
	}
}

#if UE_CHECK_FMATERIAL_LIFETIME
uint32 FMaterial::AddRef() const
{
	const int32 Refs = NumDebugRefs.Increment();
	UE_CLOGF(Refs <= 0, LogMaterial, Fatal, "FMaterial::AddRef, Invalid NumDebugRefs %d", Refs);
	UE_CLOGF(Refs > 5000, LogMaterial, Warning, "FMaterial::AddRef, Suspicious NumDebugRefs %d", Refs);
	return uint32(Refs);
}

uint32 FMaterial::Release() const
{
	const int32 Refs = NumDebugRefs.Decrement();
	UE_CLOGF(Refs < 0, LogMaterial, Fatal, "FMaterial::Release, Invalid NumDebugRefs %d", Refs);
	UE_CLOGF(Refs > 5000, LogMaterial, Warning, "FMaterial::Release, Suspicious NumDebugRefs %d", Refs);
	return uint32(Refs);
}
#endif // UE_CHECK_FMATERIAL_LIFETIME

bool FMaterial::PrepareDestroy_GameThread()
{
	check(IsInGameThread());
	
	// Make local copy to make sure lock is held at short as possible
	TArray<FMaterialPSOPrecacheRequestID> TmpPrecachedPSORequestIDs;	
	{
		FScopeLock ScopeLock(&PrecachedPSORequestIDsCS);
		TmpPrecachedPSORequestIDs = MoveTemp(PrecachedPSORequestIDs);
		PrecachedPSORequestIDs.Empty();
	}
	UE::Materials::GetMaterialHost().ReleasePSOPrecacheData(TmpPrecachedPSORequestIDs);

#if WITH_EDITOR
	UE::Materials::GetMaterialBuildHost().FMaterial_PrepareDestroy_GameThread(*this);

	const bool bReleasedCompilingId = ReleaseGameThreadCompilingShaderMap();

	if (GIsEditor)
	{
		const FSetElementId FoundId = EditorLoadedMaterialResources.FindId(this);
		if (FoundId.IsValidId())
		{
			// Remove the material from EditorLoadedMaterialResources if found
			EditorLoadedMaterialResources.Remove(FoundId);
		}
	}

	return bReleasedCompilingId;
#else
	return false;
#endif
}

void FMaterial::PrepareDestroy_RenderThread()
{
	check(IsInRenderingThread());

#if WITH_EDITOR
	RenderingThreadCompilingShaderMapId = 0u;
	RenderingThreadPendingCompilerEnvironment.SafeRelease();
#endif
}

void FMaterial::DeferredDelete(FMaterial* InMaterial)
{
	if (InMaterial)
	{
		if (InMaterial->PrepareDestroy_GameThread())
		{
			TRefCountPtr<FMaterial> Material(InMaterial);
			ENQUEUE_RENDER_COMMAND(DeferredDestroyMaterial)([Material = MoveTemp(Material)](FRHICommandListImmediate& RHICmdList) mutable
			{
				FMaterial* MaterialToDelete = Material.GetReference();
				MaterialToDelete->PrepareDestroy_RenderThread();
				Material.SafeRelease();
				delete MaterialToDelete;
			});
		}
		else
		{
			delete InMaterial;
		}
	}
}

void FMaterial::DeleteMaterialsOnRenderThread(TArray<TRefCountPtr<FMaterial>>& MaterialsRenderThread)
{
	if (MaterialsRenderThread.Num() > 0)
	{
		ENQUEUE_RENDER_COMMAND(DeferredDestroyMaterialArray)([MaterialsRenderThread = MoveTemp(MaterialsRenderThread)](FRHICommandListImmediate& RHICmdList) mutable
		{
			for (TRefCountPtr<FMaterial>& Material : MaterialsRenderThread)
			{
				FMaterial* MaterialToDestroy = Material.GetReference();
				MaterialToDestroy->PrepareDestroy_RenderThread();
				Material.SafeRelease();
				delete MaterialToDestroy;
			}
		});
	}
}

/**
 * Destructor
 */
FMaterial::~FMaterial()
{
#if WITH_ODSC
	UE::Materials::GetMaterialHost().UnregisterODSCMaterialName(this);
#endif

#if WITH_EDITOR
	check(GameThreadCompilingShaderMapId == 0u);
	check(RenderingThreadCompilingShaderMapId == 0u);
	check(!RenderingThreadPendingCompilerEnvironment.IsValid());
#endif // WITH_EDITOR

#if UE_CHECK_FMATERIAL_LIFETIME
	const uint32 NumRemainingRefs = GetRefCount();
	UE_CLOGF(NumRemainingRefs > 0u, LogMaterial, Fatal, "%ls Leaked %d refs", *GetDebugName(), NumRemainingRefs);
#endif // UE_CHECK_FMATERIAL_LIFETIME

#if WITH_EDITOR
	checkf(!EditorLoadedMaterialResources.Contains(this), TEXT("FMaterial is still in EditorLoadedMaterialResources when destroyed, should use FMaterial::DeferredDestroy to remove"));
#endif // WITH_EDITOR
}


/**
 * Caches the material shaders for this material with no static parameters on the given platform.
 * This is used by material resources of UMaterials.
 */
bool FMaterial::CacheShaders(EShaderPlatform Platform, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform)
{
	return CacheShaders(PrecompileMode, TargetPlatform);
}

bool FMaterial::CacheShaders(EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform)
{
#if WITH_EDITOR
	// Before building the id: that reads the uniform expressions, which would finish the superseded cache.
	CancelSupersededPendingCache();
#endif

	FAllowCachingStaticParameterValues AllowCachingStaticParameterValues(*this);
	FMaterialShaderMapId NoStaticParametersId;
	BuildShaderMapId(NoStaticParametersId, TargetPlatform);
	return CacheShaders(NoStaticParametersId, PrecompileMode, TargetPlatform);
}

/**
 * Caches the material shaders for the given static parameter set and platform.
 * This is used by material resources of UMaterialInstances.
 */
#if WITH_EDITOR
void FMaterial::BeginCacheShaders(const FMaterialShaderMapId& ShaderMapId, EShaderPlatform Platform, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback)
{
	BeginCacheShaders(ShaderMapId, PrecompileMode, TargetPlatform, MoveTemp(CompletionCallback));
}
#else
bool FMaterial::CacheShaders(const FMaterialShaderMapId & ShaderMapId, EShaderPlatform Platform, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform * TargetPlatform)
{
	return CacheShaders(ShaderMapId, PrecompileMode, TargetPlatform);
}
#endif

#if WITH_EDITOR
void FMaterial::BeginCacheShaders(const FMaterialShaderMapId& ShaderMapId, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void (bool bSuccess)>&& CompletionCallback)
{
	UE::Materials::GetMaterialBuildHost().FMaterial_BeginCacheShaders(*this, ShaderMapId, PrecompileMode, TargetPlatform, MoveTemp(CompletionCallback));
}
#else
bool FMaterial::CacheShaders(const FMaterialShaderMapId& ShaderMapId, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::CacheShaders);
	UE_CLOGF(!ShaderMapId.IsValid(), LogMaterial, Warning, "Invalid shader map ID caching shaders for '%ls', will use default material.", *GetFriendlyName());

	// If we loaded this material with inline shaders, use what was loaded (GameThreadShaderMap) instead of looking in the DDC
	if (bContainsInlineShaders)
	{
		TRefCountPtr<FMaterialShaderMap> ExistingShaderMap = nullptr;

		if (GameThreadShaderMap)
		{
			// Note: in the case of an inlined shader map, the shadermap Id will not be valid because we stripped some editor-only data needed to create it
			// Get the shadermap Id from the shadermap that was inlined into the package, if it exists
			ExistingShaderMap = FMaterialShaderMap::FindId(GameThreadShaderMap->GetShaderMapId(), GetShaderPlatform());
			if (ExistingShaderMap && ExistingShaderMap->HasOrphanedResource())
			{
				UE_LOGF(LogMaterial, Log, "Material '%ls' is not reusing the cached shader map because its shader library resource was orphaned by a library close, the inlined shader map is registered instead", *GetFriendlyName());
				ExistingShaderMap = nullptr;
			}
		}

		// Re-use an identical shader map in memory if possible, removing the reference to the inlined shader map
		if (ExistingShaderMap)
		{
			SetGameThreadShaderMap(ExistingShaderMap);
		}
		else if (GameThreadShaderMap)
		{
			// We are going to use the inlined shader map, register it so it can be re-used by other materials
			UpdateInlineShaderMapIsComplete();
			GameThreadShaderMap->Register(GetShaderPlatform());
		}
	}

	UMaterialInterface* MaterialInterface = GetMaterialInterface();
	const bool bMaterialInstance = MaterialInterface && MaterialInterface->IsA(UMaterialInstance::StaticClass());
	const bool bRequiredComplete = !bMaterialInstance && IsRequiredComplete();

	bool bShaderMapValid = (bool)GameThreadShaderMap;
	if (bShaderMapValid && bRequiredComplete)
	{
		// Special engine materials (default materials) are required to be complete
		bool bAssumeShaderMapIsComplete = false;
#if UE_BUILD_SHIPPING || UE_BUILD_TEST
		bAssumeShaderMapIsComplete = FPlatformProperties::RequiresCookedData();
#endif
		bShaderMapValid = bAssumeShaderMapIsComplete || GameThreadShaderMap->IsComplete(this, false);
	}

	if (!bShaderMapValid)
	{
		// if we can't compile shaders, fall into the requires cooked path
		if (bContainsInlineShaders || FPlatformProperties::RequiresCookedData() || !AllowShaderCompiling())
		{
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
			// There are two mitigation cases here:
			// - The secondary feature level does not have cooked shaders for this material. Bail from RFLS if we are still PreInit.
			// - The quality level and feature level are out of sync, leaving the primary without a shader map to draw with. Try to "borrow" from another quality level.
			FMaterialShaderMap* FLSwitchBorrowedMap = nullptr;
			bool bFLSwitchHandledNonFatally = false;
			if (bRequiredComplete && AllowRuntimeFeatureLevelSwitch()
				&& GetShaderPlatform() == GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1]
				&& IsRuntimeFeatureLevelSwitchSecondaryPlatform(GetShaderPlatform()) && GetShaderPlatform() != GMaxRHIShaderPlatform)
			{
				// RFLS enabled and secondary platform confirmed.
				UE_LOGF(LogMaterial, Warning, "FLSwitch: required-complete material %ls has no complete shader map for secondary platform %ls; it will not render at that feature level",
					*GetFriendlyName(), *LexToString(GetShaderPlatform()));
				bFLSwitchHandledNonFatally = true;
				// If we are in PreInit, we are still able to cancel RFLS.
				if (GRuntimeFeatureLevelOverride != ERHIFeatureLevel::Num && !UE::Materials::GetMaterialHost().IsEngineInitialized())
				{
					UE_LOGF(LogMaterial, Warning, "FLSwitch: clearing the pending boot feature-level override - the secondary platform is missing required-complete material shaders");
					GRuntimeFeatureLevelOverride = ERHIFeatureLevel::Num;
				}
				else if (GRuntimeFeatureLevelOverride == ERHIFeatureLevel::ES3_1)
				{
					// Otherwise, print an error and expect draw-time failure.
					UE_LOGF(LogMaterial, Error, "FLSwitch: required-complete material %ls is missing its secondary shader map while that level is pending or active", *GetFriendlyName());
				}
			}
			else if (bRequiredComplete && AllowRuntimeFeatureLevelSwitch() && GetShaderPlatform() == GMaxRHIShaderPlatform
				&& IsRuntimeFeatureLevelSwitchSecondaryPlatform(GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1])
				&& GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1] != GMaxRHIShaderPlatform)
			{
				// Look for a shader map to borrow from another quality level if we are in an inconsistent feature/quality level state during transition.
				if (UMaterialInterface* OwnerMI = GetMaterialInterface())
				{
					// Don't borrow from the Num slot, let bAllowDefaultQuality manage that.
					for (int32 QualityIndex = 0; QualityIndex < EMaterialQualityLevel::Num && FLSwitchBorrowedMap == nullptr; ++QualityIndex)
					{
						const FMaterialResource* OtherResource = OwnerMI->GetMaterialResource(GetShaderPlatform(), (EMaterialQualityLevel::Type)QualityIndex);
						if (OtherResource && (const FMaterial*)OtherResource != this)
						{
							FMaterialShaderMap* CandidateMap = OtherResource->GetGameThreadShaderMap();
							if (CandidateMap && CandidateMap->IsComplete(this, true))
							{
								FLSwitchBorrowedMap = CandidateMap;
							}
						}
					}
				}
				if (FLSwitchBorrowedMap)
				{
					UE_LOGF(LogMaterial, Warning, "FLSwitch: required-complete material %ls has no cooked %ls shader map at the active quality; borrowing a complete map from another quality so the primary platform stays renderable",
						*GetFriendlyName(), *LexToString(GetShaderPlatform()));
					bFLSwitchHandledNonFatally = true;
				}
				// else: genuine cook failure.
			}
			if (!bFLSwitchHandledNonFatally)
#endif
			{
				if (bRequiredComplete)
				{
					UMaterialInterface* Interface = GetMaterialInterface();
					FString Instance;
					if (Interface)
					{
						Instance = Interface->GetPathName();
					}

					//assert if the default material's shader map was not found, since it will cause problems later
					UE_LOGF(LogMaterial, Fatal,"Failed to find shader map for default material %ls(%ls)! Please make sure cooking was successful (%ls inline shaders, %ls GTSM)",
						*GetFriendlyName(),
						*Instance,
						bContainsInlineShaders ? TEXT("Contains") : TEXT("No"),
						GameThreadShaderMap ? TEXT("has") : TEXT("null")
					);
				}
				else
				{
					UE_LOGF(LogMaterial, Log, "Can't compile %ls with cooked content, will use default material instead", *GetFriendlyName());
				}
			}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
			if (FLSwitchBorrowedMap)
			{
				SetGameThreadShaderMap(FLSwitchBorrowedMap);
				bShaderMapValid = true;
			}
			else
#endif
			{
				// Reset the shader map so the default material will be used.
				SetGameThreadShaderMap(nullptr);
			}
		}
		else
		{
			const bool bSkipCompilationForODSC = !IsRequiredComplete() && (UE::Materials::GetMaterialBuildHost().IsShaderCompilationSkipped() || !UE::Materials::GetMaterialBuildHost().IsMaterialMapDDCEnabled());
			// If we aren't actually generating shadermaps, don't print the debug message that we are generating shadermaps.
			if (!bSkipCompilationForODSC)
			{
				const TCHAR* ShaderMapCondition = GameThreadShaderMap ? TEXT("Incomplete") : TEXT("Missing");
				UE_LOGF(LogMaterial, Display, "%ls cached shader map for material %ls, compiling. %ls",
					ShaderMapCondition,
					*GetAssetName(),
					IsSpecialEngineMaterial() ? TEXT("Is special engine material.") : TEXT("")
				);
			}

			if (!bShaderMapValid)
			{
				// If it failed to compile the material, reset the shader map so the material isn't used.
				SetGameThreadShaderMap(nullptr);
			}
		}
	}

	return bShaderMapValid;
}
#endif


FCriticalSection FMaterial::PrecachedPSORequestIDsCS;

// Deprecated 5.7
FGraphEventArray FMaterial::CollectPSOs(ERHIFeatureLevel::Type InFeatureLevel, const FPSOPrecacheVertexFactoryDataList& VertexFactoryDataList, const FPSOPrecacheParams& PreCacheParams, EPSOPrecachePriority Priority, TArray<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequestIDs)
{
	return CollectPSOs(VertexFactoryDataList, PreCacheParams, Priority, OutMaterialPSORequestIDs);
}

FGraphEventArray FMaterial::CollectPSOs(const FPSOPrecacheVertexFactoryDataList& VertexFactoryDataList, const FPSOPrecacheParams& PreCacheParams, EPSOPrecachePriority Priority, TArray<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequestIDs)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::CollectPSOs);
	
	FGraphEventArray GraphEvents;
	if (GameThreadShaderMap == nullptr)
	{
		return GraphEvents;
	}

	for (const FPSOPrecacheVertexFactoryData& VFData : VertexFactoryDataList)
	{
		if (!VFData.VertexFactoryType->SupportsPSOPrecaching())
		{
			continue;
		}

		FMaterialPSOPrecacheRequestID RequestID = UE::Materials::GetMaterialHost().PrecacheMaterialPSOs(FeatureLevel, this, VFData, PreCacheParams, Priority, GraphEvents);
		if (RequestID != INDEX_NONE)
		{
			OutMaterialPSORequestIDs.AddUnique(RequestID);

			// Verified in game thread above
			FScopeLock ScopeLock(&PrecachedPSORequestIDsCS);
			PrecachedPSORequestIDs.AddUnique(RequestID);
		}
	}
	return GraphEvents;
}

TArray<FMaterialPSOPrecacheRequestID> FMaterial::GetMaterialPSOPrecacheRequestIDs() const
{
	TArray<FMaterialPSOPrecacheRequestID> TmpPrecachedPSORequestIDs;
	{
		FScopeLock ScopeLock(&PrecachedPSORequestIDsCS);
		TmpPrecachedPSORequestIDs = PrecachedPSORequestIDs;
	}
	return TmpPrecachedPSORequestIDs;
}

void FMaterial::ClearPrecachedPSORequestIDs()
{
	FScopeLock ScopeLock(&PrecachedPSORequestIDsCS);
	PrecachedPSORequestIDs.Empty();
}


/**
 * Should the shader for this material with the given platform, shader type and vertex 
 * factory type combination be compiled
 *
 * @param ShaderType	Which shader is being compiled
 * @param VertexFactory	Which vertex factory is being compiled (can be NULL)
 *
 * @return true if the shader should be compiled
 */
// Deprecated 5.7
bool FMaterial::ShouldCache(EShaderPlatform Platform, const FShaderType* ShaderType, const FVertexFactoryType* VertexFactoryType) const
{
	return ShouldCache(ShaderType, VertexFactoryType);
}

bool FMaterial::ShouldCache(const FShaderType* ShaderType, const FVertexFactoryType* VertexFactoryType) const
{
	return true;
}

// Deprecated in 5.7
bool FMaterial::ShouldCachePipeline(EShaderPlatform Platform, const FShaderPipelineType* PipelineType, const FVertexFactoryType* VertexFactoryType) const
{
	return ShouldCachePipeline(PipelineType, VertexFactoryType);
}

bool FMaterial::ShouldCachePipeline(const FShaderPipelineType* PipelineType, const FVertexFactoryType* VertexFactoryType) const
{
	for (const FShaderType* ShaderType : PipelineType->GetStages())
	{
		if (!ShouldCache(ShaderType, VertexFactoryType))
		{
			return false;
		}
	}

	// Only include the pipeline if all shaders should be cached
	return true;
}

/**
 * Finds the shader matching the template type and the passed in vertex factory, asserts if not found.
 */
TShaderRef<FShader> FMaterial::GetShader(FMeshMaterialShaderType* ShaderType, FVertexFactoryType* VertexFactoryType, int32 PermutationId, bool bFatalIfMissing) const
{
#if WITH_EDITOR && DO_CHECK
	// Attempt to get some more info for a rare crash (UE-35937)
	FMaterialShaderMap* GameThreadShaderMapPtr = GameThreadShaderMap;
	checkf( RenderingThreadShaderMap, TEXT("RenderingThreadShaderMap was NULL (GameThreadShaderMap is %p). This may relate to bug UE-35937"), GameThreadShaderMapPtr );
#endif
	const FMeshMaterialShaderMap* MeshShaderMap = RenderingThreadShaderMap->GetMeshShaderMap(VertexFactoryType);
	FShader* Shader = MeshShaderMap ? MeshShaderMap->GetShader(ShaderType, PermutationId) : nullptr;
	if (!Shader)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::GetShader);

		if (bFatalIfMissing)
		{
			auto noinline_lambda = [&](...) FORCENOINLINE
			{
				// we don't care about thread safety because we are about to crash 
				const auto CachedGameThreadShaderMap = GameThreadShaderMap;
				const auto CachedGameMeshShaderMap = CachedGameThreadShaderMap ? CachedGameThreadShaderMap->GetMeshShaderMap(VertexFactoryType) : nullptr;
				bool bShaderWasFoundInGameShaderMap = CachedGameMeshShaderMap && CachedGameMeshShaderMap->GetShader(ShaderType, PermutationId) != nullptr;
				const FMaterialCompilationOutput& CompilationOutput = RenderingThreadShaderMap->GetCompilationOutput();

				// Get the ShouldCache results that determine whether the shader should be compiled
				auto ShaderPermutation = RenderingThreadShaderMap->GetPermutationFlags();
				bool bMaterialShouldCache = ShouldCache(ShaderType, VertexFactoryType);
				bool bVFShouldCache = FMeshMaterialShaderType::ShouldCompileVertexFactoryPermutation(GetShaderPlatform(), FCompilationShaderParameters(this, CompilationOutput), VertexFactoryType, ShaderType, ShaderPermutation);
				bool bShaderShouldCache = ShaderType->ShouldCompilePermutation(GetShaderPlatform(), FCompilationShaderParameters(this, CompilationOutput), VertexFactoryType, PermutationId, ShaderPermutation);
				FString MaterialUsage = GetMaterialUsageDescription();

				int BreakPoint = 0;

				// Assert with detailed information if the shader wasn't found for rendering.  
				// This is usually the result of an incorrect ShouldCache function.
				UE_LOGF(LogMaterial, Error,
					"Couldn't find Shader (%ls, %d) for Material Resource %ls!\n"
					"		RenderMeshShaderMap %d, RenderThreadShaderMap %d\n"
					"		GameMeshShaderMap %d, GameThreadShaderMap %d, bShaderWasFoundInGameShaderMap %d\n"
					"		With VF=%ls, Platform=%ls\n"
					"		ShouldCache: Mat=%u, VF=%u, Shader=%u \n"
					"		MaterialUsageDesc: %ls",
					ShaderType->GetName(), PermutationId, *GetFriendlyName(),
					MeshShaderMap != nullptr, RenderingThreadShaderMap != nullptr,
					CachedGameMeshShaderMap != nullptr, CachedGameThreadShaderMap != nullptr, bShaderWasFoundInGameShaderMap,
					VertexFactoryType->GetName(), *LegacyShaderPlatformToShaderFormat(GetShaderPlatform()).ToString(),
					bMaterialShouldCache, bVFShouldCache, bShaderShouldCache,
					*MaterialUsage
				);

				if (MeshShaderMap)
				{
					TMap<FHashedName, TShaderRef<FShader>> List;
					MeshShaderMap->GetShaderList(*RenderingThreadShaderMap, List);

					for (const auto& ShaderPair : List)
					{
						FString TypeName = ShaderPair.Value.GetType()->GetName();
						UE_LOGF(LogMaterial, Error, "ShaderType found in MaterialMap: %ls", *TypeName);
					}
				}

				UE_LOGF(LogMaterial, Fatal, "Fatal Error Material not found");
			};
			noinline_lambda();
		}

		return TShaderRef<FShader>();
	}

	return TShaderRef<FShader>(Shader, *RenderingThreadShaderMap);
}

void FMaterial::GetOutputPrecision(EShaderPlatform ShaderPlatform, EMaterialFloatPrecisionMode FloatPrecisionMode, bool& FullFloatPrecision, bool& FullPrecisionInMaterial)
{
	if (FloatPrecisionMode != EMaterialFloatPrecisionMode::MFPM_Default)
	{
		FullPrecisionInMaterial = (FloatPrecisionMode == EMaterialFloatPrecisionMode::MFPM_Full_MaterialExpressionOnly);
		FullFloatPrecision = (FloatPrecisionMode == EMaterialFloatPrecisionMode::MFPM_Full);
	}
	else
	{
		const UE::ShaderCompiler::EShaderFloatPrecisionOverride DefaultPrecision = UE::ShaderCompiler::GetDefaultShaderFloatPrecisionOverride(ShaderPlatform);
		FullPrecisionInMaterial = (DefaultPrecision == UE::ShaderCompiler::EShaderFloatPrecisionOverride::Full_MaterialExpressionsOnly);
		FullFloatPrecision = (DefaultPrecision == UE::ShaderCompiler::EShaderFloatPrecisionOverride::Full);
	}
}

TRACE_DECLARE_ATOMIC_INT_COUNTER(Shaders_OnDemandShaderRequests, TEXT("Shaders/OnDemandShaderRequests"));

bool FMaterial::TryGetShaders(const FMaterialShaderTypes& InTypes, const FVertexFactoryType* InVertexFactoryType, FMaterialShaders& OutShaders) const
{
	// TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::TryGetShaders); // <-- disabled by default due to verbosity (hundreds of calls per frame)


	const bool bIsInGameThread = (IsInGameThread() || IsInParallelGameThread());
	const FMaterialShaderMap* ShaderMap = bIsInGameThread ? GameThreadShaderMap : RenderingThreadShaderMap;
	const bool bShaderMapComplete = bIsInGameThread ? IsGameThreadShaderMapComplete() : IsRenderingThreadShaderMapComplete();
#if WITH_EDITOR
	// Must pair with the per-thread compiling shader map id used below. The rendering thread copy is published by a render command,
	// so the game thread can see GameThreadCompilingShaderMapId set while RenderingThreadPendingCompilerEnvironment is still null.
	const TRefCountPtr<FSharedShaderCompilerEnvironment>& PendingCompilerEnvironment = bIsInGameThread ? GameThreadPendingCompilerEnvironment : RenderingThreadPendingCompilerEnvironment;
#endif // WITH_EDITOR

	if (ShaderMap == nullptr)
	{
		return false;
	}

#if WITH_ODSC || WITH_EDITOR
	// Shaders that a cooked map lacks come from the on-demand provider.
	IMaterialOnDemandShaderProvider* OnDemandProvider = ShaderMap->GetShaderMapId().IsCookedId() ? UE::MaterialOnDemandShaders::GetProvider() : nullptr;
	const bool bShouldForceRecompile = OnDemandProvider && OnDemandProvider->ShouldForceRecompile(*ShaderMap, *this);
	const bool bUseDefaultMaterialOnRecompile = OnDemandProvider && OnDemandProvider->FallBackWhileRequestPending();
#else
	constexpr IMaterialOnDemandShaderProvider* OnDemandProvider = nullptr;
	constexpr bool bShouldForceRecompile = false;
	constexpr bool bUseDefaultMaterialOnRecompile = false;
#endif

	OutShaders.ShaderMap = ShaderMap;
	const EShaderPermutationFlags PermutationFlags = ShaderMap->GetPermutationFlags();
	const FShaderMapContent* ShaderMapContent = InVertexFactoryType
		? static_cast<const FShaderMapContent*>(ShaderMap->GetMeshShaderMap(InVertexFactoryType))
		: static_cast<const FShaderMapContent*>(ShaderMap->GetContent());

	const FMaterialCompilationOutput& CompilationOutput = ShaderMap->GetCompilationOutput();

#if WITH_EDITOR
	TArray<TRefCountPtr<FShaderCommonCompileJob>> CompileJobs;
#endif
	bool bMissingShader = false;

	auto MakeOnDemandRequest = [this, ShaderMap, InVertexFactoryType](const FShaderPipelineType* PipelineType, TConstArrayView<const FShaderType*> ShaderTypes, int32 PermutationId)
	{
		return FMaterialOnDemandShaderRequest{ *this, *ShaderMap, InVertexFactoryType, PipelineType, ShaderTypes, PermutationId };
	};

	if (InTypes.PipelineType && RHISupportsShaderPipelines(GetShaderPlatform()) && UseShaderPipelines(GetShaderPlatform()))
	{
		FShaderPipeline* Pipeline = ShaderMapContent ? ShaderMapContent->GetShaderPipeline(InTypes.PipelineType) : nullptr;
		if (Pipeline)
		{
			OutShaders.Pipeline = Pipeline;
			for (int32 FrequencyIndex = 0; FrequencyIndex < SF_NumGraphicsFrequencies; ++FrequencyIndex)
			{
				const FShaderType* ShaderType = InTypes.ShaderType[FrequencyIndex];
				FShader* Shader = Pipeline->GetShader((EShaderFrequency)FrequencyIndex);
				if (Shader)
				{
					check(Shader->GetType(ShaderMap->GetPointerTable()) == ShaderType);
					OutShaders.Shaders[FrequencyIndex] = Shader;
				}
				else
				{
					check(!ShaderType);
				}
			}
		}

		bool bRequestNewCompilation = (Pipeline == nullptr) || bShouldForceRecompile;
		if (OnDemandProvider && bRequestNewCompilation
			&& OnDemandProvider->IsRequestPending(MakeOnDemandRequest(InTypes.PipelineType, InTypes.PipelineType->GetStages(), kUniqueShaderPermutationId)))
		{
			bRequestNewCompilation = false;
			bMissingShader |= ((Pipeline == nullptr) || bUseDefaultMaterialOnRecompile);
		}

        // we don't do 'else' here because when bShouldForceRecompile is true, we still want to use the current 
        // pipeline until we have a new one ready. The ODSC server might fail to find the right shader, and this might
        // skew results when doing some A/B comparisons		
		if (bRequestNewCompilation)
		{
			if (InTypes.PipelineType->ShouldOptimizeUnusedOutputs(GetShaderPlatform()))
			{
    		    bMissingShader |= ((Pipeline == nullptr) || bUseDefaultMaterialOnRecompile);

#if WITH_EDITOR || WITH_ODSC
				for (const FShaderType* ShaderType : InTypes.PipelineType->GetStages())
				{
					const int32 PermutationId = InTypes.PermutationId[ShaderType->GetFrequency()];

					if (!ShouldCacheShaderType(ShaderType, InVertexFactoryType, PermutationId, PermutationFlags, CompilationOutput))
					{
						return false;
					}
				}
#endif // WITH_EDITOR || WITH_ODSC

				if (OnDemandProvider)
				{
					OnDemandProvider->RequestShaders(MakeOnDemandRequest(InTypes.PipelineType, InTypes.PipelineType->GetStages(), kUniqueShaderPermutationId));
				}
				else
				{
#if WITH_EDITOR
					const uint32 CompilingShaderMapId = bIsInGameThread ? GameThreadCompilingShaderMapId : RenderingThreadCompilingShaderMapId;
					if (CompilingShaderMapId == 0u)
					{
						const FMaterialShaderMapId& LoadedShaderMapId = ShaderMap->GetShaderMapId();
						if (!QueueRecompileIfMissingLateType(LoadedShaderMapId, this, InVertexFactoryType))
						{
							QueueRecompileIfMissingLateType(LoadedShaderMapId, this, InTypes.PipelineType);
						}
					}
					// Late types are never compiled into a map on demand: a map whose id has them compiles them anyway, and one compiling
					// from an older id is recompiled once it is loaded, above.
					const bool bLateRequest = GAllowLateShaderRegistration
						&& ((InVertexFactoryType && IsLateRegisteredVertexFactoryType(InVertexFactoryType)) || IsLateRegisteredShaderPipelineType(InTypes.PipelineType));
					if (CompilingShaderMapId != 0u && !bLateRequest)
					{
						if (!bShaderMapComplete)
						{
							if (InVertexFactoryType)
							{
								FMeshMaterialShaderType::BeginCompileShaderPipeline(
									EShaderCompileJobPriority::ForceLocal, 
									CompilingShaderMapId, 
									kUniqueShaderPermutationId, 
									ShaderPlatform, 
									PermutationFlags, 
									this,
									ShaderMap->GetCompilationOutput(),
									PendingCompilerEnvironment,
									InVertexFactoryType,
									InTypes.PipelineType,
									CompileJobs,
									GetDebugGroupName(),
									nullptr, 
									nullptr);
							}
							else
							{
								FMaterialShaderType::BeginCompileShaderPipeline(
									EShaderCompileJobPriority::ForceLocal, 
									CompilingShaderMapId, 
									ShaderPlatform, 
									PermutationFlags, 
									this,
									ShaderMap->GetCompilationOutput(),
									PendingCompilerEnvironment,
									InTypes.PipelineType,
									CompileJobs,
									GetDebugGroupName(),
									nullptr, 
									nullptr);
							}
						}
					}
#endif // WITH_EDITOR
				}
			}
		}
	}
	else
	{
		for (int32 FrequencyIndex = 0; FrequencyIndex < SF_NumFrequencies; ++FrequencyIndex)
		{
			const FShaderType* ShaderType = InTypes.ShaderType[FrequencyIndex];
			if (ShaderType)
			{
				const int32 PermutationId = InTypes.PermutationId[FrequencyIndex];
				FShader* Shader = ShaderMapContent ? ShaderMapContent->GetShader(ShaderType, PermutationId) : nullptr;
				if (Shader)
				{
					OutShaders.Shaders[FrequencyIndex] = Shader;
				}
		        // we don't do 'else' here because when bShouldForceRecompile is true, we still want to use the current 
		        // shader until we have a new one ready. The ODSC server might fail to find the right shader, and this might
		        // skew results when doing some A/B comparisons		

				bool bRequestNewCompilation = (Shader == nullptr) || bShouldForceRecompile;
				if (OnDemandProvider && bRequestNewCompilation
					&& OnDemandProvider->IsRequestPending(MakeOnDemandRequest(nullptr, MakeArrayView(&ShaderType, 1), PermutationId)))
				{
    				bMissingShader |= ((Shader == nullptr) || bUseDefaultMaterialOnRecompile);
					bRequestNewCompilation = false;
				}

				if (bRequestNewCompilation)
				{
    				bMissingShader |= ((Shader == nullptr) || bUseDefaultMaterialOnRecompile);
#if WITH_EDITOR || WITH_ODSC
					if (!ShouldCacheShaderType(ShaderType, InVertexFactoryType, PermutationId, PermutationFlags, CompilationOutput))
					{
						continue;
					}
#endif // WITH_EDITOR || WITH_ODSC

					if (OnDemandProvider)
					{
						OnDemandProvider->RequestShaders(MakeOnDemandRequest(nullptr, MakeArrayView(&ShaderType, 1), PermutationId));
					}
					else
					{
#if WITH_EDITOR
						const uint32 CompilingShaderMapId = bIsInGameThread ? GameThreadCompilingShaderMapId : RenderingThreadCompilingShaderMapId;
						if (CompilingShaderMapId == 0u)
						{
							const FMaterialShaderMapId& LoadedShaderMapId = ShaderMap->GetShaderMapId();
							if (!QueueRecompileIfMissingLateType(LoadedShaderMapId, this, InVertexFactoryType))
							{
								QueueRecompileIfMissingLateType(LoadedShaderMapId, this, ShaderType);
							}
						}
						// Late types are never compiled into a map on demand: a map whose id has them compiles them anyway, and one compiling
						// from an older id is recompiled once it is loaded, above.
						const bool bLateRequest = GAllowLateShaderRegistration
							&& ((InVertexFactoryType && IsLateRegisteredVertexFactoryType(InVertexFactoryType)) || IsLateRegisteredShaderType(ShaderType));
						if (CompilingShaderMapId != 0u && !bLateRequest)
						{
							if (!bShaderMapComplete)
							{
								if (InVertexFactoryType)
								{
									ShaderType->AsMeshMaterialShaderType()->BeginCompileShader(
										EShaderCompileJobPriority::ForceLocal,
										CompilingShaderMapId,
										PermutationId,
										ShaderPlatform,
										PermutationFlags,
										this,
										ShaderMap->GetCompilationOutput(),
										PendingCompilerEnvironment,
										InVertexFactoryType,
										CompileJobs,
										GetDebugGroupName(),
										nullptr,
										nullptr);
								}
								else
								{
									ShaderType->AsMaterialShaderType()->BeginCompileShader(
										EShaderCompileJobPriority::ForceLocal,
										CompilingShaderMapId,
										PermutationId,
										this,
										ShaderMap->GetCompilationOutput(),
										PendingCompilerEnvironment,
										ShaderPlatform,
										PermutationFlags,
										CompileJobs,
										GetDebugGroupName(),
										nullptr,
										nullptr);
								}
							}
						}
#endif // WITH_EDITOR
					}
				}
			}
		}
	}

#if WITH_EDITOR
	if (CompileJobs.Num() > 0)
	{
		TRACE_COUNTER_ADD(Shaders_OnDemandShaderRequests, CompileJobs.Num());
		UE::Materials::GetMaterialBuildHost().FMaterial_SubmitOnDemandCompileJobs(*this, CompileJobs, *ShaderMap);
	}
#endif

	return !bMissingShader;
}

bool FMaterial::HasShaders(const FMaterialShaderTypes& InTypes, const FVertexFactoryType* InVertexFactoryType) const
{
	FMaterialShaders UnusedShaders;
	return TryGetShaders(InTypes, InVertexFactoryType, UnusedShaders);
}

bool FMaterial::ShouldCacheShaderType(const FShaderType* ShaderType, const FVertexFactoryType* VertexFactoryType, int32 PermutationId, EShaderPermutationFlags PermutationFlags, const FMaterialCompilationOutput& CompilationOutput) const
{
	// Check to see if the FMaterial should cache these types.
	if (!ShouldCache(ShaderType, VertexFactoryType))
	{
		return false;
	}
	// if we are just a MaterialShaderType (not associated with a mesh)
	if (const FMaterialShaderType* MaterialShader = ShaderType->GetMaterialShaderType())
	{
		return MaterialShader->ShouldCompilePermutation(GetShaderPlatform(), FCompilationShaderParameters(this, CompilationOutput), PermutationId, PermutationFlags);
	}

	// if we are a MeshMaterialShader
	if (const FMeshMaterialShaderType* MeshMaterialShader = ShaderType->GetMeshMaterialShaderType())
	{
		const bool bVFShouldCache = FMeshMaterialShaderType::ShouldCompileVertexFactoryPermutation(GetShaderPlatform(), FCompilationShaderParameters(this, CompilationOutput), VertexFactoryType, ShaderType, PermutationFlags);
		const bool bShaderShouldCache = MeshMaterialShader->ShouldCompilePermutation(GetShaderPlatform(), FCompilationShaderParameters(this, CompilationOutput), VertexFactoryType, PermutationId, PermutationFlags);
		return bVFShouldCache && bShaderShouldCache;
	}

	return false;
}

bool ShouldCompileEditorOnDemandPermutation(EShaderPlatform Platform, EShaderPermutationFlags Flags, const FMaterialShaderParameters& MaterialParameters)
{
	if (EnumHasAnyFlags(Flags, EShaderPermutationFlags::HasEditorOnlyData | EShaderPermutationFlags::IsODSCOnly))
	{
		return true;
	}
	switch (GetCookedEditorShaderPermutations(Platform))
	{
	case ECookedEditorShaderPermutations::AllMaterials:
		return true;
	case ECookedEditorShaderPermutations::FallbackMaterialsOnly:
		// Materials missing them fall back to the special engine materials (hit proxies, Nanite's fixed function raster), so those keep them.
		return MaterialParameters.bIsSpecialEngineMaterial;
	default:
		return false;
	}
}

// Deprecated 5.7
bool FMaterial::ShouldCacheShaders(const EShaderPlatform InShaderPlatform, const FMaterialShaderTypes& InTypes, const FVertexFactoryType* InVertexFactoryType) const
{
	return ShouldCacheShaders(InTypes, InVertexFactoryType);
}

bool FMaterial::ShouldCacheShaders(const FMaterialShaderTypes& InTypes, const FVertexFactoryType* InVertexFactoryType) const
{
	for (int32 FrequencyIndex = 0; FrequencyIndex < SF_NumGraphicsFrequencies; ++FrequencyIndex)
	{
		const FShaderType* ShaderType = InTypes.ShaderType[FrequencyIndex];
		if (ShaderType && !ShouldCache(ShaderType, InVertexFactoryType))
		{
			return false;
		}
	}
	return true;
}

FShaderPipelineRef FMaterial::GetShaderPipeline(class FShaderPipelineType* ShaderPipelineType, FVertexFactoryType* VertexFactoryType, bool bFatalIfNotFound) const
{
	const FMeshMaterialShaderMap* MeshShaderMap = RenderingThreadShaderMap->GetMeshShaderMap(VertexFactoryType);
	FShaderPipeline* ShaderPipeline = MeshShaderMap ? MeshShaderMap->GetShaderPipeline(ShaderPipelineType) : nullptr;
	if (!ShaderPipeline)
	{
		if (bFatalIfNotFound)
		{
			auto noinline_lambda = [&](...) FORCENOINLINE
			{
				// Get the ShouldCache results that determine whether the shader should be compiled
				auto ShaderPermutation = RenderingThreadShaderMap->GetPermutationFlags();
				FString MaterialUsage = GetMaterialUsageDescription();

				const FMaterialCompilationOutput& CompilationOutput = RenderingThreadShaderMap->GetCompilationOutput();

				UE_LOGF(LogMaterial, Error,
					"Couldn't find ShaderPipeline %ls for Material Resource %ls!", ShaderPipelineType->GetName(), *GetFriendlyName());

				for (auto* ShaderType : ShaderPipelineType->GetStages())
				{
					FShader* Shader = MeshShaderMap ? MeshShaderMap->GetShader((FShaderType*)ShaderType) : RenderingThreadShaderMap->GetShader((FShaderType*)ShaderType).GetShader();
					const FCompilationShaderParameters ShaderParams(this, CompilationOutput);

					if (!Shader)
					{
						UE_LOGF(LogMaterial, Error, "Missing %ls shader %ls!", GetShaderFrequencyString(ShaderType->GetFrequency(), false), ShaderType->GetName());
					}
					else if (ShaderType->GetMeshMaterialShaderType())
					{
						bool bMaterialShouldCache = ShouldCache(ShaderType->GetMeshMaterialShaderType(), VertexFactoryType);
						bool bVFShouldCache = FMeshMaterialShaderType::ShouldCompileVertexFactoryPermutation(GetShaderPlatform(), ShaderParams, VertexFactoryType, ShaderType, ShaderPermutation);
						bool bShaderShouldCache = ShaderType->GetMeshMaterialShaderType()->ShouldCompilePermutation(GetShaderPlatform(), ShaderParams, VertexFactoryType, kUniqueShaderPermutationId, ShaderPermutation);

						UE_LOGF(LogMaterial, Error, "%ls %ls ShouldCache: Mat=%u, VF=%u, Shader=%u",
							GetShaderFrequencyString(ShaderType->GetFrequency(), false), ShaderType->GetName(), bMaterialShouldCache, bVFShouldCache, bShaderShouldCache);
					}
					else if (ShaderType->GetMaterialShaderType())
					{
						bool bMaterialShouldCache = ShouldCache(ShaderType->GetMaterialShaderType(), VertexFactoryType);
						bool bShaderShouldCache = ShaderType->GetMaterialShaderType()->ShouldCompilePermutation(GetShaderPlatform(), ShaderParams, kUniqueShaderPermutationId, ShaderPermutation);

						UE_LOGF(LogMaterial, Error, "%ls %ls ShouldCache: Mat=%u, NO VF, Shader=%u",
							GetShaderFrequencyString(ShaderType->GetFrequency(), false), ShaderType->GetName(), bMaterialShouldCache, bShaderShouldCache);
					}
				}

				int BreakPoint = 0;

				// Assert with detailed information if the shader wasn't found for rendering.  
				// This is usually the result of an incorrect ShouldCache function.
				UE_LOGF(LogMaterial, Fatal,
					"		With VF=%ls, Platform=%ls\n"
					"		MaterialUsageDesc: %ls",
					VertexFactoryType->GetName(), *LegacyShaderPlatformToShaderFormat(GetShaderPlatform()).ToString(),
					*MaterialUsage
					);
			};
			noinline_lambda();
		}

		return FShaderPipelineRef();
	}

	return FShaderPipelineRef(ShaderPipeline, *RenderingThreadShaderMap);
}

#if WITH_EDITOR
TSet<FMaterial*> FMaterial::EditorLoadedMaterialResources;
#endif // WITH_EDITOR

/*-----------------------------------------------------------------------------
	FMaterialResource
-----------------------------------------------------------------------------*/

uint32 FMaterialResource::GetNumVirtualTextureStacks() const
{
	if (const FMaterialShaderMap* ShaderMap = GetGameThreadShaderMap())
	{
		return ShaderMap->GetNumVirtualTextureStacks();
	}
	return 0;
}


FString FMaterialResource::GetMaterialUsageDescription() const
{
	check(Material);
	FString BaseDescription = FString::Printf(
		TEXT("LightingModel=%s, BlendMode=%s, "),
		*GetShadingModelFieldString(GetShadingModels()), *GetBlendModeString(GetBlendMode()));

	// this changed from ",SpecialEngine, TwoSided" to ",SpecialEngine=1, TwoSided=1, TSNormal=0, ..." to be more readable
	BaseDescription += FString::Printf(
		TEXT("SpecialEngine=%d, TwoSided=%d, TSNormal=%d, Masked=%d, Distorted=%d, WritesEveryPixel=%d, ModifiesMeshPosition=%d")
		TEXT(", Usage={"),
		(int32)IsSpecialEngineMaterial(), (int32)IsTwoSided(), (int32)IsTangentSpaceNormal(), (int32)IsMasked(), (int32)IsDistorted(), (int32)WritesEveryPixel(), (int32)MaterialMayModifyMeshPosition()
		);

	bool bFirst = true;
	for (int32 MaterialUsageIndex = 0; MaterialUsageIndex < MATUSAGE_MAX; MaterialUsageIndex++)
	{
		if (Material->GetUsageByFlag((EMaterialUsage)MaterialUsageIndex))
		{
			if (!bFirst)
			{
				BaseDescription += FString(",");
			}
			BaseDescription += UMaterialInterface::GetUsageName((EMaterialUsage)MaterialUsageIndex);
			bFirst = false;
		}
	}
	BaseDescription += FString("}");

	return BaseDescription;
}

static void AddSortedShader(TArray<FShaderType*>& Shaders, FShaderType* Shader)
{
	const int32 SortedIndex = Algo::LowerBoundBy(Shaders, Shader->GetHashedName(), [](const FShaderType* InShaderType) { return InShaderType->GetHashedName(); });
	if (SortedIndex >= Shaders.Num() || Shaders[SortedIndex] != Shader)
	{
		Shaders.Insert(Shader, SortedIndex);
	}
}

static void AddSortedShaderPipeline(TArray<const FShaderPipelineType*>& Pipelines, const FShaderPipelineType* Pipeline)
{
	const int32 SortedIndex = Algo::LowerBoundBy(Pipelines, Pipeline->GetHashedName(), [](const FShaderPipelineType* InPiplelineType) { return InPiplelineType->GetHashedName(); });
	if (SortedIndex >= Pipelines.Num() || Pipelines[SortedIndex] != Pipeline)
	{
		Pipelines.Insert(Pipeline, SortedIndex);
	}
}

// Deprecated in 5.7
void FMaterial::GetDependentShaderAndVFTypes(EShaderPlatform Platform, const FPlatformTypeLayoutParameters& LayoutParams, TArray<FShaderType*>& OutShaderTypes, TArray<const FShaderPipelineType*>& OutShaderPipelineTypes, TArray<FVertexFactoryType*>& OutVFTypes) const
{
	GetDependentShaderAndVFTypes(LayoutParams, OutShaderTypes, OutShaderPipelineTypes, OutVFTypes);
}

void FMaterial::GetDependentShaderAndVFTypes(const FPlatformTypeLayoutParameters& LayoutParams, TArray<FShaderType*>& OutShaderTypes, TArray<const FShaderPipelineType*>& OutShaderPipelineTypes, TArray<FVertexFactoryType*>& OutVFTypes) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::GetDependentShaderAndVFTypes);
	const FConservativeShaderParameters MaterialParameters(this);
	const FMaterialShaderMapLayout& Layout = AcquireMaterialShaderMapLayout(GetShaderPlatform(), GetShaderPermutationFlags(LayoutParams), MaterialParameters);

	for (const FShaderLayoutEntry& Shader : Layout.Shaders)
	{
		if (ShouldCache(Shader.ShaderType, nullptr))
		{
			AddSortedShader(OutShaderTypes, Shader.ShaderType);
		}
	}

	for (const FShaderPipelineType* Pipeline : Layout.ShaderPipelines)
	{
		if (ShouldCachePipeline(Pipeline, nullptr))
		{
			AddSortedShaderPipeline(OutShaderPipelineTypes, Pipeline);
			for (const FShaderType* Type : Pipeline->GetStages())
			{
				AddSortedShader(OutShaderTypes, (FShaderType*)Type);
			}
		}
	}

	for (const FMeshMaterialShaderMapLayout& MeshLayout : Layout.MeshShaderMaps)
	{
		bool bIncludeVertexFactory = false;
		for (const FShaderLayoutEntry& Shader : MeshLayout.Shaders)
		{
			if (ShouldCache(Shader.ShaderType, MeshLayout.VertexFactoryType))
			{
				bIncludeVertexFactory = true;
				AddSortedShader(OutShaderTypes, Shader.ShaderType);
			}
		}

		for (const FShaderPipelineType* Pipeline : MeshLayout.ShaderPipelines)
		{
			if (ShouldCachePipeline(Pipeline, MeshLayout.VertexFactoryType))
			{
				bIncludeVertexFactory = true;
				AddSortedShaderPipeline(OutShaderPipelineTypes, Pipeline);
				for (const FShaderType* Type : Pipeline->GetStages())
				{
					AddSortedShader(OutShaderTypes, (FShaderType*)Type);
				}
			}
		}

		if (bIncludeVertexFactory)
		{
			// Vertex factories are already sorted
			OutVFTypes.Add(MeshLayout.VertexFactoryType);
		}
	}
}


bool FMaterial::WritesEveryPixel(bool bShadowPass) const
{
	const bool bVFTypeSupportsNullPixelShader = !IsUsedWithInstancedStaticMeshes();
	return WritesEveryPixel(bShadowPass, bVFTypeSupportsNullPixelShader, ComputeOpacityMaskIsOpaque());
}

bool FMaterial::WritesEveryPixel(bool bShadowPass, bool bVFTypeSupportsNullPixelShader) const
{
	return WritesEveryPixel(bShadowPass, bVFTypeSupportsNullPixelShader, ComputeOpacityMaskIsOpaque());
}

bool FMaterial::ComputeOpacityMaskIsOpaque() const
{
	static const int32 bUseShaderCompilationParameters = CVarMaterialUseShaderCompilationParameters.GetValueOnAnyThread();
	if (bUseShaderCompilationParameters)
	{
		const FMaterialShaderMap* ShaderMap = (IsInGameThread() || IsInParallelGameThread())
			? GetGameThreadShaderMap()
			: GetRenderingThreadShaderMap();
		if (ShaderMap != nullptr)
		{
			const FMaterialCompilationOutput& CompOutput = ShaderMap->GetCompilationOutput();
			return ComputeOpacityMaskIsOpaque(CompOutput);
		}
	}

	return false;
}

bool FMaterial::ComputeOpacityMaskIsOpaque(const FMaterialCompilationOutput& CompOutput) const
{
	// Mirror the cook-time logic in InitializeShaderLayoutParamsFromCompOutput. The translator records the
	// "is the OpacityMask effectively opaque" decision in the FMaterialCompilationOutput, which is serialized
	// in the shader map. Reading it back here keeps runtime decisions aligned with what the cook compiled.	
	const bool bUsesOpacityMaskOrDiscard = CompOutput.bUsesOpacityMask
		|| CompOutput.bUsesCustomHLSLPixelDiscard
		|| (ShouldCastDynamicShadows() && CompOutput.bUsesOpacity);

	return !bUsesOpacityMaskOrDiscard;
}

bool FMaterial::WritesEveryPixel(bool bShadowPass, bool bVFTypeSupportsNullPixelShader, bool bOpacityMaskIsOpaque) const
{
	bool bLocalStencilDitheredLOD = IsStencilForLODDitherEnabled(GetShaderPlatform());
	return (!IsMasked() || bOpacityMaskIsOpaque)
		// Render dithered material as masked if a stencil prepass is not used (UE-50064, UE-49537)
		&& !((bShadowPass || !bLocalStencilDitheredLOD) && IsDitheredLODTransition())
		&& !IsWireframe()
		// If the VF type requires a PS, return false so a PS will be picked
		&& !(bLocalStencilDitheredLOD && IsDitheredLODTransition() && !bVFTypeSupportsNullPixelShader)
		&& !IsStencilTestEnabled();
}


void FMaterial::DumpDebugInfo(FOutputDevice& OutputDevice)
{
	if (GameThreadShaderMap)
	{
		GameThreadShaderMap->DumpDebugInfo(OutputDevice);
	}
}

void FMaterial::SaveShaderStableKeys(EShaderPlatform TargetShaderPlatform, FStableShaderKeyAndValue& SaveKeyVal)
{
	SaveShaderStableKeys(SaveKeyVal);
}

void FMaterial::SaveShaderStableKeys(FStableShaderKeyAndValue& SaveKeyVal)
{
#if WITH_EDITOR
	if (GameThreadShaderMap)
	{
		FString FeatureLevelName;
		GetFeatureLevelName(FeatureLevel, FeatureLevelName);
		SaveKeyVal.FeatureLevel = FName(*FeatureLevelName);

		FString QualityLevelString;
		GetMaterialQualityLevelName(QualityLevel, QualityLevelString);
		SaveKeyVal.QualityLevel = FName(*QualityLevelString);

		GameThreadShaderMap->SaveShaderStableKeys(GetShaderPlatform(), SaveKeyVal);
	}
#endif
}


bool UMaterialInterface::IsPropertyActive(EMaterialProperty InProperty)const
{
	//TODO: Disable properties in instances based on the currently set overrides and other material settings?
	//For now just allow all properties in instances. 
	//This had to be refactored into the instance as some override properties alter the properties that are active.
	return false;
}

#if WITH_EDITOR

int32 UMaterialInterface::CompilePropertyEx(FMaterialCompiler* Compiler, const FGuid& AttributeID )
{
	return INDEX_NONE;
}

int32 UMaterialInterface::CompileProperty(FMaterialCompiler* Compiler, EMaterialProperty Property, uint32 ForceCastFlags)
{
	return UE::Materials::GetMaterialBuildHost().MaterialInterface_CompileProperty(*this, Compiler, Property, ForceCastFlags);
}

void UMaterialInterface::AnalyzeMaterialProperty(EMaterialProperty InProperty, int32& OutNumTextureCoordinates, bool& bOutRequiresVertexData)
{
	FMaterialAnalysisResult Result;
	AnalyzeMaterialPropertyEx(InProperty, Result);

	OutNumTextureCoordinates = Result.TextureCoordinates.FindLast(true) + 1;
	bOutRequiresVertexData = Result.bRequiresVertexData;
}

void UMaterialInterface::AnalyzeMaterialPropertyEx(EMaterialProperty InProperty, FMaterialAnalysisResult& OutResult)
{
	UE::Materials::GetMaterialBuildHost().MaterialInterface_AnalyzeMaterialPropertyEx(*this, InProperty, OutResult);
}

void UMaterialInterface::AnalyzeMaterialCustomOutput(UMaterialExpressionCustomOutput* InCustomOutput, int32 InOutputIndex, FMaterialAnalysisResult& OutResult)
{
	UE::Materials::GetMaterialBuildHost().MaterialInterface_AnalyzeMaterialCustomOutput(*this, InCustomOutput, InOutputIndex, OutResult);
}

void UMaterialInterface::AnalyzeMaterialCompilationInCallback(TFunctionRef<void (FMaterialCompiler*)> InCompilationCallback, FMaterialAnalysisResult& OutResult)
{
	UE::Materials::GetMaterialBuildHost().MaterialInterface_AnalyzeMaterialCompilationInCallback(*this, InCompilationCallback, OutResult);
}

void UMaterialInterface::AnalyzeMaterialTranslationOutput(FMaterialResource* MaterialResource, EShaderPlatform ShaderPlatform, FMaterialAnalysisResult& OutResult)
{
	UMaterialInterface::AnalyzeMaterialTranslationOutput(MaterialResource, ShaderPlatform, false, OutResult);
}

void UMaterialInterface::AnalyzeMaterialTranslationOutput(FMaterialResource* MaterialResource, EShaderPlatform ShaderPlatform, bool ValidationMode, FMaterialAnalysisResult& OutResult)
{
	UE::Materials::GetMaterialBuildHost().MaterialInterface_AnalyzeMaterialTranslationOutput(*this, MaterialResource, ShaderPlatform, ValidationMode, OutResult);
}
#endif // WITH_EDITOR

#if WITH_EDITOR
bool UMaterialInterface::IsTextureReferencedByProperty(EMaterialProperty InProperty, const UTexture* InTexture)
{
	return UE::Materials::GetMaterialBuildHost().MaterialInterface_IsTextureReferencedByProperty(*this, InProperty, InTexture);
}
#endif // WITH_EDITOR
//////////////////////////////////////////////////////////////////////////
#if WITH_EDITOR
bool FMaterialShaderMapId::ContainsShaderType(const FShaderType* ShaderType, int32 PermutationId) const
{
	for (int32 TypeIndex = 0; TypeIndex < ShaderTypeDependencies.Num(); TypeIndex++)
	{
		if (ShaderTypeDependencies[TypeIndex].ShaderTypeName == ShaderType->GetHashedName() &&
			ShaderTypeDependencies[TypeIndex].PermutationId == PermutationId)
		{
			return true;
		}
	}

	return false;
}

bool FMaterialShaderMapId::ContainsShaderPipelineType(const FShaderPipelineType* ShaderPipelineType) const
{
	for (int32 TypeIndex = 0; TypeIndex < ShaderPipelineTypeDependencies.Num(); TypeIndex++)
	{
		if (ShaderPipelineTypeDependencies[TypeIndex].ShaderPipelineTypeName == ShaderPipelineType->GetHashedName())
		{
			return true;
		}
	}

	return false;
}

bool FMaterialShaderMapId::ContainsVertexFactoryType(const FVertexFactoryType* VFType) const
{
	for (int32 TypeIndex = 0; TypeIndex < VertexFactoryTypeDependencies.Num(); TypeIndex++)
	{
		if (VertexFactoryTypeDependencies[TypeIndex].VertexFactoryTypeName == VFType->GetHashedName())
		{
			return true;
		}
	}

	return false;
}
#endif // WITH_EDITOR
//////////////////////////////////////////////////////////////////////////

FMaterialResourceMemoryWriter::FMaterialResourceMemoryWriter(FArchive& Ar) :
	FMemoryWriter(Bytes, Ar.IsPersistent(), false, TEXT("FShaderMapMemoryWriter")),
	ParentAr(&Ar)
{
	check(Ar.IsSaving());
	this->SetByteSwapping(Ar.IsByteSwapping());
	this->SetSavePackageData(Ar.GetSavePackageData());
}

FMaterialResourceMemoryWriter::~FMaterialResourceMemoryWriter()
{
	SerializeToParentArchive();
}

FArchive& FMaterialResourceMemoryWriter::operator<<(class FName& Name)
{
	const int32* Idx = Name2Indices.Find(Name.GetDisplayIndex());
	int32 NewIdx;
	if (Idx)
	{
		NewIdx = *Idx;
	}
	else
	{
		NewIdx = Name2Indices.Num();
		Name2Indices.Add(Name.GetDisplayIndex(), NewIdx);
	}
	int32 InstNum = Name.GetNumber();
	static_assert(sizeof(decltype(DeclVal<FName>().GetNumber())) == sizeof(int32), "FName serialization in FMaterialResourceMemoryWriter requires changing, InstNum is no longer 32-bit");
	*this << NewIdx << InstNum;
	return *this;
}

void FMaterialResourceMemoryWriter::SerializeToParentArchive()
{
	FArchive& Ar = *ParentAr;
	check(Ar.IsSaving() && this->IsByteSwapping() == Ar.IsByteSwapping());

	// Make a array of unique names used by the shader map
	TArray<FNameEntryId> DisplayIndices;
	auto NumNames = Name2Indices.Num();
	DisplayIndices.Empty(NumNames);
	DisplayIndices.AddDefaulted(NumNames);
	for (const auto& Pair : Name2Indices)
	{
		DisplayIndices[Pair.Value] = Pair.Key;
	}

	Ar << NumNames;
	for (FNameEntryId DisplayIdx : DisplayIndices)
	{
		FName::GetEntry(DisplayIdx)->Write(Ar);
	}
	
	SERIALIZE_PROPERTY(Ar, Locs);

	int32 NumBytes = Bytes.Num();
	SERIALIZE_PROPERTY(Ar, NumBytes);

	SERIALIZE_PROPERTY_BLOCK(Ar, "Bytes", Ar.Serialize(&Bytes[0], NumBytes));
}

FMaterialResourceProxyReader::FMaterialResourceProxyReader(
	FArchive& Ar,
	ERHIFeatureLevel::Type FeatureLevel,
	EMaterialQualityLevel::Type QualityLevel) :
	FArchiveProxy(Ar),
	OffsetToEnd(-1)
{
	check(InnerArchive.IsLoading());
	Initialize(FeatureLevel, QualityLevel, FeatureLevel != ERHIFeatureLevel::Num);
}

FMaterialResourceProxyReader::FMaterialResourceProxyReader(
	const TCHAR* Filename,
	uint32 NameMapOffset,
	ERHIFeatureLevel::Type FeatureLevel,
	EMaterialQualityLevel::Type QualityLevel) :
	TUniquePtr(IFileManager::Get().CreateFileReader(Filename, FILEREAD_NoFail)), // Create and store the FileArchive
	FArchiveProxy(*Get()), // Now link it to the archive proxy
	OffsetToEnd(-1)
{
	InnerArchive.Seek(NameMapOffset);
	Initialize(FeatureLevel, QualityLevel);
}

FMaterialResourceProxyReader::~FMaterialResourceProxyReader()
{
	if (OffsetToEnd != -1)
	{
		InnerArchive.Seek(OffsetToEnd);
	}
}

FArchive& FMaterialResourceProxyReader::operator<<(class FName& Name)
{
	int32 NameIdx;
	int32 InstNum;
	static_assert(sizeof(decltype(DeclVal<FName>().GetNumber())) == sizeof(int32), "FName serialization in FMaterialResourceProxyReader requires changing, InstNum is no longer 32-bit");
	InnerArchive << NameIdx << InstNum;
	if (NameIdx >= 0 && NameIdx < Names.Num())
	{
		Name = FName(Names[NameIdx], InstNum);
	}
	else
	{
		UE_LOGF(LogMaterial, Fatal, "FMaterialResourceProxyReader: deserialized an invalid FName, NameIdx=%d, Names.Num()=%d (Offset=%lld, InnerArchive.Tell()=%lld, OffsetToFirstResource=%lld)", 
			NameIdx, Names.Num(), Tell(), InnerArchive.Tell(), OffsetToFirstResource);
	}
	return *this;
}

void FMaterialResourceProxyReader::Initialize(
	ERHIFeatureLevel::Type FeatureLevel,
	EMaterialQualityLevel::Type QualityLevel,
	bool bSeekToEnd)
{
	SCOPED_LOADTIMER(FMaterialResourceProxyReader_Initialize);

	decltype(Names.Num()) NumNames;
	InnerArchive << NumNames;
	Names.Empty(NumNames);
	for (int32 Idx = 0; Idx < NumNames; ++Idx)
	{
		FNameEntrySerialized Entry(ENAME_LinkerConstructor);
		InnerArchive << Entry;
		Names.Add(Entry);
	}

	TArray<FMaterialResourceLocOnDisk> Locs;
	InnerArchive << Locs;
	check(Locs[0].Offset == 0);
	decltype(DeclVal<TArray<uint8>>().Num()) NumBytes;
	InnerArchive << NumBytes;

	OffsetToFirstResource = InnerArchive.Tell();

	if (bSeekToEnd)
	{
		OffsetToEnd = OffsetToFirstResource + NumBytes;
	}
}

typedef TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>> FMaterialsToUpdateMap;

void SetShaderMapsOnMaterialResources_RenderThread(FRHICommandListImmediate& RHICmdList, FMaterialsToUpdateMap& MaterialsToUpdate, uint64 MaterialUpdateID)
{
	SCOPE_CYCLE_COUNTER(STAT_Scene_SetShaderMapsOnMaterialResources_RT);

#if WITH_EDITOR
	bool bUpdateFeatureLevel[ERHIFeatureLevel::Num] = { false };

	// Async RDG tasks can call FMaterialShader::SetParameters which touch the material uniform expression cache.
	FRDGBuilder::WaitForAsyncExecuteTask();

	for (auto& It : MaterialsToUpdate)
	{
		FMaterial* Material = It.Key;
		Material->SetRenderingThreadShaderMap(It.Value);
		//check(!ShaderMap || ShaderMap->IsValidForRendering());
		bUpdateFeatureLevel[Material->GetFeatureLevel()] = true;
	}

	IF_RENDER_TRACING_ENABLED(UE::Materials::GetMaterialHost().TraceMaterialUpdateShaderMapsApplied(MaterialUpdateID, MaterialsToUpdate.Num(), bUpdateFeatureLevel));

	// Iterate through all loaded material render proxies and recache their uniform expressions if needed
	// This search does not scale well, but is only used when uploading async shader compile results
	for (int32 FeatureLevelIndex = 0; FeatureLevelIndex < UE_ARRAY_COUNT(bUpdateFeatureLevel); ++FeatureLevelIndex)
	{
		if (bUpdateFeatureLevel[FeatureLevelIndex])
		{
			const ERHIFeatureLevel::Type MaterialFeatureLevel = (ERHIFeatureLevel::Type) FeatureLevelIndex;

			FScopeLock Locker(&FMaterialRenderProxy::GetMaterialRenderProxyMapLock());
			for (FMaterialRenderProxy* MaterialProxy : FMaterialRenderProxy::GetMaterialRenderProxyMap())
			{
				const FMaterial* Material = MaterialProxy->GetMaterialNoFallback(MaterialFeatureLevel);

				// Using ContainsByHash so we can pass a raw-ptr to TMap method that wants a TRefCountPtr
				if (Material && Material->GetRenderingThreadShaderMap() && MaterialsToUpdate.ContainsByHash(GetTypeHash(Material), Material))
				{
					MaterialProxy->CacheUniformExpressions(RHICmdList, true, MaterialUpdateID);
				}
			}
		}
	}
#endif // WITH_EDITOR
}

#if WITH_EDITOR

static TAtomic<uint32> GPendingMaterialShaderMapUpdates{0};

bool UE::MaterialInterface::Private::AreShaderMapUpdatesComplete()
{
	return GPendingMaterialShaderMapUpdates.Load() == 0;
}

void FMaterial::SetShaderMapsOnMaterialResources(const TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>>& MaterialsToUpdate, uint64 MaterialUpdateID)
{
    // Proxies can register after this point, so a snapshot of their parents cannot protect the later render-thread scan.
	++GPendingMaterialShaderMapUpdates;
	
	for (const auto& It : MaterialsToUpdate)
	{
		FMaterial* Material = It.Key;
		const TRefCountPtr<FMaterialShaderMap>& ShaderMap = It.Value;
		IF_RENDER_TRACING_ENABLED(UE::Materials::GetMaterialHost().TraceMaterialUpdateMaterial(MaterialUpdateID, *Material));
		Material->GameThreadShaderMap = ShaderMap;
		if (LIKELY(Material->GameThreadShaderMap))
		{
			Material->GameThreadShaderMap->GetResource()->SetOwnerName(Material->GetOwnerFName());
			Material->bGameThreadShaderMapIsComplete.store(ShaderMap->IsComplete(Material, true), std::memory_order_relaxed);
		}
		else
		{
			Material->bGameThreadShaderMapIsComplete.store(false, std::memory_order_relaxed);
		}
	}

	ENQUEUE_RENDER_COMMAND(FSetShaderMapOnMaterialResources)(
	[InMaterialsToUpdate = MaterialsToUpdate, MaterialUpdateID](FRHICommandListImmediate& RHICmdList) mutable
	{
		SetShaderMapsOnMaterialResources_RenderThread(RHICmdList, InMaterialsToUpdate, MaterialUpdateID);
		// Release resource references before allowing their owners to finish destruction.
		InMaterialsToUpdate.Empty();
		--GPendingMaterialShaderMapUpdates;
	});
}

#endif // WITH_EDITOR

static_assert(TIsTrivial<FMaterialShaderParametersBase>::Value, "FMaterialShaderParametersBase - Must be trivial for serialization and hashing");

FMaterialShaderParametersBase::FMaterialShaderParametersBase(const FMaterial* InMaterial)
{
	// zero-initialize is required even when InMaterial!=null so that all bytes in sizeof(*this) are initialized
	// and we get consistent hashes.
	FMemory::Memzero(*this);
	if (!InMaterial)
	{
		return;
	}

	MaterialDomain = InMaterial->GetMaterialDomain();
	ShadingModels = InMaterial->GetShadingModels();
	BlendMode = InMaterial->GetBlendMode();
	FeatureLevel = InMaterial->GetFeatureLevel();
	QualityLevel = InMaterial->GetQualityLevel();
	FloatPrecisionMode = InMaterial->GetMaterialFloatPrecisionMode();
	PreshaderGap = InMaterial->GetPreshaderGap();
	BlendableLocation = InMaterial->GetBlendableLocation();
	NumCustomizedUVs = InMaterial->GetNumCustomizedUVs();
	NumMaterialCacheTags = InMaterial->GetNumMaterialCacheTags();
	StencilCompare = InMaterial->GetStencilCompare();
	bIsDefaultMaterial = InMaterial->IsDefaultMaterial();
	bIsSpecialEngineMaterial = InMaterial->IsSpecialEngineMaterial();
	bIsMasked = InMaterial->IsMasked();
	bIsDitherMasked = InMaterial->IsDitherMasked();
	bIsTwoSided = InMaterial->IsTwoSided();
	bIsThinSurface = InMaterial->IsThinSurface();
	bIsDistorted = InMaterial->IsDistorted();
	bShouldCastDynamicShadows = InMaterial->ShouldCastDynamicShadows();

	if (Substrate::IsSubstrateEnabled())
	{
		bIsSubstrateMaterial = InMaterial->IsSubstrateMaterial();
		bHasDiffuseAlbedoConnected  = InMaterial->HasMaterialPropertyConnected(MP_DiffuseColor);
		bHasF0Connected = InMaterial->HasMaterialPropertyConnected(MP_SpecularColor);
		bHasBaseColorConnected = InMaterial->HasMaterialPropertyConnected(MP_BaseColor);
		bHasNormalConnected = InMaterial->HasMaterialPropertyConnected(MP_Normal);
		bHasRoughnessConnected = InMaterial->HasMaterialPropertyConnected(MP_Roughness);
		bHasSpecularConnected = InMaterial->HasMaterialPropertyConnected(MP_Specular);
		bHasMetallicConnected = InMaterial->HasMaterialPropertyConnected(MP_Metallic);
		bHasEmissiveColorConnected = InMaterial->HasMaterialPropertyConnected(MP_EmissiveColor);
		bHasAmbientOcclusionConnected = InMaterial->HasMaterialPropertyConnected(MP_AmbientOcclusion);
	}
	else
	{
		bHasBaseColorConnected = InMaterial->HasBaseColorConnected();
		bHasNormalConnected = InMaterial->HasNormalConnected();
		bHasRoughnessConnected = InMaterial->HasRoughnessConnected();
		bHasSpecularConnected = InMaterial->HasSpecularConnected();
		bHasMetallicConnected = InMaterial->HasMetallicConnected();
		bHasEmissiveColorConnected = InMaterial->HasEmissiveColorConnected();
		bHasAmbientOcclusionConnected = InMaterial->HasAmbientOcclusionConnected();
	}

	bIsTessellationEnabled = InMaterial->IsTessellationEnabled();
	bIsUsedWithStaticLighting = InMaterial->IsUsedWithStaticLighting();
	bIsUsedWithParticleSprites = InMaterial->IsUsedWithParticleSprites();
	bIsUsedWithMeshParticles = InMaterial->IsUsedWithMeshParticles();
	bIsUsedWithNiagaraSprites = InMaterial->IsUsedWithNiagaraSprites();
	bIsUsedWithNiagaraMeshParticles = InMaterial->IsUsedWithNiagaraMeshParticles();
	bIsUsedWithNiagaraRibbons = InMaterial->IsUsedWithNiagaraRibbons();
	bIsUsedWithLandscape = InMaterial->IsUsedWithLandscape();
	bIsUsedWithBeamTrails = InMaterial->IsUsedWithBeamTrails();
	bIsUsedWithSplineMeshes = InMaterial->IsUsedWithSplineMeshes();
	bIsUsedWithSkeletalMesh = InMaterial->IsUsedWithSkeletalMesh();
	bIsUsedWithMorphTargets = InMaterial->IsUsedWithMorphTargets();
	bIsUsedWithAPEXCloth = InMaterial->IsUsedWithAPEXCloth();
	bIsUsedWithGeometryCache = InMaterial->IsUsedWithGeometryCache();
	bIsUsedWithGeometryCollections = InMaterial->IsUsedWithGeometryCollections();
	bIsUsedWithHairStrands = InMaterial->IsUsedWithHairStrands();
	bIsUsedWithWater = InMaterial->IsUsedWithWater();
	bIsTranslucencyWritingVelocity = InMaterial->IsTranslucencyWritingVelocity();
	bIsTranslucencyWritingCustomDepth = InMaterial->IsTranslucencyWritingCustomDepth();
	bIsDitheredLODTransition = InMaterial->IsDitheredLODTransition();
	bIsUsedWithInstancedStaticMeshes = InMaterial->IsUsedWithInstancedStaticMeshes();
	bHasPerInstanceRandom = InMaterial->HasPerInstanceRandom();
	bHasRuntimeVirtualTextureOutput = InMaterial->HasRuntimeVirtualTextureOutput();
	bIsUsedWithLidarPointCloud = InMaterial->IsUsedWithLidarPointCloud();
	bIsUsedWithVirtualHeightfieldMesh = InMaterial->IsUsedWithVirtualHeightfieldMesh();
	bIsUsedWithNeuralNetworks = InMaterial->IsUsedWithNeuralNetworks();
	bIsUsedWithNanite = InMaterial->IsUsedWithNanite();
	bIsUsedWithVoxels = InMaterial->IsUsedWithVoxels();
	bIsUsedWithCurves = InMaterial->IsUsedWithCurves();
	bIsUsedWithNaniteAssemblies = InMaterial->IsUsedWithNaniteAssemblies();
	bIsUsedWithGridSampleGrass = InMaterial->IsUsedWithGridSampleGrass();
	bIsStencilTestEnabled = InMaterial->IsStencilTestEnabled();
	bIsTranslucencySurface = InMaterial->GetTranslucencyLightingMode() == ETranslucencyLightingMode::TLM_Surface || InMaterial->GetTranslucencyLightingMode() == ETranslucencyLightingMode::TLM_SurfacePerPixelLighting;
	bShouldDisableDepthTest = InMaterial->ShouldDisableDepthTest();
	bHasRenderTracePhysicalMaterialOutput = InMaterial->HasRenderTracePhysicalMaterialOutputs();
	bIsUsedWithVolumetricCloud = InMaterial->IsUsedWithVolumetricCloud();
	bIsUsedWithHeterogeneousVolumes = InMaterial->IsUsedWithHeterogeneousVolumes();
	bIsMobileSeparateTranslucencyEnabled = InMaterial->IsMobileSeparateTranslucencyEnabled();
	bAlwaysEvaluateWorldPositionOffset = InMaterial->ShouldAlwaysEvaluateWorldPositionOffset();
	bDisablePreExposureScale = InMaterial->GetDisablePreExposureScale();
	bAllowVariableRateShading = InMaterial->IsVariableRateShadingAllowed();
	bIsUsedWithStaticMesh = InMaterial->IsUsedWithStaticMesh();
	bIsTranslucentSurfaceLighting = InMaterial->GetTranslucencyLightingMode() == ETranslucencyLightingMode::TLM_SurfacePerPixelLighting; // get lighting mode for mobile translucent receive CSM 
	bHasFirstPersonInterpolation = InMaterial->HasFirstPersonOutput();
	bSamplesMaterialCache = InMaterial->SamplesMaterialCache();
	bHasMaterialCacheOutput = InMaterial->HasMaterialCacheOutput();
	bIsUsedWithMeshDeformer = InMaterial->IsUsedWithMeshDeformer();
	bIsUsedWithInstancedSkinnedMesh = InMaterial->IsUsedWithInstancedSkinnedMesh();
	OITWeights = uint16(InMaterial->GetOITWeights());
}

FMaterialShaderParameters::FMaterialShaderParameters(const FMaterial* InMaterial)
	: FMaterialShaderParametersBase(InMaterial)
{
#if WITH_EDITOR
	if (InMaterial)
	{
		InMaterial->GetShaderTags(MaterialShaderTags);
	}
#endif

}

void FMaterialShaderParameters::InitializeShaderLayoutParamsFromMaterial(const FMaterial* InMaterial)
{
	if (Substrate::IsSubstrateEnabled())
	{
		bHasAnisotropyConnected = InMaterial->HasMaterialPropertyConnected(MP_Anisotropy);
	}
	else
	{
		bHasAnisotropyConnected = InMaterial->HasAnisotropyConnected();
	}

	bHasVertexPositionOffsetConnected = InMaterial->HasVertexPositionOffsetConnected();
	bHasPixelDepthOffsetConnected = InMaterial->HasPixelDepthOffsetConnected();
	bHasDisplacementConnected = InMaterial->HasDisplacementConnected();
	bMaterialMayModifyMeshPosition = InMaterial->MaterialMayModifyMeshPosition();
	bHasPerInstanceCustomData = InMaterial->HasPerInstanceCustomData();
	bHasVertexInterpolator = InMaterial->HasVertexInterpolator();
	bUsesTemporalResponsiveness = InMaterial->UsesTemporalResponsiveness();
	bUsesMotionVectorWorldOffset = InMaterial->UsesMotionVectorWorldOffset();

	// Use full version of WritesEveryPixel because we want to avoid using Compilation Output in ComputeOpacityMaskIsOpaque()
	const bool bVFTypeSupportsNullPixelShader = !InMaterial->IsUsedWithInstancedStaticMeshes();
	bWritesEveryPixel = InMaterial->WritesEveryPixel(/*bShadowPass*/false, bVFTypeSupportsNullPixelShader, false);
	bWritesEveryPixelShadowPass = InMaterial->WritesEveryPixel(/*bShadowPass*/true, bVFTypeSupportsNullPixelShader, false);
	bWritesEveryPixelForNullPixelShaderVF = InMaterial->WritesEveryPixel(/*bShadowPass*/false, /*bVFTypeSupportsNullPixelShader*/true, false);

	bLayoutParamsFromCompOutput = false;
}

void FMaterialShaderParameters::InitializeShaderLayoutParamsFromCompOutput(const FMaterial* InMaterial, const FMaterialCompilationOutput& InCompilationOutput)
{
	bHasAnisotropyConnected = InCompilationOutput.bUsesAnisotropy;
	bHasVertexPositionOffsetConnected = InCompilationOutput.bUsesWorldPositionOffset;
	bHasPixelDepthOffsetConnected = InCompilationOutput.bUsesPixelDepthOffset;
	bHasDisplacementConnected = InCompilationOutput.bUsesDisplacement;
	bMaterialMayModifyMeshPosition = InCompilationOutput.bModifiesMeshPosition;
	bHasPerInstanceCustomData = InCompilationOutput.bUsesPerInstanceCustomData;
	bHasVertexInterpolator = InCompilationOutput.bUsesVertexInterpolator;
	bUsesTemporalResponsiveness = InCompilationOutput.bUsesTemporalResponsiveness;
	bUsesMotionVectorWorldOffset = InCompilationOutput.bUsesMotionVectorWorldOffset;
	
	// Consider whether opacity mask is actually used when calculating WritesEveryPixel().
	// Treat the case where a custom HLSL expression is discarding pixels as equivalent to the use of opacity mask here.
	const bool bVFTypeSupportsNullPixelShader = !InMaterial->IsUsedWithInstancedStaticMeshes();
	const bool bOpacityMaskIsOpaque = InMaterial->ComputeOpacityMaskIsOpaque(InCompilationOutput);

	bWritesEveryPixel = InMaterial->WritesEveryPixel(/*bShadowPass*/false, bVFTypeSupportsNullPixelShader, bOpacityMaskIsOpaque);
	bWritesEveryPixelShadowPass = InMaterial->WritesEveryPixel(/*bShadowPass*/true, bVFTypeSupportsNullPixelShader, bOpacityMaskIsOpaque);
	bWritesEveryPixelForNullPixelShaderVF = InMaterial->WritesEveryPixel(/*bShadowPass*/false, /*bVFTypeSupportsNullPixelShader*/true, bOpacityMaskIsOpaque);

	bLayoutParamsFromCompOutput = true;
}

FCompilationShaderParameters::FCompilationShaderParameters(const FMaterial* InMaterial, const FMaterialCompilationOutput& InCompilationOutput)
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	: FMaterialShaderParameters(InMaterial)
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
{
	static const int32 bUseShaderCompilationParameters = CVarMaterialUseShaderCompilationParameters.GetValueOnAnyThread();
	if (bUseShaderCompilationParameters)
	{
		InitializeShaderLayoutParamsFromCompOutput(InMaterial, InCompilationOutput);
	}
	else
	{
		InitializeShaderLayoutParamsFromMaterial(InMaterial);
	}
}

FConservativeShaderParameters::FConservativeShaderParameters()
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	: FMaterialShaderParameters() {}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

FConservativeShaderParameters::FConservativeShaderParameters(const FMaterial* InMaterial)
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	: FMaterialShaderParameters(InMaterial)
PRAGMA_ENABLE_DEPRECATION_WARNINGS
{
	InitializeShaderLayoutParamsFromMaterial(InMaterial);
}

#if WITH_EDITOR
void FMaterial::AddShaderMapIDsWithUnfinishedCompilation(TArray<int32>& ShaderMapIds)
{
	UE::Materials::GetMaterialBuildHost().FMaterial_AddShaderMapIDsWithUnfinishedCompilation(*this, ShaderMapIds);
}

bool FMaterial::IsCompilationFinished() const
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_IsCompilationFinished(*this);
}

void FMaterial::CancelSupersededPendingCache()
{
	UE::Materials::GetMaterialBuildHost().FMaterial_CancelSupersededPendingCache(*this);
}

void FMaterial::CancelCompilation()
{
	UE::Materials::GetMaterialBuildHost().FMaterial_CancelCompilation(*this);
}

void FMaterial::FinishCompilation()
{
	UE::Materials::GetMaterialBuildHost().FMaterial_FinishCompilation(*this);
}

void FMaterial::FinishCompilation(const TCHAR* MaterialName, const TArray<FMaterial*>& MaterialsToCompile)
{
	UE::Materials::GetMaterialBuildHost().FMaterial_FinishCompilationBatch(MaterialName, MaterialsToCompile);
}

bool FMaterial::IsUsingNewHLSLGenerator() const
{
	const UMaterialInterface* MaterialInterface = GetMaterialInterface();
	return MaterialInterface ? MaterialInterface->IsUsingNewHLSLGenerator() : false;
}

const FSubstrateCompilationConfig& FMaterial::GetSubstrateCompilationConfig() const
{
	const UMaterialInterface* MaterialInterface = GetMaterialInterface();
	static FSubstrateCompilationConfig DefaultFSubstrateCompilationConfig = FSubstrateCompilationConfig();
	return MaterialInterface ? MaterialInterface->GetSubstrateCompilationConfig() : DefaultFSubstrateCompilationConfig;
}

void FMaterial::SetSubstrateCompilationConfig(FSubstrateCompilationConfig& SubstrateCompilationConfig)
{
	UMaterialInterface* MaterialInterface = GetMaterialInterface();
	if (MaterialInterface)
	{
		MaterialInterface->SetSubstrateCompilationConfig(SubstrateCompilationConfig);
	}
}

void FMaterial::SetGameThreadShaderMapForStats(FMaterialShaderMap* InMaterialShaderMap)
{
	checkSlow(IsInGameThread() || IsInAsyncLoadingThread() || IsInParallelLoadingThread());
	check(IsUsedForMaterialStats());

	const bool bIsComplete = InMaterialShaderMap ? InMaterialShaderMap->IsComplete(this, true) : false;
	GameThreadShaderMap = InMaterialShaderMap;
	bGameThreadShaderMapIsComplete.store(bIsComplete, std::memory_order_relaxed);
}

void FMaterial::SetCompilingShaderMap(FMaterialShaderMap* InMaterialShaderMap)
{
	UE::Materials::GetMaterialBuildHost().FMaterial_SetCompilingShaderMap(*this, InMaterialShaderMap);
}

bool FMaterial::ReleaseGameThreadCompilingShaderMap()
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_ReleaseGameThreadCompilingShaderMap(*this);
}

bool FMaterial::TryMakeCookedShaderMapCompilable(FString& OutFailureReason)
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_TryMakeCookedShaderMapCompilable(*this, OutFailureReason);
}

void FMaterial::SetupMaterialEnvironment(
	TConstArrayView<FShaderParametersMetadata*> InUniformBufferStructs,
	const FMaterialUniformView& InUniforms,
	FShaderCompilerEnvironment& OutEnvironment) const
{
	UE::Materials::GetMaterialBuildHost().FMaterial_SetupMaterialEnvironment(*this, InUniformBufferStructs, InUniforms, OutEnvironment);
}

// Deprecated in 5.7
FString FMaterial::GetUniqueAssetName(EShaderPlatform Platform, const FMaterialShaderMapId& ShaderMapId) const
{
	return GetUniqueAssetName(ShaderMapId);
}

FString FMaterial::GetUniqueAssetName(const FMaterialShaderMapId& ShaderMapId) const
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_GetUniqueAssetName(*this, ShaderMapId);
}

// Deprecated in 5.7
void FMaterial::BeginCacheShaders(EShaderPlatform Platform, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback)
{
	BeginCacheShaders(PrecompileMode, TargetPlatform, MoveTemp(CompletionCallback));
}

void FMaterial::BeginCacheShaders(EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback)
{
	// Before building the id: that reads the uniform expressions, which would finish the superseded cache.
	CancelSupersededPendingCache();

	FAllowCachingStaticParameterValues AllowCachingStaticParameterValues(*this);
	FMaterialShaderMapId NoStaticParametersId;
	BuildShaderMapId(NoStaticParametersId, TargetPlatform);
	return BeginCacheShaders(NoStaticParametersId, PrecompileMode, TargetPlatform, MoveTemp(CompletionCallback));
}

bool FMaterial::IsCachingShaders() const
{
	return PendingCacheAttempt.IsValid();
}

bool FMaterial::ValidateCacheAttempt() const
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_ValidateCacheAttempt(*this);
}

bool FMaterial::FinishCacheShaders() const
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_FinishCacheShaders(*this);
}

// Deprecated in 5.7
bool FMaterial::CacheShaders(const FMaterialShaderMapId& ShaderMapId, EShaderPlatform Platform, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform)
{
	return CacheShaders(ShaderMapId, PrecompileMode, TargetPlatform);
}

bool FMaterial::CacheShaders(const FMaterialShaderMapId& ShaderMapId, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform)
{
	BeginCacheShaders(ShaderMapId, PrecompileMode, TargetPlatform);

	return FinishCacheShaders();
}

// Deprecated in 5.7
void FMaterial::CacheGivenTypes(EShaderPlatform Platform, const TArray<const FVertexFactoryType*>& VFTypes, const TArray<const FShaderPipelineType*>& PipelineTypes, const TArray<const FShaderType*>& ShaderTypes)
{
	CacheGivenTypes(VFTypes, PipelineTypes, ShaderTypes);
}

void FMaterial::CacheGivenTypes(const TArray<const FVertexFactoryType*>& VFTypes, const TArray<const FShaderPipelineType*>& PipelineTypes, const TArray<const FShaderType*>& ShaderTypes)
{
	UE::Materials::GetMaterialBuildHost().FMaterial_CacheGivenTypes(*this, VFTypes, PipelineTypes, ShaderTypes);
}

bool FMaterial::Translate(const FMaterialShaderMapId& InShaderMapId, const FStaticParameterSet& InStaticParameters, const ITargetPlatform* InTargetPlatform, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment)
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_Translate(*this, InShaderMapId, InStaticParameters, InTargetPlatform, OutCompilationOutput, OutMaterialEnvironment);
}

bool FMaterial::BeginCompileShaderMap(
	const FMaterialShaderMapId& ShaderMapId,
	const FStaticParameterSet& StaticParameterSet,
	EMaterialShaderPrecompileMode PrecompileMode,
	const ITargetPlatform* TargetPlatform)
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_BeginCompileShaderMap(*this, ShaderMapId, StaticParameterSet, PrecompileMode, TargetPlatform);
}

void FMaterial::SubmitCompileJobs_GameThread(EShaderCompileJobPriority Priority)
{
	UE::Materials::GetMaterialBuildHost().FMaterial_SubmitCompileJobs_GameThread(*this, Priority);
}

void FMaterial::SubmitCompileJobs_RenderThread(EShaderCompileJobPriority Priority) const
{
	UE::Materials::GetMaterialBuildHost().FMaterial_SubmitCompileJobs_RenderThread(*this, Priority);
}

int32 FMaterialResource::GetSamplerUsage() const
{
	if (GetGameThreadShaderMap())
	{
		return GetGameThreadShaderMap()->GetMaxTextureSamplers();
	}

	return -1;
}

void FMaterialResource::GetUserInterpolatorUsage(uint32& NumUsedUVScalars, uint32& NumUsedCustomInterpolatorScalars) const
{
	NumUsedUVScalars = NumUsedCustomInterpolatorScalars = 0;

	if (const FMaterialShaderMap* ShaderMap = GetGameThreadShaderMap())
	{
		NumUsedUVScalars = ShaderMap->GetNumUsedUVScalars();
		NumUsedCustomInterpolatorScalars = ShaderMap->GetNumUsedCustomInterpolatorScalars();
	}
}

void FMaterialResource::GetEstimatedNumTextureSamples(uint32& VSSamples, uint32& PSSamples) const
{
	VSSamples = PSSamples = 0;
	if (const FMaterialShaderMap* ShaderMap = GetGameThreadShaderMap())
	{
		ShaderMap->GetEstimatedNumTextureSamples(VSSamples, PSSamples);
	}
}

uint32 FMaterialResource::GetEstimatedNumVirtualTextureLookups() const
{
	if (const FMaterialShaderMap* ShaderMap = GetGameThreadShaderMap())
	{
		return ShaderMap->GetEstimatedNumVirtualTextureLookups();
	}
	return 0;
}

void FMaterialResource::GetEstimatedLWCFuncUsages(FLWCUsagesArray& UsagesVS, FLWCUsagesArray& UsagesPS, FLWCUsagesArray& UsagesCS) const
{
	if (const FMaterialShaderMap* ShaderMap = GetGameThreadShaderMap())
	{
		ShaderMap->GetEstimatedLWCFuncUsages(UsagesVS, UsagesPS, UsagesCS);
	}
}

void FMaterialResource::GetEstimatedPrecisionUsage(uint32& OutHalfComponents, uint32& OutFullComponents) const
{
	OutHalfComponents = 0;
	OutFullComponents = 0;

	if (const FMaterialShaderMap* ShaderMap = GetGameThreadShaderMap())
	{
		ShaderMap->GetEstimatedPrecisionUsage(OutHalfComponents, OutFullComponents);
	}
}

uint64 FMaterial::GetReferencedTexturesHash() const
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_GetReferencedTexturesHash(*this);
}

uint64 FMaterial::GetExpressionIncludesHash() const
{
	return UE::Materials::GetMaterialBuildHost().FMaterial_GetExpressionIncludesHash(*this);
}

uint64 FMaterial::GetExternalCodeReferencesHash() const
{
	return GetCachedExpressionData().GetExternalCodeReferencesHash();
}
#endif // WITH_EDITOR

bool FMaterial::GetMaterialExpressionSource(FString& OutSource)
{
#if WITH_EDITOR
	return UE::Materials::GetMaterialBuildHost().FMaterial_GetMaterialExpressionSource(*this, OutSource);
#else
	UE_LOGF(LogMaterial, Fatal, "Not supported.");
	return false;
#endif
}

void FMaterial::GetPreshaderStats(uint32& TotalParameters, uint32& TotalOps) const
{
	FPreshaderStats Stats;
	GetPreshaderStats(Stats);

	TotalParameters = Stats.NumParameters;
	TotalOps = Stats.NumOps;
}

void FMaterial::GetPreshaderStats(FPreshaderStats& OutStats) const
{
	OutStats = FPreshaderStats();

#if WITH_EDITOR
	UE::Materials::GetMaterialBuildHost().FMaterial_GetPreshaderStats(*this, OutStats);
#else
	UE_LOGF(LogMaterial, Fatal, "GetPreshaderStats is only supported for WITH_EDITOR builds.");
#endif
}

#if WITH_EDITOR
void FMaterial::UpdateEditorLoadedMaterialResources(EShaderPlatform InShaderPlatform)
{
	UE::Materials::GetMaterialBuildHost().FMaterial_UpdateEditorLoadedMaterialResources(InShaderPlatform);
}

void FMaterial::GetShaderTypesForLayout(EShaderPlatform Platform, const FShaderMapLayout& Layout, FVertexFactoryType* VertexFactory, TArray<FDebugShaderTypeInfo>& OutShaderInfo) const
{
	GetShaderTypesForLayout(Layout, VertexFactory, OutShaderInfo);
}

void FMaterial::GetShaderTypesForLayout(const FShaderMapLayout& Layout, FVertexFactoryType* VertexFactory, TArray<FDebugShaderTypeInfo>& OutShaderInfo) const
{
	FDebugShaderTypeInfo DebugInfo;
	DebugInfo.VFType = VertexFactory;

	for (const FShaderLayoutEntry& Shader : Layout.Shaders)
	{
		if (ShouldCache(Shader.ShaderType, VertexFactory))
		{
			DebugInfo.ShaderTypes.Add(Shader.ShaderType);
		}
	}

	for (const FShaderPipelineType* Pipeline : Layout.ShaderPipelines)
	{
		if (ShouldCachePipeline(Pipeline, VertexFactory))
		{
			FDebugShaderPipelineInfo PipelineInfo;
			PipelineInfo.Pipeline = Pipeline;

			for (const FShaderType* Type : Pipeline->GetStages())
			{
				PipelineInfo.ShaderTypes.Add((FShaderType*)Type);
			}

			DebugInfo.Pipelines.Add(PipelineInfo);
		}
	}

	OutShaderInfo.Add(DebugInfo);
}

// Deprecated in 5.7
void FMaterial::GetShaderTypes(EShaderPlatform Platform, const FPlatformTypeLayoutParameters& LayoutParams, TArray<FDebugShaderTypeInfo>& OutShaderInfo) const
{
	GetShaderTypes(LayoutParams, OutShaderInfo, FConservativeShaderParameters(this));
}

void FMaterial::GetShaderTypes(const FPlatformTypeLayoutParameters& LayoutParams, TArray<FDebugShaderTypeInfo>& OutShaderInfo) const
{
	const FConservativeShaderParameters MaterialParameters(this);
	GetShaderTypes(LayoutParams, OutShaderInfo, MaterialParameters);
}

void FMaterial::GetShaderTypes(const FPlatformTypeLayoutParameters& LayoutParams, TArray<FDebugShaderTypeInfo>& OutShaderInfo, const FMaterialShaderParameters& InParameters) const
{
	const FMaterialShaderMapLayout& Layout = AcquireMaterialShaderMapLayout(GetShaderPlatform(), GetShaderPermutationFlags(LayoutParams), InParameters);
	GetShaderTypesForLayout(Layout, nullptr, OutShaderInfo);

	for (const FMeshMaterialShaderMapLayout& MeshLayout : Layout.MeshShaderMaps)
	{
		GetShaderTypesForLayout(MeshLayout, MeshLayout.VertexFactoryType, OutShaderInfo);
	}
}

void FMaterialShaderParametersBase::SetupPrecisionCompileEnvironment(EShaderPlatform ShaderPlatform, FShaderCompilerEnvironment& OutEnvironment) const
{
	bool bFullFloatPrecision = false;
	bool bFullPrecisionInMaterial = false;
	FMaterial::GetOutputPrecision(ShaderPlatform, FloatPrecisionMode, bFullFloatPrecision, bFullPrecisionInMaterial);
	if (bFullFloatPrecision)
	{
		OutEnvironment.CompilerFlags.Add(CFLAG_ForceFullFloatPrecision);
	}
}

void FMaterialShaderParametersBase::Save(FCbWriter& Writer) const
{
	Writer.AddBinary(FMemoryView(this, sizeof(*this)));
}

bool FMaterialShaderParametersBase::TryLoad(FCbFieldView Field)
{
	*this = FMaterialShaderParametersBase();

	FMemoryView MemoryView = Field.AsBinaryView();
	if (Field.HasError() || MemoryView.GetSize() != sizeof(*this))
	{
		return false;
	}
	FMemory::Memcpy(this, MemoryView.GetData(), sizeof(*this));
	return true;
}

bool LoadFromCompactBinary(FCbFieldView Field, FMaterialShaderParametersBase& OutValue)
{
	return OutValue.TryLoad(Field);
}

int32 FMaterialCompilationOutput::FindOrAddUserSceneTexture(FName UserSceneTexture)
{
	FScriptName UserSceneTextureScript(UserSceneTexture);
	int32 FoundIndex = UserSceneTextureInputs.Find(UserSceneTextureScript);
	if (FoundIndex != INDEX_NONE)
	{
		return FoundIndex + PPI_UserSceneTexture0;
	}

	if (UserSceneTextureInputs.Num() < (int32)UE::Materials::MaxPostProcessMaterialInputs)
	{
		FoundIndex = UserSceneTextureInputs.Num();
		UserSceneTextureInputs.Add(UserSceneTextureScript);
		return FoundIndex + PPI_UserSceneTexture0;
	}
	return INDEX_NONE;
}

int32 FMaterialCompilationOutput::FindUserSceneTexture(FName UserSceneTexture) const
{
	FScriptName UserSceneTextureScript(UserSceneTexture);
	int32 FoundIndex = UserSceneTextureInputs.Find(UserSceneTextureScript);
	if (FoundIndex != INDEX_NONE)
	{
		return FoundIndex + PPI_UserSceneTexture0;
	}
	return INDEX_NONE;
}

int32 FMaterialCompilationOutput::GetNumPostProcessInputsUsed() const
{
	// Check how many post process inputs are used in the mask (SceneTexture nodes explicitly referencing PostProcessInput0-6)
	int32 NumPostProcessInputs = 0;
	for (int32 InputIndex = 0; InputIndex < (int32)UE::Materials::MaxPostProcessMaterialInputs; InputIndex++)
	{
		if (IsSceneTextureUsed((ESceneTextureId)(PPI_PostProcessInput0 + InputIndex)))
		{
			NumPostProcessInputs++;
		}
	}

	// Add any UserSceneTexture inputs, which take up any remaining unused input slots
	return NumPostProcessInputs + UserSceneTextureInputs.Num();
}

const TArray<TObjectPtr<UObject>>& FEditorMaterialResourceBase::GetMatDefaultTextures() const
{
	return ReferencedTextures;
}

int32 FEditorMaterialResourceBase::GetMatDefaultTextureIdx(TObjectPtr<UObject> InTexture) const
{
	return ReferencedTextures.Find(InTexture);
}

TObjectPtr<UObject> FEditorMaterialResourceBase::GetMatDefaultTextureAtIdx(const int32 InIdx) const
{
	if (!ensureAlwaysMsgf(ReferencedTextures.IsValidIndex(InIdx), TEXT("Invalid texture Idx %d requested from Array with %d Elements."), InIdx, ReferencedTextures.Num()))
	{
		return nullptr;
	}

	return ReferencedTextures[InIdx];
}

TArrayView<const TObjectPtr<UObject>> FEditorMaterialResourceBase::GetReferencedTextures() const
{
	return ReferencedTextures;
}

TConstArrayView<TObjectPtr<UTextureCollection>> FEditorMaterialResourceBase::GetReferencedTextureCollections() const
{
	return MakeArrayView(ReferencedTextureCollections);
}

bool FMaterial::RemoveImportedShaders(const FVertexFactoryType* VertexFactoryType, TConstArrayView<const FShaderType*> ShaderTypes)
{
	check(IsInGameThread());
	// Only compiling maps import shaders.
	FMaterialShaderMap* CompilingShaderMap = GameThreadCompilingShaderMapId != 0u ? FMaterialShaderMap::FindCompilingShaderMap(GameThreadCompilingShaderMapId) : nullptr;
	if (!CompilingShaderMap)
	{
		return false;
	}
	CompilingShaderMap->RemoveImportedShaders(VertexFactoryType, ShaderTypes);

	// Another material with the same id may have removed them already, while this one still has the previous map.
	FMaterialShaderMap* ShaderMap = CompilingShaderMap->AcquireFinalizedClone();
	if (ShaderMap == GameThreadShaderMap)
	{
		return false;
	}
	TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>> MaterialsToUpdate;
	MaterialsToUpdate.Add(this, ShaderMap);
	SetShaderMapsOnMaterialResources(MaterialsToUpdate);
	return true;
}
#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE
