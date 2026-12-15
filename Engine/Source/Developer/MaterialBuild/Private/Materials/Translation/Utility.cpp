// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Utility.h"

#if WITH_EDITOR

#include "AssetRegistry/IAssetRegistry.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "MaterialCachedData.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialAttributeDefinitions.h"
#include "Materials/MaterialAttributesAggregate.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialLayersFunctions.h"
#include "Materials/MaterialParameters.h"
#include "Materials/Translation/MaterialBuiltinNames.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/Translation/MaterialModuleData.h"
#include "MIR/MIREmitter.h"
#include "MIR/MIRUserData.h"
#include "MIR/MIRValues.h"
#include "Misc/PackageName.h"
#include "RenderUtils.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"

// Finds the expression input index. Although the implementation has O(n) complexity, it is only used for error reporting.
static int32 SlowFindExpressionInputIndex(UMaterialExpression* Expression, const FExpressionInput* InInput)
{
	for (FExpressionInputIterator It{ Expression }; It; ++It)
	{
		if (It.Input == InInput)
		{
			return It.Index;
		}
	}
	return -1;
}

FName MaterialTranslation::SlowFindInputName(UMaterialExpression* Expression, const FExpressionInput* InInput)
{
	if (!Expression)
	{
		return FName{};
	}
	int32 InputIndex = SlowFindExpressionInputIndex(Expression, InInput);
	return InputIndex != INDEX_NONE ? Expression->GetInputName(InputIndex) : FName{};
}

void MaterialTranslation::AppendMissingPackageDependencies(const UObject* Object, FString& InOutMessage)
{
	IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
	if (!Object || !AssetRegistry)
	{
		return;
	}

	// The asset registry keeps the import table's dependencies even when the import failed to load.
	const FName PackageName = Object->GetPackage()->GetFName();
	TArray<FName> Dependencies;
	AssetRegistry->GetDependencies(PackageName, Dependencies, UE::AssetRegistry::EDependencyCategory::Package);

	TArray<FString> Missing;
	for (FName Dependency : Dependencies)
	{
		FString DependencyName = Dependency.ToString();
		if (!FPackageName::IsScriptPackage(DependencyName) && !FPackageName::IsVersePackage(DependencyName) && !FPackageName::DoesPackageExist(DependencyName))
		{
			Missing.Add(MoveTemp(DependencyName));
		}
	}

	if (!Missing.IsEmpty())
	{
		// The registry's dependency order differs from one process to the next.
		Missing.Sort();
		InOutMessage += FString::Printf(TEXT("\nMissing package dependencies are: %s"), *FString::Join(Missing, TEXT(", ")));
	}
}

void MaterialTranslation::RequestMaterialPropertyPrecision(MIR::FValueRef Value, EMaterialProperty Property)
{
	// Precision must not propagate backwards onto uniforms.
	if (!Value.IsValid() || Value->HasFlags(MIR::EValueFlags::Uniform) || Property >= MP_MaterialAttributes)
	{
		return;
	}

	FMaterialAggregateAttribute const* AttributeInfo = MaterialAttributesAggregate::GetAttribute(Property);
	if (!AttributeInfo)
	{
		return;
	}

	switch (AttributeInfo->Precision)
	{
		case EMaterialAttributePrecision::Half:
			Value->PrecisionFlags |= MIR::EPrecisionFlags::HalfRequested;
			break;
		case EMaterialAttributePrecision::Full:
			Value->PrecisionFlags |= MIR::EPrecisionFlags::FullRequested;
			break;
		default:
			break;
	}
}

MIR::EPrecisionFlags MaterialTranslation::GetPrecisionFlags(EMaterialExpressionPrecision Precision)
{
	switch (Precision)
	{
		case EMaterialExpressionPrecision::Full: return MIR::EPrecisionFlags::FullRequested;
		case EMaterialExpressionPrecision::Half: return MIR::EPrecisionFlags::HalfRequested;
		default: return MIR::EPrecisionFlags::None;
	}
}

MIR::FValueRef MaterialTranslation::BuildParameterValue(FMaterialEmitter& Em, UMaterialExpression* Expr, const FMaterialEmitter::FParameterParams& Options)
{
	FMaterialParameterMetadata Metadata;
	if (!Expr->GetParameterValue(Metadata))
	{
		return Em.Errorf(TEXT("Could not get parameter value from expression '%s'."), *Expr->GetName());
	}

	FMaterialEmitter::FParameterParams ExpressionOptions = Options;
	ExpressionOptions.SourceExpression = Expr;
	return Em.Parameter(Expr->GetParameterName(), Metadata, ExpressionOptions);
}

MIR::FValueRef MaterialTranslation::GetMaterialExpressionParameterMetadata(FMaterialEmitter& Em, UMaterialExpression* Expr, FMaterialParameterMetadata& OutMetadata)
{
	if (!Expr->GetParameterValue(OutMetadata))
	{
		return Em.Errorf(TEXT("Could not get parameter value from expression '%s'."), *Expr->GetName());
	}

	Em.ApplyParameterOverrides(Expr->GetParameterName(), OutMetadata);
	return {};
}

void MaterialTranslation::BuildParticleSubUV(FMaterialEmitter& Em, UMaterialExpressionTextureSample* Expr, MIR::FValueRef TextureValue, EMaterialSamplerType SamplerType, bool bBlend, MIR::FValueRef DummyDependency)
{
	// Although the parent UMaterialExpressionTextureSample class includes an automatic view mip bias flag, it is specifically ignored by ParticleSubUV.
	const bool bAutomaticViewMipBias = false;

	MIR::FValueRef TexCoords0 = DummyDependency
		? Em.Builtin(MaterialBuiltins::ParticleSubUVCoords0, { DummyDependency })
		: Em.Builtin(MaterialBuiltins::ParticleSubUVCoords0);

	MIR::FValueRef Sample0 = Expr->BuildTextureSample(Em, TextureValue, SamplerType, TexCoords0, bAutomaticViewMipBias);

	if (bBlend)
	{
		MIR::FValueRef TexCoords1 = Em.Builtin(MaterialBuiltins::ParticleSubUVCoords1);
		MIR::FValueRef Sample1 = Expr->BuildTextureSample(Em, TextureValue, SamplerType, TexCoords1, bAutomaticViewMipBias);

		MIR::FValueRef SubImageLerp = Em.Builtin(MaterialBuiltins::ParticleSubUVLerp);

		Sample0 = Em.Lerp(Sample0, Sample1, SubImageLerp);
	}

	// Same outputs as UMaterialExpressionTextureSample
	Em.Output(0, Em.Swizzle(Sample0, MIR::FSwizzleMask::XYZ()));
	Em.Output(1, Em.Subscript(Sample0, 0));
	Em.Output(2, Em.Subscript(Sample0, 1));
	Em.Output(3, Em.Subscript(Sample0, 2));
	Em.Output(4, Em.Subscript(Sample0, 3));
	Em.Output(5, Sample0);
}

void MaterialTranslation::BuildBinaryOperatorWithDefaults(FMaterialEmitter& Em, MIR::EOperator Op, const FExpressionInput* A, float ConstA, const FExpressionInput* B, float ConstB)
{
	MIR::FValueRef AVal = Em.InputDefaultFloat(A, ConstA);
	MIR::FValueRef BVal = Em.InputDefaultFloat(B, ConstB);
	Em.Output(0, Em.Operator(Op, AVal, BVal));
}

void MaterialTranslation::BuildTernaryOperatorWithDefaults(FMaterialEmitter& Em, MIR::EOperator Op, const FExpressionInput* A, float ConstA, const FExpressionInput* B, float ConstB, const FExpressionInput* C, float ConstC)
{
	MIR::FValueRef AVal = Em.InputDefaultFloat(A, ConstA);
	MIR::FValueRef BVal = Em.InputDefaultFloat(B, ConstB);
	MIR::FValueRef CVal = Em.InputDefaultFloat(C, ConstC);
	Em.Output(0, Em.Operator(Op, AVal, BVal, CVal));
}

MIR::FValueRef MaterialTranslation::GetTrigonometricInputWithPeriod(FMaterialEmitter& Em, const FExpressionInput* Input, float Period)
{
	// Get input after checking it has primitive type.
	MIR::FValueRef Value = Em.CheckIsArithmetic(Em.Input(Input));
	if (Period > 0.0f)
	{
		Value = Em.Multiply(Value, Em.ConstantFloat(2.0f * (float)UE_PI / Period));
	}
	return Value;
}

ERHIFeatureLevel::Type MaterialTranslation::GetFeatureLevelToCompile(EShaderPlatform ShaderPlatform, ERHIFeatureLevel::Type FeatureLevel)
{
	// Preview platforms use their parent's material logic.
	if (FDataDrivenShaderPlatformInfo::GetIsPreviewPlatform(ShaderPlatform))
	{
		return FDataDrivenShaderPlatformInfo::GetMaxFeatureLevel(FDataDrivenShaderPlatformInfo::GetPreviewShaderPlatformParent(ShaderPlatform));
	}
	return FeatureLevel;
}

bool MaterialTranslation::IsMaterialLayerActive(TConstArrayView<TObjectPtr<UMaterialFunctionInterface>> InLayers, TConstArrayView<bool> InLayerStates, int32 InLayerIndex)
{
	return InLayers.IsValidIndex(InLayerIndex) && InLayers[InLayerIndex] && (!InLayerStates.IsValidIndex(InLayerIndex) || InLayerStates[InLayerIndex]);
}

void MaterialTranslation::UpdateMaterialLayerFunctions(const FMaterialModuleParams& Params)
{
	// The stack the layers expression builds is the override of the static parameter set, else its defaults, which the
	// cached expression data of the material holds.
	FMaterialLayersFunctions OverrideLayers;
	TConstArrayView<TObjectPtr<UMaterialFunctionInterface>> Layers;
	TConstArrayView<TObjectPtr<UMaterialFunctionInterface>> Blends;
	TConstArrayView<bool> LayerStates;
	if (Params.StaticParameters && Params.StaticParameters->GetMaterialLayers(OverrideLayers))
	{
		Layers = OverrideLayers.Layers;
		Blends = OverrideLayers.Blends;
		LayerStates = OverrideLayers.EditorOnly.LayerStates;
	}
	else
	{
		const FMaterialCachedExpressionData& CachedExpressionData = Params.MaterialInterface->GetCachedExpressionData();
		if (!CachedExpressionData.bHasMaterialLayers)
		{
			return;
		}
		Layers = CachedExpressionData.MaterialLayers.Layers;
		Blends = CachedExpressionData.MaterialLayers.Blends;
		if (CachedExpressionData.EditorOnlyData)
		{
			LayerStates = CachedExpressionData.EditorOnlyData->MaterialLayers.LayerStates;
		}
	}

	// The functions the layers expression builds: those of the active layers, and of the blends onto those layers.
	TArray<UMaterialFunctionInterface*, TInlineAllocator<16>> Functions;
	for (int32 LayerIndex = 0; LayerIndex < Layers.Num(); ++LayerIndex)
	{
		if (!IsMaterialLayerActive(Layers, LayerStates, LayerIndex))
		{
			continue;
		}
		Functions.AddUnique(Layers[LayerIndex]);

		const int32 BlendIndex = LayerIndex - 1;
		if (Blends.IsValidIndex(BlendIndex) && Blends[BlendIndex])
		{
			Functions.AddUnique(Blends[BlendIndex]);
		}
	}
	if (Functions.IsEmpty())
	{
		return;
	}

	// The update can write function call expressions, which is only safe on the game thread.
	checkf(IsInGameThread(), TEXT("The layer functions of %s would be brought up to date off the game thread."), *Params.MaterialInterface->GetPathName());
	for (UMaterialFunctionInterface* Function : Functions)
	{
		Function->UpdateFromFunctionResource();
	}
}

namespace MaterialTranslation
{
	// Compatibility mode: the primitive values that a static switch yielding MaterialAttributes passed through from its
	// active branch.
	struct FStaticSwitchPrimitives
	{
		TSet<const MIR::FValue*> Values;
	};
}

void MaterialTranslation::RecordStaticSwitchPrimitive(FMaterialEmitter& Em, MIR::FValueRef Value)
{
	Em.BuildUserData().GetOrSetNew<FStaticSwitchPrimitives>().Values.Add(Value);
}

MIR::FValueRef MaterialTranslation::MakeStaticSwitchPrimitiveMaterialAttributes(FMaterialEmitter& Em, MIR::FValueRef Value)
{
	const FStaticSwitchPrimitives* StaticSwitchPrimitives = Em.BuildUserData().Get<FStaticSwitchPrimitives>();
	if (!StaticSwitchPrimitives || !Value)
	{
		return {};
	}

	MIR::FValue* RecordedValue = Value;
	while (const MIR::FPrecisionCast* PrecisionCast = MIR::As<MIR::FPrecisionCast>(RecordedValue))
	{
		RecordedValue = PrecisionCast->Arg;
	}
	if (!StaticSwitchPrimitives->Values.Contains(RecordedValue))
	{
		return {};
	}

	const MIR::FAttributeAssignment BaseColorAssignment = { *FMaterialAttributeDefinitions::GetAttributeName(MP_BaseColor), Value };
	return Em.Aggregate(Em.GetMaterialAttributesAggregate(), {}, MakeArrayView(&BaseColorAssignment, 1));
}

void MaterialTranslation::ApplyStaticSwitchPrimitive(FMaterialEmitter& Em, MIR::FValueRef& InOutValue)
{
	if (!Em.IsCompatibilityMode())
	{
		return;
	}
	if (const MIR::FValueRef StaticSwitchValue = MakeStaticSwitchPrimitiveMaterialAttributes(Em, InOutValue))
	{
		InOutValue = InOutValue.To(StaticSwitchValue);
	}
}

ERHIShadingPath::Type MaterialTranslation::GetShadingPathToCompile(EShaderPlatform ShaderPlatform, ERHIFeatureLevel::Type FeatureLevel)
{
	// Ignore out of range overrides: the result indexes the Shading Path Switch inputs.
	if (const int32 Override = GetMaterialShadingPathNodeOverride(ShaderPlatform); Override >= 0 && Override < ERHIShadingPath::Num)
	{
		return ERHIShadingPath::Type(Override);
	}
	if (IsForwardShadingEnabled(ShaderPlatform))
	{
		return ERHIShadingPath::Forward;
	}
	return FeatureLevel < ERHIFeatureLevel::SM5 ? ERHIShadingPath::Mobile : ERHIShadingPath::Deferred;
}

#endif // WITH_EDITOR
