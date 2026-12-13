// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MaterialLegacyCompile.cpp: The material bodies that run the HLSL material translator or the translation dispatcher, which
	are Engine code. The rest of the material cache and compile path is in MaterialBuild (MaterialCompileHost.cpp).
=============================================================================*/

#include "Algo/Sort.h"
#include "HAL/IConsoleManager.h"
#include "MaterialShared.h"
#include "Materials/HLSLMaterialTranslator.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialInterface.h"
#include "RenderUtils.h"

#if WITH_EDITOR
#include "Materials/MaterialInsights.h"
#include "Materials/MaterialShaderMapKey.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "Shader/Preshader2Build.h"
#include "Shader/PreshaderDebug.h"
#include "Shader/PreshaderEvaluate.h"
#endif

#if WITH_EDITOR

static TAutoConsoleVariable<bool> CVarMaterialEdPreshaderDumpToHLSL(
	TEXT("r.MaterialEditor.PreshaderDumpToHLSL"),
	true,
	TEXT("Controls whether to append preshader expressions and parameter reference counts to the HLSL source window (as comments at the end of the code)."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarMIRSamplerEstimateBias(
	TEXT("r.Material.Translator.MIRSamplerEstimateBias"),
	0,
	TEXT("Added to the estimated texture sample count before it is compared against the platform sampler limit."),
	ECVF_Default);

// Applied at comparison time only, never baked into the stored estimate.
static uint16 GetMIRSamplerEstimateBias()
{
	return (uint16)FMath::Clamp(CVarMIRSamplerEstimateBias.GetValueOnAnyThread(), 0, (int32)MAX_uint16);
}

// Whether translating a material for ShaderPlatform should capture insights for the editor UI.
//
// Feature levels compiled for all materials are the editor's own plus, while a preview platform is active, the previewed
// one.  Check if the ShaderPlatform passed in matches one of those platforms, going through GShaderPlatformForFeatureLevel
// to remap from feature level to platform.  The goal is to avoid generating Insights for platforms compiled for stats only.
static bool ShouldCaptureMaterialInsights(EShaderPlatform ShaderPlatform)
{
	bool bShouldCapture = false;
	UMaterialInterface::IterateOverActiveFeatureLevels([&bShouldCapture, ShaderPlatform](ERHIFeatureLevel::Type FeatureLevel)
	{
		bShouldCapture |= (GShaderPlatformForFeatureLevel[FeatureLevel] == ShaderPlatform);
	});

	return bShouldCapture;
}

#endif // WITH_EDITOR

namespace UE::Materials::Private
{

#if WITH_EDITOR
void MaterialInterface_AnalyzeMaterialPropertyExImpl(UMaterialInterface& Material, EMaterialProperty InProperty, FMaterialAnalysisResult& OutResult)
{
	Material.AnalyzeMaterialCompilationInCallback([InProperty, &Material](FMaterialCompiler* Compiler)
	{
		Compiler->SetMaterialProperty(InProperty);
		Material.CompileProperty(Compiler, InProperty);
	}, OutResult);
}

void MaterialInterface_AnalyzeMaterialCustomOutputImpl(UMaterialInterface& Material, UMaterialExpressionCustomOutput* InCustomOutput, int32 InOutputIndex, FMaterialAnalysisResult& OutResult)
{
	Material.AnalyzeMaterialCompilationInCallback([InCustomOutput, InOutputIndex](FMaterialCompiler* Compiler)
	{
		Compiler->SetMaterialProperty(MP_MAX, InCustomOutput->GetShaderFrequency(InOutputIndex));
		InCustomOutput->Compile(Compiler, InOutputIndex);
	}, OutResult);
}

void MaterialInterface_AnalyzeMaterialCompilationInCallbackImpl(UMaterialInterface& Material, TFunctionRef<void(FMaterialCompiler*)> InCompilationCallback, FMaterialAnalysisResult& OutResult)
{
	// FHLSLMaterialTranslator collects all required information during translation, but these data are protected. Needs to
	// derive own class from it to get access to these data.
	class FMaterialAnalyzer : public FHLSLMaterialTranslator
	{
	public:
		FMaterialAnalyzer(FMaterial* InMaterial, FMaterialCompilationOutput& InMaterialCompilationOutput, const FStaticParameterSet& StaticParameters, EShaderPlatform InPlatform, EMaterialQualityLevel::Type InQualityLevel, ERHIFeatureLevel::Type InFeatureLevel)
			: FHLSLMaterialTranslator(InMaterial, InMaterialCompilationOutput, StaticParameters, InPlatform, InQualityLevel, InFeatureLevel)
		{}

		using FHLSLMaterialTranslator::AllocatedUserTexCoords;
		using FHLSLMaterialTranslator::ShadingModelsFromCompilation;
		using FHLSLMaterialTranslator::bUsesVertexColor;
		using FHLSLMaterialTranslator::bUsesTransformVector;
		using FHLSLMaterialTranslator::bNeedsWorldPositionExcludingShaderOffsets;
		using FHLSLMaterialTranslator::bUsesAOMaterialMask;
		using FHLSLMaterialTranslator::bUsesLightmapUVs;
		using FHLSLMaterialTranslator::bUsesVertexPosition;
	};

	FMaterialCompilationOutput TempOutput;
	FMaterialResource* MaterialResource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
	if (MaterialResource == nullptr)
	{
		Material.ForceRecompileForRendering(); // Make sure material has a resource to avoid crash
		MaterialResource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
	}

	FMaterialShaderMapId ShaderMapID;
	MaterialResource->BuildShaderMapId(ShaderMapID, nullptr);
	FStaticParameterSet StaticParamSet;
	MaterialResource->GetStaticParameterSet(StaticParamSet);
	FMaterialAnalyzer MaterialTranslator(MaterialResource, TempOutput, StaticParamSet, GMaxRHIShaderPlatform, MaterialResource->GetQualityLevel(), GMaxRHIFeatureLevel);

	InCompilationCallback(&MaterialTranslator);

	// Request data from translator
	OutResult.TextureCoordinates = MaterialTranslator.AllocatedUserTexCoords;
	OutResult.ShadingModels = MaterialTranslator.ShadingModelsFromCompilation;
	OutResult.bRequiresVertexData =
		MaterialTranslator.bUsesVertexColor ||
		MaterialTranslator.bUsesTransformVector ||
		MaterialTranslator.bNeedsWorldPositionExcludingShaderOffsets ||
		MaterialTranslator.bUsesAOMaterialMask ||
		MaterialTranslator.bUsesLightmapUVs ||
		MaterialTranslator.bUsesVertexPosition;
	OutResult.bRequiresWorldPosition =
		MaterialTranslator.bUsesVertexPosition ||
		MaterialTranslator.bNeedsWorldPositionExcludingShaderOffsets;
	OutResult.EstimatedNumTextureSamplesVS = TempOutput.EstimatedNumTextureSamplesVS;
	OutResult.EstimatedNumTextureSamplesPS = TempOutput.EstimatedNumTextureSamplesPS;
}

// The FMaterial and FMaterialResource bodies that need Engine code. They read and write private members of FMaterial,
// FMaterialResource and FUniformExpressionSet, which befriend this struct.
struct FMaterialLegacyCompileAccess
{
	static bool Translate(
		FMaterial& Material,
		const FMaterialShaderMapId& InShaderMapId,
		const FStaticParameterSet& InStaticParameters,
		const ITargetPlatform* InTargetPlatform,
		FMaterialCompilationOutput& OutCompilationOutput,
		TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FMaterial::Translate);
		FTranslateMaterialParams Params;
		Params.Material = &Material;
		Params.TargetPlatform = InTargetPlatform;
		Params.FeatureLevel = InShaderMapId.FeatureLevel;
		Params.QualityLevel = InShaderMapId.QualityLevel;
		Params.StaticParameters = &InStaticParameters;
		Params.PreviewExpression = Material.GetMaterialGraphNodePreviewExpression();
		Params.PreviewOutputIndex = Material.GetMaterialGraphNodePreviewOutputIndex();
		Params.bPreviewLinear = Material.IsMaterialGraphPreviewLinear();
		Params.ShaderMapId = &InShaderMapId;
		Params.bAllowPixelDepthOffset = Material.AllowPixelDepthOffset();
		Params.OutCompileErrors = &Material.CompileErrors;
		Params.OutErrorExpressions = &Material.ErrorExpressions;

		// MaterialInsights is an editor-only diagnostic payload, kept on the resource that produced it.  Skip during cook, skip
		// for resources that are never inspected (preview thumbnails), and skip shader platforms the editor has no way to display
		// (see ShouldCaptureMaterialInsights), typically those compiled only for stats.
		if (Material.GetMaterialInterface() != nullptr && !IsRunningCookCommandlet() && Material.ShouldWriteMaterialInsights() && (Material.ShouldCaptureMaterialInsightsOnAnyPlatform() || ShouldCaptureMaterialInsights(Material.GetShaderPlatform())))
		{
			// Discard whatever the previous translation captured; these insights describe this translation only.
			Material.MaterialInsights = MakePimpl<FMaterialInsights>();
			Params.TargetInsights = Material.MaterialInsights.Get();
		}

		return MaterialTranslation::TranslateMaterialToHLSL(Params, OutCompilationOutput, OutMaterialEnvironment);
	}

	static bool GetMaterialExpressionSource(FMaterial& Material, FString& OutSource)
	{
		const ITargetPlatform* TargetPlatform = nullptr;

		FMaterialShaderMapId ShaderMapId;
		Material.BuildShaderMapId(ShaderMapId, TargetPlatform);
		FStaticParameterSet StaticParameterSet;
		Material.GetStaticParameterSet(StaticParameterSet);

		FMaterialCompilationOutput NewCompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> MaterialEnvironment;
		const bool bSuccess = Material.Translate(ShaderMapId, StaticParameterSet, TargetPlatform, NewCompilationOutput, MaterialEnvironment);

		if (bSuccess)
		{
			FString* Source = MaterialEnvironment->IncludeVirtualPathToContentsMap.Find(TEXT("/Engine/Generated/Material.ush"));
			if (Source)
			{
				OutSource = MoveTemp(*Source);

				// If we've succesfully translated using the new translator, let's compile w/ the old translator so we have source to compare against.
				if (ShaderMapId.bUsingNewHLSLGenerator)
				{
					ShaderMapId.bUsingNewHLSLGenerator = false;
					UE::MaterialBuild::RestoreForcedDynamicStaticSwitches(ShaderMapId, StaticParameterSet);

					// Translate_Legacy will fill out FMaterialInsights::Legacy_ShaderStringParameters
					FMaterialCompilationOutput LegacyNewCompilationOutput;
					TRefCountPtr<FSharedShaderCompilerEnvironment> LegacyMaterialEnvironment;
					FTranslateMaterialParams LegacyParams;
					LegacyParams.Material = &Material;
					LegacyParams.TargetPlatform = TargetPlatform;
					LegacyParams.FeatureLevel = ShaderMapId.FeatureLevel;
					LegacyParams.QualityLevel = Material.GetQualityLevel();
					LegacyParams.StaticParameters = &StaticParameterSet;
					LegacyParams.ShaderMapId = &ShaderMapId;
					LegacyParams.bAllowPixelDepthOffset = Material.AllowPixelDepthOffset();
					MaterialTranslation::TranslateMaterialToHLSL(LegacyParams, LegacyNewCompilationOutput, LegacyMaterialEnvironment);
				}

				if (CVarMaterialEdPreshaderDumpToHLSL.GetValueOnGameThread())
				{
					OutSource.AppendChar('\n');

					TMap<FString, uint32> ParameterReferences;
					FMaterialRenderContext MaterialContext(nullptr, Material, nullptr);
					UE::Shader::FPreshaderDataContext PreshaderContextBase(NewCompilationOutput.UniformExpressionSet.UniformPreshaderData);
					for (int32 PreshaderIndex = 0; PreshaderIndex < NewCompilationOutput.UniformExpressionSet.UniformPreshaders.Num(); PreshaderIndex++)
					{
						const FMaterialUniformPreshaderHeader& PreshaderHeader = NewCompilationOutput.UniformExpressionSet.UniformPreshaders[PreshaderIndex];

						UE::Shader::FPreshaderDataContext PreshaderContext(PreshaderContextBase, PreshaderHeader.OpcodeOffset, PreshaderHeader.OpcodeSize);
						FString PreshaderDebug = PreshaderGenerateDebugString(NewCompilationOutput.UniformExpressionSet, MaterialContext, PreshaderContext, &ParameterReferences);

						// If this is a numeric field, add a swizzle for it
						const TCHAR* SwizzleSuffix = TEXT("");
						if (((uint8)PreshaderHeader.Type >= (uint8)UE::Shader::EValueType::Float1 && (uint8)PreshaderHeader.Type <= (uint8)UE::Shader::EValueType::Float4) ||
							((uint8)PreshaderHeader.Type >= (uint8)UE::Shader::EValueType::Int1 && (uint8)PreshaderHeader.Type <= (uint8)UE::Shader::EValueType::Int4) ||
							((uint8)PreshaderHeader.Type >= (uint8)UE::Shader::EValueType::Bool1 && (uint8)PreshaderHeader.Type <= (uint8)UE::Shader::EValueType::Bool4))
						{
							UE::Shader::FType ShaderType(PreshaderHeader.Type);

							// First axis is offset, second axis is number of components (minus one)
							static const TCHAR* SwizzleTable[4][4] =
							{
								{ TEXT(".x"), TEXT(".xy"), TEXT(".xyz"), TEXT(".xyzw") },
								{ TEXT(".y"), TEXT(".yz"), TEXT(".yzw"), TEXT(".yzw?") },
								{ TEXT(".z"), TEXT(".zw"), TEXT(".zw?"), TEXT(".zw??") },
								{ TEXT(".w"), TEXT(".w?"), TEXT(".w??"), TEXT(".w???") },
							};
							SwizzleSuffix = SwizzleTable[PreshaderHeader.BufferOffset % 4][ShaderType.GetNumComponents() - 1];
						}

						OutSource.Appendf(TEXT("// PreshaderBuffer[%d]%s = %s\n"), PreshaderHeader.BufferOffset / 4, SwizzleSuffix, *PreshaderDebug);
					}

					// Sort parameter references by frequency
					TArray<FSetElementId> ParameterReferencesSort;
					ParameterReferencesSort.Reserve(ParameterReferences.Num());
					for (auto ParameterReferenceIt = ParameterReferences.CreateConstIterator(); ParameterReferenceIt; ++ParameterReferenceIt)
					{
						ParameterReferencesSort.Add(ParameterReferenceIt.GetId());
					}
					Algo::Sort(ParameterReferencesSort, [&ParameterReferences](const FSetElementId& A, const FSetElementId& B)
						{
							const auto& ParameterReferenceA = ParameterReferences.Get(A);
							const auto& ParameterReferenceB = ParameterReferences.Get(B);
							if (ParameterReferenceA.Value != ParameterReferenceB.Value)
							{
								// Descending count
								return ParameterReferenceA.Value > ParameterReferenceB.Value;
							}
							return ParameterReferenceA.Key < ParameterReferenceB.Key;
						});

					// Print parameter references
					OutSource.Append("\n// Preshader parameter reference counts:\n");

					for (int32 ParameterReferenceIndex = 0; ParameterReferenceIndex < ParameterReferencesSort.Num(); ++ParameterReferenceIndex)
					{
						const auto& ParameterReference = ParameterReferences.Get(ParameterReferencesSort[ParameterReferenceIndex]);
						OutSource.Appendf(TEXT("// Param[\"%s\"] = %d\n"), *ParameterReference.Key, ParameterReference.Value);
					}
				}
				return true;
			}
		}
		return false;
	}

	static void GetPreshaderStats(const FMaterial& Material, FPreshaderStats& OutStats)
	{
		OutStats = FPreshaderStats();

		const FMaterialShaderMap* ShaderMap = Material.GetGameThreadShaderMap();
		if (ShaderMap)
		{
			const FMaterialCompilationOutput& CompilationOutput = ShaderMap->GetCompilationOutput();
			if (CompilationOutput.UsesUniformTable())
			{
				const FMaterialUniformTable& UniformTable = CompilationOutput.UniformTable;

				TArray<FString> PreshaderInstructions;
				UE::Preshader2::Print(UniformTable.PreshaderData, {}, PreshaderInstructions);

				OutStats.NumOutputs = CompilationOutput.NumPreshaderOutputs;
				OutStats.NumParameters = (uint32)UniformTable.NumericParameterSlots.Num();
				OutStats.NumOps = (uint32)(PreshaderInstructions.Num() + UniformTable.TextureValues.Num());
				OutStats.NumOpBytes = UniformTable.PreshaderData.Data.Num();
				return;
			}

			const FUniformExpressionSet& UniformExpressionSet = ShaderMap->GetUniformExpressionSet();

			// Original translator: one opcode block per output, walked by the stack machine's debug evaluator.
			FMaterialRenderContext MaterialContext(nullptr, Material, nullptr);
			UE::Shader::FPreshaderDataContext PreshaderContextBase(UniformExpressionSet.UniformPreshaderData);
			for (const FMaterialUniformPreshaderHeader& PreshaderHeader : UniformExpressionSet.UniformPreshaders)
			{
				UE::Shader::FPreshaderDataContext PreshaderContext(PreshaderContextBase, PreshaderHeader.OpcodeOffset, PreshaderHeader.OpcodeSize);
				PreshaderComputeDebugStats(UniformExpressionSet, MaterialContext, PreshaderContext, OutStats.NumParameters, OutStats.NumOps);

				OutStats.NumOpBytes += PreshaderHeader.OpcodeSize;
			}
			OutStats.NumOutputs += (uint32)UniformExpressionSet.UniformPreshaders.Num();

			// New translator: a single Preshader2 bytecode stream, preceded by a batch of direct parameter evaluations which
			// load parameters into the buffer without any bytecode.
			//
			// Note this is keyed off the original translator's header array being empty rather than off FPreshaderData::bPreshader2,
			// which is only set when the first opcode is emitted, and so is still false for a material with only direct parameter copies.
			if (UniformExpressionSet.UniformPreshaders.IsEmpty())
			{
				const uint32 NumParameterEvaluations = (uint32)UniformExpressionSet.UniformParameterEvaluations.Num();

				TArray<FString> Preshader2Instructions;
				UE::Preshader2::Print(UniformExpressionSet.UniformPreshaderData, {}, Preshader2Instructions);

				OutStats.NumOutputs += ShaderMap->GetCompilationOutput().NumPreshaderOutputs;
				OutStats.NumParameters += NumParameterEvaluations;
				OutStats.NumOps += Preshader2Instructions.Num();
				OutStats.NumOpBytes += UniformExpressionSet.UniformPreshaderData.Data.Num();
			}
		}
	}

	static EMaterialTranslateValidationFlags Resource_GetMaterialTranslateValidationFlags(const FMaterialResource& Resource)
	{
		return Resource.Material->GetPartial<FMaterialBuildData>().GetMaterialTranslateValidationFlags();
	}

	static bool Resource_CheckInValidStateForCompilation(const FMaterialResource& Resource, FMaterialCompiler* Compiler)
	{
		return Resource.Material && Resource.Material->GetPartial<FMaterialBuildEngineData>().CheckInValidStateForCompilation(Compiler);
	}
};

bool FMaterial_TranslateImpl(
	FMaterial& Material,
	const FMaterialShaderMapId& InShaderMapId,
	const FStaticParameterSet& InStaticParameters,
	const ITargetPlatform* InTargetPlatform,
	FMaterialCompilationOutput& OutCompilationOutput,
	TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment)
{
	return FMaterialLegacyCompileAccess::Translate(Material, InShaderMapId, InStaticParameters, InTargetPlatform, OutCompilationOutput, OutMaterialEnvironment);
}

bool FMaterial_GetMaterialExpressionSourceImpl(FMaterial& Material, FString& OutSource)
{
	return FMaterialLegacyCompileAccess::GetMaterialExpressionSource(Material, OutSource);
}

void FMaterial_GetPreshaderStatsImpl(const FMaterial& Material, FPreshaderStats& OutStats)
{
	FMaterialLegacyCompileAccess::GetPreshaderStats(Material, OutStats);
}

EMaterialTranslateValidationFlags FMaterialResource_GetMaterialTranslateValidationFlagsImpl(const FMaterialResource& Resource)
{
	return FMaterialLegacyCompileAccess::Resource_GetMaterialTranslateValidationFlags(Resource);
}

bool FMaterialResource_CheckInValidStateForCompilationImpl(const FMaterialResource& Resource, FMaterialCompiler* Compiler)
{
	return FMaterialLegacyCompileAccess::Resource_CheckInValidStateForCompilation(Resource, Compiler);
}

int32 MaterialInterface_CompilePropertyImpl(UMaterialInterface& Material, FMaterialCompiler* Compiler, EMaterialProperty Property, uint32 ForceCastFlags)
{
	int32 Result = INDEX_NONE;

	if (Material.IsPropertyActive(Property))
	{
		Result = Material.CompilePropertyEx(Compiler, FMaterialAttributeDefinitionMap::GetID(Property));
	}
	else
	{
		Result = FMaterialAttributeDefinitionMap::CompileDefaultExpression(Compiler, Property);
	}

	if (Result == INDEX_NONE && Property == MP_FrontMaterial && Substrate::IsSubstrateEnabled())
	{
		Result = Compiler->SubstrateCreateAndRegisterNullMaterial();
	}

	if (Result != INDEX_NONE)
	{
		// Cast is always required to go between float and LWC
		const EMaterialValueType ResultType = Compiler->GetParameterType(Result);
		const EMaterialValueType PropertyType = FMaterialAttributeDefinitionMap::GetValueType(Property);
		if ((ForceCastFlags & MFCF_ForceCast) || IsLWCType(ResultType) != IsLWCType(PropertyType))
		{
			Result = Compiler->ForceCast(Result, PropertyType, ForceCastFlags);
		}
	}

	return Result;
}

void MaterialInterface_AnalyzeMaterialTranslationOutputImpl(
	UMaterialInterface& Material,
	FMaterialResource* MaterialResource,
	EShaderPlatform ShaderPlatform,
	bool ValidationMode,
	FMaterialAnalysisResult& OutResult)
{
	// The dispatch derives the platform from the resource, so a caller requesting a different one would silently analyze something else.
	// We could remove the ShaderPlatform parameter if we don't mind deprecating the API.
	if (!ensureMsgf(MaterialResource->GetShaderPlatform() == ShaderPlatform,
		TEXT("AnalyzeMaterialTranslationOutput called with a shader platform that does not match the resource.")))
	{
		// Leave an error string so consumers reading GetCompileErrors report the misuse rather than a bare translation failure.
		MaterialResource->SetCompileErrors({ TEXT("AnalyzeMaterialTranslationOutput called with a shader platform that does not match the resource.") });
		OutResult = {};
		return;
	}

	FStaticParameterSet StaticParamSet;
	MaterialResource->GetStaticParameterSet(StaticParamSet);

	FMaterialShaderMapId ShaderMapId;
	MaterialResource->BuildShaderMapId(ShaderMapId, nullptr);

	FMaterialCompilationOutput TempOutput;
	TRefCountPtr<FSharedShaderCompilerEnvironment> MaterialEnvironment;

	FTranslateMaterialParams Params;
	Params.Material = MaterialResource;
	Params.TargetPlatform = nullptr;
	Params.FeatureLevel = ShaderMapId.FeatureLevel;
	Params.QualityLevel = MaterialResource->GetQualityLevel();
	Params.StaticParameters = &StaticParamSet;
	Params.ShaderMapId = &ShaderMapId;
	Params.OutCompileErrors = &MaterialResource->GetCompileErrorsMutable();
	Params.OutErrorExpressions = &MaterialResource->GetErrorExpressionsMutable();
	Params.bValidationMode = ValidationMode;
	Params.bForceDisableTranslationDDC = true;
	Params.bForceLegacyCompatibilityValidation = true;

	OutResult.bTranslationSuccess = MaterialTranslation::TranslateMaterialToHLSL(Params, TempOutput, MaterialEnvironment);
	OutResult.EstimatedNumTextureSamplesVS = TempOutput.EstimatedNumTextureSamplesVS;
	OutResult.EstimatedNumTextureSamplesPS = TempOutput.EstimatedNumTextureSamplesPS;

	// This condition mirrors the dispatch inside TranslateMaterialToHLSL exactly, including the
	// restrictive mode override, so it agrees with the translator that actually ran.
	if (ShaderMapId.bUsingNewHLSLGenerator)
	{
		OutResult.SamplerEstimateBias = GetMIRSamplerEstimateBias();
	}
	else
	{
		OutResult.SamplerEstimateBias = 0;
	}
}

bool MaterialInterface_IsTextureReferencedByPropertyImpl(UMaterialInterface& Material, EMaterialProperty InProperty, const UTexture* InTexture)
{
	class FFindTextureVisitor : public IMaterialExpressionVisitor
	{
	public:
		explicit FFindTextureVisitor(const UTexture* InTexture) : Texture(InTexture), FoundTexture(false) {}

		virtual EMaterialExpressionVisitResult Visit(UMaterialExpression* InExpression) override
		{
			const UMaterialExpression::ReferencedTextureArray ReferencedTextures = InExpression->GetReferencedTextures();
			if (ReferencedTextures.Contains(Texture))
			{
				FoundTexture = true;
				return MVR_STOP;
			}
			return MVR_CONTINUE;
		}

		const UTexture* Texture;
		bool FoundTexture;
	};

	FMaterialResource* MaterialResource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
	if (!MaterialResource)
	{
		return false;
	}

	FMaterialCompilationOutput TempOutput;
	FMaterialShaderMapId ShaderMapID;
	MaterialResource->BuildShaderMapId(ShaderMapID, nullptr);
	FStaticParameterSet StaticParamSet;
	MaterialResource->GetStaticParameterSet(StaticParamSet);
	FHLSLMaterialTranslator MaterialTranslator(MaterialResource, TempOutput, StaticParamSet, GMaxRHIShaderPlatform, MaterialResource->GetQualityLevel(), GMaxRHIFeatureLevel);

	FFindTextureVisitor Visitor(InTexture);
	MaterialTranslator.VisitExpressionsForProperty(InProperty, Visitor);
	return Visitor.FoundTexture;
}

#endif // WITH_EDITOR

} // namespace UE::Materials::Private
