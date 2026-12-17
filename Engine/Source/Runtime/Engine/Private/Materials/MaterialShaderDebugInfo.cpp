// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialSharedBuild.h"

#if WITH_EDITOR
#include "DataDrivenShaderPlatformInfo.h"
#include "Materials/HLSLMaterialTranslator.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialShaderMapKey.h"
#include "Materials/MaterialShaderMapLayout.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "MaterialShared.h"
#include "MeshMaterialShaderType.h"
#include "MIR/MIRModule.h"

// Helper class for getting translation output from a Material/Material Instance.
class FDebugShaderInfoMaterialResource : public FMaterialResource
{
public:
	FDebugShaderInfoMaterialResource(UMaterial* InMat, UMaterialInstance* InMatInstance, const ERHIFeatureLevel::Type FeatureLevel, const EShaderPlatform ShaderPlatform,
		const EMaterialQualityLevel::Type QualityLevel)
		: FMaterialResource()
	{
		SetMaterial(InMat);
		SetMaterialInstance(InMatInstance);

		SetQualityLevelProperties(ShaderPlatform, QualityLevel);
	}

	virtual ~FDebugShaderInfoMaterialResource() = default;

	// OutErrors, when given, receives the translation errors. TargetPlatform selects the shader map id the cook builds.
	bool TryBuildCompilationOutput(FMaterialCompilationOutput& OutCompilationOutput, TArray<FString>* OutErrors = nullptr, const ITargetPlatform* TargetPlatform = nullptr)
	{
		FStaticParameterSet UsedStaticParams;

		if (MaterialInstance)
		{
			MaterialInstance->GetStaticParameterValues(UsedStaticParams);
		}
		else if (Material)
		{
			Material->GetStaticParameterValues(UsedStaticParams);
		}
		else
		{
			UE_LOGF(LogMaterial, Error, "FDebugShaderInfoMaterialResource created without Material or MaterialInstance");
			return false;
		}

		FMaterialShaderMapId ShaderMapId;
		BuildShaderMapId(ShaderMapId, TargetPlatform);

		// This path stays deliberately MIR-only rather than routing through the shared dispatch in
		// TranslateMaterialToHLSL: it gates no content and only estimates a shader layout.
		// TODO: Handle DDC Key creation once new translator supports it
		if (ShaderMapId.bUsingNewHLSLGenerator)
		{
			// Everything else this material needs is derived from the resource itself, so the remaining
			// fields stay null: no preview expression and no insights.
			FTranslateMaterialParams TranslateParams;
			TranslateParams.Material = this;
			TranslateParams.TargetPlatform = TargetPlatform;
			TranslateParams.FeatureLevel = ShaderMapId.FeatureLevel;
			TranslateParams.QualityLevel = GetQualityLevel();
			TranslateParams.StaticParameters = &UsedStaticParams;
			TranslateParams.bAllowPixelDepthOffset = AllowPixelDepthOffset();
			TranslateParams.OutCompileErrors = OutErrors;

			MIR::FModule Module;
			return MaterialTranslation::TranslateMaterialToMIR(TranslateParams, Module, OutCompilationOutput) == MaterialTranslation::EMaterialTranslationResult::Succeeded;
		}
		else
		{
			FUtf8String MaterialTranslationDDCKeyString = GetMaterialShaderMapKeyString(ShaderMapId, FConservativeShaderParameters(this), GetShaderPlatform(), false);
			// A translator is single use, and a derived data cache entry that fails validation asks for a fresh one that skips the cache.
			auto Translate = [this, &OutCompilationOutput, &UsedStaticParams, &ShaderMapId, TargetPlatform, &MaterialTranslationDDCKeyString](bool bDisableDDC)
			{
				FHLSLMaterialTranslator MaterialTranslator(this, OutCompilationOutput, UsedStaticParams, GetShaderPlatform(), GetQualityLevel(), ShaderMapId.FeatureLevel, TargetPlatform, &ShaderMapId.SubstrateCompilationConfig, MaterialTranslationDDCKeyString);
				return MaterialTranslator.Translate(bDisableDDC);
			};
			EHLSLMaterialTranslatorResult Result = Translate(false);
			if (Result == EHLSLMaterialTranslatorResult::RetryWithoutDDC)
			{
				OutCompilationOutput = FMaterialCompilationOutput();
				Result = Translate(true);
			}
			if (OutErrors)
			{
				*OutErrors = GetCompileErrors();
			}

			return Result == EHLSLMaterialTranslatorResult::Success;
		}
	}

};

TArray<FDebugShaderTypeInfo> GetShadersUsingCompilationParameters_GameThread(UMaterialInterface* InMaterial, const EShaderPlatform InShaderPlatform)
{
	UMaterialInstance* Inst = Cast<UMaterialInstance>(InMaterial);
	FPlatformTypeLayoutParameters LayoutParams;
	LayoutParams.InitializeForPlatform(nullptr);

	FMaterialResource* Resource = InMaterial->GetMaterialResource(InShaderPlatform);

	if (Resource)
	{
		if (Resource->IsGameThreadShaderMapComplete())
		{
			const FMaterialShaderMap* ShaderMap = Resource->GetGameThreadShaderMap();
			const FMaterialCompilationOutput& CompOutput = ShaderMap->GetCompilationOutput();

			TArray<FDebugShaderTypeInfo> ShaderTypeInfos;
			Resource->GetShaderTypes(LayoutParams, ShaderTypeInfos, FCompilationShaderParameters(Resource, CompOutput));

			return ShaderTypeInfos;
		}
	}
	UMaterial* BaseMaterial = InMaterial->GetMaterial();
	FDebugShaderInfoMaterialResource ShaderInfoResource(BaseMaterial, Inst, GMaxRHIFeatureLevel, InShaderPlatform, EMaterialQualityLevel::Num);

	FMaterialCompilationOutput CompOutput;
	const bool bValidOutput = ShaderInfoResource.TryBuildCompilationOutput(CompOutput);

	TArray<FDebugShaderTypeInfo> ShaderTypeInfos;
	if (bValidOutput)
	{
		ShaderInfoResource.GetShaderTypes(LayoutParams, ShaderTypeInfos, FCompilationShaderParameters(&ShaderInfoResource, CompOutput));
	}
	else
	{
		UE_LOGF(LogMaterial, Display, ("Failed to translate material resource (in %ls hierarchy) for Compilation Output. Returning Conservative Shader Layout"),
			*ShaderInfoResource.GetFriendlyName());

		ShaderInfoResource.GetShaderTypes(LayoutParams, ShaderTypeInfos, FConservativeShaderParameters(&ShaderInfoResource));
	}

	return ShaderTypeInfos;
}

bool ForEachMaterialShaderInLayout_GameThread(
	UMaterialInterface* InMaterial,
	const EShaderPlatform InShaderPlatform,
	const EMaterialQualityLevel::Type InQualityLevel,
	const ITargetPlatform* InTargetPlatform,
	const FMaterialShaderMap* InCompiledShaderMap,
	TArray<FString>& OutErrors,
	TFunctionRef<void(const FVertexFactoryType* VertexFactoryType, const FShaderType* ShaderType, const FShaderPipelineType* PipelineType, int32 PermutationId)> Visitor)
{
	OutErrors.Reset();

	FDebugShaderInfoMaterialResource ShaderInfoResource(InMaterial->GetMaterial(), Cast<UMaterialInstance>(InMaterial), FDataDrivenShaderPlatformInfo::GetMaxFeatureLevel(InShaderPlatform), InShaderPlatform, InQualityLevel);

	FMaterialCompilationOutput TranslatedOutput;
	if (!InCompiledShaderMap && !ShaderInfoResource.TryBuildCompilationOutput(TranslatedOutput, &OutErrors, InTargetPlatform))
	{
		if (OutErrors.IsEmpty())
		{
			OutErrors.Add(FString::Printf(TEXT("Failed to translate material %s."), *ShaderInfoResource.GetFriendlyName()));
		}
		return false;
	}

	FPlatformTypeLayoutParameters LayoutParams;
	LayoutParams.InitializeForPlatform(InTargetPlatform);

	// The editor adds IsODSCOnly to every permutation, for shaders it compiles on demand; a cook for a target platform does not.
	EShaderPermutationFlags PermutationFlags = GetShaderPermutationFlags(LayoutParams);
	if (InTargetPlatform)
	{
		EnumRemoveFlags(PermutationFlags, EShaderPermutationFlags::IsODSCOnly);
	}

	const FMaterialCompilationOutput& CompilationOutput = InCompiledShaderMap ? InCompiledShaderMap->GetCompilationOutput() : TranslatedOutput;
	FCompilationShaderParameters MaterialParameters(&ShaderInfoResource, CompilationOutput);
	// The parameters read the material cache tag count off the resource's shader map, which this resource has none of.
	MaterialParameters.NumMaterialCacheTags = (int8)FMaterialUniformView(CompilationOutput).GetMaterialCacheTagStacks().Num();
	const FMaterialShaderMapLayout& Layout = AcquireMaterialShaderMapLayout(InShaderPlatform, PermutationFlags, MaterialParameters);
	FMaterialShaderMapId ShaderMapId;
	if (InCompiledShaderMap)
	{
		ShaderMapId = InCompiledShaderMap->GetShaderMapId();
	}
	else
	{
		ShaderInfoResource.BuildShaderMapId(ShaderMapId, InTargetPlatform);
	}
	ForEachShaderInMaterialShaderMapLayout(ShaderInfoResource, InShaderPlatform, Layout, ShaderMapId, Visitor);
	return true;
}

EMaterialQualityLevel::Type GetMaterialQualityLevelForCooking(UMaterialInterface* InShaderMapOwner, const EShaderPlatform InShaderPlatform, const EMaterialQualityLevel::Type InQualityLevel)
{
	if (InQualityLevel >= EMaterialQualityLevel::Num)
	{
		return EMaterialQualityLevel::Num;
	}

	TArray<bool, TInlineAllocator<EMaterialQualityLevel::Num>> QualityLevelsUsed;
	InShaderMapOwner->GetQualityLevelUsageForCooking(QualityLevelsUsed, InShaderPlatform);
	return QualityLevelsUsed[InQualityLevel] ? InQualityLevel : EMaterialQualityLevel::Num;
}

#endif // WITH_EDITOR
