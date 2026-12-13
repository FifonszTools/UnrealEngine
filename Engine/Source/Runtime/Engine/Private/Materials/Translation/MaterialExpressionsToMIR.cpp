// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_EDITOR

#include "ColorManagement/ColorSpace.h"
#include "Curves/CurveLinearColorAtlas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/SpecularProfile.h"
#include "Engine/SubsurfaceProfile.h"
#include "Engine/ToonProfile.h"
#include "Field/FieldSystemTypes.h"
#include "MaterialCachedData.h"
#include "MaterialDomain.h"
#include "MaterialExpressionIO.h"
#include "Materials/Material.h"
#include "Materials/Translation/DistanceFieldTranslation.h"
#include "Materials/Translation/MaterialModuleData.h"
#include "Materials/Translation/NoiseTranslation.h"
#include "Materials/Translation/PhysicsFieldTranslation.h"
#include "Materials/Translation/SceneTextureTranslation.h"
#include "Materials/Translation/SparseVolumeTextureTranslation.h"
#include "Materials/Translation/SubstrateTranslation.h"
#include "Materials/Translation/TransformTranslation.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialAttributesAggregate.h"
#include "Materials/MaterialBuildExpressionTranslation.h"
#include "Materials/MaterialBuildUtils.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionAbs.h"
#include "Materials/MaterialExpressionAbsorptionMediumMaterialOutput.h"
#include "Materials/MaterialExpressionActorPositionWS.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionAntialiasedTextureMask.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionArccosine.h"
#include "Materials/MaterialExpressionArccosineFast.h"
#include "Materials/MaterialExpressionArcsine.h"
#include "Materials/MaterialExpressionArcsineFast.h"
#include "Materials/MaterialExpressionArctangent.h"
#include "Materials/MaterialExpressionArctangent2.h"
#include "Materials/MaterialExpressionArctangent2Fast.h"
#include "Materials/MaterialExpressionArctangentFast.h"
#include "Materials/MaterialExpressionAtmosphericLightColor.h"
#include "Materials/MaterialExpressionAtmosphericLightVector.h"
#include "Materials/MaterialExpressionBentNormalCustomOutput.h"
#include "Materials/MaterialExpressionBlackBody.h"
#include "Materials/MaterialExpressionBlend.h"
#include "Materials/MaterialExpressionBlendMaterialAttributes.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionBumpOffset.h"
#include "Materials/MaterialExpressionCameraPositionWS.h"
#include "Materials/MaterialExpressionCameraVectorWS.h"
#include "Materials/MaterialExpressionCeil.h"
#include "Materials/MaterialExpressionChannelMaskParameter.h"
#include "Materials/MaterialExpressionClamp.h"
#include "Materials/MaterialExpressionClearCoatNormalCustomOutput.h"
#include "Materials/MaterialExpressionClip.h"
#include "Materials/MaterialExpressionFirstPersonOutput.h"
#include "Materials/MaterialExpressionCloudLayer.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionCollectionTransform.h"
#include "Materials/MaterialExpressionColorRamp.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant2Vector.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionConstantBiasScale.h"
#include "Materials/MaterialExpressionConvert.h"
#include "Materials/MaterialExpressionCosine.h"
#include "Materials/MaterialExpressionCrossProduct.h"
#include "Materials/MaterialExpressionCurveAtlasRowParameter.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionDataDrivenShaderPlatformInfoSwitch.h"
#include "Materials/MaterialExpressionDBufferTexture.h"
#include "Materials/MaterialExpressionDDX.h"
#include "Materials/MaterialExpressionDDY.h"
#include "Materials/MaterialExpressionDecalColor.h"
#include "Materials/MaterialExpressionDecalDerivative.h"
#include "Materials/MaterialExpressionDecalLifetimeOpacity.h"
#include "Materials/MaterialExpressionDecalMipmapLevel.h"
#include "Materials/MaterialExpressionDeltaTime.h"
#include "Materials/MaterialExpressionDepthFade.h"
#include "Materials/MaterialExpressionDepthOfFieldFunction.h"
#include "Materials/MaterialExpressionDeriveNormalZ.h"
#include "Materials/MaterialExpressionDesaturation.h"
#include "Materials/MaterialExpressionDistance.h"
#include "Materials/MaterialExpressionDistanceCullFade.h"
#include "Materials/MaterialExpressionDistanceFieldApproxAO.h"
#include "Materials/MaterialExpressionDistanceFieldGradient.h"
#include "Materials/MaterialExpressionDistanceFieldsRenderingSwitch.h"
#include "Materials/MaterialExpressionDistanceToNearestSurface.h"
#include "Materials/MaterialExpressionDivide.h"
#include "Materials/MaterialExpressionDotProduct.h"
#include "Materials/MaterialExpressionDoubleVectorParameter.h"
#include "Materials/MaterialExpressionDynamicParameter.h"
#include "Materials/MaterialExpressionError.h"
#include "Materials/MaterialExpressionExponential.h"
#include "Materials/MaterialExpressionExponential2.h"
#include "Materials/MaterialExpressionEyeAdaptation.h"
#include "Materials/MaterialExpressionEyeAdaptationInverse.h"
#include "Materials/MaterialExpressionFeatureLevelSwitch.h"
#include "Materials/MaterialExpressionFloor.h"
#include "Materials/MaterialExpressionFmod.h"
#include "Materials/MaterialExpressionAtmosphericFogColor.h"
#include "Materials/MaterialExpressionFontSample.h"
#include "Materials/MaterialExpressionFontSampleParameter.h"
#include "Materials/MaterialExpressionFrac.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionGenericConstant.h"
#include "Materials/MaterialExpressionGetMaterialAttributes.h"
#include "Materials/MaterialExpressionGIReplace.h"
#include "Materials/MaterialExpressionHairAttributes.h"
#include "Materials/MaterialExpressionHairColor.h"
#include "Materials/MaterialExpressionHsvToRgb.h"
#include "Materials/MaterialExpressionIf.h"
#include "Materials/MaterialExpressionIfThenElse.h"
#include "Materials/MaterialExpressionLoop.h"
#include "Materials/MaterialExpressionInverseLinearInterpolate.h"
#include "Materials/MaterialExpressionIsOrthographic.h"
#include "Materials/MaterialExpressionLength.h"
#include "Materials/MaterialExpressionLightmapUVs.h"
#include "Materials/MaterialExpressionLightVector.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionLightmassReplace.h"
#include "Materials/MaterialExpressionLocalPosition.h"
#include "Materials/MaterialExpressionLogarithm.h"
#include "Materials/MaterialExpressionLogarithm10.h"
#include "Materials/MaterialExpressionLogarithm2.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMapARPassthroughCameraUV.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "Materials/MaterialExpressionMaterialCache.h"
#include "Materials/MaterialExpressionMaterialCacheFieldParameter.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionMaterialProxyReplace.h"
#include "Materials/MaterialExpressionMax.h"
#include "Materials/MaterialExpressionMeshPaintTextureObject.h"
#include "Materials/MaterialExpressionMeshPaintTextureReplace.h"
#include "Materials/MaterialExpressionMin.h"
#include "Materials/MaterialExpressionModulo.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionNaniteReplace.h"
#include "Materials/MaterialExpressionNoise.h"
#include "Materials/MaterialExpressionNormalize.h"
#include "Materials/MaterialExpressionNeuralPostProcessNode.h"
#include "Materials/MaterialExpressionObjectBounds.h"
#include "Materials/MaterialExpressionObjectLocalBounds.h"
#include "Materials/MaterialExpressionBounds.h"
#include "Materials/MaterialExpressionObjectOrientation.h"
#include "Materials/MaterialExpressionObjectPositionWS.h"
#include "Materials/MaterialExpressionObjectRadius.h"
#include "Materials/MaterialExpressionOneMinus.h"
#include "Materials/MaterialExpressionPanner.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionParticleColor.h"
#include "Materials/MaterialExpressionParticleDirection.h"
#include "Materials/MaterialExpressionParticleMacroUV.h"
#include "Materials/MaterialExpressionParticleMotionBlurFade.h"
#include "Materials/MaterialExpressionParticlePositionWS.h"
#include "Materials/MaterialExpressionParticleRadius.h"
#include "Materials/MaterialExpressionParticleRandom.h"
#include "Materials/MaterialExpressionParticleRelativeTime.h"
#include "Materials/MaterialExpressionParticleSize.h"
#include "Materials/MaterialExpressionParticleSpeed.h"
#include "Materials/MaterialExpressionParticleSubUV.h"
#include "Materials/MaterialExpressionParticleSubUVProperties.h"
#include "Materials/MaterialExpressionPathTracingBufferTexture.h"
#include "Materials/MaterialExpressionPathTracingQualitySwitch.h"
#include "Materials/MaterialExpressionPathTracingRayTypeSwitch.h"
#include "Materials/MaterialExpressionPerInstanceCustomData.h"
#include "Materials/MaterialExpressionPerInstanceFadeAmount.h"
#include "Materials/MaterialExpressionPerInstanceRandom.h"
#include "Materials/MaterialExpressionPrimitiveData.h"
#include "Materials/MaterialExpressionPixelDepth.h"
#include "Materials/MaterialExpressionPixelNormalWS.h"
#include "Materials/MaterialExpressionPower.h"
#include "Materials/MaterialExpressionPrecomputedAOMask.h"
#include "Materials/MaterialExpressionPreSkinnedLocalBounds.h"
#include "Materials/MaterialExpressionPreSkinnedNormal.h"
#include "Materials/MaterialExpressionPreSkinnedPosition.h"
#include "Materials/MaterialExpressionPreviousFrameSwitch.h"
#include "Materials/MaterialExpressionSamplePhysicsField.h"
#include "Materials/MaterialExpressionSphericalParticleOpacity.h"
#include "Materials/MaterialExpressionQualitySwitch.h"
#include "Materials/MaterialExpressionRayTracingQualitySwitch.h"
#include "Materials/MaterialExpressionRecordTextureStreamingInfo.h"
#include "Materials/MaterialExpressionReflectionCapturePassSwitch.h"
#include "Materials/MaterialExpressionReflectionVectorWS.h"
#include "Materials/MaterialExpressionRequiredSamplersSwitch.h"
#include "Materials/MaterialExpressionReroute.h"
#include "Materials/MaterialExpressionRerouteBase.h"
#include "Materials/MaterialExpressionRgbToHsv.h"
#include "Materials/MaterialExpressionRotateAboutAxis.h"
#include "Materials/MaterialExpressionRotator.h"
#include "Materials/MaterialExpressionRound.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureOutput.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureReplace.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureSample.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureSampleParameter.h"
#include "Materials/MaterialExpressionSaturate.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSceneColor.h"
#include "Materials/MaterialExpressionSceneDepth.h"
#include "Materials/MaterialExpressionSceneDepthWithoutWater.h"
#include "Materials/MaterialExpressionSceneTexelSize.h"
#include "Materials/MaterialExpressionSceneTexture.h"
#include "Materials/MaterialExpressionScreenPosition.h"
#include "Materials/MaterialExpressionSetMaterialAttributes.h"
#include "Materials/MaterialExpressionShaderStageSwitch.h"
#include "Materials/MaterialExpressionShadingModel.h"
#include "Materials/MaterialExpressionShadingPathSwitch.h"
#include "Materials/MaterialExpressionShadowReplace.h"
#include "Materials/MaterialExpressionSingleLayerWaterMaterialOutput.h"
#include "Materials/MaterialExpressionSign.h"
#include "Materials/MaterialExpressionSine.h"
#include "Materials/MaterialExpressionSkyAtmosphereLightDirection.h"
#include "Materials/MaterialExpressionSkyAtmosphereLightIlluminance.h"
#include "Materials/MaterialExpressionSkyAtmosphereViewLuminance.h"
#include "Materials/MaterialExpressionSkyLightEnvMapSample.h"
#include "Materials/MaterialExpressionSmoothStep.h"
#include "Materials/MaterialExpressionSobol.h"
#include "Materials/MaterialExpressionSparseVolumeTextureObject.h"
#include "Materials/MaterialExpressionSparseVolumeTextureSample.h"
#include "Materials/MaterialExpressionSpeedTree.h"
#include "Materials/MaterialExpressionSphereMask.h"
#include "Materials/MaterialExpressionSquareRoot.h"
#include "Materials/MaterialExpressionSRGBColorToWorkingColorSpace.h"
#include "Materials/MaterialExpressionStaticBool.h"
#include "Materials/MaterialExpressionStaticComponentMaskParameter.h"
#include "Materials/MaterialExpressionStaticSwitch.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionStep.h"
#include "Materials/MaterialExpressionSubtract.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTangent.h"
#include "Materials/MaterialExpressionTangentOutput.h"
#include "Materials/MaterialExpressionTemporalSobol.h"
#include "Materials/MaterialExpressionTextureCollection.h"
#include "Materials/MaterialExpressionTextureCollectionParameter.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureObject.h"
#include "Materials/MaterialExpressionTextureObjectFromCollection.h"
#include "Materials/MaterialExpressionTextureObjectParameter.h"
#include "Materials/MaterialExpressionTextureProperty.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2DArray.h"
#include "Materials/MaterialExpressionTextureSampleParameterCube.h"
#include "Materials/MaterialExpressionTextureSampleParameterSubUV.h"
#include "Materials/MaterialExpressionTextureSampleParameterVolume.h"
#include "Materials/MaterialExpressionThinTranslucentMaterialOutput.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionTransformPosition.h"
#include "Materials/MaterialExpressionTruncate.h"
#include "Materials/MaterialExpressionTruncateLWC.h"
#include "Materials/MaterialExpressionTwoSidedSign.h"
#include "Materials/MaterialExpressionUserSceneTexture.h"
#include "Materials/MaterialExpressionUtils.h"
#include "Materials/MaterialExpressionVectorNoise.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionVertexNormalWS.h"
#include "Materials/MaterialExpressionVertexTangentWS.h"
#include "Materials/MaterialExpressionViewProperty.h"
#include "Materials/MaterialExpressionViewSize.h"
#include "Materials/MaterialExpressionVirtualTextureFeatureSwitch.h"
#include "Materials/MaterialExpressionVolumetricAdvancedMaterialInput.h"
#include "Materials/MaterialExpressionVolumetricAdvancedMaterialOutput.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/MaterialExpressionFloatToUInt.h"
#include "Materials/MaterialExternalCodeRegistry.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialLayerSignature.h"
#include "StaticParameterSet.h"
#include "UObject/StrongObjectPtr.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialExpressionOperator.h"
#include "Materials/MaterialExpressionAggregate.h"
#include "Materials/MaterialSharedPrivate.h"
#include "Materials/MaterialExpressionMainDirectionalLight.h"
#include "Materials/MaterialExpressionMotionVectorWorldOffsetOutput.h"
#include "Materials/MaterialExpressionTemporalResponsivenessOutput.h"
#include "Materials/MaterialExpressionOutlineLerp.h"
#include "Materials/MaterialExpressionSubsurfaceMediumMaterialOutput.h"
#include "Materials/MaterialExpressionPostVolumeUserFlagTest.h"
#include "Materials/MaterialExpressionBindlessSwitch.h"
#include "Materials/MaterialExpressionSubstrate.h"
#include "Materials/Translation/VirtualTextureTranslation.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/Translation/MaterialGraph.h"
#include "MaterialShared.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRExtern.h"
#include "Materials/Translation/Utility.h"
#include "MaterialCacheDefinitions.h"
#include "Misc/MemStackUtility.h"
#include "RenderUtils.h"
#include "Shader/Preshader2.h"
#include "ShaderPlatformConfig.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "Materials/SubstrateTranslatorCommon.h"
#include "TextureResource.h"
#include "VT/MeshPaintVirtualTexture.h"

#include "PostProcess/PostProcessMaterialInputs.h"

using FValueRef = MIR::FValueRef;

/* Material builtin values emission */

/* Helper functions to emit inline HLSL instructions */

static void CheckExternalCodeIdentifierIsValid(const UMaterialExpressionExternalCodeBase& InExpression, int32 InExternalCodeIdentifierIndex)
{
	checkf(InExternalCodeIdentifierIndex >= 0 && InExternalCodeIdentifierIndex < InExpression.ExternalCodeIdentifiers.Num(),
		   TEXT("External code identifier index (%d) out of bounds; Upper bound is %d"), InExternalCodeIdentifierIndex, InExpression.ExternalCodeIdentifiers.Num());
}

template <typename... TArguments>
requires (std::same_as<TArguments, FValueRef> && ...)
static FValueRef MaterialExpressionExternalCodeBase_EmitExtern(FMaterialEmitter& Em, const UMaterialExpressionExternalCodeBase& InExpression, int32 InExternalCodeIdentifierIndex, TArguments... InArguments)
{
	CheckExternalCodeIdentifierIsValid(InExpression, InExternalCodeIdentifierIndex);

	// Read of leaf extern value -- mark as passthrough to allow scoping of precision markup via FPrecisionCast, to avoid affecting all instances of the value.
	const FName ExternalCodeIdentifier = InExpression.ExternalCodeIdentifiers[InExternalCodeIdentifierIndex];
	return Em.ExternFromMaterialDecl(ExternalCodeIdentifier, { InArguments... }).AsPassthrough();
}

template <typename... TArguments>
requires (std::same_as<TArguments, FValueRef> && ...)
static void BuildMaterialExpressionExternalCodeBase(FMaterialEmitter& Em, UMaterialExpressionExternalCodeBase& InExpression, TArguments... InArguments)
{
	// If the external code expression has only one identifier, evaluate it and flow its result to all expression outputs.
	if (InExpression.ExternalCodeIdentifiers.Num() == 1)
	{
		FValueRef ExternValue = MaterialExpressionExternalCodeBase_EmitExtern(Em, InExpression, 0, InArguments...);

		// The "else" case below calls Em.Output, which handles precision markup, but OutputsWithComponentMask does not.  It never calls
		// Em.Output(int32,FValueRef), and instead directly calls the lower level Em.Output(const FExpressionOutput*, FValueRef).
		// Handle precision here.
		const MIR::EPrecisionFlags PrecisionMarkup = MaterialTranslation::GetPrecisionFlags(InExpression.Precision);

		if (PrecisionMarkup != MIR::EPrecisionFlags::None)
		{
			// We don't want to add precision markup to the canonical version of the external code value, otherwise a single reference
			// with precision markup affects all instances.  Use a precision cast to avoid this.
			ExternValue = Em.PrecisionCast(ExternValue, PrecisionMarkup);
		}

		Em.OutputsWithComponentMask(ExternValue);
	}
	else 
	{
		// Make sure the number of identifiers perfectly matches the number of expression outputs.
		if (InExpression.ExternalCodeIdentifiers.Num() != InExpression.GetOutputs().Num())
		{
			UE_MIR_ERROR(Em, TEXT("Internal Error: The number of external code identifiers (%d) does not match the number of expression outputs (%d) in expression '%s'."),
					  InExpression.ExternalCodeIdentifiers.Num(), InExpression.GetOutputs().Num(), *InExpression.GetName());
		}

		// Evaluate each external code identifier separately and flow it to its own matching expression output only.
		for (int32 OutputIndex = 0; OutputIndex < InExpression.ExternalCodeIdentifiers.Num(); ++OutputIndex)
		{
			Em.Output(OutputIndex, MaterialExpressionExternalCodeBase_EmitExtern(Em, InExpression, OutputIndex, InArguments...));
		}
	}
}

// Em is only needed to resolve MaterialAttributes, whose aggregate is declared in the module being built.
static MIR::FType GetMaterialExpressionErrorType(FMaterialEmitter* Em, EMaterialExpressionErrorType Type)
{
	switch (Type)
	{
		case EMaterialExpressionErrorType::Unknown: return MIR::FType::MakePoison();
		case EMaterialExpressionErrorType::Bool1: return MIR::FType::MakeBoolVector(1);
		case EMaterialExpressionErrorType::Bool2: return MIR::FType::MakeBoolVector(2);
		case EMaterialExpressionErrorType::Bool3: return MIR::FType::MakeBoolVector(3);
		case EMaterialExpressionErrorType::Bool4: return MIR::FType::MakeBoolVector(4);
		case EMaterialExpressionErrorType::Integer1: return MIR::FType::MakeIntVector(1);
		case EMaterialExpressionErrorType::Integer2: return MIR::FType::MakeIntVector(2);
		case EMaterialExpressionErrorType::Integer3: return MIR::FType::MakeIntVector(3);
		case EMaterialExpressionErrorType::Integer4: return MIR::FType::MakeIntVector(4);
		case EMaterialExpressionErrorType::Float1: return MIR::FType::MakeFloatVector(1);
		case EMaterialExpressionErrorType::Float2: return MIR::FType::MakeFloatVector(2);
		case EMaterialExpressionErrorType::Float3: return MIR::FType::MakeFloatVector(3);
		case EMaterialExpressionErrorType::Float4: return MIR::FType::MakeFloatVector(4);
		case EMaterialExpressionErrorType::LWC1: return MIR::FType::MakeDoubleVector(1);
		case EMaterialExpressionErrorType::LWC2: return MIR::FType::MakeDoubleVector(2);
		case EMaterialExpressionErrorType::LWC3: return MIR::FType::MakeDoubleVector(3);
		case EMaterialExpressionErrorType::LWC4: return MIR::FType::MakeDoubleVector(4);
		case EMaterialExpressionErrorType::MaterialAttributes:
			check(Em);
			return Em->GetMaterialAttributesType();
		default: return MIR::FType::MakePoison();
	}
}

void UMaterialExpressionError::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.AnalysisError(GetMaterialExpressionErrorType(&Em, Type), Message));
}

void UMaterialExpressionError::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Error"));
}

EMaterialValueType UMaterialExpressionError::GetOutputValueType(int32 OutputIndex)
{
	return Type == EMaterialExpressionErrorType::MaterialAttributes
		? MCT_MaterialAttributes
		: MaterialTranslation::MaterialValueTypeFromMIRType(GetMaterialExpressionErrorType(nullptr, Type));
}

bool UMaterialExpressionError::IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard)
{
	return Type == EMaterialExpressionErrorType::MaterialAttributes;
}

void FMaterialExpressionMaterialFunctionCallTranslation::Build(FMaterialEmitter& Em)
{
	UMaterialExpressionMaterialFunctionCall& Call = GetOwner();
	if (!Call.MaterialFunction)
	{
		FString Message = TEXT("Missing Material Function");
		MaterialTranslation::AppendMissingPackageDependencies(&Call, Message);
		FValueRef MissingFunctionError = Em.Error(Message);
		for (int32 OutputIndex = 0; OutputIndex < Call.GetOutputs().Num(); ++OutputIndex)
		{
			Em.Output(OutputIndex, MissingFunctionError);
		}
		return;
	}

	MIR::TTemporaryArray<FMaterialSubgraphOutputMapping> OutputMappings{ Call.FunctionOutputs.Num() };
	for (int i = 0; i < Call.FunctionOutputs.Num(); ++i)
	{
		OutputMappings[i].Expression  = Call.FunctionOutputs[i].ExpressionOutput.Get();
		OutputMappings[i].OutputIndex = 0; // Note: UMaterialExpressionFunctionOutput have a single bypass expression output
	}
	// Pass FunctionParameterInfo so that material parameters inside layer/blend functions are scoped with
	// {Name, LayerParameter/BlendParameter, Index}.
	Em.Subgraph(Call.MaterialFunction->GetFName(), Call.FunctionInputs.Num(), OutputMappings, Call.FunctionParameterInfo, Call.MaterialFunction);
}

// Present in the build user data once the layers expression of the material has been built, as only one is allowed.
struct FMaterialLayersTranslationState
{
};

// The scope an active layer or blend of a layer stack builds in.
struct FMaterialLayerScope
{
	// The inputs and outputs of the layer or blend function, as a call of it would list them.
	TArray<FFunctionExpressionInput> FunctionInputs;
	TArray<FFunctionExpressionOutput> FunctionOutputs;

	// What Declaration views. Inputs is parallel to FunctionInputs.
	TArray<FMaterialSubgraphInput> Inputs;
	TArray<FMaterialSubgraphOutputMapping> Outputs;

	FMaterialSubgraphDeclaration Declaration;
};

// Fills the scope of a layer or blend function: one input per function input, read by its function input expression and
// fed by nothing yet, and one output per function output.
static void InitializeMaterialLayerScope(FMaterialLayerScope& OutScope, UMaterialFunctionInterface* InFunction, EMaterialParameterAssociation InAssociation, int32 InIndex)
{
	InFunction->GetInputsAndOutputs(OutScope.FunctionInputs, OutScope.FunctionOutputs);

	OutScope.Inputs.SetNum(OutScope.FunctionInputs.Num());
	for (int32 InputIndex = 0; InputIndex < OutScope.FunctionInputs.Num(); ++InputIndex)
	{
		OutScope.Inputs[InputIndex].Reader = OutScope.FunctionInputs[InputIndex].ExpressionInput.Get();
	}

	OutScope.Outputs.Reserve(OutScope.FunctionOutputs.Num());
	for (const FFunctionExpressionOutput& FunctionOutput : OutScope.FunctionOutputs)
	{
		// A function output expression has a single bypass output.
		OutScope.Outputs.Add({ FunctionOutput.ExpressionOutput.Get(), 0 });
	}

	// The parameter owner scopes the material parameters inside the function with {Name, LayerParameter/BlendParameter, Index}.
	OutScope.Declaration.Name = InFunction->GetFName();
	OutScope.Declaration.ParameterOwner.Association = InAssociation;
	OutScope.Declaration.ParameterOwner.Index = InIndex;
	OutScope.Declaration.Function = InFunction;
}

// Returns the input of InOutScope that feeds InFunctionInput, one of its function inputs.
static FMaterialSubgraphInput& GetMaterialLayerScopeInput(FMaterialLayerScope& InOutScope, const FFunctionExpressionInput* InFunctionInput)
{
	return InOutScope.Inputs[UE_PTRDIFF_TO_INT32(InFunctionInput - InOutScope.FunctionInputs.GetData())];
}

// Passes the ReadOnly pin to the read-only input of InOutScope, if it has one. Returns the error when it has one and the pin is not active, else null.
static MIR::FValueRef ConnectMaterialLayerReadOnlyInput(UMaterialExpressionMaterialAttributeLayers const& InSelf, FMaterialLayerScope& InOutScope, MIR::FEmitter& InOutEm)
{
	FFunctionExpressionInput* ReadOnlyInput = UE::MaterialLayers::FindReadOnlyInput(InOutScope.FunctionInputs);
	if (!ReadOnlyInput)
	{
		return {};
	}
	if (!InSelf.IsReadOnlyInputActive())
	{
		return InOutEm.Errorf(TEXT("MaterialAttributeLayers: %s declares a ReadOnly input, but the ReadOnly pin of the layers node is not connected."), *InOutScope.Declaration.Function->GetName());
	}
	GetMaterialLayerScopeInput(InOutScope, ReadOnlyInput).Connection = &InSelf.ReadOnly;
	return {};
}

// Feeds the Bottom and Top payload inputs of the blend scope InBlendScope from the first output of the scopes InBottomScope and InTopScope.
static void ConnectMaterialLayerBlendInputs(TArrayView<FMaterialLayerScope> InOutScopes, int32 InBlendScope, int32 InBottomScope, int32 InTopScope)
{
	FMaterialLayerScope& BlendScope = InOutScopes[InBlendScope];
	UMaterialExpressionMaterialAttributeLayers::FBlendCallerMAInputs Slots = UMaterialExpressionMaterialAttributeLayers::ResolveBlendCallerMAInputs(MakeArrayView(BlendScope.FunctionInputs));
	if (Slots.Bottom)
	{
		GetMaterialLayerScopeInput(BlendScope, Slots.Bottom).NestedScope = InBottomScope;
	}
	if (Slots.Top)
	{
		GetMaterialLayerScopeInput(BlendScope, Slots.Top).NestedScope = InTopScope;
	}
}

void UMaterialExpressionMaterialAttributeLayers::Build(FMaterialEmitter& Em)
{
	// The layer stack belongs to the material: inside a material function, the Input and ReadOnly pins would not read
	// what the function is called with.
	if (Em.GetSubgraphExpression())
	{
		UE_MIR_ERROR(Em, TEXT("MaterialAttributeLayers: Layer expressions cannot be used within a material function."));
	}

	// Only one MaterialAttributeLayers expression is supported per material.
	if (Em.BuildUserData().Get<FMaterialLayersTranslationState>())
	{
		UE_MIR_ERROR(Em, TEXT("Material has more than one MaterialAttributeLayers expression. Only one is allowed."));
	}

	Em.BuildUserData().SetNew<FMaterialLayersTranslationState>();

	// Resolve effective layer stack: instance override from the static parameter set, else the expression's defaults.
	// When an override is present, also stash a copy keyed by FMaterialLayersFunctions for later feedback to FMaterialResource.
	const FStaticParameterSet* StaticParameters = Em.GetStaticParameterSet();
	const FMaterialLayersFunctions* EffectiveLayers = &DefaultLayers;
	{
		FMaterialLayersFunctions OverrideLayers;
		if (StaticParameters && StaticParameters->GetMaterialLayers(OverrideLayers))
		{
			EffectiveLayers = Em.BuildUserData().SetNew<FMaterialLayersFunctions>(MoveTemp(OverrideLayers));
		}
	}
	const TArray<bool>& LayerStates = EffectiveLayers->EditorOnly.LayerStates;

	TArray<FString> ValidationErrors;
	if (!ValidateLayerConfiguration(*EffectiveLayers, /*Compiler*/ nullptr, /*bReportErrors*/ true, &ValidationErrors))
	{
		UE_MIR_ERROR(Em, TEXT("MaterialAttributeLayers: %s"), ValidationErrors.IsEmpty() ? TEXT("invalid layer configuration.") : *ValidationErrors[0]);
	}

	// The scopes of the active layers and blends, nested in the scope of this expression.
	TArray<FMaterialLayerScope> Scopes;
	Scopes.Reserve(EffectiveLayers->Layers.Num() + EffectiveLayers->Blends.Num());

	// The scope of each active layer, as an index in Scopes.
	TArray<int32, TInlineAllocator<8>> LayerScopes;
	for (int32 LayerIndex = 0; LayerIndex < EffectiveLayers->Layers.Num(); ++LayerIndex)
	{
		if (!MaterialTranslation::IsMaterialLayerActive(EffectiveLayers->Layers, LayerStates, LayerIndex))
		{
			continue;
		}

		LayerScopes.Add(Scopes.Num());
		FMaterialLayerScope& Scope = Scopes.AddDefaulted_GetRef();
		InitializeMaterialLayerScope(Scope, EffectiveLayers->Layers[LayerIndex], EMaterialParameterAssociation::LayerParameter, LayerIndex);

		// Pass the layers expression Input pin to the layer's payload input (base material attributes).
		FFunctionExpressionInput* PayloadInput = UE::MaterialLayers::FindLayerPayloadInput(Scope.FunctionInputs);
		if (PayloadInput && Input.GetTracedInput().Expression)
		{
			GetMaterialLayerScopeInput(Scope, PayloadInput).Connection = &Input;
		}
		UE_MIR_CHECK(Em, ConnectMaterialLayerReadOnlyInput(*this, Scope, Em));
	}

	// The scope of the blend of each active layer above the first, INDEX_NONE for a null blend function (an opaque layer).
	TArray<int32, TInlineAllocator<8>> BlendScopes;
	for (int32 BlendIndex = 0; BlendIndex < EffectiveLayers->Blends.Num(); ++BlendIndex)
	{
		if (!MaterialTranslation::IsMaterialLayerActive(EffectiveLayers->Layers, LayerStates, BlendIndex + 1))
		{
			continue;
		}

		if (!EffectiveLayers->Blends[BlendIndex])
		{
			BlendScopes.Add(INDEX_NONE);
			continue;
		}

		BlendScopes.Add(Scopes.Num());
		FMaterialLayerScope& Scope = Scopes.AddDefaulted_GetRef();
		InitializeMaterialLayerScope(Scope, EffectiveLayers->Blends[BlendIndex], EMaterialParameterAssociation::BlendParameter, BlendIndex);
		UE_MIR_CHECK(Em, ConnectMaterialLayerReadOnlyInput(*this, Scope, Em));
	}

	// Connect blend inputs so each blend mixes (previous result, current layer).
	if (LayerScopes.Num() >= 2 && BlendScopes.Num() >= 1)
	{
		if (BlendScopes[0] != INDEX_NONE)
		{
			ConnectMaterialLayerBlendInputs(Scopes, BlendScopes[0], LayerScopes[0], LayerScopes[1]);
		}

		for (int32 LayerIndex = 2; LayerIndex < LayerScopes.Num(); ++LayerIndex)
		{
			const int32 CurrentBlend = BlendScopes[LayerIndex - 1];
			if (CurrentBlend == INDEX_NONE)
			{
				continue;
			}

			// Active blend input is previous blend, or the direct layer if previous was opaque.
			const int32 PrevBlend = BlendScopes[LayerIndex - 2];
			const int32 BlendInput = PrevBlend != INDEX_NONE ? PrevBlend : LayerScopes[LayerIndex - 1];
			ConnectMaterialLayerBlendInputs(Scopes, CurrentBlend, BlendInput, LayerScopes[LayerIndex]);
		}
	}

	// The top active layer decides the final material attributes: its blend when it has one,
	// else the layer itself, which is then opaque and hides every layer below it.
	int32 TerminalScope = INDEX_NONE;
	if (!BlendScopes.IsEmpty() && BlendScopes.Last() != INDEX_NONE)
	{
		TerminalScope = BlendScopes.Last();
	}
	else if (!LayerScopes.IsEmpty())
	{
		TerminalScope = LayerScopes.Last();
	}

	if (TerminalScope == INDEX_NONE)
	{
		// No active layers: pass through the Input pin.
		FValueRef InputValue = Em.TryInput(&Input);
		UE_MIR_CHECK(Em, InputValue);
		if (!PayloadAggregate)
		{
			Em.Output(0, InputValue ? InputValue : Em.DefaultMaterialAttributes());
			return;
		}

		FValueRef Error;
		MIR::FAggregate const* MIRPayloadAggregate = Em.DeclareMaterialAggregate(PayloadAggregate, Error);
		UE_MIR_CHECK(Em, Error);
		FValueRef OutputValue = InputValue ? Em.CheckIsAggregate(InputValue, MIRPayloadAggregate) : Em.Aggregate(MIRPayloadAggregate);
		UE_MIR_CHECK(Em, OutputValue);
		Em.Output(0, OutputValue);
		return;
	}

	if (Scopes[TerminalScope].Outputs.IsEmpty())
	{
		UE_MIR_ERROR(Em, TEXT("MaterialAttributeLayers: %s has no outputs."), *Scopes[TerminalScope].Declaration.Function->GetName());
	}

	TArray<FMaterialSubgraphDeclaration, TInlineAllocator<16>> NestedDeclarations;
	NestedDeclarations.Reserve(Scopes.Num());
	for (FMaterialLayerScope& Scope : Scopes)
	{
		Scope.Declaration.Inputs = Scope.Inputs;
		Scope.Declaration.Outputs = Scope.Outputs;
		NestedDeclarations.Add(Scope.Declaration);
	}

	// Declare this expression as a subgraph with the layer and blend scopes nested in it. It has no inputs, as the layer
	// scopes read the Input and ReadOnly pins themselves, and its single output is the first output of the terminal scope.
	FMaterialSubgraphDeclaration Declaration;
	Declaration.Outputs = MakeArrayView(&Scopes[TerminalScope].Outputs[0], 1);
	Declaration.OutputNestedScopes = MakeArrayView(&TerminalScope, 1);
	Declaration.NestedScopes = NestedDeclarations;
	Em.Subgraph(Declaration);
}

void UMaterialExpressionLayerStack::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Error(RemovedError));
}

void FMaterialExpressionFunctionInputTranslation::Build(FMaterialEmitter& Em)
{
	UMaterialExpressionFunctionInput& Input = GetOwner();
	if (Input.InputType == FunctionInput_Aggregate && !Input.InputAggregate)
	{
		UE_MIR_ERROR(Em, TEXT("Function input '%s' is of type Aggregate but has no aggregate asset."), *Input.InputName.ToString());
	}

	FValueRef OutputValue{};

	// Only an aggregate input passes the variant through. Compatibility mode: a primitive one does too, as it reads a
	// MaterialAttributes value as the attribute of the slice, see FMaterialGraph::RequestInputValue.
	const uint64 InputVariant = Input.InputType == FunctionInput_MaterialAttributes || Input.InputType == FunctionInput_Aggregate || Em.IsCompatibilityMode() ? Em.GetVariant() : 0;

	// When inside the scope of a function (a function call, or a layer or blend of a layer stack), find our input index
	// and fetch the value the scope provides.
	if (const UMaterialFunctionInterface* SubgraphFunction = Em.GetSubgraphFunction())
	{
		const int32 InputIndex = Em.FindSubgraphInput(&Input);
		if (InputIndex != INDEX_NONE)
		{
			// Fetch non-erroring; an unconnected input falls through to the Preview pin and then a type-appropriate default below (object types still error there).                                             
			OutputValue = Em.TrySubgraphInput(InputIndex, InputVariant);
			UE_MIR_CHECK(Em, OutputValue);

			// Compatibility mode: like legacy, a connected caller pin with no value gives no value, not the preview.
			if (!OutputValue && Em.IsCompatibilityMode() && Em.IsSubgraphInputConnected(InputIndex))
			{
				return;
			}
		}
		else if (!Em.IsCompatibilityMode())
		{
			UE_MIR_ERROR(Em, TEXT("Function input '%s' not found in call '%s'."), *Input.InputName.ToString(), *SubgraphFunction->GetName());
		}
		else if (!Input.bUsePreviewValueAsDefault && !Input.Preview.GetTracedInput().Expression)
		{
			// Compatibility mode: a stale call without this input falls back to the preview, like legacy, which errors only when there is none.
			UE_MIR_ERROR(Em, TEXT("Missing function input '%s'"), *Input.InputName.ToString());
		}
	}

	// Not inside a call or no provided value. Use the preview connection or a default constant.
	if (!OutputValue)
	{
		OutputValue = Em.TryInput(&Input.Preview, InputVariant);

		// Compatibility mode: like legacy, a connected Preview pin with no value gives no value, not the preview value.
		if (Em.IsValueMissing(&Input.Preview, OutputValue))
		{
			return;
		}
	}

	// A user aggregate is never cast. The value must already be of the declared aggregate. With no value from the caller
	// or the Preview pin, the input takes the aggregate's attribute defaults.
	if (Input.InputType == FunctionInput_Aggregate)
	{
		FValueRef Error;
		const MIR::FAggregate* MIRInputAggregate = Em.DeclareMaterialAggregate(Input.InputAggregate, Error);
		UE_MIR_CHECK(Em, Error);

		OutputValue = OutputValue ? Em.CheckIsAggregate(OutputValue, MIRInputAggregate) : Em.Aggregate(MIRInputAggregate);
		UE_MIR_CHECK(Em, OutputValue);
		Em.Output(0, OutputValue);
		return;
	}

	// If a Value is available (either from the call or the preview input) cast it to our type.
	if (OutputValue)
	{
		MIR::FType Type = Em.TypeFromMaterialValue(Input.GetInputValueType(0));

		// A MaterialAttributes input has no primitive type to widen, compatibility mode passes the value through below.
		if (OutputValue->Type.IsDouble() && Type.IsPrimitive())
		{
			// Preserve LWC scalar kind when the input value is LWC.
			Type = Type.GetPrimitive().ToScalarKind(MIR::EScalarKind::Double);
		}

		// Compatibility mode: mirror legacy ValidCast() polymorphic scalar behavior. 
		// Legacy translator types most scalar-producing expressions as MCT_Float (the bitmask of Float1|2|3|4), 
		// so ValidCast to MCT_FloatN is a no-op and the scalar stays scalar through the function body. 
		// The MIR strict cast MIR splats scalar -> vectorN instead.
		// The different behavior can lead to downstream differences, and cause errors for MIR on legacy materials.
		const bool bSkipPolymorphicScalarCast = Em.IsCompatibilityMode() && OutputValue->Type.IsScalar() && Type.IsPrimitive() && Type.GetPrimitive().NumColumns > 1;

		// Compatibility mode: legacy ValidCast permits any source type to flow into a MaterialAttributes socket as a pass-through.
		// In strict mode we error and require explicit type matching for function inputs. 
		const bool bSkipMaterialAttributesCast = Em.IsCompatibilityMode() && Em.IsMaterialAttributes(Type) && !Em.IsMaterialAttributes(OutputValue->Type);
		const bool bSkipVirtualTextureCast = MaterialTranslation::IsVirtualTextureType(OutputValue->Type) && Type == MIR::FType::MakeTexture2D();

		if (!bSkipMaterialAttributesCast && !bSkipPolymorphicScalarCast && !bSkipVirtualTextureCast)
		{
			OutputValue = Em.Cast(OutputValue, Type);
		}
	}
	else
	{
		switch (Input.InputType)
		{
			case FunctionInput_Scalar:
				OutputValue = Em.ConstantFloat(Input.PreviewValue.X);
				break;

			case FunctionInput_Vector2:
				OutputValue = Em.ConstantFloat2({ Input.PreviewValue.X, Input.PreviewValue.Y });
				break;

			case FunctionInput_Vector3:
				OutputValue = Em.ConstantFloat3({ Input.PreviewValue.X, Input.PreviewValue.Y, Input.PreviewValue.Z });
				break;

			case FunctionInput_Vector4:
				OutputValue = Em.ConstantFloat4(Input.PreviewValue);
				break;

			case FunctionInput_Bool:
			case FunctionInput_StaticBool:
				OutputValue = Em.ConstantBool(Input.PreviewValue.X != 0.0f);
				break;

			case FunctionInput_MaterialAttributes:
			{
				// Like legacy, the preview value goes to EmissiveColor and the other attributes take their defaults.
				const MIR::FAttributeAssignment EmissiveColorAssignment = { *FMaterialAttributeDefinitionMap::GetAttributeName(MP_EmissiveColor), Em.ConstantFloat3({ Input.PreviewValue.X, Input.PreviewValue.Y, Input.PreviewValue.Z }) };
				OutputValue = Em.Aggregate(Em.GetMaterialAttributesAggregate(), {}, MakeArrayView(&EmissiveColorAssignment, 1));
				break;
			}

			case FunctionInput_Substrate:
				// Legacy also sets the slab emissive to the preview value, which the default slab does not carry.
				OutputValue = MaterialTranslation::GetSubstrateTranslator().EmitDefaultSlab(Em);
				break;

			case FunctionInput_Texture2D:
			case FunctionInput_TextureCube:
			case FunctionInput_Texture2DArray:
			case FunctionInput_VolumeTexture:
			case FunctionInput_TextureExternal:
				UE_MIR_ERROR(Em, TEXT("Function input of object type requires preview input to be provided."));
				break;

			default:
				UE_MIR_UNREACHABLE();
		}
	}

	Em.Output(0, OutputValue);
}

void FMaterialExpressionFunctionOutputTranslation::Build(FMaterialEmitter& Em)
{
	UMaterialExpressionFunctionOutput& Output = GetOwner();
	MIR::FValueRef Value = Em.Input(&Output.A);
	if (!Value)
	{
		return;
	}

	if (Output.OutputAggregate)
	{
		MIR::FValueRef Error;
		const MIR::FAggregate* MIROutputAggregate = Em.DeclareMaterialAggregate(Output.OutputAggregate, Error);
		UE_MIR_CHECK(Em, Error);
		Value = Em.CheckIsAggregate(Value, MIROutputAggregate);
		UE_MIR_CHECK(Em, Value);
	}

	// Precision markup for a function's output is authored on the MaterialFunctionCall node in the parent material,
	// which passes it to the scope it declares. Add a precision cast if present, so precision changes will only
	// affect the given instance of the material function output, and not all usages.
	const MIR::EPrecisionFlags CallPrecision = Em.GetSubgraphOutputPrecision();
	if (CallPrecision != MIR::EPrecisionFlags::None && !Value->IsConstant() && !Value->HasFlags(MIR::EValueFlags::Uniform))
	{
		Value = Em.PrecisionCast(Value, CallPrecision);
	}

	Em.Output(0, Value);
}

void FMaterialExpressionConstantTranslation::Build(FMaterialEmitter& Em)
{
	FValueRef Value = Em.ConstantFloat(GetOwner().R);
	Em.Output(0, Value);
}

void UMaterialExpressionConstant2Vector::Build(FMaterialEmitter& Em)
{
	FValueRef Value = Em.ConstantFloat2({ R, G });
	Em.Output(0, Value);
	for (int i = 0; i < 2; ++i)
	{
		Em.Output(i + 1, Em.Subscript(Value, i));
	}
}

void FMaterialExpressionConstant3VectorTranslation::Build(FMaterialEmitter& Em)
{
	const FLinearColor& Constant = GetOwner().Constant;
	FValueRef Value = Em.ConstantFloat3({ Constant.R, Constant.G, Constant.B });
	Em.Output(0, Value);
	for (int i = 0; i < 3; ++i)
	{
		Em.Output(i + 1, Em.Subscript(Value, i));
	}
}

void UMaterialExpressionConstant4Vector::Build(FMaterialEmitter& Em)
{
	FValueRef Value = Em.ConstantFloat4(Constant);
	Em.Output(0, Value);
	for (int i = 0; i < 4; ++i)
	{
		Em.Output(i + 1, Em.Subscript(Value, i));
	}
	Em.Output(5, Em.Swizzle(Value, MIR::FSwizzleMask::XYZ()));
}

void UMaterialExpressionGenericConstant::Build(FMaterialEmitter& Em)
{
	FValueRef Value = Em.ConstantFromShaderValue(GetConstantValue());
	Em.Output(0, Value);
}

void UMaterialExpressionConstantBiasScale::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Multiply(Em.Add(Em.ConstantFloat(Bias), Em.Input(&Input)), Em.ConstantFloat(Scale)));
}

void UMaterialExpressionStaticBool::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ConstantBool(Value));
}

static MIR::FValueRef GetMaterialExpressionParameterMetadata(FMaterialEmitter& Em, UMaterialExpression* Expr, FMaterialParameterMetadata& OutMetadata)
{
	if (!Expr->GetParameterValue(OutMetadata))
	{
		return Em.Errorf(TEXT("Could not get parameter value from expression '%s'."), *Expr->GetName());
	}

	Em.ApplyParameterOverrides(Expr->GetParameterName(), OutMetadata);
	return {};
}

static FValueRef BuildParameterValue(FMaterialEmitter& Em, UMaterialExpression* Expr, const FMaterialEmitter::FParameterParams& Options = {})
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

void FMaterialExpressionScalarParameterTranslation::Build(FMaterialEmitter& Em)
{
	Em.Output(0, BuildParameterValue(Em, &GetOwner()));
}

void FMaterialExpressionVectorParameterTranslation::Build(FMaterialEmitter& Em)
{
	FValueRef Value = BuildParameterValue(Em, &GetOwner());
	Em.Output(0, Em.Swizzle(Value, MIR::FSwizzleMask::XYZ()));
	Em.Output(1, Em.Subscript(Value, 0));
	Em.Output(2, Em.Subscript(Value, 1));
	Em.Output(3, Em.Subscript(Value, 2));
	Em.Output(4, Em.Subscript(Value, 3));
	Em.Output(5, Value);
}

void UMaterialExpressionDoubleVectorParameter::Build(FMaterialEmitter& Em)
{
	FValueRef Value = BuildParameterValue(Em, this);
	Em.Output(0, Em.Cast(Value, MIR::FType::MakeDoubleVector(3)));
	Em.Output(1, Em.Subscript(Value, 0));
	Em.Output(2, Em.Subscript(Value, 1));
	Em.Output(3, Em.Subscript(Value, 2));
	Em.Output(4, Em.Subscript(Value, 3));
}

void UMaterialExpressionChannelMaskParameter::Build(FMaterialEmitter& Em)
{
	FValueRef Value = BuildParameterValue(Em, this);
	Em.Output(0, Em.Dot(Em.CastToFloat(Em.Input(&Input), 4), Value));
}

void UMaterialExpressionStaticBoolParameter::Build(FMaterialEmitter& Em)
{
	Em.Output(0, BuildParameterValue(Em, this));
}

void UMaterialExpressionStaticComponentMaskParameter::Build(FMaterialEmitter& Em)
{
	FMaterialParameterMetadata Metadata;
	UE_MIR_CHECK(Em, GetMaterialExpressionParameterMetadata(Em, this, Metadata));

	check(Metadata.Value.Type == EMaterialParameterType::StaticComponentMask);

	MIR::FSwizzleMask Mask;
	if (Metadata.Value.Bool[0])
	{
		Mask.Append(MIR::EVectorComponent::X);
	}
	if (Metadata.Value.Bool[1])
	{
		Mask.Append(MIR::EVectorComponent::Y);
	}
	if (Metadata.Value.Bool[2])
	{
		Mask.Append(MIR::EVectorComponent::Z);
	}
	if (Metadata.Value.Bool[3])
	{
		Mask.Append(MIR::EVectorComponent::W);
	}

	FValueRef Value = Em.Input(&Input);

	// Treat scalar input with multi-component mask as a splat.
	if (Value.IsValid() && Value->Type.IsScalar())
	{
		for (int32 Index = 0; Index < Mask.NumComponents; ++Index)
		{
			Mask.Components[Index] = MIR::EVectorComponent::X;
		}
	}

	Em.Output(0, Em.Swizzle(Value, Mask));
}

static FValueRef CompileStaticSwitchActiveBranch(FMaterialEmitter& Em, UMaterialExpression* InSwitchExpression, FValueRef InActiveValue)
{
	if (!Em.IsCompatibilityMode() || !InActiveValue || !InActiveValue->Type.IsPrimitive() || !InSwitchExpression->IsResultMaterialAttributes(0, {}))
	{
		return InActiveValue;
	}

	// Compatibility mode matches legacy CompileStaticSwitchBranch.
	// When a static switch yields MaterialAttributes but its active branch is a non-MaterialAttributes value, legacy compiles the
	// attribute defaults for everything but BaseColor while a MaterialAttributes consumer compiles it per attribute.
	// Broadcast instead, a 0 would mark Displacement as used while legacy and the cached expression data see it as unset.
	// The value is passed through unchanged and only recorded, BroadcastPrimitiveToMaterialAttributes applies the rule.
	MaterialTranslation::RecordStaticSwitchPrimitive(Em, InActiveValue);
	return InActiveValue;
}

void UMaterialExpressionStaticSwitch::Build(FMaterialEmitter& Em)
{
	const FValueRef ConditionValue = Em.CheckIsBoolean(Em.CompileWithDefaultBool(&Value, DefaultValue));
	UE_MIR_CHECK(Em, ConditionValue);

	// Common static permutation case takes a StaticBool or a StaticBoolParameter with Dynamic=false.
	if (ConditionValue->IsA(MIR::VK_Constant))
	{
		bool bCondition;
		UE_MIR_CHECK(Em, Em.ToConstantBool(ConditionValue, bCondition));
		FExpressionInput* ActiveInput = bCondition ? &A : &B;

		const FValueRef ActiveValue = Em.IsCompatibilityMode() ? Em.TryWholeInput(ActiveInput) : Em.Input(ActiveInput);
		if (!ActiveValue)
		{
			return;
		}

		Em.Output(0, CompileStaticSwitchActiveBranch(Em, this, ActiveValue));
		return;
	}

	// Also support branching for StaticBoolParameter with Dynamic=true.
	const bool bCompatibility = Em.IsCompatibilityMode();
	const FValueRef AValue = bCompatibility ? Em.TryInput(&A) : Em.Input(&A);
	const FValueRef BValue = bCompatibility ? Em.TryInput(&B) : Em.Input(&B);

	// Strict mode will error if either case is disconnected.
	UE_MIR_CHECK(Em, AValue, BValue);

	// In compatibilty mode DynamicBranch falls back to the connected side when only one input is wired.
	// When both cases are disconnected the below evaluates to default values.
	if (!AValue)
	{
		Em.Output(0, BValue);
		return;
	}
	if (!BValue)
	{
		Em.Output(0, AValue);
		return;
	}

	Em.Output(0, Em.Branch(ConditionValue, AValue, BValue));
}

// Like the legacy DynamicBranch, an arm with no value falls back to the other one.
static FValueRef EmitDynamicBranchCompat(FMaterialEmitter& Em, FValueRef Condition, FValueRef AValue, FValueRef BValue)
{
	if (!AValue)
	{
		return BValue;
	}
	if (!BValue)
	{
		return AValue;
	}
	return Em.Branch(Condition, AValue, BValue);
}

void UMaterialExpressionStaticSwitchParameter::Build(FMaterialEmitter& Em)
{
	if (Em.IsCompatibilityMode())
	{
		UE_MIR_CHECK(Em, Em.CheckInputIsConnected(A, TEXT("A")), Em.CheckInputIsConnected(B, TEXT("B")));
	}

	MIR::FValueRef Condition = BuildParameterValue(Em, this);
	UE_MIR_CHECK(Em, Condition);

	MIR::FValueRef Result;
	if (Condition->IsConstant())
	{
		bool bCondition;
		UE_MIR_CHECK(Em, Em.ToConstantBool(Condition, bCondition));
		const FExpressionInput* ActiveInput = bCondition ? &A : &B;
		Result = CompileStaticSwitchActiveBranch(Em, this, Em.IsCompatibilityMode() ? Em.TryWholeInput(ActiveInput) : Em.Input(ActiveInput));
	}
	else if (Em.IsCompatibilityMode())
	{
		Result = EmitDynamicBranchCompat(Em, Condition, Em.TryInput(&A), Em.TryInput(&B));
	}
	else
	{
		Result = Em.Branch(Condition, Em.Input(&A), Em.Input(&B));
	}

	Em.Output(0, Result);
}

void UMaterialExpressionDataDrivenShaderPlatformInfoSwitch::Build(FMaterialEmitter& Em)
{
	FString Error;
	FExpressionInput* EffectiveInput = GetEffectiveInput(Em.GetShaderPlatform(), Error);
	if (!EffectiveInput)
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *Error);
	}

	// Compatibility mode: legacy compiles the effective input without checking it is connected.
	Em.Output(0, Em.IsCompatibilityMode() ? Em.TryInput(EffectiveInput) : Em.Input(EffectiveInput));
}

void UMaterialExpressionDistanceFieldsRenderingSwitch::Build(FMaterialEmitter& Em)
{
	const bool bDistanceFieldsEnabled = MaterialTranslation::IsDistanceFieldsEnabled(Em.GetShaderPlatform());

	// Make sure both input pins are always connected to some expression even if we don't build one.
	if (Em.IsCompatibilityMode())
	{
		UE_MIR_CHECK(Em, Em.CheckInputIsConnected(Yes, TEXT("Yes")), Em.CheckInputIsConnected(No, TEXT("No")));
	}

	Em.Output(0, Em.Input(bDistanceFieldsEnabled ? &Yes : &No));
}

void UMaterialExpressionFeatureLevelSwitch::Build(FMaterialEmitter& Em)
{
	FExpressionInput* FeatureInput = &Inputs[Em.GetFeatureLevelToCompile()];
	FValueRef Result = Em.TryInput(FeatureInput);
	UE_MIR_CHECK(Em, Result);

	// Compatibility mode: like legacy, a connected input is selected even when it has no value.
	if (!Result && !Em.IsValueMissing(FeatureInput, Result))
	{
		Result = Em.Input(&Default);
	}
	else if (Em.IsCompatibilityMode())
	{
		// Make sure the default pin is always connected to some expression even if we don't build it.
		UE_MIR_CHECK(Em, Em.CheckInputIsConnected(Default, TEXT("Default")));
	}

	Em.Output(0, Result);
}

void UMaterialExpressionQualitySwitch::Build(FMaterialEmitter& Em)
{
	if (Em.IsCompatibilityMode())
	{
		// Make sure the default pin is always connected to some expression even if we don't build it.
		UE_MIR_CHECK(Em, Em.CheckInputIsConnected(Default, TEXT("Default")));
	}

	// Validation pass: build every connected quality input so its subgraph is type checked, then discard the results.
	if (Em.IsValidating())
	{
		for (int32 QualityIndex = 0; QualityIndex < (int32)UE_ARRAY_COUNT(Inputs); ++QualityIndex)
		{
			if (Inputs[QualityIndex].IsConnected())
			{
				(void)Em.TryInput(&Inputs[QualityIndex]);
			}
		}
	}

	EMaterialQualityLevel::Type QualityLevelToCompile = Em.GetQualityLevel();
	if (QualityLevelToCompile != EMaterialQualityLevel::Num)
	{
		check(QualityLevelToCompile < UE_ARRAY_COUNT(Inputs));

		FExpressionInput* QualityInput = &Inputs[QualityLevelToCompile];
		FValueRef Result = Em.TryInput(QualityInput);

		// Compatibility mode: like legacy, a connected input is selected even when it has no value.
		if (!Result && !Em.IsValueMissing(QualityInput, Result))
		{
			// Compatibility mode passes through invalid inputs, rather than erroring, with the exception of the error
			// at the top of this function, where nothing is connected to Default.
			Result = Em.IsCompatibilityMode() ? Em.TryInput(&Default) : Em.Input(&Default);
		}
		Em.Output(0, Result);
	}
	else
	{
		Em.Output(0, Em.IsCompatibilityMode() ? Em.TryInput(&Default) : Em.Input(&Default));
	}
}

void UMaterialExpressionRequiredSamplersSwitch::Build(FMaterialEmitter& Em)
{
	const EShaderPlatform ShaderPlatform = Em.GetShaderPlatform();
	const bool bCheck = RequiredSamplers <= FDataDrivenShaderPlatformInfo::GetMaxSamplers(ShaderPlatform);

	// Compatibility mode: legacy compiles the selected input without checking it is connected.
	FExpressionInput* SelectedInput = bCheck ? &InputTrue : &InputFalse;
	Em.Output(0, Em.IsCompatibilityMode() ? Em.TryInput(SelectedInput) : Em.Input(SelectedInput));
}

void UMaterialExpressionShaderStageSwitch::Build(FMaterialEmitter& Em)
{
	FValueRef PixelValue = Em.Input(&PixelShader);
	FValueRef VertexValue = Em.Input(&VertexShader);
	UE_MIR_CHECK(Em, PixelValue, VertexValue);

	// Compatibility mode: legacy compiles only the current stage's input, so a stage with no value only affects
	// that stage. StageSwitch turns a null stage into an error reported only if that stage uses it.
	const FValueRef Value = Em.StageSwitch(VertexValue, PixelValue);
	UE_MIR_CHECK(Em, Value);
	if (Value)
	{
		Em.Output(0, Value);
	}
}

void UMaterialExpressionShadingPathSwitch::Build(FMaterialEmitter& Em)
{
	FExpressionInput* ShadingPathInput = &Inputs[Em.GetShadingPathToCompile()];
	FValueRef Result = Em.TryInput(ShadingPathInput);

	// Compatibility mode: like legacy, a connected input is selected even when it has no value.
	if (!Result && !Em.IsValueMissing(ShadingPathInput, Result))
	{
		Result = Em.Input(&Default);
	}
	else if (Em.IsCompatibilityMode())
	{
		// Make sure the default pin is always connected to some expression even if we don't build it.
		UE_MIR_CHECK(Em, Em.CheckInputIsConnected(Default, TEXT("Default")));
	}
	Em.Output(0, Result);
}

void UMaterialExpressionVirtualTextureFeatureSwitch::Build(FMaterialEmitter& Em)
{
	// Make sure both input pins are always connected to some expression even if we don't build one.
	if (Em.IsCompatibilityMode())
	{
		UE_MIR_CHECK(Em, Em.CheckInputIsConnected(Yes, TEXT("Yes")), Em.CheckInputIsConnected(No, TEXT("No")));
	}

	Em.Output(0, Em.Input(UseVirtualTexturing(Em.GetShaderPlatform()) ? &Yes : &No));
}

// Compatibility mode: what a conditional replace gives when one of its inputs has no value, following the legacy compiler op.
enum class EConditionalReplaceNullInput
{
	NoValue,	// No value, like the legacy GenericSwitch.
	UseDefault,	// Default when Replace has no value, otherwise no value.
	UseOther,	// The input that has a value, if any.
};

static void EmitExternalCodeConditionalReplace(FMaterialEmitter& Em, FName ExternalCodeIdentifier, FExpressionInput& Default, FExpressionInput& Replace,
	EConditionalReplaceNullInput NullInput = EConditionalReplaceNullInput::NoValue)
{
	FValueRef DefaultValue = Em.Input(&Default);
	FValueRef ReplaceValue = Em.Input(&Replace);
	UE_MIR_CHECK(Em, DefaultValue, ReplaceValue);

	if (!DefaultValue || !ReplaceValue)
	{
		const bool bUseDefault = DefaultValue && NullInput != EConditionalReplaceNullInput::NoValue;
		const bool bUseReplace = ReplaceValue && NullInput == EConditionalReplaceNullInput::UseOther;
		if (bUseDefault || bUseReplace)
		{
			Em.Output(0, bUseDefault ? DefaultValue : ReplaceValue);
		}
		return;
	}

	MIR::FType CommonType;
	UE_MIR_CHECK(Em, Em.GetCommonType(DefaultValue->Type, ReplaceValue->Type, CommonType));

	DefaultValue = Em.Cast(DefaultValue, CommonType);
	ReplaceValue = Em.Cast(ReplaceValue, CommonType);

	Em.Output(0, Em.Branch(Em.ExternFromMaterialDecl(ExternalCodeIdentifier), ReplaceValue, DefaultValue));
}

static void EmitFalseConditionalReplace(FMaterialEmitter& Em, FExpressionInput& Default, FExpressionInput& Replace)
{
	// Still process both inputs (even though only the false Default input is emitted), so the common type is consistent.
	FValueRef DefaultValue = Em.Input(&Default);
	FValueRef ReplaceValue = Em.Input(&Replace);
	UE_MIR_CHECK(Em, DefaultValue, ReplaceValue);

	// Compatibility mode: legacy only compiles Default here, so Replace having no value does not matter.
	if (!DefaultValue || !ReplaceValue)
	{
		if (DefaultValue)
		{
			Em.Output(0, DefaultValue);
		}
		return;
	}

	MIR::FType CommonType;
	UE_MIR_CHECK(Em, Em.GetCommonType(DefaultValue->Type, ReplaceValue->Type, CommonType));

	DefaultValue = Em.Cast(DefaultValue, CommonType);

	Em.Output(0, DefaultValue);
}

void UMaterialExpressionLightmassReplace::Build(FMaterialEmitter& Em)
{
	if (Em.IsLightmassExport())
	{
		// Like the legacy translator, the Lightmass input flows out as is and the realtime one is not built, but must be connected.
		UE_MIR_CHECK(Em, Em.CheckInputIsConnected(Realtime, TEXT("Realtime")));
		Em.Output(0, Em.Input(&Lightmass));
	}
	else
	{
		EmitExternalCodeConditionalReplace(Em, FName("LightmassReplace"), Realtime, Lightmass, EConditionalReplaceNullInput::UseOther);
	}
}

void UMaterialExpressionMeshPaintTextureReplace::Build(FMaterialEmitter& Em)
{
	if (MeshPaintVirtualTexture::IsSupported(Em.GetShaderPlatform()))
	{
		EmitExternalCodeConditionalReplace(Em, FName("MeshPaintTextureReplace"), Default, MeshPaintTexture);
	}
	else
	{
		EmitFalseConditionalReplace(Em, Default, MeshPaintTexture);
	}
}

void UMaterialExpressionNaniteReplace::Build(FMaterialEmitter& Em)
{
	// Legacy ignores the Nanite input on platforms without Nanite support.
	const bool bSupportsNanite = FDataDrivenShaderPlatformInfo::GetSupportsNanite(Em.GetShaderPlatform());
	EmitExternalCodeConditionalReplace(Em, FName("NaniteReplace"), Default, Nanite, bSupportsNanite ? EConditionalReplaceNullInput::NoValue : EConditionalReplaceNullInput::UseDefault);
}

void UMaterialExpressionReflectionCapturePassSwitch::Build(FMaterialEmitter& Em)
{
	EmitExternalCodeConditionalReplace(Em, FName("ReflectionCapturePassSwitch"), Default, Reflection);
}

void UMaterialExpressionShadowReplace::Build(FMaterialEmitter& Em)
{
	EmitExternalCodeConditionalReplace(Em, FName("ShadowReplace"), Default, Shadow);
}

void UMaterialExpressionRuntimeVirtualTextureReplace::Build(FMaterialEmitter& Em)
{
	if (UseVirtualTexturing(Em.GetShaderPlatform()))
	{
		// Legacy compiles only one of the inputs depending on the pass; Default is the one outside runtime virtual texture output.
		EmitExternalCodeConditionalReplace(Em, FName("RuntimeVirtualTextureReplace"), Default, VirtualTextureOutput, EConditionalReplaceNullInput::UseDefault);
	}
	else
	{
		// On platforms with no virtual texture support whatsoever, we can compile out the conditional, knowing it will always be false.
		EmitFalseConditionalReplace(Em, Default, VirtualTextureOutput);
	}
}

void UMaterialExpressionAppendVector::Build(FMaterialEmitter& Em)
{
	FValueRef AVal = Em.CheckIsScalarOrVector(Em.Input(&A));
	FValueRef BVal = Em.CheckIsScalarOrVector(Em.TryInput(&B));

	// Compatibility mode: like legacy, a connected input with no value gives no value.
	if (!AVal || Em.IsValueMissing(&B, BVal))
	{
		return;
	}

	// AppendVector promotes all non-LWC inputs to float.
	MIR::EScalarKind ResultKind = (AVal->Type.IsDouble() || (BVal && BVal->Type.IsDouble())) ? MIR::EScalarKind::Double : MIR::EScalarKind::Float;
	AVal = Em.CastToScalarKind(AVal, ResultKind);
	BVal = Em.CastToScalarKind(BVal, ResultKind);
	Em.Output(0, BVal ? Em.Vector(AVal, BVal) : AVal);
}

/* Unary Operators */

void UMaterialExpressionAbs::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Abs(Em.Input(&Input)));
}

void UMaterialExpressionCeil::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Ceil(Em.Input(&Input)));
}

void UMaterialExpressionFloor::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Floor(Em.Input(&Input)));
}

void UMaterialExpressionFrac::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Frac(Em.Input(&Input)));
}

void UMaterialExpressionLength::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Length(Em.Input(&Input)));
}

void UMaterialExpressionNormalize::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.Input(&VectorInput);
	if (!InputValue)
	{
		return;
	}
	if (InputValue->Type.IsScalar())
	{
		Em.Output(0, Em.ConstantOne(MIR::EScalarKind::Float));
	}
	else
	{
		Em.Output(0, Em.Normalize(InputValue));
	}
}

void UMaterialExpressionRound::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Round(Em.Input(&Input)));
}

void UMaterialExpressionExponential::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Exponential(Em.Input(&Input)));
}

void UMaterialExpressionExponential2::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Exponential2(Em.Input(&Input)));
}

void UMaterialExpressionLogarithm::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Logarithm(Em.Input(&Input)));
}

void UMaterialExpressionLogarithm2::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Logarithm2(Em.Input(&X)));
}

void UMaterialExpressionLogarithm10::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Logarithm10(Em.Input(&X)));
}

void UMaterialExpressionTruncate::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Truncate(Em.Input(&Input)));
}

void UMaterialExpressionArccosine::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ACos(Em.Input(&Input)));
}

void UMaterialExpressionArcsine::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ASin(Em.Input(&Input)));
}

void UMaterialExpressionArctangent::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ATan(Em.Input(&Input)));
}

void UMaterialExpressionArccosineFast::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Operator(MIR::UO_ACosFast, Em.Input(&Input)));
}

void UMaterialExpressionArcsineFast::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Operator(MIR::UO_ASinFast, Em.Input(&Input)));
}

void UMaterialExpressionArctangentFast::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Operator(MIR::UO_ATanFast, Em.Input(&Input)));
}

void UMaterialExpressionComponentMask::Build(FMaterialEmitter& Em)
{
	FValueRef Value = Em.Input(&Input);

	MIR::FSwizzleMask Mask;
	if (R)
	{
		Mask.Append(MIR::EVectorComponent::X);
	}
	if (G)
	{
		Mask.Append(MIR::EVectorComponent::Y);
	}
	if (B)
	{
		Mask.Append(MIR::EVectorComponent::Z);
	}
	if (A)
	{
		Mask.Append(MIR::EVectorComponent::W);
	}

	// Treat scalar input with multi-component mask as a splat.
	if (Value.IsValid() && Value->Type.IsScalar())
	{
		for (int32 Index = 0; Index < Mask.NumComponents; ++Index)
		{
			Mask.Components[Index] = MIR::EVectorComponent::X;
		}
	}

	Em.Output(0, Em.Swizzle(Value, Mask));
}

static FValueRef PositiveClampedPow(FMaterialEmitter& Em, FValueRef Base, FValueRef Exponent)
{
	FValueRef PrimitiveBase = Em.CheckIsPrimitive(Base);
	return Em.Select(
				Em.LessThanOrEquals(PrimitiveBase, Em.ConstantFloat(2.980233e-8f)),
				Em.ConstantZeroLike(PrimitiveBase),
				Em.Pow(PrimitiveBase, Exponent));
}

void UMaterialExpressionPower::Build(FMaterialEmitter& Em)
{
	Em.Output(0, PositiveClampedPow(Em, 
					 				Em.Input(&Base),
					 				Em.InputDefaultFloat(&Exponent, ConstExponent)));
}

static FValueRef GetTrigonometricInputWithPeriod(FMaterialEmitter& Em, const FExpressionInput* Input, float Period)
{
	// Get input after checking it has primitive type.
	FValueRef Value = Em.CheckIsArithmetic(Em.Input(Input));
	if (Period > 0.0f)
	{
		Value = Em.Multiply(Value, Em.ConstantFloat(2.0f * (float)UE_PI / Period));
	}
	return Value;
}

void UMaterialExpressionCosine::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Cos(GetTrigonometricInputWithPeriod(Em, &Input, Period)));
}

void UMaterialExpressionSine::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Sin(GetTrigonometricInputWithPeriod(Em, &Input, Period)));
}

void UMaterialExpressionTangent::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Tan(GetTrigonometricInputWithPeriod(Em, &Input, Period)));
}

void UMaterialExpressionSaturate::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Saturate(Em.Input(&Input)));
}

void UMaterialExpressionSign::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Sign(Em.Input(&Input)));
}

void UMaterialExpressionSquareRoot::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Sqrt(Em.Input(&Input)));
}

void UMaterialExpressionExternalCodeBase::Build(FMaterialEmitter& Em)
{
	BuildMaterialExpressionExternalCodeBase(Em, *this);
}

void UMaterialExpressionMeshPaintTextureObject::Build(FMaterialEmitter& Em)
{
	Em.Output(0, MaterialTranslation::EmitMeshPaintVirtualTexture(Em));
}

void UMaterialExpressionPrimitiveData::Build(FMaterialEmitter& Em)
{
	const int32 IdentifierIndex = ExternalCodeIdentifiers.IndexOfByKey(SelectedPrimitiveProperty);
	if (IdentifierIndex == INDEX_NONE)
	{
		UE_MIR_ERROR(Em, TEXT("PrimitiveData: identifier '%s' not found in BaseMaterialExpressions.ini"), *SelectedPrimitiveProperty.ToString());
	}
	Em.OutputsWithComponentMask(Em.ExternFromMaterialDecl(SelectedPrimitiveProperty));
}

/* Binary Operators */

void UMaterialExpressionDesaturation::Build(FMaterialEmitter& Em)
{
	FValueRef ColorValue = Em.CastToFloat(Em.Input(&Input), 3);
	FValueRef GreyOrLerpValue = Em.Dot(ColorValue, Em.ConstantFloat3(FVector3f(LuminanceFactors))); // todo: check
	FValueRef FractionValue = Em.TryInput(&Fraction);

	// Compatibility mode: like legacy, a connected Fraction with no value gives no value.
	if (FractionValue || Em.IsValueMissing(&Fraction, FractionValue))
	{
		GreyOrLerpValue = Em.Lerp(ColorValue, GreyOrLerpValue, FractionValue);
	}
	Em.Output(0, GreyOrLerpValue);
}

void UMaterialExpressionDistance::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Length(Em.Subtract(Em.Input(&A), Em.Input(&B))));
}

void UMaterialExpressionFmod::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Fmod(Em.Input(&A), Em.Input(&B)));
}

static void BuildBinaryOperatorWithDefaults(FMaterialEmitter& Em, MIR::EOperator Op, const FExpressionInput* A, float ConstA, const FExpressionInput* B, float ConstB)
{
	FValueRef AVal = Em.InputDefaultFloat(A, ConstA);
	FValueRef BVal = Em.InputDefaultFloat(B, ConstB);
	Em.Output(0, Em.Operator(Op, AVal, BVal));
}

void UMaterialExpressionAdd::Build(FMaterialEmitter& Em)
{ 
	BuildBinaryOperatorWithDefaults(Em, MIR::BO_Add, &A, ConstA, &B, ConstB);
}

void UMaterialExpressionSubtract::Build(FMaterialEmitter& Em)
{
	BuildBinaryOperatorWithDefaults(Em, MIR::BO_Subtract, &A, ConstA, &B, ConstB);
}

void FMaterialExpressionMultiplyTranslation::Build(FMaterialEmitter& Em)
{
	const UMaterialExpressionMultiply& Multiply = GetOwner();
	BuildBinaryOperatorWithDefaults(Em, MIR::BO_Multiply, &Multiply.A, Multiply.ConstA, &Multiply.B, Multiply.ConstB);
}

void UMaterialExpressionDivide::Build(FMaterialEmitter& Em)
{
	// Fast divide is the default behavior of the legacy translator, for all divides
	BuildBinaryOperatorWithDefaults(Em, MIR::BO_DivideFast, &A, ConstA, &B, ConstB);
}

void UMaterialExpressionMax::Build(FMaterialEmitter& Em)
{
	BuildBinaryOperatorWithDefaults(Em, MIR::BO_Max, &A, ConstA, &B, ConstB);
}

void UMaterialExpressionMin::Build(FMaterialEmitter& Em)
{ 
	BuildBinaryOperatorWithDefaults(Em, MIR::BO_Min, &A, ConstA, &B, ConstB);
}

void UMaterialExpressionModulo::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Operator(MIR::BO_Modulo, Em.Input(&A), Em.Input(&B)));
}

void UMaterialExpressionStep::Build(FMaterialEmitter& Em)
{
	BuildBinaryOperatorWithDefaults(Em, MIR::BO_Step, &Y, ConstY, &X, ConstX);
}

void UMaterialExpressionDotProduct::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Dot(Em.Input(&A), Em.Input(&B)));
}

void UMaterialExpressionCrossProduct::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Cross(Em.Input(&A), Em.Input(&B)));
}

void UMaterialExpressionArctangent2::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Atan2(Em.Input(&Y), Em.Input(&X)));
}

void UMaterialExpressionArctangent2Fast::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Operator(MIR::BO_ATan2Fast, Em.Input(&Y), Em.Input(&X)));
}

void UMaterialExpressionEyeAdaptationInverse::Build(FMaterialEmitter& Em)
{
	check(ExternalCodeIdentifiers.Num() == 1);
	FValueRef LightValue = Em.CastToFloat(Em.InputDefaultFloat(&LightValueInput, 1.0f), 3);
	FValueRef AlphaValue = Em.CastToFloat(Em.InputDefaultFloat(&AlphaInput, 1.0f), 1);
	FValueRef MultiplierValue = MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, AlphaValue);
	Em.Output(0, Em.Multiply(LightValue, MultiplierValue));
}

void UMaterialExpressionOneMinus::Build(FMaterialEmitter& Em)
{
	// Default input to zero if not connected, then get it as a primitive.
	FValueRef Value = Em.CheckIsPrimitive(Em.InputDefaultFloat(&Input, 0.0f));

	// Make a "One" value of the same type and dimension as input's.
	FValueRef One = Em.ConstantOneLike(Value);

	// And flow the subtraction out of the expression's only output.
	Em.Output(0, Em.Subtract(One, Value));
}

void UMaterialExpressionIfThenElse::Build(FMaterialEmitter& Em)
{
	// Get the condition value checking it is a bool scalar
	FValueRef ConditionValue = Em.CastToBool(Em.InputDefaultBool(&Condition, false), 1);

	UE_MIR_CHECK(Em, ConditionValue); // Make sure the condition value is valid

	// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
	if (!ConditionValue)
	{
		return;
	}

	// If condition boolean is constant, select which input is active and simply
	// bypass its value to our output.
	if (MIR::FConstant* Constant = ConditionValue->As<MIR::FConstant>())
	{
		FExpressionInput* ActiveInput = Constant->Boolean ? &True : &False;
		Em.Output(0, Em.Input(ActiveInput));
		return;
	}

	// The condition isn't static; Get the true and false values.
	// If any is disconnected, the emitter will report an error.
	FValueRef ThenValue = Em.Input(&True);
	FValueRef ElseValue = Em.Input(&False);

	// Make sure both true and false inputs are defined
	UE_MIR_CHECK(Em, ThenValue, ElseValue);
	if (!ThenValue || !ElseValue)
	{
		return;
	}

	MIR::FType CommonType;
	UE_MIR_CHECK(Em, Em.GetCommonType(ThenValue->Type, ElseValue->Type, CommonType));

	// Cast the "then" and "else" values to the common type.
	ThenValue = Em.Cast(ThenValue, CommonType);
	ElseValue = Em.Cast(ElseValue, CommonType);

	// Emit the branch instruction
	FValueRef OutputValue = Em.Branch(ConditionValue, ThenValue, ElseValue);

	Em.Output(0, OutputValue);
}

FValueRef UMaterialExpressionLoop::GetIterationValue(FMaterialEmitter& Em)
{
	if (MIR::FValue* const* EmittedIterationValue = Em.FindExpressionState<MIR::FValue*>(this))
	{
		return *EmittedIterationValue;
	}

	// The loop has the type of the connected Init, otherwise it iterates over float4 values. Its type doesn't depend on the
	// variant of the expression asking for it, so the default variant is read.
	// A pending Init reads as FInvalid, which Check returns too, so the caller's UE_MIR_CHECK defers the build.
	const FValueRef InitValue = Em.TryInput(&Init, 0);
	if (FValueRef ErrorValue = Em.Check(InitValue))
	{
		return ErrorValue;
	}

	const FValueRef IterationValue = Em.LoopIterationValue(InitValue ? InitValue->Type : MIR::FType::MakeFloatVector(4));
	Em.GetExpressionState<MIR::FValue*>(this) = IterationValue;
	return IterationValue;
}

void UMaterialExpressionLoop::Build(FMaterialEmitter& Em)
{
	const FValueRef IterationValue = GetIterationValue(Em);
	FValueRef InitValue = Em.TryInput(&Init);
	FValueRef CountValue = Em.TryInput(&Count);
	FValueRef NextValue = Em.Input(&Next);
	FValueRef ConditionValue = Em.TryInput(&Condition);
	UE_MIR_CHECK(Em, IterationValue, InitValue, CountValue, NextValue, ConditionValue);

	if (!InitValue)
	{
		InitValue = Em.ConstantFloat(ConstInit);
	}
	if (!CountValue)
	{
		CountValue = Em.ConstantInt(ConstCount);
	}

	Em.Output(0, Em.Loop(IterationValue, InitValue, CountValue, NextValue, ConditionValue));
}

void UMaterialExpressionLoopIteration::Build(FMaterialEmitter& Em)
{
	if (!IsValid(Loop))
	{
		UE_MIR_ERROR(Em, TEXT("Loop Iteration does not reference a loop."));
	}

	const FValueRef IterationValue = Loop->GetIterationValue(Em);
	UE_MIR_CHECK(Em, IterationValue);

	Em.Output(0, Em.LoopIterationIndex(IterationValue));
	Em.Output(1, IterationValue);
}

void UMaterialExpressionIf::Build(FMaterialEmitter& Em)
{
	FValueRef AValue = Em.CompileWithDefaultFloat(&A, 0.f);
	FValueRef BValue = Em.CompileWithDefaultFloat(&B, ConstB);
	FValueRef AGreaterThanBValue = Em.CompileWithDefaultFloat(&AGreaterThanB, 0.f);
	FValueRef AEqualsBValue = Em.TryInput(&AEqualsB);
	FValueRef ALessThanBValue = Em.CompileWithDefaultFloat(&ALessThanB, 0.f);

	// Compatibility mode: the legacy translator accepts bool A and B, which HLSL promotes to 0/1 in the comparisons below.
	if (Em.IsCompatibilityMode())
	{
		for (FValueRef* Operand : { &AValue, &BValue })
		{
			if (Operand->IsNotPoison() && (*Operand)->Type.IsBoolean())
			{
				*Operand = Operand->To(Em.CastToFloatKind(*Operand));
			}
		}
	}

	// The result width comes from the widest result arm input.
	// But legacy sizes the result from the greater and less arms only and casts the equals arm to that type.
	// So in compatibility mode the equals arm does not widen the result.
	const bool bEqualsArmSetsWidth = !Em.IsCompatibilityMode();
	int32 ResultNumComponents = 0;
	for (FValueRef const& Result : { AGreaterThanBValue, ALessThanBValue, bEqualsArmSetsWidth ? AEqualsBValue : FValueRef() })
	{
		if (Result.IsValid() && Result->Type.IsPrimitive())
		{
			ResultNumComponents = FMath::Max(ResultNumComponents, Result->Type.GetPrimitive().NumComponents());
		}
	}

	// This node is componentwise so that with vector A/B we pick an arm per component.
	auto EmitSelectOrBranch = [&Em, ResultNumComponents](FValueRef Condition, FValueRef True, FValueRef False)
	{
		// Narrow a wider condition to the result width.
		if (Condition.IsValid() && Condition->Type.IsVector() && ResultNumComponents > 0
			&& Condition->Type.GetPrimitive().NumComponents() > ResultNumComponents)
		{
			Condition = Em.CastToBool(Condition, ResultNumComponents);
		}

		// A vector condition selects per component, a scalar one (including a narrowed one) branches.
		const bool bComponentwise = Condition.IsValid() && True.IsValid() && False.IsValid()
			&& Condition->Type.AsVector().IsSet() && True->Type.IsPrimitive() && False->Type.IsPrimitive();

		return bComponentwise ? Em.Select(Condition, True, False) : Em.Branch(Condition, True, False);
	};

	// Greater/less split, matching the legacy translator: select(A >= B, AGreaterThanB, ALessThanB).
	// If the equals value isn't present (see below), AGreaterThanBValue also covers the equal case.
	FValueRef AGreaterOrEqualsBConditionValue = Em.GreaterThanOrEquals(AValue, BValue);
	FValueRef OutputValue = EmitSelectOrBranch(AGreaterOrEqualsBConditionValue, AGreaterThanBValue, ALessThanBValue);

	// Equals value is optional. When present, emit it as the OUTER test with AEqualsB on the false
	// branch, to match the legacy translator: select(abs(A - B) > Threshold, greater/less, AEqualsB).
	// Note that a NaN operand makes every comparison false, so it resolves to AEqualsB.
	if (AEqualsBValue.IsValid())
	{
		// The legacy path truncates a wider vector, replicates a scalar and pads a narrower vector with zeros.
		if (!bEqualsArmSetsWidth && OutputValue.IsValid() && OutputValue->Type.IsPrimitive() && AEqualsBValue->Type.IsPrimitive())
		{
			AEqualsBValue = Em.Cast(AEqualsBValue, OutputValue->Type);
		}

		FValueRef NotAlmostEqualsConditionValue = Em.GreaterThan(Em.Abs(Em.Subtract(AValue, BValue)), Em.ConstantFloat(EqualsThreshold));
		OutputValue = EmitSelectOrBranch(NotAlmostEqualsConditionValue, OutputValue, AEqualsBValue);
	}

	Em.Output(0, OutputValue);
}

// Coordinates is an offset fraction (DefaultOffset if unset) when DefaultOffset is set, otherwise a viewport UV (the
// pixel's if unset).
static FValueRef SceneTextureExpressionTexCoords(FMaterialEmitter& Em, FValueRef SceneTextureInput, const FExpressionInput& Coordinates, const FVector2D* DefaultOffset = nullptr, bool bClamped = false)
{
	const FValueRef UV = DefaultOffset ? Em.InputDefaultFloat2(&Coordinates, { (float)DefaultOffset->X, (float)DefaultOffset->Y }) : Em.TryInput(&Coordinates);
	return MaterialTranslation::EmitSceneTextureUV(Em, SceneTextureInput, UV, DefaultOffset != nullptr, bClamped);
}

void UMaterialExpressionSceneTexture::Build(FMaterialEmitter& Em)
{
	const FValueRef Texture = MaterialTranslation::EmitSceneTexture(Em, SceneTextureId);
	Em.Output(0, MaterialTranslation::EmitSceneTextureSample(Em, Texture, Em.TryInput(&Coordinates), bFiltered));
	const FValueRef ViewSize = MaterialTranslation::EmitSceneTextureViewSize(Em, Texture);
	Em.Output(1, Em.Swizzle(ViewSize, MIR::FSwizzleMask::XY()));
	Em.Output(2, Em.Swizzle(ViewSize, MIR::FSwizzleMask::ZW()));
}

void UMaterialExpressionUserSceneTexture::Build(FMaterialEmitter& Em)
{
	const FValueRef Texture = MaterialTranslation::EmitUserSceneTexture(Em, UserSceneTexture);
	Em.Output(0, MaterialTranslation::EmitSceneTextureSample(Em, Texture, Em.TryInput(&Coordinates), bFiltered, bClamped));
	const FValueRef ViewSize = MaterialTranslation::EmitSceneTextureViewSize(Em, Texture);
	Em.Output(1, Em.Swizzle(ViewSize, MIR::FSwizzleMask::XY()));
	Em.Output(2, Em.Swizzle(ViewSize, MIR::FSwizzleMask::ZW()));
}

// OutUV is an offset fraction (ConstInput by default) or a viewport UV, null (the pixel's) when the input has no value,
// like the legacy translator. Returns false if the offset fraction is missing, which gives the expression no value.
static bool ReadSceneAttributeUV(FMaterialEmitter& Em, const FExpressionInput& Input, EMaterialSceneAttributeInputMode::Type InputMode, const FVector2D& ConstInput, FValueRef& OutUV)
{
	if (InputMode != EMaterialSceneAttributeInputMode::OffsetFraction)
	{
		OutUV = Em.TryInput(&Input);
		return true;
	}

	OutUV = Em.InputDefaultFloat2(&Input, { (float)ConstInput.X, (float)ConstInput.Y });
	return !Em.IsValueMissing(&Input, OutUV);
}

void UMaterialExpressionSceneColor::Build(FMaterialEmitter& Em)
{
	FValueRef UV;
	if (ReadSceneAttributeUV(Em, Input, InputMode, ConstInput, UV))
	{
		Em.OutputsWithComponentMask(MaterialTranslation::EmitSceneColorSample(Em, UV, InputMode == EMaterialSceneAttributeInputMode::OffsetFraction));
	}
}

void UMaterialExpressionSceneDepth::Build(FMaterialEmitter& Em)
{
	FValueRef UV;
	if (ReadSceneAttributeUV(Em, Input, InputMode, ConstInput, UV))
	{
		Em.Output(0, MaterialTranslation::EmitSceneDepthSample(Em, UV, InputMode == EMaterialSceneAttributeInputMode::OffsetFraction));
	}
}

void UMaterialExpressionSceneDepthWithoutWater::Build(FMaterialEmitter& Em)
{
	FValueRef UV;
	if (ReadSceneAttributeUV(Em, Input, InputMode, ConstInput, UV))
	{
		Em.Output(0, MaterialTranslation::EmitSceneDepthWithoutWaterSample(Em, UV, InputMode == EMaterialSceneAttributeInputMode::OffsetFraction, Em.ConstantFloat(FallbackDepth)));
	}
}

void UMaterialExpressionDBufferTexture::Build(FMaterialEmitter& Em)
{
	Em.OutputsWithComponentMask(MaterialTranslation::EmitDBufferTextureSample(Em, DBufferTextureId, Em.TryInput(&Coordinates)));
}

void UMaterialExpressionSphericalParticleOpacity::Build(FMaterialEmitter& Em)
{
	FValueRef DensityValue = Em.InputDefaultFloat(&Density, ConstantDensity);
	UE_MIR_CHECK(Em, DensityValue);
	BuildMaterialExpressionExternalCodeBase(Em, *this, DensityValue);
}

void UMaterialExpressionShadingModel::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ShadingModel(ShadingModel));
}

void UMaterialExpressionTextureObject::Build(FMaterialEmitter& Em)
{
	if (!Texture)
	{
		UE_MIR_ERROR(Em, TEXT("No texture specified for this expression."));
	}
	// Non-parameter texture reference: emit a nameless uniform (NAME_None) so material instance overrides don't bind to it.
	Em.Output(0, Em.TextureUniform(NAME_None, Texture, SamplerType));
}

// SamplerType is the sampler type to read Texture with, SAMPLERTYPE_MAX to read it with the one it was declared with.
static FValueRef BuildTextureSample(FMaterialEmitter& Em, UMaterialExpressionTextureSample* Expr, FValueRef Texture, EMaterialSamplerType SamplerType, FValueRef TexCoords, bool bAutomaticViewMipBias)
{
	// Compatibility mode: no texture or coordinates value gives no value, like legacy INDEX_NONE.
	if (!Texture || !TexCoords)
	{
		return {};
	}

	// A texture with no asset (e.g. of a collection) uses the expression's sampler type.
	const EMaterialSamplerType ReadSamplerType = MaterialTranslation::GetTextureObject(Texture) ? SamplerType : EMaterialSamplerType(Expr->SamplerType);
	FMaterialEmitter::FTextureSampleParams Options
	{
		.Mip = { .Mode = Expr->MipValueMode },
		.GatherMode = Expr->GatherMode,
		.SamplerSourceMode = Expr->SamplerSource,
		.SamplerType = ReadSamplerType,
		.bAutomaticViewMipBias = bAutomaticViewMipBias,
		.Precision = MaterialTranslation::GetPrecisionFlags(Expr->Precision),
	};

	// A gather reads no mip pins.
	if (Expr->GatherMode == TGM_None)
	{
		if (Expr->MipValueMode == TMVM_MipLevel || Expr->MipValueMode == TMVM_MipBias)
		{
			// Get the mip value level (either through the expression input or using the given constant if disconnected).
			FValueRef MipValue = Em.InputDefaultInt(&Expr->MipValue, Expr->ConstMipValue);
			// Compatibility mode: legacy samples with a zero mip value when a connected MipValue has no value.
			MipValue = MipValue ? MipValue : Em.ConstantInt(0);
			// Legacy translator coerces the MipValue input to MCT_Float1 so do the same in compatibility mode.
			Options.Mip.Value = Em.IsCompatibilityMode() ? Em.CastToScalar(MipValue) : Em.CheckIsScalar(MipValue);
		}
		else if (Expr->MipValueMode == TMVM_Derivative)
		{
			Options.Mip.Ddx = Em.Input(&Expr->CoordinatesDX);
			Options.Mip.Ddy = Em.Input(&Expr->CoordinatesDY);
		}
	}

	return Em.SampleTexture(Texture, TexCoords, Options);
}

// bLegacyIgnoresTextureObject: the legacy expression only uses the Texture property, so an empty TextureObject pin falls back to it.
// OutSamplerType receives the sampler type to read the texture with, SAMPLERTYPE_MAX for the one it was declared with.
static FValueRef BuildTextureValue(FMaterialEmitter& Em, UMaterialExpressionTextureSample* Expr, EMaterialSamplerType& OutSamplerType, bool bLegacyIgnoresTextureObject = false)
{
	OutSamplerType = SAMPLERTYPE_MAX;
	FValueRef TextureValue = Em.TryInput(&Expr->TextureObject);
	if (!TextureValue)
	{
		// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
		if (!bLegacyIgnoresTextureObject && Em.IsValueMissing(&Expr->TextureObject, TextureValue))
		{
			return TextureValue;
		}

		if (!Expr->Texture)
		{
			return Em.Error(TEXT("No texture specified for this expression."));
		}

		// Non-parameter texture reference: emit a nameless uniform (NAME_None) so material instance overrides don't bind to it.
		TextureValue = Em.TextureUniform(NAME_None, Expr->Texture.Get(), Expr->SamplerType);
		OutSamplerType = Expr->SamplerType;
	}
	return TextureValue;
}

static void BuildTextureSampleExpression(FMaterialEmitter& Em, UMaterialExpressionTextureSample* Expr, FValueRef Texture, EMaterialSamplerType SamplerType, bool bMarkPotentiallyManipulateTexCoords = false)
{
	FValueRef TexCoords = Em.TryInput(&Expr->Coordinates);
	if (TexCoords)
	{
		if (bMarkPotentiallyManipulateTexCoords)
		{
			TexCoords = Em.PotentiallyManipulatedTexCoord(TexCoords);
		}
	}
	else if (!Em.IsCompatibilityMode() || !Em.IsInputConnected(&Expr->Coordinates))
	{
		TexCoords = Em.TexCoord(Expr->ConstCoordinate);
	}
	else
	{
		// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
		return;
	}

	// Named parameter nodes ignore the pin and use the property (legacy parity); base nodes read the pin.
	bool bAutomaticViewMipBias;
	if (const UMaterialExpressionTextureSampleParameter* Param = Cast<UMaterialExpressionTextureSampleParameter>(Expr);
		Param && Param->GetParameterName().IsValid() && !Param->GetParameterName().IsNone())
	{
		bAutomaticViewMipBias = Expr->AutomaticViewMipBias;
	}
	else
	{
		UE_MIR_CHECK(Em, Em.ToConstantBool(Em.CompileWithDefaultBool(&Expr->AutomaticViewMipBiasValue, Expr->AutomaticViewMipBias), bAutomaticViewMipBias));
	}

	FValueRef TextureRead = BuildTextureSample(Em, Expr, Texture, SamplerType, TexCoords, bAutomaticViewMipBias);

	// Outputs 0-4 are masked views of TextureRead. Register the unmasked source so the Compatibility mode can honor legacy connection-mask form.
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	Em.SetPreMaskOutputValue(TextureRead);
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	Em.Output(0, Em.Swizzle(TextureRead, MIR::FSwizzleMask::XYZ()));
	Em.Output(1, Em.Subscript(TextureRead, 0));
	Em.Output(2, Em.Subscript(TextureRead, 1));
	Em.Output(3, Em.Subscript(TextureRead, 2));
	Em.Output(4, Em.Subscript(TextureRead, 3));
	Em.Output(5, TextureRead);
}

void UMaterialExpressionTextureSample::Build(FMaterialEmitter& Em)
{
	EMaterialSamplerType ReadSamplerType = SAMPLERTYPE_MAX;
	FValueRef TextureValue = Em.TryInput(&TextureObject);
	if (!TextureValue)
	{
		// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
		if (Em.IsValueMissing(&TextureObject, TextureValue))
		{
			return;
		}

		if (!Texture)
		{
			UE_MIR_ERROR(Em, TEXT("No texture specified for this expression."));
		}

		// Non-parameter texture reference: emit a nameless uniform (NAME_None) so material instance overrides don't bind to it.
		TextureValue = Em.TextureUniform(NAME_None, Texture.Get(), SamplerType);
		ReadSamplerType = SamplerType;
	}

	UE_MIR_CHECK(Em, TextureValue);

	// Prefer the source texture asset's material type, falling back to the MIR type kind for sources with no associated UObject (e.g. textures resolved from a UTextureCollection, or mesh-paint VT carried on the MIR type).
	UObject* DefaultTexture = MaterialTranslation::GetTextureObject(TextureValue);
	const EMaterialValueType TextureType = DefaultTexture ? MaterialTranslation::GetTextureMaterialValueType(DefaultTexture) : MaterialTranslation::MaterialValueTypeFromMIRType(TextureValue->Type);
	if (TextureType == MCT_Unknown)
	{
		UE_MIR_ERROR(Em, TEXT("Missing texture object from input"));
	}

	BuildTextureSampleExpression(Em, this, TextureValue, ReadSamplerType);
}

static void EmitParticleSubUV(FMaterialEmitter& Em, UMaterialExpressionTextureSample* Expr, FValueRef TextureValue, EMaterialSamplerType SamplerType, bool bBlend, FValueRef DummyDependency)
{
	// Although the parent UMaterialExpressionTextureSample class includes an automatic view mip bias flag, it is specifically ignored by ParticleSubUV.
	const bool bAutomaticViewMipBias = false;

	static FName NAME_ParticleSubUVCoords0("ParticleSubUVCoords0");
	static FName NAME_ParticleSubUVCoords1("ParticleSubUVCoords1");
	static FName NAME_ParticleSubUVLerp("ParticleSubUVLerp");

	FValueRef TexCoords0 = DummyDependency
		? Em.ParticleSubUVCoords0(DummyDependency)
		: Em.ParticleSubUVCoords0();
	
	FValueRef Sample0 = BuildTextureSample(Em, Expr, TextureValue, SamplerType, TexCoords0, bAutomaticViewMipBias);

	if (bBlend)
	{
		FValueRef TexCoords1 = Em.ParticleSubUVCoords1();
		FValueRef Sample1 = BuildTextureSample(Em, Expr, TextureValue, SamplerType, TexCoords1, bAutomaticViewMipBias);

		FValueRef SubImageLerp = Em.ParticleSubUVLerp();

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

// Inherits from UMaterialExpressionTextureSample, but uses different particle specific UVs, and optionally supports blending two different texture samples.
void UMaterialExpressionParticleSubUV::Build(FMaterialEmitter& Em)
{
	EMaterialSamplerType ReadSamplerType;
	FValueRef TextureValue = BuildTextureValue(Em, this, ReadSamplerType);
	UE_MIR_CHECK(Em, TextureValue);
	if (!TextureValue)
	{
		return;
	}

	EmitParticleSubUV(Em, this, TextureValue, ReadSamplerType, bBlend, {});
}

// Similar to above, but texture comes from a parameter, rather than a local or object texture reference.
void UMaterialExpressionTextureSampleParameterSubUV::Build(FMaterialEmitter& Em)
{
	FMaterialParameterMetadata Metadata;
	UE_MIR_CHECK(Em, GetMaterialExpressionParameterMetadata(Em, this, Metadata));

	FString ErrorMessage;
	if (!TextureIsValid(Metadata.Value.Texture, ErrorMessage))
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *ErrorMessage);
	}

	FValueRef ParameterValue = Em.Parameter(GetParameterName(), Metadata, { .SamplerType = SamplerType });
	UE_MIR_CHECK(Em, ParameterValue);

	// while this expression does provide a TextureCoordinate input pin, it is, and has always been, ignored.  And only
	// supports using UV0.  Further, in order to support non-vertex fetch implementations we need to be sure to register
	// the use of the first texture slot
	FValueRef DummyDependency = Em.TexCoord(0);

	EmitParticleSubUV(Em, this, ParameterValue, SamplerType, bBlend, DummyDependency);
}

// Inherits from UMaterialExpressionTextureSample, but does extra math on the sample afterwards.  Note that this was an HLSL utility function in the
// original translator, but uses ops here.  The main advantage of the ops version is that it uses the standard texture sampling code path, rather than
// sampling the texture in the utility function, meaning it supports all sampling features (the original would break if using non-standard sampling).
void UMaterialExpressionAntialiasedTextureMask::Build(FMaterialEmitter& Em)
{
	// Check if a texture is assigned and the right type.
	FString ErrorMessage;
	if (!TextureIsValid(Texture, ErrorMessage))
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *ErrorMessage);
	}

	FValueRef TexCoords = Em.InputDefault(&Coordinates, [&Em, this] { return Em.TexCoord(ConstCoordinate); });

	EMaterialSamplerType ReadSamplerType;
	FValueRef TextureValue = BuildTextureValue(Em, this, ReadSamplerType, /*bLegacyIgnoresTextureObject=*/ true);
	UE_MIR_CHECK(Em, TextureValue);
	if (!TexCoords)
	{
		return;
	}
	FValueRef Sample1 = BuildTextureSample(Em, this, TextureValue, ReadSamplerType, TexCoords, /*bAutomaticViewMipBias=*/ false);

	FValueRef ThresholdConst = Em.ConstantFloat(Threshold);

	// Logic below ported from the AntialiasedTextureMask HLSL function.
	Sample1 = Em.Subscript(Sample1, FMath::Clamp(Channel, 0, 3));

	FValueRef TexDDLength = Em.Max(Em.Abs(Em.PartialDerivative(Sample1, MIR::EDerivativeAxis::X)), Em.Abs(Em.PartialDerivative(Sample1, MIR::EDerivativeAxis::Y)));
	FValueRef Top = Em.Subtract(Sample1, ThresholdConst);
	Em.Output(0, Em.Add(Em.Divide(Top, TexDDLength), ThresholdConst));
}

static void BuildTextureSampleParameter(FMaterialEmitter& Em, UMaterialExpressionTextureSampleParameter* Expr)
{
	FString ErrorMessage;
	if (!Expr->TextureIsValid(Expr->Texture, ErrorMessage))
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *ErrorMessage);
	}

	FValueRef ParameterValue = BuildParameterValue(Em, Expr, { .SamplerType = Expr->SamplerType });
	UE_MIR_CHECK(Em, ParameterValue);

	BuildTextureSampleExpression(Em, Expr, ParameterValue, Expr->SamplerType, /*bMarkPotentiallyManipulateTexCoords=*/true);
}

void UMaterialExpressionTextureSampleParameter::Build(FMaterialEmitter& Em)
{
	BuildTextureSampleParameter(Em, this);
}

static void BuildTextureSampleParameterWithCoordinatesInput(FMaterialEmitter& Em, UMaterialExpressionTextureSampleParameter* Expr)
{
	// Cubemap, 2DArray, and Volume sampling requires coordinates input specified
	FValueRef CoordinatesValue = Em.Input(&Expr->Coordinates);
	UE_MIR_CHECK(Em, CoordinatesValue);

	BuildTextureSampleParameter(Em, Expr);
}

void UMaterialExpressionTextureSampleParameterCube::Build(FMaterialEmitter& Em)
{
	BuildTextureSampleParameterWithCoordinatesInput(Em, this);
}

void UMaterialExpressionTextureSampleParameter2DArray::Build(FMaterialEmitter& Em)
{
	BuildTextureSampleParameterWithCoordinatesInput(Em, this);
}

void UMaterialExpressionTextureSampleParameterVolume::Build(FMaterialEmitter& Em)
{
	BuildTextureSampleParameterWithCoordinatesInput(Em, this);
}

void UMaterialExpressionTextureObjectParameter::Build(FMaterialEmitter& Em)
{
	FString ErrorMessage;
	if (!TextureIsValid(Texture, ErrorMessage))
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *ErrorMessage);
	}

	Em.Output(0, BuildParameterValue(Em, this, { .SamplerType = SamplerType }));
}

// Shared output emission for UMaterialExpressionTextureCollection and UMaterialExpressionTextureCollectionParameter.
// Output 0 is the collection value, output 1 is its runtime element count.
static void EmitTextureCollectionOutputs(FMaterialEmitter& Em, FValueRef CollectionValue)
{
	Em.Output(0, CollectionValue);
	Em.Output(1, Em.TextureCollectionCount(CollectionValue));
}

void UMaterialExpressionTextureCollection::Build(FMaterialEmitter& Em)
{
	EmitTextureCollectionOutputs(Em, Em.TextureCollectionUniform(NAME_None, TextureCollection));
}

void UMaterialExpressionTextureCollectionParameter::Build(FMaterialEmitter& Em)
{
	EmitTextureCollectionOutputs(Em, BuildParameterValue(Em, this));
}

// Maps the front-end ETextureCollectionMemberType to the MIR FType expected by Em.TextureFromCollection.
// Keeps the enum confined to the material-graph adapter layer; MIR speaks only in FType.
static MIR::FType MIRTypeForCollectionMember(ETextureCollectionMemberType MemberType)
{
	switch (MemberType)
	{
		case ETextureCollectionMemberType::Texture2D:        return MIR::FType::MakeTexture2D();
		case ETextureCollectionMemberType::TextureCube:      return MIR::FType::MakeTextureCube();
		case ETextureCollectionMemberType::Texture2DArray:   return MIR::FType::MakeTexture2DArray();
		case ETextureCollectionMemberType::TextureCubeArray: return MIR::FType::MakeTextureCubeArray();
		case ETextureCollectionMemberType::TextureVolume:    return MIR::FType::MakeTexture3D();
	}
	checkNoEntry();
	return MIR::FType::MakeTexture2D();
}

void UMaterialExpressionTextureObjectFromCollection::Build(FMaterialEmitter& Em)
{
	FValueRef CollectionValue = Em.InputDefault(&TextureCollection, [&Em, this] { return Em.TextureCollectionUniform(NAME_None, TextureCollectionObject); });
	FValueRef IndexValue = Em.InputDefaultInt(&CollectionIndex, ConstCollectionIndex);

	Em.Output(0, Em.TextureFromCollection(CollectionValue, IndexValue, MIRTypeForCollectionMember(TextureType)));
}

void UMaterialExpressionTextureCoordinate::Build(FMaterialEmitter& Em)
{
	FValueRef OutputValue = Em.TexCoord(CoordinateIndex);

	if (UnMirrorU || UnMirrorV)
	{
		// Parameters.UnMirrored is +1 for non-mirrored fragments, -1 for mirrored ones,
		// It is written per-pixel by every vertex factory from TangentToWorld2.w.
		FValueRef UnMirroredParam = Em.UnMirrored();
		FValueRef Scale = Em.Multiply(UnMirroredParam, Em.ConstantFloat(0.5f));
		FValueRef Bias = Em.ConstantFloat(0.5f);

		FValueRef U = Em.Swizzle(OutputValue, MIR::EVectorComponent::X);
		FValueRef V = Em.Swizzle(OutputValue, MIR::EVectorComponent::Y);

		if (UnMirrorU)
		{
			U = Em.Add(Em.Multiply(U, Scale), Bias);
		}
		if (UnMirrorV)
		{
			V = Em.Add(Em.Multiply(V, Scale), Bias);
		}

		OutputValue = Em.Vector2(U, V);
	}

	// Multiply the UV input by the UV tiling constants
	OutputValue = Em.Multiply(OutputValue, Em.ConstantFloat2({ UTiling, VTiling }));

	// Mark this UV path as potentially manipulating texcoords.
	Em.Output(0, Em.PotentiallyManipulatedTexCoord(OutputValue));
}

void UMaterialExpressionTextureProperty::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef TextureValue = Em.Input(&TextureObject);
	UE_MIR_CHECK(Em, TextureValue);
	if (!TextureValue)
	{
		return;
	}

	const MIR::FValueRef Value = Property == TMTM_ResidentTextureSize ? Em.TextureResidentSize(TextureValue)
		: Property == TMTM_TexelSize ? Em.TextureTexelSize(TextureValue)
		: Em.TextureSize(TextureValue);
	UE_MIR_CHECK(Em, Value);
	Em.Output(0, Value);
}

void UMaterialExpressionFontSample::Build(FMaterialEmitter& Em)
{
	// Nameless uniform so material instance overrides don't bind to it.
	const FValueRef Texture = Em.FontTextureUniform(NAME_None, Font, FontTexturePage);
	UE_MIR_CHECK(Em, Texture);

	Em.OutputsWithComponentMask(Em.TextureSample(Texture, Em.TexCoord(0), false, { MIR::EPrecisionFlags::None, SSM_FromTextureAsset }));
}

void UMaterialExpressionFontSampleParameter::Build(FMaterialEmitter& Em)
{
	// Without a name, font or page, fall back to Font Sample, which reports what's missing.
	if (!ParameterName.IsValid() || ParameterName.IsNone() || !Font || !Font->Textures.IsValidIndex(FontTexturePage))
	{
		UMaterialExpressionFontSample::Build(Em);
		return;
	}

	const FValueRef Texture = BuildParameterValue(Em, this);
	UE_MIR_CHECK(Em, Texture);
	if (!Texture->Type.IsTexture())
	{
		UE_MIR_ERROR(Em, TEXT("Parameter is not a texture"));
	}

	Em.OutputsWithComponentMask(Em.TextureSample(Texture, Em.TexCoord(0), false, { MIR::EPrecisionFlags::None, SSM_FromTextureAsset }));
}

void UMaterialExpressionCurveAtlasRowParameter::Build(FMaterialEmitter& Em)
{
	// Some error checking. Note that when bUseCustomPrimitiveData is true we don't rely on the Curve at all
	if (!Atlas && !Curve && !bUseCustomPrimitiveData)
	{
		UE_MIR_ERROR(Em, TEXT("The curve and atlas are not currently set."));
	}
	else if (!Atlas)
	{
		UE_MIR_ERROR(Em, TEXT("The atlas is not currently set."));
	}
	else if (!Curve && !bUseCustomPrimitiveData)
	{
		UE_MIR_ERROR(Em, TEXT("The curve is not currently set."));
	}

	FValueRef Slot;
	int32 CurveIndex = 0;

	// Support for using the Custom Primitive Data to fetch an atlas index if that is chosen
	if (bUseCustomPrimitiveData)
	{
		Slot = Em.CustomPrimitiveDataFloat1(PrimitiveDataIndex, this);
	}
	else if (Curve && Atlas->GetCurveIndex(Curve, CurveIndex))
	{
		// Retrieve the curve index directly from the atlas rather than relying on the scalar parameter defaults
		Slot = Em.NamedPrimitiveUniform(ParameterName, Em.ConstantFloat((float)CurveIndex));
	}
	else if (Em.IsCompatibilityMode())
	{
		// Compatibility: fall back to the serialized scalar default so content with a curve not in the atlas keeps compiling, matching the legacy translator.
		Slot = Em.NamedPrimitiveUniform(ParameterName, Em.ConstantFloat(DefaultValue));
	}
	else
	{
		// The curve is set but isn't part of the atlas, so there is no valid row to sample.
		Slot = Em.Error(TEXT("The curve is not contained within the atlas."));
	}

	const FValueRef Sample = Em.SampleCurveAtlas(Atlas, Slot, Em.InputDefaultFloat(&InputTime, 0.0f), MaterialTranslation::GetPrecisionFlags(Precision));

	Em.Output(0, Em.Swizzle(Sample, MIR::FSwizzleMask::XYZ()));
	Em.Output(1, Em.Subscript(Sample, 0));
	Em.Output(2, Em.Subscript(Sample, 1));
	Em.Output(3, Em.Subscript(Sample, 2));
	Em.Output(4, Em.Subscript(Sample, 3));
	Em.Output(5, Sample);
}

void UMaterialExpressionRuntimeVirtualTextureSample::Build(FMaterialEmitter& Em)
{
	MaterialTranslation::FRuntimeVirtualTextureSampleParams Params
	{
		.MaterialType = MaterialType,
		.bSinglePhysicalSpace = bSinglePhysicalSpace,
		.SamplerSourceMode = GetSamplerSourceMode(),
		.bEnableFeedback = bEnableFeedback,
	};

	auto OutputValues = [&Em, &Params]
	{
		const FValueRef Sample = MaterialTranslation::EmitRuntimeVirtualTextureSample(Em, Params);
		for (int32 OutputIndex = 0; OutputIndex < MaterialTranslation::NumRuntimeVirtualTextureSampleValues; ++OutputIndex)
		{
			Em.Output(OutputIndex, Em.Subscript(Sample, OutputIndex));
		}
	};

	// Without virtual texturing, every output is its default value, or the error of the strict mode.
	if (!UseVirtualTexturing(Em.GetShaderPlatform()))
	{
		OutputValues();
		return;
	}

	// Check validity of current texture
	FString TextureValidityError;
	bool bIsVirtualTextureValid = false;
	if (!ValidateVirtualTextureParameters(TextureValidityError, bIsVirtualTextureValid))
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *TextureValidityError);
	}
	else if (!TextureValidityError.IsEmpty())
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *TextureValidityError);
	}

	// A non-parameter node with no bound texture isn't an error for the legacy translator: it emits the
	// per-output default constants and skips the sample. Reproduce that in compatibility mode, error in strict.
	if (!IsParameter() && !VirtualTexture)
	{
		if (!Em.IsCompatibilityMode())
		{
			UE_MIR_ERROR(Em, TEXT("No virtual texture object specified."));
		}

		OutputValues();
		return;
	}

	if (IsParameter())
	{
		FMaterialParameterMetadata Metadata;
		UE_MIR_CHECK(Em, GetMaterialExpressionParameterMetadata(Em, this, Metadata));

		// Like the legacy translator: sample the resolved parameter value, falling back to the serialized VirtualTexture
		// default, which ValidateVirtualTextureParameters guarantees is non-null.
		Params.Name = GetParameterName();
		Params.Texture = Metadata.Value.RuntimeVirtualTexture ? Metadata.Value.RuntimeVirtualTexture : VirtualTexture.Get();
	}
	else
	{
		// Nameless uniform so material instance overrides don't bind to it.
		Params.Texture = VirtualTexture;
	}

	// We use the texture world space transform by default
	if (Coordinates.GetTracedInput().Expression != nullptr && WorldPosition.GetTracedInput().Expression != nullptr)
	{
		UE_MIR_ERROR(Em, TEXT("Only one of 'Coordinates' and 'WorldPosition' can be used"));
	}

	// Compatibility mode: missing coordinates or world position leave the samples without a value, like legacy INDEX_NONE.
	// The outputs the texture doesn't hold are still their constants.
	Params.Coordinates = Em.TryInput(&Coordinates);
	if (!Params.Coordinates && !Em.IsValueMissing(&Coordinates, Params.Coordinates))
	{
		Params.bWorldPosition = true;
		if (WorldPosition.GetTracedInput().Expression != nullptr)
		{
			Params.Coordinates = Em.Input(&WorldPosition);
			if (!Params.Coordinates.IsNullOrPoison() && WorldPositionOriginType == EPositionOrigin::CameraRelative)
			{
				// Promote camera relative world position to LWC for calculating texture coordinates.
				// This can all be done in single precision if we can guarantee that world is small enough. 
				// todo: Consider making that an option on the RVT sample material expression for "float precision only" or something.
				Params.Coordinates = MaterialTranslation::EmitTransformVector(Em, Params.Coordinates, MCB_TranslatedWorld, MCB_World, true, {}, {});
			}
		}
		else
		{
			Params.Coordinates = Em.WorldPosition(UE::MaterialTranslatorUtils::GetWorldPositionTypeWithOrigin(EPositionOrigin::Absolute));
		}
	}

	const bool bMipValueExpressionValid = MipValue.GetTracedInput().Expression != nullptr;
	switch (MipValueMode)
	{
		case RVTMVM_MipLevel:
		case RVTMVM_MipBias:
			Params.Mip.Mode = MipValueMode == RVTMVM_MipLevel ? TMVM_MipLevel : TMVM_MipBias;
			Params.Mip.Value = bMipValueExpressionValid ? Em.Input(&MipValue) : FValueRef{};

			// Compatibility mode: legacy samples with a zero mip value when a connected MipValue has no value.
			if (!Params.Mip.Value)
			{
				Params.Mip.Value = Em.ConstantFloat(0.0f);
			}
			break;

		case RVTMVM_DerivativeUV:
		case RVTMVM_DerivativeWorld:
			Params.Mip.Mode = TMVM_Derivative;
			Params.Mip.Ddx = Em.Input(&DDX);
			Params.Mip.Ddy = Em.Input(&DDY);
			Params.bWorldDerivatives = MipValueMode == RVTMVM_DerivativeWorld;
			break;

		default:
			break;
	}

	OutputValues();
}

void UMaterialExpressionRuntimeVirtualTextureOutput::Build(FMaterialEmitter& Em)
{
	// Prevent the virtual texture custom outputs from being generated if the platform has the feature disabled.
	if (!UseVirtualTexturing(Em.GetShaderPlatform()))
	{
		return;
	}

	// Get RVT Values
	FValueRef BaseColorValue	= Em.TryInput(&BaseColor);
	FValueRef SpecularValue		= Em.TryInput(&Specular);
	FValueRef RoughnessValue	= Em.TryInput(&Roughness);
	FValueRef NormalValue		= Em.TryInput(&Normal);
	FValueRef WorldHeightValue	= Em.TryInput(&WorldHeight);
	FValueRef OpacityValue		= Em.TryInput(&Opacity);
	FValueRef MaskValue			= Em.TryInput(&Mask);
	FValueRef DisplacementValue	= Em.TryInput(&Displacement);
	FValueRef Mask4Value		= Em.TryInput(&Mask4);

	// Compatibility mode: like legacy, a connected pin writes its attribute even with no value, which then leaves its
	// output slot unset (legacy INDEX_NONE) instead of taking the default.
	const bool bCompatibility = Em.IsCompatibilityMode();
	auto IsWritten = [bCompatibility](const FExpressionInput& Input, FValueRef Value)
	{
		return bCompatibility ? Input.IsConnected() : Value.Value != nullptr;
	};
	auto DefaultUnlessWritten = [&IsWritten](const FExpressionInput& Input, FValueRef Value, FValueRef Default)
	{
		return IsWritten(Input, Value) ? FValueRef{} : Default;
	};

	// Generate output mask (Note opacity does not have a type bit)
	uint8 AttributeMask = 0;
	if (IsWritten(BaseColor, BaseColorValue))       AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::BaseColor;
	if (IsWritten(Specular, SpecularValue))         AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::Specular;
	if (IsWritten(Roughness, RoughnessValue))       AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::Roughness;
	if (IsWritten(Normal, NormalValue))             AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::Normal;
	if (IsWritten(WorldHeight, WorldHeightValue))   AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::WorldHeight;
	if (IsWritten(Mask, MaskValue))                 AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::Mask;
	if (IsWritten(Displacement, DisplacementValue)) AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::Displacement;
	if (IsWritten(Mask4, Mask4Value))               AttributeMask |= 1 << (uint8)ERuntimeVirtualTextureAttributeType::Mask4;

	// Generate output value array to match VirtualTextureMaterial.usf GetVirtualTextureOutputX order
	FValueRef OutputValues[] =
	{
		BaseColorValue		? Em.CastToFloat(BaseColorValue, 3)		: DefaultUnlessWritten(BaseColor, BaseColorValue, Em.ConstantFloat3({0.f, 0.f, 0.f})),		// 0: BaseColor
		SpecularValue		? Em.CastToFloat(SpecularValue, 1)		: DefaultUnlessWritten(Specular, SpecularValue, Em.ConstantFloat(0.5f)),					// 1: Specular
		RoughnessValue		? Em.CastToFloat(RoughnessValue, 1)		: DefaultUnlessWritten(Roughness, RoughnessValue, Em.ConstantFloat(0.5f)),					// 2: Roughness
		NormalValue			? Em.CastToFloat(NormalValue, 3)		: DefaultUnlessWritten(Normal, NormalValue, Em.ConstantFloat3({0.f, 0.f, 1.f})),			// 3: Normal
		WorldHeightValue	? Em.CastToFloat(WorldHeightValue, 1)	: DefaultUnlessWritten(WorldHeight, WorldHeightValue, Em.ConstantFloat(0.f)),				// 4: WorldHeight
		OpacityValue		? Em.CastToFloat(OpacityValue, 1)		: DefaultUnlessWritten(Opacity, OpacityValue, Em.ConstantFloat(1.f)),						// 5: Opacity
		MaskValue			? Em.CastToFloat(MaskValue, 1)			: DefaultUnlessWritten(Mask, MaskValue, Em.ConstantFloat(1.f)),							// 6: Mask
		DisplacementValue	? Em.CastToFloat(DisplacementValue, 1)	: DefaultUnlessWritten(Displacement, DisplacementValue, Em.ConstantFloat(0.f)),				// 7: Displacement
		Mask4Value			? Em.CastToFloat(Mask4Value, 4)			: DefaultUnlessWritten(Mask4, Mask4Value, Em.ConstantFloat4(FLinearColor(0.f, 0.f, 0.f, 0.f))),	// 8: Mask4
	};

	Em.SetCustomOutputs(TEXTVIEW("VirtualTextureOutput"), OutputValues, EMaterialOutputFrequency::PerPixel);

	FMaterialCompilationOutput& CompilationOutput = FMaterialModuleData::Get(Em.GetModule()).CompilationOutput;
	CompilationOutput.bHasRuntimeVirtualTextureOutputNode |= (AttributeMask != 0);
	CompilationOutput.RuntimeVirtualTextureOutputAttributeMask |= AttributeMask;
}

void UMaterialExpressionSparseVolumeTextureObject::Build(FMaterialEmitter& Em)
{
	if (!SparseVolumeTexture)
	{
		UE_MIR_ERROR(Em, TEXT("No SparseVolumeTexture specified."));
	}
	// Non-parameter texture reference: emit a nameless uniform (NAME_None) so material instance overrides don't bind to it.
	Em.Output(0, Em.TextureUniform(NAME_None, SparseVolumeTexture.Get(), SAMPLERTYPE_LinearColor));
}

void UMaterialExpressionSparseVolumeTextureObjectParameter::Build(FMaterialEmitter& Em)
{
	FMaterialParameterMetadata Metadata;
	UE_MIR_CHECK(Em, GetMaterialExpressionParameterMetadata(Em, this, Metadata));

	if (!Metadata.Value.SparseVolumeTexture)
	{
		UE_MIR_ERROR(Em, TEXT("No SparseVolumeTexture specified."));
	}
	Em.Output(0, Em.Parameter(GetParameterName(), Metadata));
}

static void BuildSparseVolumeTextureSampleExpression(FMaterialEmitter& Em, UMaterialExpressionSparseVolumeTextureSample* Expr, FValueRef SVTValue)
{
	FValueRef UVW = Em.InputDefault(&Expr->Coordinates, [&Em] { return Em.ObjectLocalBoundsUVW(); });

	FValueRef MipValueRef;
	if (Expr->MipValueMode == TMVM_MipLevel || Expr->MipValueMode == TMVM_MipBias)
	{
		MipValueRef = Em.InputDefaultInt(&Expr->MipValue, Expr->ConstMipValue);
		// Legacy translator coerces the MipValue input to MCT_Float1 so do the same in compatibility mode.
		MipValueRef = Em.IsCompatibilityMode() ? Em.CastToScalar(MipValueRef) : Em.CheckIsScalar(MipValueRef);
	}

	// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
	if (!UVW || ((Expr->MipValueMode == TMVM_MipLevel || Expr->MipValueMode == TMVM_MipBias) && !MipValueRef))
	{
		return;
	}

	// For Derivative mode the explicit DDX/DDY inputs are evaluated once and shared across both attribute channels.
	FValueRef ExplicitDdx;
	FValueRef ExplicitDdy;
	if (Expr->MipValueMode == TMVM_Derivative)
	{
		// Match column count to UVW then demote any LWC to float.
		ExplicitDdx = Em.CastToFloatKind(Em.Cast(Em.Input(&Expr->CoordinatesDX), UVW->Type));
		ExplicitDdy = Em.CastToFloatKind(Em.Cast(Em.Input(&Expr->CoordinatesDY), UVW->Type));
		if (!ExplicitDdx || !ExplicitDdy)
		{
			return;
		}
	}

	const FMaterialEmitter::FTextureSampleMip Mip
	{
		.Mode = Expr->MipValueMode,
		.Value = MipValueRef,
		.Ddx = ExplicitDdx,
		.Ddy = ExplicitDdy,
	};

	static constexpr int32 NumSVTAttributeSets = 2;
	for (int32 Channel = 0; Channel < NumSVTAttributeSets; ++Channel)
	{
		Em.Output(Channel, MaterialTranslation::EmitSparseVolumeTextureSample(Em, SVTValue, UVW, Mip, Channel, Expr->SamplerSource));
	}
}

void UMaterialExpressionSparseVolumeTextureSample::Build(FMaterialEmitter& Em)
{
	FValueRef SVTValue = Em.TryInput(&TextureObject);
	if (!SVTValue)
	{
		// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
		if (Em.IsValueMissing(&TextureObject, SVTValue))
		{
			return;
		}

		if (!SparseVolumeTexture)
		{
			UE_MIR_ERROR(Em, TEXT("No SparseVolumeTexture specified."));
		}
		// Non-parameter texture reference: emit a nameless uniform (NAME_None) so material instance overrides don't bind to it.
		SVTValue = Em.TextureUniform(NAME_None, SparseVolumeTexture.Get(), SAMPLERTYPE_LinearColor);
	}

	UE_MIR_CHECK(Em, SVTValue);
	BuildSparseVolumeTextureSampleExpression(Em, this, SVTValue);
}

void UMaterialExpressionSparseVolumeTextureSampleParameter::Build(FMaterialEmitter& Em)
{
	FValueRef SVTValue = Em.TryInput(&TextureObject);
	if (!SVTValue)
	{
		// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
		if (Em.IsValueMissing(&TextureObject, SVTValue))
		{
			return;
		}

		if (!SparseVolumeTexture)
		{
			UE_MIR_ERROR(Em, TEXT("No SparseVolumeTexture specified."));
		}

		SVTValue = BuildParameterValue(Em, this);
	}

	UE_MIR_CHECK(Em, SVTValue);
	BuildSparseVolumeTextureSampleExpression(Em, this, SVTValue);
}

// Unpacks the runtime argument array into a compile-time Em.Extern call. Em.Extern bakes its argument count into the
// extern type (TConcreteExtern<Def, N>), but the material cache make helper takes a data-driven count.
template <typename TDefinition, uint32... Indices>
static FValueRef EmitMaterialCacheExternWithArgs(FMaterialEmitter& Em, TDefinition const& Definition, TConstArrayView<FValueRef> Args, TIntegerSequence<uint32, Indices...>)
{
	return Em.Extern<TDefinition>(Definition, Args[Indices]...);
}

// Dispatches on the runtime argument count, calling Em.Extern with that exact (compile-time) arity, up to MaxArgs.
// Returns an invalid ref when Args.Num() is 0 or exceeds MaxArgs so the caller can report a translation error.
template <typename TDefinition, uint32 MaxArgs>
static FValueRef EmitMaterialCacheCountedExtern(FMaterialEmitter& Em, TDefinition const& Definition, TConstArrayView<FValueRef> Args)
{
	if constexpr (MaxArgs == 0)
	{
		return FValueRef{};
	}
	else
	{
		if (Args.Num() == (int32)MaxArgs)
		{
			return EmitMaterialCacheExternWithArgs<TDefinition>(Em, Definition, Args, TMakeIntegerSequence<uint32, MaxArgs>{});
		}
		return EmitMaterialCacheCountedExtern<TDefinition, MaxArgs - 1>(Em, Definition, Args);
	}
}

// Upper bound on the number of flat-packed attributes in one tag.
static constexpr uint32 MaxMaterialCacheMakeArgs = 16;

void UMaterialExpressionMaterialCacheFieldParameter::Build(FMaterialEmitter& Em)
{
	Em.Output(0, BuildParameterValue(Em, this));
}

void UMaterialExpressionMaterialCache::Build(FMaterialEmitter& Em)
{
	auto RetainWriteError = [this, &Em](FValueRef Value) -> FValueRef
	{
		return IsSample() ? Value : MaterialTranslation::RetainMaterialCacheError(Em, Value);
	};

	// Constructs the opaque per-tag ABuffer from all flat-packed attribute values, in declaration-flattened order.
	// Lowers to the per-tag helper MakeMaterialCacheABuffer_<N>() generated by the virtual texture module.
	struct FMakeABufferExtern
	{
		MIR::FType Type;
		int32 StackIndex;

		MIR::FExternInfo GetInfo() const
		{
			return {
				.Name  = TEXTVIEW("MaterialCacheMakeABuffer"),
				.Type  = Type,
				.Flags = MIR::EExternFlags::ZeroDifferentials | MIR::EExternFlags::Pure,
				.GraphProperties = MIR::EGraphProperties::DisabledInLayers,
			};
		}

		void ToHLSL(MIR::FExternPrinterHLSL& Printer) const
		{
			using namespace MIR::PrintTokens;
			Printer << TEXTVIEW("MakeMaterialCacheABuffer_") << StackIndex << BeginArgs;
			for (int32 i = 0; i < Printer.Arguments.Num(); ++i)
			{
				Printer << ListSeparator << Printer.Arg(i);
			}
			Printer << EndArgs;
		}

		void EmitDebugInfo(FString& Out) const
		{
			Out.Appendf(TEXT("StackIndex=%d"), StackIndex);
		}

		void CopyTo(FMakeABufferExtern& Other) const
		{
			Other.Type = Type;
			Other.StackIndex = StackIndex;
		}
	};

	// The write fails like the samples of the tag.
	if (const FString LayoutError = MaterialTranslation::GetMaterialCacheTagLayoutError(TagLayout); !LayoutError.IsEmpty())
	{
		UE_MIR_CHECK(Em, RetainWriteError(Em.Error(LayoutError)));
	}

	if (Attributes.Num() != TagAttributes.Num())
	{
		UE_MIR_CHECK(Em, RetainWriteError(Em.Error(TEXT("Material Cache node is out of date with its Tag asset. Reapply the Tag to rebuild its pins."))));
	}

	// Register the tag stack up front: both the ABuffer FType spelling (FMaterialCacheABuffer_<N>) and the make/unpack
	// externs need the stack index while emitting. Idempotent across a tag's write and per-layer sample uniforms.
	const int32 StackIndex = MaterialTranslation::RegisterMaterialCacheTagStack(Em, TagLayout);

	// The node's pins follow the tag's declaration order, while the generated ABuffer fields and the parameters of
	// MakeMaterialCacheABuffer_<N> run in packed layer-major order. Flatten the layout once so both paths can resolve a
	// pin to its packed slot by name, the attribute's identity within a tag: a tag may declare the same type more than
	// once, and matching on the type alone would point every such pin at the first slot.
	TArray<FMaterialCacheAttributeDecl, TInlineAllocator<MaxMaterialCacheMakeArgs>> PackedAttributes;
	for (FMaterialCacheLayer const& Layer : TagLayout.Layers)
	{
		PackedAttributes.Append(Layer.Attributes);
	}

	auto FindPackedIndex = [&PackedAttributes](FName Name)
	{
		return PackedAttributes.IndexOfByPredicate([Name](const FMaterialCacheAttributeDecl& Declaration)
		{
			return Declaration.Name == Name;
		});
	};

	// Read the sample-path inputs up front, before the write path records anything into the module sidecar. TryInput can
	// defer this Build() (leaving the emitter pending, which UE_MIR_CHECK returns on) so the expression is rebuilt once
	// the input resolves, which means every deferral point must precede the non-idempotent output record below --
	// otherwise the re-entry would see its own slot already filled and report a spurious duplicate-writer error.
	// Null means unconnected, which is the legitimate default-substitution case handled after each check. A write
	// node shows no source pin, so it always reads back its own primitive.
	const bool bPositionSample = IsSample() && SampleMode == EMaterialCacheSampleMode::Position;

	MaterialTranslation::FMaterialCacheSampleParams Params
	{
		.TagLayout = &TagLayout,
		.Attributes = TagAttributes,
		.bPosition = bPositionSample,
		.bAnalyticField = bAnalyticField,
		.SurfaceDistanceFallback = SurfaceDistanceFallback,
		.bGeometricNormal = HasGeometricNormalOutput(),
	};

	if (bPositionSample)
	{
		Params.Coordinates = Em.TryInput(&Position);
		UE_MIR_CHECK(Em, Params.Coordinates);
	}

	// Source of the sampled cache: a field header or tag offset, an explicit primitive, or the shaded primitive's own
	if (IsSample())
	{
		switch (SampleSource)
		{
			case EMaterialCacheSampleSource::Field:
			{
				switch (BindMode)
				{
					case EMaterialCacheFieldBindMode::Parameter:
					{
						Params.Source = Em.TryInput(&Field);
						UE_MIR_CHECK(Em, Params.Source);

						if (!Params.Source)
						{
							UE_MIR_ERROR(Em, TEXT("Sample source is Field, but no field is connected"));
						}

						if (!MaterialTranslation::IsMaterialCacheFieldType(Params.Source->Type) && !Params.Source->Type.IsScalar())
						{
							UE_MIR_ERROR(Em, TEXT("Field input must be a Material Cache Field or a tag offset"));
						}
						break;
					}
					case EMaterialCacheFieldBindMode::Global:
					{
						if (!bPositionSample)
						{
							UE_MIR_ERROR(Em, TEXT("Bind mode is Global, which resolves a field from a position, but the sample mode is not Position"));
						}

						Params.bGlobalField = true;
						break;
					}
					default:
					{
						break;
					}
				}
				break;
			}
			case EMaterialCacheSampleSource::Primitive:
			{
				Params.Primitive = Em.TryInput(&PrimitiveId);
				UE_MIR_CHECK(Em, Params.Primitive);

				if (Params.Primitive)
				{
					Params.Primitive = Em.CastToInt(Params.Primitive, 1);
				}
				break;
			}
			case EMaterialCacheSampleSource::TagOffset:
			{
				Params.Source = Em.TryInput(&TagOffset);
				UE_MIR_CHECK(Em, Params.Source);

				if (!Params.Source)
				{
					UE_MIR_ERROR(Em, TEXT("Sample source is Tag Offset, but no offset is connected"));
				}

				Params.Source = Em.CastToInt(Params.Source, 1);
				break;
			}
			default:
			{
				break;
			}
		}
	}

	if (!bPositionSample)
	{
		Params.Coordinates = Em.InputDefault(&UV, [&Em] { return Em.TexCoord(0); });
		UE_MIR_CHECK(Em, RetainWriteError(Params.Coordinates));
	}

	// The mip pins are subject to the same deferral constraint, so they are read here too. A write node has no mip
	// pins and reads back its own cache at the hardware computed level.
	Params.Mip.Mode = IsSample() ? MipValueMode.GetValue() : TMVM_None;
	switch (Params.Mip.Mode)
	{
		case TMVM_MipLevel:
		case TMVM_MipBias:
		{
			Params.Mip.Value = Em.InputDefaultInt(&MipValue, ConstMipValue);
			UE_MIR_CHECK(Em, Params.Mip.Value);

			// Legacy translator coerces the MipValue input to MCT_Float1 so do the same in compatibility mode.
			Params.Mip.Value = Em.IsCompatibilityMode() ? Em.CastToScalar(Params.Mip.Value) : Em.CheckIsScalar(Params.Mip.Value);
			UE_MIR_CHECK(Em, Params.Mip.Value);
			break;
		}
		case TMVM_Derivative:
		{
			// Compatibility mode: a connected UV with no value leaves the samples without a value, see below.
			if (!Params.Coordinates && !bPositionSample)
			{
				break;
			}

			Params.Mip.Ddx = Em.Input(&CoordinatesDX);
			Params.Mip.Ddy = Em.Input(&CoordinatesDY);
			UE_MIR_CHECK(Em, Params.Mip.Ddx, Params.Mip.Ddy);
			break;
		}
		default:
		{
			break;
		}
	}

	// Write path: non-sample nodes emit the packed ABuffer as a deferred custom output. Aggregation into the single
	// "MaterialCache" custom-output group happens during VT finalization so multiple tags share it.
	if (!IsSample())
	{
		const int32 FlatCount = PackedAttributes.Num();
		if (FlatCount == 0 || FlatCount > (int32)MaxMaterialCacheMakeArgs)
		{
			UE_MIR_CHECK(Em, RetainWriteError(Em.Errorf(TEXT("Material cache tag packs %d attributes, which is outside the supported range of 1 to %d."), FlatCount, (int32)MaxMaterialCacheMakeArgs)));
		}

		// One value per packed slot, claimed in pin order.
		TArray<FValueRef> Args;
		Args.SetNum(FlatCount);

		for (int32 i = 0; i < Attributes.Num(); ++i)
		{
			FMaterialExpressionMaterialCacheAttribute const& Attribute = Attributes[i];
			const FMaterialCacheAttributeDecl& Declaration = TagAttributes[i];
			const EMaterialCacheAttribute AttributeKind = Declaration.Attribute;

			// Names are unique within a tag, so each pin lands on a slot of its own and a tag that packs the same type
			// more than once cannot overwrite one slot and leave a hole. A hole would collapse the make-ABuffer extern
			// to an invalid value and drop the write silently.
			const int32 PackedIndex = FindPackedIndex(Declaration.Name);
			if (PackedIndex == INDEX_NONE)
			{
				UE_MIR_CHECK(Em, RetainWriteError(Em.Errorf(TEXT("Material cache attribute '%s' has no slot in the tag layout."), *GetMaterialCacheAttributeDisplayName(Declaration))));
			}

			const int32 NumComponents = GetMaterialCacheAttributeComponentCount(AttributeKind, /* bIsStore */ false);

			// The cache render derives it from the sample, see ResolveMaterialCacheDerivedAttributes. The pin is hidden, so
			// the slot is only filled to keep the make extern whole.
			if (IsMaterialCacheAttributeDerived(AttributeKind))
			{
				Args[PackedIndex] = Em.ConstantFloat(0.f);
				continue;
			}

			FValueRef Value = Em.TryInput(&Attribute.Input);
			UE_MIR_CHECK(Em, RetainWriteError(Value));

			if (Value)
			{
				// Match legacy ForceCast to the attribute's value type. All cache attributes are float scalars/vectors.
				Value = Em.CastToFloat(Value, NumComponents);
			}
			else if (Em.IsValueMissing(&Attribute.Input, Value))
			{
				// Like legacy, a connected attribute with no value fails the write rather than taking the default.
				UE_MIR_CHECK(Em, RetainWriteError(Em.Errorf(TEXT("Failed to compile attribute '%s'"), *Attribute.Decoration)));
			}
			else
			{
				// Unbound inputs are supported, albeit a waste. Defaults match DefaultMaterialCacheABuffer_<N> so the
				// written value equals legacy's DefaultMaterialCacheAttribute result.
				UE_LOGF(LogMaterial, Warning, "Material Cache expression with unbound inputs in '%ls', consider a minimal tag.", Material ? *Material->GetName() : TEXT("Unknown"));

				if (AttributeKind == EMaterialCacheAttribute::Normal)
				{
					Value = Em.ConstantFloat3({ 0.f, 0.f, 1.f });
				}
				else if (NumComponents == 3)
				{
					Value = Em.ConstantFloat3({ 0.f, 0.f, 0.f });
				}
				else
				{
					Value = Em.ConstantFloat(0.f);
				}
			}

			Args[PackedIndex] = Value;
		}

		// Every packed slot must be filled. A hole reaches the extern as a null argument, which it reports the same way
		// as a genuine emit failure, so diagnose it here where the offending slot is still known.
		for (int32 Slot = 0; Slot < FlatCount; ++Slot)
		{
			if (!Args[Slot])
			{
				UE_MIR_CHECK(Em, RetainWriteError(Em.Errorf(TEXT("Material cache tag layout slot %d ('%s') has no matching pin on this node."), Slot, *GetMaterialCacheAttributeDisplayName(PackedAttributes[Slot]))));
			}
		}

		const MIR::FType ABufferType = MaterialTranslation::GetMaterialCacheABufferType(Em, StackIndex);
		FValueRef ABuffer = EmitMaterialCacheCountedExtern<FMakeABufferExtern, MaxMaterialCacheMakeArgs>(Em, { ABufferType, StackIndex }, Args);
		UE_MIR_CHECK(Em, RetainWriteError(ABuffer));

		if (!ABuffer)
		{
			UE_MIR_CHECK(Em, RetainWriteError(Em.Error(TEXT("Failed to construct the material cache ABuffer for this tag."))));
		}

		UE_MIR_CHECK(Em, MaterialTranslation::RecordMaterialCacheOutput(Em, StackIndex, ABuffer, Tag ? *Tag->GetName() : TEXT("Unknown")));
	}

	// Compatibility mode: like legacy, a connected UV, mip or derivative input with no value gives the samples no value.
	const bool bUVMissing = !bPositionSample && !Params.Coordinates;
	const bool bMipValueMissing = (Params.Mip.Mode == TMVM_MipLevel || Params.Mip.Mode == TMVM_MipBias) && !Params.Mip.Value;
	const bool bDerivativeMissing = Params.Mip.Mode == TMVM_Derivative && (!Params.Mip.Ddx || !Params.Mip.Ddy);
	if (bUVMissing || bMipValueMissing || bDerivativeMissing)
	{
		return;
	}

	// Sample path, also for write nodes so their outputs can be read: an output per tag attribute, then the geometric
	// normal. MIR builds every custom output as a root, so an unconnected sample node registers one benign extra tag
	// stack, which legacy skips. Source, UV and mip were resolved above, before the write path's sidecar side effect.
	const FValueRef Sample = MaterialTranslation::EmitMaterialCacheSample(Em, Params);
	const int32 NumOutputs = Params.Attributes.Num() + (Params.bGeometricNormal ? 1 : 0);
	for (int32 OutputIndex = 0; OutputIndex < NumOutputs; ++OutputIndex)
	{
		Em.Output(OutputIndex, Em.Subscript(Sample, OutputIndex));
	}
}

void UMaterialExpressionRecordTextureStreamingInfo::Build(FMaterialEmitter& Em)
{
	FValueRef TextureValue = Em.Input(&TextureObject);

	// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
	if (!TextureValue)
	{
		return;
	}

	if (!MaterialTranslation::IsVirtualTextureType(TextureValue->Type))
	{
		TextureValue = Em.CheckIsTexture(TextureValue);
	}
	const FValueRef CoordinatesValue = Em.CastToFloat(Em.Input(&Coordinates), 2);

	// Compatibility mode: like legacy, connected coordinates with no value only skip the markup.
	if (!CoordinatesValue)
	{
		Em.Output(0, TextureValue);
		return;
	}

	const FValueRef StoreScaleValue = Em.TextureStreamingCoordinates(TextureValue, CoordinatesValue);

	// Emit a side-effect node to forward the texture object while keeping StoreScaleValue live.
	Em.Output(0, Em.SideEffect(TextureValue, StoreScaleValue));
}

void UMaterialExpressionTime::Build(FMaterialEmitter& Em)
{
	// When pausing the game is ignored for this time expression, use real-time instead of game-time.
	if (!bOverride_Period)
	{
		// Note the time externs are emitted with EPrecisionFlags::Unbounded set (see EmitGameTime/EmitRealTime), which
		// keeps any downstream subexpression that depends on them at full precision until a bounded-output op is reached.
		Em.Output(0, bIgnorePause ? Em.RealTime() : Em.GameTime());
	}
	else if (Period == 0.0f)
	{
		Em.Output(0, Em.ConstantFloat(0.0f));
	}
	else
	{
		// Originally a forced full float precision fmod was emitted as HLSL here, with the output implicitly demoted to
		// MaterialFloat (half when half precision is enabled).  The "Unbounded" flag now makes this sort of demotion
		// happen everywhere in the graph automatically, so we can use a standard Fmod.
		FValueRef TimeValue = bIgnorePause ? Em.RealTime() : Em.GameTime();
		FValueRef PeriodValue = Em.ConstantFloat(Period);
		Em.Output(0, Em.Fmod(TimeValue, PeriodValue));
	}
}

static void BuildTransformVector(
	FMaterialEmitter& Em, const FExpressionInput* Input, EMaterialCommonBasis TransformSourceBasis, EMaterialCommonBasis TransformDestBasis,
	bool bIsPositionTransform, MIR::FValueRef PeriodicWorldTileSizeValue, MIR::FValueRef FirstPersonInterpolationAlphaValue)
{
	FValueRef InputValue = Em.CheckIsPrimitive(Em.Input(Input));
	UE_MIR_CHECK(Em, InputValue);

	// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
	if (!InputValue)
	{
		return;
	}

	Em.Output(0, MaterialTranslation::EmitTransformVector(Em, InputValue, TransformSourceBasis, TransformDestBasis, bIsPositionTransform, PeriodicWorldTileSizeValue, FirstPersonInterpolationAlphaValue));
}

void UMaterialExpressionTransform::Build(FMaterialEmitter& Em)
{
	const EMaterialCommonBasis TransformSourceBasis = UE::MaterialTranslatorUtils::GetMaterialCommonBasis(TransformSourceType);
	const EMaterialCommonBasis TransformDestBasis = UE::MaterialTranslatorUtils::GetMaterialCommonBasis(TransformType);

	constexpr bool bIsPositionTransform = false;
	BuildTransformVector(Em, &Input, TransformSourceBasis, TransformDestBasis, bIsPositionTransform, {}, {});
}

void UMaterialExpressionTransformPosition::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef PeriodicWorldTileSizeValue, FirstPersonInterpolationAlphaValue;
	if (TransformSourceType == TRANSFORMPOSSOURCE_PeriodicWorld || TransformType == TRANSFORMPOSSOURCE_PeriodicWorld)
	{
		PeriodicWorldTileSizeValue = Em.InputDefaultFloat(&PeriodicWorldTileSize, ConstPeriodicWorldTileSize);
	}
	if (TransformSourceType == TRANSFORMPOSSOURCE_FirstPersonTranslatedWorld || TransformType == TRANSFORMPOSSOURCE_FirstPersonTranslatedWorld)
	{
		FirstPersonInterpolationAlphaValue = Em.InputDefaultFloat(&FirstPersonInterpolationAlpha, ConstFirstPersonInterpolationAlpha);
	}

	const EMaterialCommonBasis TransformSourceBasis = UE::MaterialTranslatorUtils::GetMaterialCommonBasis(TransformSourceType);
	const EMaterialCommonBasis TransformDestBasis = UE::MaterialTranslatorUtils::GetMaterialCommonBasis(TransformType);

	constexpr bool bIsPositionTransform = true;
	BuildTransformVector(Em, &Input, TransformSourceBasis, TransformDestBasis, bIsPositionTransform, PeriodicWorldTileSizeValue, FirstPersonInterpolationAlphaValue);
}

void FMaterialExpressionRerouteTranslation::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.TryInput(&GetOwner().Input));
}

void FMaterialExpressionNamedRerouteDeclarationTranslation::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.TryInput(&GetOwner().Input));
}

void FMaterialExpressionNamedRerouteUsageTranslation::Build(FMaterialEmitter& Em)
{
	const UMaterialExpressionNamedRerouteUsage& Usage = GetOwner();
	if (!Usage.IsDeclarationValid())
	{
		// Legacy silently treats a broken named reroute usage as a disconnected input.
		// Mirror that here and emit nothing so that downstream Inputs fall back to their pin defaults.
		if (Em.IsCompatibilityMode())
		{
			return;
		}
		UE_MIR_ERROR(Em, TEXT("Named reroute expression does not have a valid declaration."));
	}

	MIR::FValueRef Value = Em.TryInput(&Usage.Declaration->Input);

	// Named reroute can have precision defined on either the Declaration or the Usage.  If set on both,
	// the Usage takes precedence.  The "Output" call below will handle precision on the Usage if present,
	// so we only need to consider precision on the Declaration (when Usage precision isn't set).
	if (Value.IsValid() && !Value->HasFlags(MIR::EValueFlags::Uniform) && (Usage.Precision == EMaterialExpressionPrecision::Default) && (Usage.Declaration->Precision != EMaterialExpressionPrecision::Default))
	{
		const MIR::EPrecisionFlags PrecisionMarkup =
			Usage.Declaration->Precision == EMaterialExpressionPrecision::Full ? MIR::EPrecisionFlags::FullRequested : MIR::EPrecisionFlags::HalfRequested;

		Value = Em.PrecisionCast(Value, PrecisionMarkup);
	}

	Em.Output(0, Value);
}

void UMaterialExpressionClamp::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.Input(&Input);
	FValueRef MinValue = Em.InputDefaultFloat(&Min, MinDefault);
	FValueRef MaxValue = Em.InputDefaultFloat(&Max, MaxDefault);

	FValueRef OutputValue = nullptr;
	if (ClampMode == CMODE_Clamp)
	{
		OutputValue = Em.Clamp(InputValue, MinValue, MaxValue);
	}
	else if (ClampMode == CMODE_ClampMin)
	{
		OutputValue = Em.Max(InputValue, MinValue);
	}
	else if (ClampMode == CMODE_ClampMax)
	{
		OutputValue = Em.Min(InputValue, MaxValue);
	}

	Em.Output(0, OutputValue);
}

void UMaterialExpressionClip::Build(FMaterialEmitter& Em)
{
	// Not Inline: the discard must run once, where it is emitted, not at every use of Value.
	struct FClipExtern
	{
		int32 NumComponents;

		MIR::FExternInfo GetInfo() const
		{
			return {
				.Name  = TEXTVIEW("Clip"),
				.Type  = MIR::FType::MakeFloatVector(NumComponents),
				.Flags = MIR::EExternFlags::PassthroughDifferentials,
			};
		}

		void Analyze(MIR::FExternAnalysisContext& Context)
		{
			FMaterialModuleData& ModuleData = FMaterialModuleData::Get(*Context.Module);
			// Opaque surfaces render depth and shadows without the material's pixel shader, so the discard would not apply there.
			if (ModuleData.MaterialDomain == MD_Surface && IsOpaqueBlendMode(ModuleData.BlendMode))
			{
				Context.Error(TEXT("Clip cannot be used in Opaque surface materials; use the Masked or a translucent blend mode."));
			}

			ModuleData.CompilationOutput.bUsesCustomHLSLPixelDiscard = true;
		}

		void AnalyzeInStage(MIR::FExternAnalysisContext& Context, MIR::EStage Stage)
		{
			// Matches FHLSLMaterialTranslator::Clip; MaterialClip is a pass-through outside PIXELSHADER.
			Context.CheckStage(Stage, MIR::EStageMask::PixelAndCompute, TEXT("MaterialExpressionClip"));
		}

		void ToHLSL(MIR::FExternPrinterHLSL& Printer) const
		{
			Printer << TEXTVIEW("MaterialClip($0, $1)");
		}
	};

	FValueRef ValueValue = Em.CheckIsScalarOrVector(Em.CastToFloatKind(Em.Input(&Value)));
	UE_MIR_CHECK(Em, ValueValue);

	// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
	if (!ValueValue)
	{
		return;
	}

	const int32 NumComponents = ValueValue->Type.AsPrimitive()->NumComponents();
	FValueRef ThresholdValue = Em.CastToFloat(Em.InputDefaultFloat(&Threshold, ConstThreshold), NumComponents);
	UE_MIR_CHECK(Em, ThresholdValue);

	Em.Output(0, Em.Extern<FClipExtern>({ NumComponents }, ValueValue, ThresholdValue));
}

void BuildTernaryArithmeticOperator(FMaterialEmitter& Em, MIR::EOperator Op, FExpressionInput* A, float ConstA, FExpressionInput* B, float ConstB, FExpressionInput* C, float ConstC)
{
	FValueRef ValueA = Em.InputDefaultFloat(A, ConstA);
	FValueRef ValueB = Em.InputDefaultFloat(B, ConstB);
	FValueRef ValueC = Em.InputDefaultFloat(C, ConstC);
	Em.Output(0, Em.Operator(Op, ValueA, ValueB, ValueC));
}

void UMaterialExpressionColorRamp::Build(FMaterialEmitter& Em)
{	
	// Check that the ColorCurve is set
	if (!ColorCurve)
	{
		UE_MIR_ERROR(Em, TEXT("Missing ColorCurve"));
	}

	FValueRef InputValue = Em.CastToFloat(Em.InputDefaultFloat(&Input, ConstInput), 1);

	// If the input is constant, evaluate at compile time.
	if (const MIR::FConstant* Constant = MIR::As<MIR::FConstant>(InputValue))
	{
		FLinearColor ColorValue = ColorCurve->GetLinearColorValue(Constant->Float);
		Em.Output(0, Em.ConstantFloat4(ColorValue));
		return;
	}

	// Helper lambda to evaluate a curve
	auto EvaluateCurve = [&Em, InputValue](const FRichCurve& Curve) -> FValueRef
		{
			const int32 NumKeys = Curve.Keys.Num();

			switch (NumKeys)
			{
				case 0:
					return Em.ConstantFloat(0.0f);

				case 1:
					return Em.ConstantFloat(Curve.Keys[0].Value);

				case 2:
				{
					float StartTime = Curve.Keys[0].Time;
					float EndTime = Curve.Keys[1].Time;
					float StartValue = Curve.Keys[0].Value;
					float EndValue = Curve.Keys[1].Value;

					FValueRef TimeDelta = Em.ConstantFloat(EndTime - StartTime);
					FValueRef TimeDiff = Em.Subtract(InputValue, Em.ConstantFloat(StartTime));
					FValueRef Fraction = Em.Divide(TimeDiff, TimeDelta);

					return Em.Lerp(Em.ConstantFloat(StartValue), Em.ConstantFloat(EndValue), Fraction);
				}
			}

			FValueRef InValueVec = Em.Vector4(InputValue, InputValue, InputValue, InputValue);

			FValueRef Result = Em.ConstantFloat(Curve.Keys[0].Value);
			int32 i = 0;

			// Use vector operations for segments of 4
			for (; i < NumKeys - 4; i += 4)
			{
				FVector4f StartTimeVector(
					Curve.Keys[i].Time,
					Curve.Keys[i + 1].Time,
					Curve.Keys[i + 2].Time,
					Curve.Keys[i + 3].Time
				);
				FValueRef StartTimeVec = Em.ConstantFloat4(StartTimeVector);

				FVector4f EndTimeVector(
					Curve.Keys[i + 1].Time,
					Curve.Keys[i + 2].Time,
					Curve.Keys[i + 3].Time,
					Curve.Keys[i + 4].Time
				);
				FValueRef EndTimeVec = Em.ConstantFloat4(EndTimeVector);

				FVector4f StartValueVector(
					Curve.Keys[i].Value,
					Curve.Keys[i + 1].Value,
					Curve.Keys[i + 2].Value,
					Curve.Keys[i + 3].Value
				);
				FValueRef StartValueVec = Em.ConstantFloat4(StartValueVector);

				FVector4f EndValueVector(
					Curve.Keys[i + 1].Value,
					Curve.Keys[i + 2].Value,
					Curve.Keys[i + 3].Value,
					Curve.Keys[i + 4].Value
				);
				FValueRef EndValueVec = Em.ConstantFloat4(EndValueVector);

				FValueRef TimeDeltaVec = Em.Subtract(EndTimeVec, StartTimeVec);
				FValueRef ValueDeltaVec = Em.Subtract(EndValueVec, StartValueVec);

				FValueRef TimeDiffVec = Em.Subtract(InValueVec, StartTimeVec);
				FValueRef FractionVec = Em.Divide(TimeDiffVec, TimeDeltaVec);
				FValueRef SatFractionVec = Em.Saturate(FractionVec);
				FValueRef ContributionVec = Em.Multiply(ValueDeltaVec, SatFractionVec);

				FVector4f Ones(1.0f, 1.0f, 1.0f, 1.0f);
				FValueRef OnesVec = Em.ConstantFloat4(Ones);
				FValueRef ContributionSum = Em.Dot(ContributionVec, OnesVec);

				Result = Em.Add(Result, ContributionSum);
			}
			
			// Use scalar operations for the remaining keys
			for (; i < NumKeys - 1; i++)
			{
				float StartTime = Curve.Keys[i].Time;
				float EndTime = Curve.Keys[i + 1].Time;
				float StartValue = Curve.Keys[i].Value;
				float EndValue = Curve.Keys[i + 1].Value;

				FValueRef TimeDelta = Em.ConstantFloat(EndTime - StartTime);
				FValueRef ValueDelta = Em.ConstantFloat(EndValue - StartValue);
				FValueRef TimeDiff = Em.Subtract(InputValue, Em.ConstantFloat(StartTime));
				FValueRef Fraction = Em.Divide(TimeDiff, TimeDelta);
				FValueRef SatFraction = Em.Saturate(Fraction);
				FValueRef Contribution = Em.Multiply(ValueDelta, SatFraction);
				Result = Em.Add(Result, Contribution);
			}
			return Result;
		};

	FValueRef Red = EvaluateCurve(ColorCurve->FloatCurves[0]);
	FValueRef Green = EvaluateCurve(ColorCurve->FloatCurves[1]);
	FValueRef Blue = EvaluateCurve(ColorCurve->FloatCurves[2]);
	FValueRef Alpha = EvaluateCurve(ColorCurve->FloatCurves[3]);

	FValueRef FinalVector = Em.Vector4(Red, Green, Blue, Alpha);
	Em.Output(0, FinalVector);
}

void UMaterialExpressionInverseLinearInterpolate::Build(FMaterialEmitter& Em)
{
	FValueRef ValueA = Em.InputDefaultFloat(&A, ConstA);
	FValueRef ValueB = Em.InputDefaultFloat(&B, ConstB);
	FValueRef ValueC = Em.InputDefaultFloat(&Value, ConstValue);
	FValueRef Result = Em.Divide(Em.CastToFloatKind(Em.Subtract(ValueC, ValueA)), Em.CastToFloatKind(Em.Subtract(ValueB, ValueA)));
	if (bClampResult)
	{
		Result = Em.Saturate(Result);
	}
	Em.Output(0, Result);
}

void UMaterialExpressionLinearInterpolate::Build(FMaterialEmitter& Em)
{
	BuildTernaryArithmeticOperator(Em, MIR::TO_Lerp, &A, ConstA, &B, ConstB, &Alpha, ConstAlpha);
}

void UMaterialExpressionSmoothStep::Build(FMaterialEmitter& Em)
{
	BuildTernaryArithmeticOperator(Em, MIR::TO_Smoothstep, &Min, ConstMin, &Max, ConstMax, &Value, ConstValue);
}

void UMaterialExpressionConvert::Build(FMaterialEmitter& Em)
{
	TArray<FValueRef, TInlineAllocator<8>> InputValues;
	InputValues.Init(nullptr, ConvertInputs.Num());

	for (int32 OutputIndex = 0; OutputIndex < ConvertOutputs.Num(); ++OutputIndex)
	{
		const FMaterialExpressionConvertOutput& ConvertOutput = ConvertOutputs[OutputIndex];
		FValueRef OutComponents[4] = { nullptr, nullptr, nullptr, nullptr };

		for (const FMaterialExpressionConvertMapping& Mapping : ConvertMappings)
		{
			// We only care about mappings relevant to this output
			if (Mapping.OutputIndex != OutputIndex)
			{
				continue;
			}

			const int32 OutputComponentIndex = Mapping.OutputComponentIndex;
			if (!IsValidComponentIndex(OutputComponentIndex, ConvertOutput.Type))
			{
				UE_MIR_ERROR(Em, TEXT("Convert mapping's output component `%d` is invalid."), OutputComponentIndex);
			}

			const int32 InputIndex = Mapping.InputIndex;
			if (!ConvertInputs.IsValidIndex(InputIndex))
			{
				UE_MIR_ERROR(Em, TEXT("Convert mapping's input `%d` is invalid."), InputIndex);
			}

			FMaterialExpressionConvertInput& ConvertInput = ConvertInputs[InputIndex];
			const int32 InputComponentIndex = Mapping.InputComponentIndex;
			if (!IsValidComponentIndex(InputComponentIndex, ConvertInput.Type))
			{
				UE_MIR_ERROR(Em, TEXT("Convert mapping's input component `%d` is invalid."), InputComponentIndex);
			}

			// If not already emitted, read the input value, cast it to the specified input
			// type and cache it into an array, as each input could be used multiple times
			// by output values.
			if (!InputValues[InputIndex])
			{
				// Read the input's value (or read float zero if disconnected).
				InputValues[InputIndex] = Em.InputDefaultFloat4(&ConvertInput.ExpressionInput, ConvertInput.DefaultValue);

				// Compatibility mode: like legacy, a connected input with no value leaves the component at its output default.
				if (!InputValues[InputIndex])
				{
					continue;
				}

				// Forward upstream poison so its error is reported, instead of masking it below.
				UE_MIR_CHECK(Em, InputValues[InputIndex]);

				// Expect type to be primitive.
				TOptional<MIR::FPrimitive> InputPrimitiveType = InputValues[InputIndex]->Type.AsPrimitive();
				if (!InputPrimitiveType)
				{
					UE_MIR_ERROR(Em, TEXT("Input `%d` of type `%s` is not primitive."), InputComponentIndex, *InputValues[InputIndex]->Type.GetSpelling());
				}

				// Determine the target type.
				MIR::FType InputType = MIR::FType::MakeVector(InputPrimitiveType->ScalarKind, MaterialExpressionConvertType::GetComponentCount(ConvertInput.Type));

				// Cast the input value to the target type.
				InputValues[InputIndex] = Em.Cast(InputValues[InputIndex], InputType);
			}

			// Subscript the input value to the specified component index.
			OutComponents[OutputComponentIndex] = Em.Subscript(InputValues[InputIndex], InputComponentIndex);
		}

		const int32 OutputNumComponents = MaterialExpressionConvertType::GetComponentCount(ConvertOutput.Type);

		// For any component still unset, give assign it to the default value.
		for (int32 OutputComponentIndex = 0; OutputComponentIndex < OutputNumComponents; ++OutputComponentIndex)
		{
			// If we don't have a compile result here, default it to a that component's default value
			if (!OutComponents[OutputComponentIndex])
			{
				OutComponents[OutputComponentIndex] = Em.ConstantFloat(ConvertOutput.DefaultValue.Component(OutputComponentIndex));
			}
		}

		// Finally create the output dimensional value by combining the output components.
		FValueRef OutValue;
		switch (OutputNumComponents)
		{
			case 1: OutValue = OutComponents[0]; break;
			case 2: OutValue = Em.Vector2(OutComponents[0], OutComponents[1]); break;
			case 3: OutValue = Em.Vector3(OutComponents[0], OutComponents[1], OutComponents[2]); break;
			case 4: OutValue = Em.Vector4(OutComponents[0], OutComponents[1], OutComponents[2], OutComponents[3]); break;
			
			default:
				OutValue = Em.Errorf(TEXT("Convert node has an invalid component count of %d"), OutputNumComponents);
				break;
		}

		Em.Output(OutputIndex, OutValue);
	}
}

void UMaterialExpressionViewProperty::Build(FMaterialEmitter& Em)
{
	for (int32 OutputIndex = 0; OutputIndex < 2; ++OutputIndex)
	{
		const bool bInvProperty = OutputIndex == 1;
		Em.Output(OutputIndex, Em.ViewProperty(Property, bInvProperty));
	}
}

void UMaterialExpressionViewSize::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ViewProperty(MEVP_ViewSize));
}

void UMaterialExpressionSceneTexelSize::Build(FMaterialEmitter& Em)
{
	// To make sure any material that were correctly handling BufferUV != ViewportUV, we just lie to material
	// to make it believe ViewSize == BufferSize, so they are still compatible with SceneTextureLookup().
	Em.Output(0, Em.ViewProperty(MEVP_ViewSize, true));
}

void UMaterialExpressionCameraPositionWS::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ViewProperty(MEVP_WorldSpaceCameraPosition));
}

void UMaterialExpressionPixelNormalWS::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.PixelNormalWS());
}

// Compatibility mode: the legacy translator silently passes through a disconnected input.
// Strict mode reports it as an authoring error.
void UMaterialExpressionDDX::Build(FMaterialEmitter& Em)
{
	const FValueRef Input = Em.IsCompatibilityMode() ? Em.TryInput(&Value) : Em.Input(&Value);
	Em.Output(0, Em.PartialDerivative(Input, MIR::EDerivativeAxis::X));
}

void UMaterialExpressionDDY::Build(FMaterialEmitter& Em)
{
	const FValueRef Input = Em.IsCompatibilityMode() ? Em.TryInput(&Value) : Em.Input(&Value);
	Em.Output(0, Em.PartialDerivative(Input, MIR::EDerivativeAxis::Y));
}

static constexpr MIR::EOperator MaterialExpressionOperatorToMIR(EMaterialExpressionOperatorKind Operator)
{
	return static_cast<MIR::EOperator>(static_cast<uint32>(Operator) + 1);
}

// Checks to make sure the two enums are aligned.
static_assert(MaterialExpressionOperatorToMIR(EMaterialExpressionOperatorKind::BitwiseNot) == MIR::UO_BitwiseNot);
static_assert(MaterialExpressionOperatorToMIR(EMaterialExpressionOperatorKind::Sign) == MIR::UO_Sign);
static_assert(MaterialExpressionOperatorToMIR(EMaterialExpressionOperatorKind::BitwiseAnd) == MIR::BO_BitwiseAnd);
static_assert(MaterialExpressionOperatorToMIR(EMaterialExpressionOperatorKind::Smoothstep) == MIR::TO_Smoothstep);

uint32 GetMaterialExpressionOperatorArity(EMaterialExpressionOperatorKind Operator)
{
	return MIR::GetOperatorArity(MaterialExpressionOperatorToMIR(Operator));
}

void UMaterialExpressionOperator::Build(FMaterialEmitter& Em)
{
	FValueRef AValue = Em.CompileWithDefaultFloat(&DynamicInputs[0].ExpressionInput, DynamicInputs[0].ConstValue);
	if (bAllowAddPin)
	{
		MIR::EOperator OpMIR = MaterialExpressionOperatorToMIR(Operator);

		// Apply operation to iteratively to all input values
		FValueRef Value = AValue;
		for (int32 i = 1; i < DynamicInputs.Num(); i++)
		{
			FValueRef CurValue = Em.CompileWithDefaultFloat(&DynamicInputs[i].ExpressionInput, DynamicInputs[i].ConstValue);
			Value = Em.Operator(OpMIR, Value, CurValue);
		}

		Em.Output(0, Value);
	}
	else
	{
		MIR::EOperator OpMIR = MaterialExpressionOperatorToMIR(Operator);
		int32 OperatorArity = MIR::GetOperatorArity(OpMIR);

		FValueRef BValue = OperatorArity >= 2 ? Em.CompileWithDefaultFloat(&DynamicInputs[1].ExpressionInput, DynamicInputs[1].ConstValue) : FValueRef{};
		FValueRef CValue = OperatorArity >= 3 ? Em.CompileWithDefaultFloat(&DynamicInputs[2].ExpressionInput, DynamicInputs[2].ConstValue) : FValueRef{};

		Em.Output(0, Em.Operator(OpMIR, AValue, BValue, CValue));
	}
}

void UMaterialExpressionFloatToUInt::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.CastToIntKind(Em.Input(&Input)));
}

void UMaterialExpressionUIntToFloat::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.CastToFloatKind(Em.Input(&Input)));
}

void UMaterialExpressionTruncateLWC::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.Input(&Input);
	int32 LWCTruncateMode = UE::MaterialBuild::GetLWCTruncateMode();

	if (InputValue && (LWCTruncateMode == 1 || LWCTruncateMode == 2))
	{
		TOptional<MIR::FPrimitive> Primitive = InputValue->Type.AsPrimitive();
		if (Primitive && Primitive->ScalarKind == MIR::EScalarKind::Double)
		{
			Em.Output(0, Em.CastToFloatKind(Em.Input(&Input)));
			return;
		}
	}

	Em.Output(0, InputValue);
}

void UMaterialExpressionActorPositionWS::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ActorOrObjectPosition(FMaterialEmitter::EActorOrObjectPosition::Actor, OriginType));
}

void UMaterialExpressionObjectPositionWS::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ActorOrObjectPosition(FMaterialEmitter::EActorOrObjectPosition::Object, OriginType));
}

void UMaterialExpressionWorldPosition::Build(FMaterialEmitter& Em)
{
	FValueRef WorldPosition = Em.WorldPosition(WorldPositionShaderOffset);

	Em.Output(0, WorldPosition);
	Em.Output(1, Em.Swizzle(WorldPosition, MIR::FSwizzleMask::XY()));
	Em.Output(2, Em.Subscript(WorldPosition, 2));
}

void UMaterialExpressionLocalPosition::Build(FMaterialEmitter& Em)
{
	FValueRef LocalPosition = Em.LocalPosition(LocalOrigin, IncludedOffsets);

	Em.Output(0, LocalPosition);
	Em.Output(1, Em.Swizzle(LocalPosition, MIR::FSwizzleMask::XY()));
	Em.Output(2, Em.Subscript(LocalPosition, 2));
}

// When the builder breaks an expression loop (see FMaterialModuleParams::bBreakLoopsPerOutput), the MaterialAttributes
// expressions below can be built for a single attribute, like the legacy translator which compiles one attribute at a
// time. A slice is the part of the aggregate a build is for. It travels as the emitter's opaque build variant: the
// aggregate attribute index plus one, zero being the whole aggregate.
struct FMaterialAttributesSlice
{
	static FMaterialAttributesSlice Whole() { return FMaterialAttributesSlice(INDEX_NONE); }
	static FMaterialAttributesSlice Single(int32 AttributeIndex) { return FMaterialAttributesSlice(AttributeIndex); }
	static FMaterialAttributesSlice FromVariant(uint64 Variant) { return FMaterialAttributesSlice(int32(Variant) - 1); }

	uint64 ToVariant() const { return IsWhole() ? 0 : uint64(AttributeIndex) + 1; }
	bool IsWhole() const { return AttributeIndex == INDEX_NONE; }
	bool Includes(int32 Index) const { return IsWhole() || Index == AttributeIndex; }

	// The only attribute this slice covers, INDEX_NONE for the whole aggregate.
	int32 GetAttributeIndex() const { return AttributeIndex; }

private:
	explicit FMaterialAttributesSlice(int32 InAttributeIndex) : AttributeIndex(InAttributeIndex) {}

	int32 AttributeIndex;
};

// Returns the MaterialAttributes aggregate attribute index of the given attribute, INDEX_NONE for attributes without one (deprecated).
static int32 GetMaterialAttributeIndex(const FGuid& AttributeID)
{
	return UE::MaterialAggregate::FindAttributeIndexByName(*MaterialAttributesAggregate::Get(), *FMaterialAttributeDefinitionMap::GetAttributeName(AttributeID));
}

void UMaterialExpressionMakeMaterialAttributes::Build(FMaterialEmitter& Em)
{
	MIR::TTemporaryArray<MIR::FAttributeAssignment> Assignments{ MP_MAX };
	int32 NumAssignments = 0;

	// Built for a single attribute, only that attribute's pin is read.
	const FMaterialAttributesSlice Slice = FMaterialAttributesSlice::FromVariant(Em.GetVariant());

	auto PushAttributeAssignment = [&](EMaterialProperty Property, FExpressionInput* Input)
	{
		if (!Slice.Includes(MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(Property)))
		{
			return;
		}

		// Attribute pins hold whole values, whatever attribute this expression is built for.
		if (FValueRef Value = Em.TryAttributePinInput(Input, MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(Property)))
		{
			Assignments[NumAssignments++] = { *FMaterialAttributeDefinitionMap::GetAttributeName(Property), Value };
		}
	};

	PushAttributeAssignment(MP_BaseColor, &BaseColor);
	PushAttributeAssignment(MP_Metallic, &Metallic);
	PushAttributeAssignment(MP_Specular, &Specular);
	PushAttributeAssignment(MP_Roughness, &Roughness);
	PushAttributeAssignment(MP_Anisotropy, &Anisotropy);
	PushAttributeAssignment(MP_EmissiveColor, &EmissiveColor);
	PushAttributeAssignment(MP_Opacity, &Opacity);
	PushAttributeAssignment(MP_OpacityMask, &OpacityMask);
	PushAttributeAssignment(MP_Normal, &Normal);
	PushAttributeAssignment(MP_Tangent, &Tangent);
	PushAttributeAssignment(MP_WorldPositionOffset, &WorldPositionOffset);
	PushAttributeAssignment(MP_SubsurfaceColor, &SubsurfaceColor);
	PushAttributeAssignment(MP_CustomData0, &ClearCoat);
	PushAttributeAssignment(MP_CustomData1, &ClearCoatRoughness);
	PushAttributeAssignment(MP_AmbientOcclusion, &AmbientOcclusion);
	PushAttributeAssignment(MP_Refraction, &Refraction);
	PushAttributeAssignment(MP_PixelDepthOffset, &PixelDepthOffset);
	PushAttributeAssignment(MP_ShadingModel, &ShadingModel);
	PushAttributeAssignment(MP_Displacement, &Displacement);

	for (int32 i = 0; i < 8; ++i)
	{
		PushAttributeAssignment(EMaterialProperty(MP_CustomizedUVs0 + i), &CustomizedUVs[i]);
	}
	UE_MIR_CHECK(Em);

	Em.Output(0, Em.Aggregate(Em.GetMaterialAttributesAggregate(), {}, Assignments.Left(NumAssignments)));
}

// The value of the pin of the attribute at AttributeIndex of MaterialAttributes, an output of Break or Get Material
// Attributes. SubsurfaceColor is stored as a float4 whose w the material fills with the subsurface profile, but its pin is
// the float3 color, like the legacy translator.
static FValueRef ReadMaterialAttributePin(FMaterialEmitter& Em, FValueRef MaterialAttributes, int32 AttributeIndex)
{
	const FValueRef Value = Em.Subscript(MaterialAttributes, AttributeIndex);
	if (Value && AttributeIndex == MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(MP_SubsurfaceColor))
	{
		return Em.Swizzle(Value, MIR::FSwizzleMask::XYZ());
	}
	return Value;
}

void UMaterialExpressionBreakMaterialAttributes::Build(FMaterialEmitter& Em)
{
	// Order must match UMaterialExpressionBreakMaterialAttributes constructor output pins.
	static const EMaterialProperty Properties[] = {
		MP_BaseColor,
		MP_Metallic,
		MP_Specular,
		MP_Roughness,
		MP_Anisotropy,
		MP_EmissiveColor,
		MP_Opacity,
		MP_OpacityMask,
		MP_Normal,
		MP_Tangent,
		MP_WorldPositionOffset,
		MP_SubsurfaceColor,
		MP_CustomData0, // ClearCoat
		MP_CustomData1, // ClearCoatRoughness
		MP_AmbientOcclusion,
		MP_Refraction,
		MP_CustomizedUVs0,
		MP_CustomizedUVs1,
		MP_CustomizedUVs2,
		MP_CustomizedUVs3,
		MP_CustomizedUVs4,
		MP_CustomizedUVs5,
		MP_CustomizedUVs6,
		MP_CustomizedUVs7,
		MP_PixelDepthOffset,
		MP_ShadingModel,
		MP_Displacement
	};
	check(UE_ARRAY_COUNT(Properties) == Outputs.Num());

	// Built for a single output, only that output's attribute is read from the input.
	const int32 RequestedOutput = Em.GetRequestedOutput();
	const FMaterialAttributesSlice InputSlice = RequestedOutput != INDEX_NONE
		? FMaterialAttributesSlice::Single(MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(Properties[RequestedOutput]))
		: FMaterialAttributesSlice::Whole();

	FValueRef Input = Em.IsCompatibilityMode() ? Em.TryInput(&MaterialAttributes, InputSlice.ToVariant()) : Em.Input(&MaterialAttributes, InputSlice.ToVariant());
	UE_MIR_CHECK(Em, Input);
	if (!Input)
	{
		Input = Input.To(Em.Aggregate(Em.GetMaterialAttributesAggregate()));
	}

	MaterialTranslation::ApplyStaticSwitchPrimitive(Em, Input);

	// Legacy translator can silently pass a non MaterialAttributes value through a FunctionInput and it broadcasts to all properties.
	// Allow on compatibility mode, though this is likely never an intentional setup. Error on strict mode.
	const bool bBroadcastNonAggregate = Em.IsCompatibilityMode() && Input.IsValid() && !Em.IsMaterialAttributes(Input->Type);

	FValueRef Prototype;
	if (!bBroadcastNonAggregate)
	{
		Prototype = Em.CheckIsAggregate(Input, Em.GetMaterialAttributesAggregate());
		UE_MIR_CHECK(Em, Prototype);
	}

	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Properties); ++Index)
	{
		if (RequestedOutput != INDEX_NONE && Index != RequestedOutput)
		{
			continue;
		}

		FValueRef OutputValue = bBroadcastNonAggregate ? Input : ReadMaterialAttributePin(Em, Prototype, MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(Properties[Index]));
		Em.Output(Index, OutputValue);
	}
}

// Verifies that the attribute ids in the MaterialAttributes expression are valid (e.g. no duplicates, proper mapping).
// Returns null on success, otherwise the error value for the caller to flow (see UE_MIR_CHECK).
static FValueRef CheckMaterialAttributesExpression(FMaterialEmitter& Em, TConstArrayView<FGuid> AttributeIds)
{
	const UMaterialAggregate* Aggregate = MaterialAttributesAggregate::Get();

	for (int32 i = 0; i < AttributeIds.Num(); ++i)
	{
		for (int j = i + 1; j < AttributeIds.Num(); ++j)
		{
			if (AttributeIds[i] == AttributeIds[j])
			{
				return Em.Error(TEXT("Duplicate attribute types."));
			}
		}

		const FString& AttributeName = FMaterialAttributeDefinitionMap::GetAttributeName(AttributeIds[i]);
		if (UE::MaterialAggregate::FindAttributeIndexByName(*Aggregate, *AttributeName) == INDEX_NONE)
		{
			// Deprecated attributes (e.g. WorldDisplacement, TessellationMultiplier) are still registered in FMaterialAttributeDefinitionMap but were dropped from MaterialAttributesAggregate.
			// The legacy translator silently no-ops them so mirror that in Compatibility mode. Strict mode still errors so authors fix stale slots.
			// MIREmitter::Aggregate drops unknown-name assignments at lowering, so a continue here is enough.
			if (Em.IsCompatibilityMode())
			{
				continue;
			}
			return Em.Errorf(TEXT("Unknown material attribute '%s' on Get/SetMaterialAttributes pin %d."), *AttributeName, i);
		}
	}
	return {};
}

// Emits the registered default value of an attribute that no longer has a slot in MaterialAttributesAggregate.
// Deprecated attributes still live in FMaterialAttributeDefinitionMap.
static FValueRef ConstantDeprecatedAttributeDefault(FMaterialEmitter& Em, FGuid const& AttributeID)
{
	const MIR::FType Type = Em.TypeFromMaterialValue(FMaterialAttributeDefinitionMap::GetValueType(AttributeID));
	TOptional<MIR::FPrimitive> const Primitive = Type.AsPrimitive();
	if (!Primitive || Primitive->IsMatrix())
	{
		return Em.Errorf(TEXT("Removed material attribute '%s' has type '%s'. Expected a scalar or vector."),
			*FMaterialAttributeDefinitionMap::GetAttributeName(AttributeID), *Type.GetSpelling());
	}

	return Em.ConstantPrimitive(Type, FMaterialAttributeDefinitionMap::GetDefaultValue(AttributeID));
}

// Emits the type default of the MaterialAttributes attribute at AttributeIndex, ignoring the legacy special defaults
// applied when constructing a MaterialAttributes value. Custom outputs are left unset by construction, so use this
// where a value is needed.
static FValueRef EmitMaterialAttributeTypeDefault(FMaterialEmitter& Em, int32 AttributeIndex)
{
	const MIR::FAggregateAttribute& Attribute = Em.GetMaterialAttributesAggregate()->Attributes[AttributeIndex];
	if (MaterialTranslation::IsSubstrateData(Attribute.Type))
	{
		return MaterialTranslation::GetSubstrateTranslator().EmitDefaultSlab(Em);
	}
	if (const MIR::FAggregate* NestedAggregate = Attribute.Type.AsAggregate())
	{
		return Em.Aggregate(NestedAggregate);
	}

	return Em.ConstantPrimitive(Attribute.Type, MaterialAttributesAggregate::Get()->Attributes[AttributeIndex].DefaultValue);
}

void UMaterialExpressionGetMaterialAttributes::Build(FMaterialEmitter& Em)
{
	UE_MIR_CHECK(Em, CheckMaterialAttributesExpression(Em, AttributeGetTypes));

	// Built for a single output, the pass-through output 0 reads the input in the requested variant and any other output
	// reads only its attribute.
	const int32 RequestedOutput = Em.GetRequestedOutput();
	FMaterialAttributesSlice InputSlice = RequestedOutput == 0 ? FMaterialAttributesSlice::FromVariant(Em.GetVariant()) : FMaterialAttributesSlice::Whole();
	if (RequestedOutput > 0 && AttributeGetTypes.IsValidIndex(RequestedOutput - 1))
	{
		const int32 AttributeIndex = GetMaterialAttributeIndex(AttributeGetTypes[RequestedOutput - 1]);
		if (AttributeIndex == INDEX_NONE)
		{
			// A deprecated attribute's default doesn't depend on the input, see below.
			Em.Output(RequestedOutput, ConstantDeprecatedAttributeDefault(Em, AttributeGetTypes[RequestedOutput - 1]));
			return;
		}
		InputSlice = FMaterialAttributesSlice::Single(AttributeIndex);
	}

	FValueRef Input = Em.TryInput(&MaterialAttributes, InputSlice.ToVariant());
	UE_MIR_CHECK(Em, Input);

	// Legacy translator can silently pass a non MaterialAttributes value through a FunctionInput and it broadcasts to all properties.
	// Allow on compatibility mode, though this is likely never an intentional setup. Error on strict mode.
	const MIR::FAggregate* MIRMaterialAttributes = Em.GetMaterialAttributesAggregate();

	MaterialTranslation::ApplyStaticSwitchPrimitive(Em, Input);

	const bool bBroadcastNonAggregate = Em.IsCompatibilityMode() && Input.IsValid() && !Em.IsMaterialAttributes(Input->Type);

	FValueRef Prototype;
	if (!bBroadcastNonAggregate)
	{
		Prototype = Em.CheckIsAggregate(Input, MIRMaterialAttributes);
		UE_MIR_CHECK(Em, Prototype);

		// When the MaterialAttributes input is disconnected, fall back to a default aggregate.
		if (!Prototype)
		{
			Prototype = Em.DefaultMaterialAttributes();
		}
	}

	if (RequestedOutput == INDEX_NONE || RequestedOutput == 0)
	{
		Em.Output(0, bBroadcastNonAggregate ? Input : Prototype);
	}

	// Lookup by AttributeID-derived name covers both standard and custom-output slots uniformly.
	for (int32 i = 0; i < AttributeGetTypes.Num(); ++i)
	{
		if (RequestedOutput != INDEX_NONE && i + 1 != RequestedOutput)
		{
			continue;
		}

		FString const& AttributeName = FMaterialAttributeDefinitionMap::GetAttributeName(AttributeGetTypes[i]);
		int32 const AttributeIndex = MIRMaterialAttributes->FindAttributeIndex(*AttributeName);
		if (AttributeIndex == INDEX_NONE)
		{
			// Deprecated attributes (e.g. WorldDisplacement, TessellationMultiplier) are still registered in FMaterialAttributeDefinitionMap.
			// CheckMaterialAttributesExpression lets them through on the Compatibility mode only and errors out on the strict mode before reaching here.
			Em.Output(i + 1, ConstantDeprecatedAttributeDefault(Em, AttributeGetTypes[i]));
			continue;
		}

		FValueRef SlotValue;
		if (bBroadcastNonAggregate)
		{
			SlotValue = Input;
		}
		else
		{
			SlotValue = ReadMaterialAttributePin(Em, Prototype, AttributeIndex);

			// Custom output slots are Optional attributes, intentionally left null unless assigned so the builder
			// knows which slots were explicitly assigned. That null leaks through Subscript here as an invalid
			// FValueRef, which would cause Em.Output to skip binding, and any downstream reader to error.
			// Mirror the legacy behavior and fall back to the attribute default.
			if (!SlotValue.IsValid() && Prototype.IsValid())
			{
				SlotValue = EmitMaterialAttributeTypeDefault(Em, AttributeIndex);
			}
		}

		Em.Output(i + 1, SlotValue);
	}
}

// Compatibility mode: whether a SetMaterialAttributes attribute pin connected to an expression with no value gives the
// attribute default instead of the base's attribute, like legacy compiling the pin to INDEX_NONE for that attribute.
// Custom output attributes are left to the base, there is no default to assign them.
static bool IsConnectedPinWithoutValueDefaulted(FMaterialEmitter& Em, const FExpressionInput& Pin, const FGuid& AttributeID)
{
	return Em.IsCompatibilityMode()
		&& Em.IsInputConnected(&Pin)
		&& !FMaterialAttributeDefinitionMap::GetCustomAttribute(AttributeID)
		&& GetMaterialAttributeIndex(AttributeID) != INDEX_NONE;
}

void UMaterialExpressionSetMaterialAttributes::Build(FMaterialEmitter& Em)
{
	UE_MIR_CHECK(Em, CheckMaterialAttributesExpression(Em, AttributeSetTypes));

	// Built for a single attribute, only the attribute's own pin is read, and the base only if that pin yields no value.
	const FMaterialAttributesSlice Slice = FMaterialAttributesSlice::FromVariant(Em.GetVariant());
	int32 SlicePinIndex = INDEX_NONE;
	bool bSlicePinHasValue = false;
	if (!Slice.IsWhole())
	{
		SlicePinIndex = AttributeSetTypes.IndexOfByPredicate([&Slice](const FGuid& AttributeID) { return GetMaterialAttributeIndex(AttributeID) == Slice.GetAttributeIndex(); });
		if (SlicePinIndex != INDEX_NONE)
		{
			// Read like in the pin loop below.
			FValueRef SlicePinValue = Em.TryAttributePinInput(&Inputs[SlicePinIndex + 1], GetMaterialAttributeIndex(AttributeSetTypes[SlicePinIndex]));
			UE_MIR_CHECK(Em);
			bSlicePinHasValue = static_cast<bool>(SlicePinValue) || IsConnectedPinWithoutValueDefaulted(Em, Inputs[SlicePinIndex + 1], AttributeSetTypes[SlicePinIndex]);
		}
	}

	FValueRef Prototype = bSlicePinHasValue ? FValueRef{} : Em.TryInput(&Inputs[0]);
	UE_MIR_CHECK(Em, Prototype);

	const MIR::FAggregate* MIRMaterialAttributes = Em.GetMaterialAttributesAggregate();

	// Compatibility mode: a non-MaterialAttributes value on the MA base pin is routed to BaseColor only (the rest default), matching legacy CompileStaticSwitchBranch. Strict mode errors via CheckIsAggregate.
	if (Em.IsCompatibilityMode())
	{
		if (Prototype.IsValid() && !Em.IsMaterialAttributes(Prototype->Type))
		{
			// Seed a prototype carrying only BaseColor; the attribute pins below layer over it, so an explicit BaseColor pin takes precedence.
			const MIR::FAttributeAssignment BaseColorAssignment = { *FMaterialAttributeDefinitionMap::GetAttributeName(MP_BaseColor), Prototype };
			Prototype = Em.Aggregate(MIRMaterialAttributes, {}, MakeArrayView(&BaseColorAssignment, 1));
		}
	}
	else
	{
		Prototype = Em.CheckIsAggregate(Prototype, MIRMaterialAttributes);
	}

	// Som custom output attributes are grouped as siblings under the same custom output expression class.
	// For example TransmittanceColor and ThinTranslucentSurfaceCoverage are both managed by UMaterialExpressionThinTranslucentMaterialOutput.
	// If we only partially set the group attributes, then we want to at default all the unset siblings here.
	TArray<FMaterialCustomOutputAttributeDefinition> AllCustomAttribs;
	FMaterialAttributeDefinitionMap::GetCustomAttributeList(AllCustomAttribs);

	MIR::TTemporaryArray<MIR::FAttributeAssignment> Assignments{ AttributeSetTypes.Num() + AllCustomAttribs.Num() };
	int32 NumAssignments = 0;

	TSet<UClass*> TouchedClasses;
	TSet<FGuid> UserSetGuids;

	for (int32 i = 0; i < AttributeSetTypes.Num(); ++i)
	{
		if (!Slice.IsWhole() && i != SlicePinIndex)
		{
			continue;
		}

		// Attribute pins hold whole values, whatever attribute this expression is built for.
		FValueRef Value = Em.TryAttributePinInput(&Inputs[i + 1], GetMaterialAttributeIndex(AttributeSetTypes[i]));
		if (!Value && IsConnectedPinWithoutValueDefaulted(Em, Inputs[i + 1], AttributeSetTypes[i]))
		{
			const int32 SlotIndex = GetMaterialAttributeIndex(AttributeSetTypes[i]);
			Assignments[NumAssignments++] = { *FMaterialAttributeDefinitionMap::GetAttributeName(AttributeSetTypes[i]), EmitMaterialAttributeTypeDefault(Em, SlotIndex) };
		}
		else if (Value)
		{
			FGuid const& AttributeID = AttributeSetTypes[i];
			FString const& AttributeName = FMaterialAttributeDefinitionMap::GetAttributeName(AttributeID);
			Assignments[NumAssignments++] = { *AttributeName, Value };
			UserSetGuids.Add(AttributeID);

			if (FMaterialCustomOutputAttributeDefinition const* Custom = FMaterialAttributeDefinitionMap::GetCustomAttribute(AttributeID))
			{
				if (Custom->CustomOutputExpressionStaticClass)
				{
					TouchedClasses.Add(Custom->CustomOutputExpressionStaticClass);
				}
			}
		}
	}
	UE_MIR_CHECK(Em);

	if (!TouchedClasses.IsEmpty())
	{
		const int32 FirstCustomSlot = MIRMaterialAttributes->Attributes.Num() - AllCustomAttribs.Num();

		for (int32 i = 0; i < AllCustomAttribs.Num(); ++i)
		{
			FMaterialCustomOutputAttributeDefinition const& Sibling = AllCustomAttribs[i];
			if (!TouchedClasses.Contains(Sibling.CustomOutputExpressionStaticClass))
			{
				continue;
			}
			if (UserSetGuids.Contains(Sibling.AttributeID))
			{
				continue;
			}
			// If the prototype already carries this sibling, let it pass through unchanged.
			const int32 SiblingSlotIndex = FirstCustomSlot + i;
			if (Prototype && Em.Subscript(Prototype, SiblingSlotIndex))
			{
				continue;
			}
			Assignments[NumAssignments++] = { *Sibling.AttributeName, EmitMaterialAttributeTypeDefault(Em, SiblingSlotIndex) };
		}
	}

	Prototype = Em.Aggregate(MIRMaterialAttributes, Prototype, Assignments.Left(NumAssignments));

	Em.Output(0, Prototype);
}

// Broadcasts a primitive value to the float slots of a MaterialAttributes value, leaving non-float slots (e.g. ShadingModel, FrontMaterial)
// and custom outputs at their defaults. This mirrors the legacy translator, which compiles the graph once per attribute, so a primitive
// value flowing where MaterialAttributes are expected stands in for every attribute.
static FValueRef BroadcastPrimitiveToMaterialAttributes(FMaterialEmitter& Em, FValueRef Value)
{
	const MIR::FAggregate* MaterialAttributes = Em.GetMaterialAttributesAggregate();

	// A primitive passed through by a static switch yielding MaterialAttributes only sets BaseColor, see MaterialTranslation::RecordStaticSwitchPrimitive.
	if (const FValueRef StaticSwitchValue = MaterialTranslation::MakeStaticSwitchPrimitiveMaterialAttributes(Em, Value))
	{
		return StaticSwitchValue;
	}

	MIR::TTemporaryArray<FValueRef> SlotValues{ MaterialAttributes->Attributes.Num() };
	for (int32 i = 0; i < MaterialAttributes->Attributes.Num(); ++i)
	{
		const bool bIsCustomOutputSlot = MaterialAttributesAggregate::AttributeIndexToMaterialProperty(i) == MP_CustomOutput;
		SlotValues[i] = (MaterialAttributes->Attributes[i].Type.IsFloat() && !bIsCustomOutputSlot) ? Value : FValueRef{};
	}
	return Em.Aggregate(MaterialAttributes, {}, SlotValues);
}

// Utility to input a MaterialAttributes value, or return the default instance (with each attribute set to zero).
static FValueRef InputDefaultMaterialAttributes(FMaterialEmitter& Em, FExpressionInput* Input)
{
	const MIR::FAggregate* MaterialAttributes = Em.GetMaterialAttributesAggregate();
	FValueRef Value = Em.TryInput(Input);

	// Compatibility mode: legacy content can pass a non-MaterialAttributes value through a MaterialAttributes function input.
	if (Em.IsCompatibilityMode() && Value.IsValid() && Value->Type.IsPrimitive())
	{
		return BroadcastPrimitiveToMaterialAttributes(Em, Value);
	}

	Value = Em.CheckIsAggregate(Value, MaterialAttributes);
	return Value ? Value : Em.Aggregate(MaterialAttributes);
}

// Converts old EMaterialAttributeBlend::Type to EMaterialExpressionBlendMode.
static EMaterialExpressionBlendMode ConvertMaterialAttributeBlend(EMaterialAttributeBlend::Type InBlend)
{
	switch (InBlend)
	{
		case EMaterialAttributeBlend::Blend: return EMaterialExpressionBlendMode::Blend;
		case EMaterialAttributeBlend::UseA: return EMaterialExpressionBlendMode::UseA;
		case EMaterialAttributeBlend::UseB: return EMaterialExpressionBlendMode::UseB;
		default: UE_MIR_UNREACHABLE();
	}
}

// Forward declaration.
static FValueRef Blend(FMaterialEmitter& Em, EMaterialExpressionBlendMode PixelAttributeBlendMode, EMaterialExpressionBlendMode VertexAttributeBlendMode, FValueRef A, FValueRef B, FValueRef Alpha);

// Resolves the shader frequency of a single MaterialAttributes slot, including custom-output slots
// (which all map to the synthetic MP_CustomOutput property and must be resolved by attribute name).
static EShaderFrequency GetSlotShaderFrequency(const MIR::FAggregate* Aggregate, int32 SlotIndex)
{
	const EMaterialProperty Property = MaterialAttributesAggregate::AttributeIndexToMaterialProperty(SlotIndex);
	if (Property != MP_CustomOutput)
	{
		return FMaterialAttributeDefinitionMap::GetShaderFrequency(Property);
	}

	const FGuid AttributeID = FMaterialAttributeDefinitionMap::GetCustomAttributeID(Aggregate->Attributes[SlotIndex].Name.ToString());
	return FMaterialAttributeDefinitionMap::GetShaderFrequency(AttributeID);
}

// Blends two argument aggregate values based on [0-1] alpha value. See Blend() below for more info.
static FValueRef BlendAggregate(FMaterialEmitter& Em, EMaterialExpressionBlendMode PixelAttributesBlendMode, EMaterialExpressionBlendMode VertexAttributesBlendMode, FValueRef A, FValueRef B, FValueRef Alpha)
{
	const MIR::FAggregate* MaterialAggregate = A->Type.AsAggregate();
	MIR::TTemporaryArray<MIR::FValueRef> AttributeValues{ MaterialAggregate->Attributes.Num() };

	for (int32 i = 0; i < MaterialAggregate->Attributes.Num(); ++i)
	{
		EMaterialExpressionBlendMode BlendMode = PixelAttributesBlendMode;
		if (Em.IsMaterialAttributes(A->Type))
		{
			BlendMode = (GetSlotShaderFrequency(MaterialAggregate, i) == SF_Vertex) ? VertexAttributesBlendMode : PixelAttributesBlendMode;
		}

		if (BlendMode == EMaterialExpressionBlendMode::UseA)
		{
			AttributeValues[i] = Em.Subscript(A, i);
		}
		if (BlendMode == EMaterialExpressionBlendMode::UseB)
		{
			AttributeValues[i] = Em.Subscript(B, i);
		}
		else if (BlendMode == EMaterialExpressionBlendMode::Blend)
		{
			FValueRef AVal = Em.Subscript(A, i);
			FValueRef BVal = Em.Subscript(B, i);
			if (!AVal && !BVal)
			{
				// Neither side assigned this slot. Custom output slots should be left null by when unassigned.
				AttributeValues[i] = FValueRef{};
			}
			else
			{
				// For custom output slots, exactly one side may be null. Set a default for the unassigned side so that Blend produces a true lerp against the default.
				if (!AVal)
				{
					AVal = EmitMaterialAttributeTypeDefault(Em, i);
				}
				if (!BVal)
				{
					BVal = EmitMaterialAttributeTypeDefault(Em, i);
				}
				AttributeValues[i] = Blend(Em, PixelAttributesBlendMode, VertexAttributesBlendMode, AVal, BVal, Alpha);
			}
		}
	}

	return Em.Aggregate(MaterialAggregate, {}, AttributeValues);
}

// Blends two argument values based on [0-1] alpha value. 
// If argument values are or contain MaterialAttributes aggregates, PixelAttributeBlendMode and VertexAttributeBlendMode instruct on how to blend the attributes depending on whether they're evaluated in pixel or vertex shaders.
// Note: VertexAttributeBlendMode are only used when blending MaterialAttributes. Otherwise, PixelAttributeBlendMode is used.
static FValueRef Blend(FMaterialEmitter& Em, EMaterialExpressionBlendMode PixelAttributeBlendMode, EMaterialExpressionBlendMode VertexAttributeBlendMode, FValueRef A, FValueRef B, FValueRef Alpha)
{
	if (FValueRef ErrorValue = Em.Check(A, B, Alpha))
	{
		return ErrorValue;
	}

	// Find the common type between arguments
	MIR::FType CommonType;
	if (FValueRef ErrorValue = Em.GetCommonType(A->Type, B->Type, CommonType))
	{
		return ErrorValue;
	}

	// And cast both arguments to the common type
	A = Em.Cast(A, CommonType);
	B = Em.Cast(B, CommonType);

	if (FValueRef ErrorValue = Em.Check(A, B, Alpha))
	{
		return ErrorValue;
	}

	if (A->Type.IsAnyFloat())
	{
		// Blend floating point values using linear interpolation
		return Em.Lerp(A, B, Alpha);
	}
	else if (A->Type.IsInteger())
	{
		// "Blend" integer values by selecting A or B based on whether alpha is less than 0.5.
		return Em.Select(Em.LessThan(Alpha, Em.ConstantFloat(0.5f)), A, B);
	}
	else if (A->Type.AsAggregate())
	{
		// Arguments are aggregates, so recursively blend each attribute pair.
		return BlendAggregate(Em, PixelAttributeBlendMode, VertexAttributeBlendMode, A, B, Alpha);
	}
	else if (MaterialTranslation::IsSubstrateData(A->Type))
	{
		// Ignore this attribute for now. FrontMaterial should be removed from MaterialAttributes. @massimo.tristano, @charles.derousiers, @sebastien.hillaire
		return MaterialTranslation::GetSubstrateTranslator().EmitDefaultSlab(Em);
	}
	else
	{
		return Em.Errorf(TEXT("Cannot blend values of type '%s'."), *A->Type.GetSpelling());
	}
}

void UMaterialExpressionBlendMaterialAttributes::Build(FMaterialEmitter& Em)
{
	const MIR::FAggregate* MaterialAttributes = Em.GetMaterialAttributesAggregate();

	// Built for a single attribute, only the sides its blend mode keeps are read.
	bool bReadA = true;
	bool bReadB = true;
	const FMaterialAttributesSlice Slice = FMaterialAttributesSlice::FromVariant(Em.GetVariant());
	if (!Slice.IsWhole())
	{
		const EMaterialAttributeBlend::Type BlendType = GetSlotShaderFrequency(MaterialAttributes, Slice.GetAttributeIndex()) == SF_Vertex ? VertexAttributeBlendType : PixelAttributeBlendType;
		bReadA = BlendType != EMaterialAttributeBlend::UseB;
		bReadB = BlendType != EMaterialAttributeBlend::UseA;
	}

	FValueRef AValue = bReadA ? InputDefaultMaterialAttributes(Em, &A) : Em.Aggregate(MaterialAttributes);
	FValueRef BValue = bReadB ? InputDefaultMaterialAttributes(Em, &B) : Em.Aggregate(MaterialAttributes);
	FValueRef AlphaValue = bReadA && bReadB ? Em.CastToFloat(Em.InputDefaultFloat(&Alpha, 0.0f), 1) : Em.ConstantFloat(0.0f);

	UE_MIR_CHECK(Em, AValue, BValue, AlphaValue);

	FValueRef Result = BlendAggregate(
		Em, 
		ConvertMaterialAttributeBlend(PixelAttributeBlendType),
		ConvertMaterialAttributeBlend(VertexAttributeBlendType),
		AValue,
		BValue,
		AlphaValue);

	Em.Output(0, Result);
}

void UMaterialExpressionAggregate::Build(FMaterialEmitter& Em)
{
	// Get the material aggregate definition.
	const UMaterialAggregate* Aggregate = GetAggregate();
	if (!Aggregate)
	{
		UE_MIR_ERROR(Em, TEXT("Unspecified material aggregate."));
	}

	FValueRef Error;
	const MIR::FAggregate* MIRAggregate = Em.DeclareMaterialAggregate(Aggregate, Error);
	UE_MIR_CHECK(Em, Error);

	// Read the aggregate prototype value, if present, and make sure it is of the right type.
	FValueRef Prototype = Em.CheckIsAggregate(Em.TryInput(&PrototypeInput), MIRAggregate);
	UE_MIR_CHECK(Em, Prototype);

	// Collect the attribute assignments from the input pins.
	MIR::TTemporaryArray<MIR::FAttributeAssignment> Assignments{ Entries.Num() };
	int32 NumAssignments = 0;

	for (const FMaterialExpressionAggregateEntry& Entry : Entries)
	{
		// If value is present, push this attribute assignment.
		if (FValueRef AttributeValue = Em.TryInput(&Entry.Input))
		{
			Assignments[NumAssignments++] = { Aggregate->Attributes[Entry.AttributeIndex].Name, AttributeValue };
		}
	}
	
	// Make the aggregate value using the optional prototype and assignments.
	Prototype = Em.Aggregate(MIRAggregate, Prototype, Assignments.Left(NumAssignments));

	// Output the aggregate value
	Em.Output(0, Prototype);

	// And output each individual aggregate attribute through the invidual output pins
	for (int i = 0; i < Entries.Num(); ++i)
	{
		Em.Output(i + 1, Em.Subscript(Prototype, Entries[i].AttributeIndex));
	}
}

void UMaterialExpressionBlend::Build(FMaterialEmitter& Em)
{
	// Try reading the input values (could be null).
	FValueRef AValue = Em.TryInput(&A);
	FValueRef BValue = Em.TryInput(&B);

	if (!AValue && !BValue)
	{
		UE_MIR_ERROR(Em, TEXT("No input value provided."));
	}

	// Create a default value from the other input's type if any input is missing.
	if (!AValue)
	{
		AValue = Em.ConstantDefault(BValue->Type);
	}
	else if (!BValue)
	{
		BValue = Em.ConstantDefault(AValue->Type);
	}

	// Read the alpha value (defaulting it to 0.0f)
	FValueRef AlphaValue = Em.CastToFloat(Em.CompileWithDefaultFloat(&Alpha, 0.0f), 1);

	// Make sure all previous operations went well.
	UE_MIR_CHECK(Em, AValue, BValue, AlphaValue);

	// Blend the input values.
	FValueRef Result = Blend(Em, PixelAttributesBlendMode, VertexAttributesBlendMode, AValue, BValue, AlphaValue);
	
	Em.Output(0, Result);
}

// Returns null on success, otherwise the error value for the caller to flow.
static FValueRef GetExpressionCollectionParameter(FMaterialEmitter& Em, UMaterialParameterCollection* Collection, FName ParameterName, const FGuid& ParameterId, int32& OutParamIndex, int32& OutComponentIndex)
{
	if (!Collection)
	{
		return Em.Errorf(TEXT("CollectionParameter has invalid Collection!"));
	}

	Collection->GetParameterIndex(ParameterId, OutParamIndex, OutComponentIndex);
	if (OutParamIndex == INDEX_NONE)
	{
		return Em.Errorf(TEXT("CollectionParameter has invalid parameter %s"), *ParameterName.ToString());
	}

	return {};
}

void UMaterialExpressionCollectionParameter::Build(FMaterialEmitter& Em)
{
	int32 ParameterIndex = INDEX_NONE;
	int32 ComponentIndex = INDEX_NONE;
	UE_MIR_CHECK(Em, GetExpressionCollectionParameter(Em, Collection, ParameterName, ParameterId, ParameterIndex, ComponentIndex));

	Em.Output(0, Em.ParameterCollectionMember(Collection, ParameterId));
}

void UMaterialExpressionCollectionTransform::Build(FMaterialEmitter& Em)
{
	int32 ParameterIndex = INDEX_NONE;
	int32 ComponentIndex = INDEX_NONE;
	UE_MIR_CHECK(Em, GetExpressionCollectionParameter(Em, Collection, ParameterName, ParameterId, ParameterIndex, ComponentIndex));

	if (ComponentIndex != INDEX_NONE)
	{
		UE_MIR_ERROR(Em, TEXT("CollectionTransform parameter %s is scalar, vectors are required"), *ParameterName.ToString());
	}

	FValueRef Value = Em.CheckIsPrimitive(Em.Input(&Input));

	UE_MIR_CHECK(Em, Value);

	// Compatibility mode: a connected input with no value gives no value.
	if (!Value)
	{
		return;
	}

	if (!Value->Type.IsAnyFloat() || Value->Type.GetPrimitive().NumRows != 1 || Value->Type.GetPrimitive().NumColumns < 3)
	{
		UE_MIR_ERROR(Em, TEXT("CollectionTransform requires float3 vector input"));
	}

	int32 NumVectors = 0;
	if (TransformType == EParameterCollectionTransformType::Position || TransformType == EParameterCollectionTransformType::Projection)
	{
		if (ParameterIndex + 4 > Collection->GetTotalVectorStorage())
		{
			UE_MIR_ERROR(Em, TEXT("CollectionTransform parameter %s requires 4 vectors for Position or Projection matrix"), *ParameterName.ToString());
		}
		NumVectors = 4;
	}
	else if (TransformType == EParameterCollectionTransformType::Vector)
	{
		if (ParameterIndex + 3 > Collection->GetTotalVectorStorage())
		{
			UE_MIR_ERROR(Em, TEXT("CollectionTransform parameter %s requires 3 vectors for Vector matrix"), *ParameterName.ToString());
		}
		NumVectors = 3;
	}
	else
	{
		check(TransformType == EParameterCollectionTransformType::LocalToWorld || TransformType == EParameterCollectionTransformType::WorldToLocal);
		if (ParameterIndex + 5 > Collection->GetTotalVectorStorage())
		{
			UE_MIR_ERROR(Em, TEXT("CollectionTransform parameter %s requires 5 vectors for LWC Matrix"), *ParameterName.ToString());
		}
		NumVectors = 5;
	}

	TArray<FValueRef, TFixedAllocator<5>> CollectionParameters;

	for (int32 i = 0; i < NumVectors; i++)
	{
		CollectionParameters.Add(Em.ParameterCollectionVector(Collection, ParameterIndex + i));
	}

	MIR::FValueRef Result;

	// Matrix transforms cobbled together from primitive ops (rather than using mul or LWCMultiply), so analytic derivatives are supported for free
	if (TransformType == EParameterCollectionTransformType::Vector)
	{
		// Treat input as a direction vector (w = 0)
		Value = Em.Cast(Value, MIR::FType::MakeFloatVector(3));

		Result =        Em.Multiply(Em.Subscript(Value, 0), Em.Swizzle(CollectionParameters[0], MIR::FSwizzleMask::XYZ()));
		Result = Em.Add(Em.Multiply(Em.Subscript(Value, 1), Em.Swizzle(CollectionParameters[1], MIR::FSwizzleMask::XYZ())), Result);
		Result = Em.Add(Em.Multiply(Em.Subscript(Value, 2), Em.Swizzle(CollectionParameters[2], MIR::FSwizzleMask::XYZ())), Result);
	}
	else if (TransformType == EParameterCollectionTransformType::Projection)
	{
		// Optimized to save many ALU for a standard perspective or orthographic projection matrix, where most of the elements of the matrix are zero.
		Result = Em.Vector4(
			Em.Multiply(Em.Subscript(Value, 0), Em.Subscript(CollectionParameters[0], 0)),														// Value.x * Matrix._00
			Em.Multiply(Em.Subscript(Value, 1), Em.Subscript(CollectionParameters[1], 1)),														// Value.y * Matrix._11
			Em.Add(Em.Multiply(Em.Subscript(Value, 2), Em.Subscript(CollectionParameters[2], 2)), Em.Subscript(CollectionParameters[3], 2)),	// Value.z * Matrix._22 + Matrix._32
			Em.Add(Em.Multiply(Em.Subscript(Value, 2), Em.Subscript(CollectionParameters[2], 3)), Em.Subscript(CollectionParameters[3], 3)));	// Value.z * Matrix._23 + Matrix._33
	}
	else
	{
		// Position, LocalToWorld, WorldToLocal
		if (TransformType == EParameterCollectionTransformType::WorldToLocal)
		{
			// Pre subtract tile value, to convert this to float (LWC inverse matrices have their tile negated, so adding means we are subtracting the tile value).
			// The tile value only applies to XYZ -- if the input Value has a fourth component, the Add operation will pad the tile argument with zero if needed.
			Value = Em.Add(Em.CastToScalarKind(Value, MIR::EScalarKind::Double), Em.LWCTile(Em.Swizzle(CollectionParameters[4], MIR::FSwizzleMask::XYZ())));
		}

		Value = Em.CastToFloatKind(Value);

		// If a 3-element vector is provided as input, we want to generate a 3-element vector as output.  Swizzle the collection parameters to achieve this.
		if (Value->Type.GetPrimitive().NumColumns == 3)
		{
			for (int32 i = 0; i < 4; i++)
			{
				CollectionParameters[i] = Em.Swizzle(CollectionParameters[i], MIR::FSwizzleMask::XYZ());
			}
		}

		Result =        Em.Multiply(Em.Subscript(Value, 0), CollectionParameters[0]);
		Result = Em.Add(Em.Multiply(Em.Subscript(Value, 1), CollectionParameters[1]), Result);
		Result = Em.Add(Em.Multiply(Em.Subscript(Value, 2), CollectionParameters[2]), Result);

		if (Value->Type.GetPrimitive().NumColumns == 3)
		{
			// Treat input as a translation vector (w = 1)
			Result = Em.Add(CollectionParameters[3], Result);
		}
		else
		{
			// Treat input as a homogenous vector (w = user specified)
			Result = Em.Add(Em.Multiply(Em.Subscript(Value, 3), CollectionParameters[3]), Result);
		}

		if (TransformType == EParameterCollectionTransformType::LocalToWorld)
		{
			// Post add tile value, to convert this to LWC
			Result = Em.Add(Em.CastToScalarKind(Result, MIR::EScalarKind::Double), Em.LWCTile(Em.Swizzle(CollectionParameters[4], MIR::FSwizzleMask::XYZ())));
		}
	}

	Em.Output(0, Result);
}

void UMaterialExpressionAtmosphericFogColor::Build(FMaterialEmitter& Em)
{
	// This node is deprecated in favor of UMaterialExpressionSkyAtmosphereAerialPerspective, and falls through to the newer expression
	FValueRef PositionValue = Em.WorldPositionOrDefault(Em.TryInput(&WorldPosition), WorldPositionOriginType);
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, PositionValue));
}

void UMaterialExpressionBlackBody::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.BlackBody(Em.InputDefaultFloat(&Temp, 0.f)));
}

void UMaterialExpressionDepthFade::Build(FMaterialEmitter& Em)
{
	// Scales Opacity by a Linear fade based on SceneDepth, from 0 at PixelDepth to 1 at FadeDistance
	// Result = Opacity * saturate((SceneDepth - PixelDepth) / max(FadeDistance, DELTA))
	FValueRef OpacityValue = Em.InputDefaultFloat(&InOpacity, OpacityDefault);
	FValueRef FadeDistanceValue = Em.Max(Em.InputDefaultFloat(&FadeDistance, FadeDistanceDefault), Em.ConstantFloat(UE_DELTA));

	static FName NAME_PixelDepth("PixelDepth");
	FValueRef PixelDepth = Em.PixelDepth();
	// On mobile scene depth is limited to 65500 
	// to avoid false fading on objects that are close or exceed this limit we clamp pixel depth to (65500 - FadeDistance)
	if (Em.GetFeatureLevel() <= ERHIFeatureLevel::ES3_1)
	{
		PixelDepth = Em.Min(PixelDepth, Em.Subtract(Em.ConstantFloat(65500.f), FadeDistanceValue));
	}

	const FValueRef SceneDepth = MaterialTranslation::EmitPixelSceneDepth(Em);

	Em.Output(0, Em.Multiply(OpacityValue, Em.Saturate(Em.Divide(Em.Subtract(SceneDepth, PixelDepth), FadeDistanceValue))));
}

void UMaterialExpressionDeriveNormalZ::Build(FMaterialEmitter& Em)
{
	// z = sqrt(saturate(1 - ( x * x + y * y)));
	FValueRef InputVector = Em.Cast(Em.Input(&InXY), MIR::FType::MakeFloatVector(2));
	FValueRef DotResult = Em.Dot(InputVector, InputVector);
	FValueRef InnerResult = Em.Subtract(Em.ConstantFloat(1.0f), DotResult);
	FValueRef SaturatedInnerResult = Em.Saturate(InnerResult);
	FValueRef DerivedZ = Em.Sqrt(SaturatedInnerResult);
	
	Em.Output(0, Em.Vector3(Em.Subscript(InputVector, 0), Em.Subscript(InputVector, 1), DerivedZ));
}
	
void UMaterialExpressionDistanceFieldApproxAO::Build(FMaterialEmitter& Em)
{
	FValueRef PositionInputValue = Em.TryInput(&Position);

	// Compatibility mode: a connected position with no value gives no value, like legacy INDEX_NONE.
	if (Em.IsValueMissing(&Position, PositionInputValue))
	{
		return;
	}

	const FValueRef PositionValue = Em.WorldPositionOrDefault(PositionInputValue, WorldPositionOriginType);
	const FValueRef NormalValue = Em.TryInput(&Normal);
	if (Em.IsValueMissing(&Normal, NormalValue))
	{
		return;
	}
	const FValueRef BaseDistanceValue = Em.InputDefaultFloat(&BaseDistance, BaseDistanceDefault);
	// A single step doesn't reach the radius.
	const FValueRef RadiusValue = FMath::Clamp(NumSteps, 1u, 4u) > 1 ? Em.InputDefaultFloat(&Radius, RadiusDefault) : FValueRef{};
	Em.Output(0, MaterialTranslation::EmitDistanceFieldApproxAO(Em, PositionValue, NormalValue, BaseDistanceValue, RadiusValue, NumSteps, StepScaleDefault));
}

// Position defaults to the pixel's.
static void EmitDistanceFieldExpression(FMaterialEmitter& Em, FExpressionInput& Position, EPositionOrigin WorldPositionOriginType, FValueRef (*Function)(FMaterialEmitter&, FValueRef))
{
	FValueRef PositionInputValue = Em.TryInput(&Position);

	// Compatibility mode: a connected position with no value gives no value, like legacy INDEX_NONE.
	if (Em.IsValueMissing(&Position, PositionInputValue))
	{
		return;
	}
	Em.Output(0, Function(Em, Em.WorldPositionOrDefault(PositionInputValue, WorldPositionOriginType)));
}

void UMaterialExpressionDistanceFieldGradient::Build(FMaterialEmitter& Em)
{
	EmitDistanceFieldExpression(Em, Position, WorldPositionOriginType, &MaterialTranslation::EmitDistanceFieldGradient);
}

void UMaterialExpressionDistanceToNearestSurface::Build(FMaterialEmitter& Em)
{
	EmitDistanceFieldExpression(Em, Position, WorldPositionOriginType, &MaterialTranslation::EmitDistanceToNearestSurface);
}

void UMaterialExpressionFresnel::Build(FMaterialEmitter& Em)
{
	FValueRef NormalValue = Em.TryInput(&Normal);	// null when unconnected -> pixel normal

	// Compatibility mode: a connected normal with no value gives no value, like legacy INDEX_NONE.
	if (Em.IsValueMissing(&Normal, NormalValue))
	{
		return;
	}

	Em.Output(0, Em.Fresnel(NormalValue,
		Em.InputDefaultFloat(&ExponentIn, Exponent),
		Em.InputDefaultFloat(&BaseReflectFractionIn, BaseReflectFraction)));
}

void UMaterialExpressionReflectionVectorWS::Build(FMaterialEmitter& Em)
{
	FValueRef NormalValue = Em.TryInput(&CustomWorldNormal);

	// Lightmass reflects about a fixed direction whatever the normal, see FMaterialEmitter::TryEmitBakeReplacement.
	const bool bLightmassExport = Em.IsLightmassExport();

	// Compatibility mode: a connected normal with no value gives no value, like legacy INDEX_NONE.
	if (!bLightmassExport && Em.IsValueMissing(&CustomWorldNormal, NormalValue))
	{
		return;
	}

	if (NormalValue && !bLightmassExport)
	{
		NormalValue = Em.Cast(NormalValue, MIR::FType::MakeFloatVector(3));

		// Ported from HLSL utility function ReflectionAboutCustomWorldNormal
		if (bNormalizeCustomWorldNormal)
		{
			NormalValue = Em.Multiply(NormalValue, Em.Rsqrt(Em.Dot(NormalValue, NormalValue)));
		}

		// Normal * dot(Normal, CameraVector) * 2.0 - CameraVector;
		FValueRef CameraVector = Em.CameraVector();
		Em.Output(0, Em.Subtract(Em.Multiply(NormalValue, Em.Multiply(Em.Dot(NormalValue, CameraVector), Em.ConstantFloat(2.0f))), CameraVector));
	}
	else
	{
		static FName NAME_ReflectionVector("ReflectionVector");
		Em.Output(0, Em.ReflectionVector());
	}
}

void UMaterialExpressionRgbToHsv::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.CastToFloatKind(Em.Input(&Input));

	// Legacy passes scalar and 2D inputs through unconverted
	if (Em.IsCompatibilityMode() && InputValue.IsNotPoison() && InputValue->Type.IsPrimitive() && InputValue->Type.GetPrimitive().NumComponents() < 3)
	{
		Em.Output(0, InputValue);
		return;
	}

	const bool bInputIsColumnVector = InputValue.IsNotPoison() && InputValue->Type.GetPrimitive().IsColumnVector();
	if (bInputIsColumnVector)
	{
		InputValue = Em.Transpose(InputValue);
	}
	
	InputValue = Em.CheckIsVector(InputValue, 3, 4);
	if (InputValue.IsNullOrPoison())
	{
		Em.Output(0, InputValue);
		return;
	}
	
	MIR::FPrimitive Primitive = InputValue->Type.GetPrimitive();

	FValueRef R = Em.Subscript(InputValue, 0);
	FValueRef G = Em.Subscript(InputValue, 1);
	FValueRef B = Em.Subscript(InputValue, 2);

	FValueRef NegOne		= Em.ConstantFloat(-1.0f);
	FValueRef TwoThirds		= Em.Divide(Em.ConstantFloat(2.0f), Em.ConstantFloat(3.0f));
	FValueRef Zero			= Em.ConstantFloat(0.0f);
	FValueRef NegOneThird	= Em.Divide(Em.ConstantFloat(-1.0f), Em.ConstantFloat(3.0f));
	FValueRef Six			= Em.ConstantFloat(6.0f);
	FValueRef Epsilon		= Em.ConstantFloat(1e-10f);

	// P = (G < B) ? float4(B, G, -1.0, 2.0/3.0) : float4(G, B, 0.0, -1.0/3.0)
	FValueRef P = Em.Branch(Em.LessThan(G, B), Em.Vector4(B, G, NegOne, TwoThirds), Em.Vector4(G, B, Zero, NegOneThird));

	FValueRef Px = Em.Subscript(P, 0);
	FValueRef Py = Em.Subscript(P, 1);
	FValueRef Pz = Em.Subscript(P, 2);
	FValueRef Pw = Em.Subscript(P, 3);

	// Q = (R < P.x) ? float4(P.xyw, R) : float4(R, P.yzx)
	FValueRef Q = Em.Branch(Em.LessThan(R, Px), Em.Vector4(Px, Py, Pw, R), Em.Vector4(R, Py, Pz, Px));

	FValueRef Qx = Em.Subscript(Q, 0);
	FValueRef Qy = Em.Subscript(Q, 1);
	FValueRef Qz = Em.Subscript(Q, 2);
	FValueRef Qw = Em.Subscript(Q, 3);

	// Chroma = Q.x - min(Q.w, Q.y)
	FValueRef Chroma = Em.Subtract(Qx, Em.Min(Qw, Qy));

	// Hue = abs((Q.w - Q.y) / (6.0 * Chroma + 1e-10) + Q.z)
	FValueRef Hue = Em.Abs(Em.Add( Em.Divide(Em.Subtract(Qw, Qy), Em.Add(Em.Multiply(Six, Chroma), Epsilon)), Qz));

	// S = Chroma / (Q.x + 1e-10)
	FValueRef S = Em.Divide(Chroma, Em.Add(Qx, Epsilon));

	// Result = float3(Hue, S, Q.x) or float4(Hue, S, Q.x, input.w)
	FValueRef Result;
	if (Primitive.NumComponents() == 4)
	{
		Result = Em.Vector4(Hue, S, Qx, Em.Subscript(InputValue, 3));
	}
	else
	{
		Result = Em.Vector3(Hue, S, Qx);
	}

	if (bInputIsColumnVector)
	{
		Result = Em.Transpose(Result);
	}

	Em.Output(0, Result);
}

void UMaterialExpressionRotateAboutAxis::Build(FMaterialEmitter& Em)
{
	FValueRef Angle = Em.Multiply(Em.Subscript(Em.Input(&RotationAngle), 0), Em.ConstantFloat(2.0f * (float)UE_PI / Period));
	FValueRef Axis = Em.Cast(Em.Input(&NormalizedRotationAxis), MIR::FType::MakeFloatVector(3));
	FValueRef PosOnAxis = Em.Input(&PivotPoint);
	FValueRef Pos = Em.Input(&Position);

	// Math adapted from RotateAboutAxis, but simplified and optimized slightly.  Note that the function returns an offset to
	// the rotated position, not an absolute position, and so the offset will be non-LWC.  This initial subtraction is LWC aware,
	// but we can then use float operations for the remainder (the LWC RotateAboutAxis HLSL function does the same).
	FValueRef PosOffset = Em.Cast(Em.Subtract(Pos, PosOnAxis), MIR::FType::MakeFloatVector(3));

	// Construct orthogonal axes in the plane of rotation.  The UAxis is computed by subtracting the projection of
	// PosOffset along the Axis vector.
	FValueRef UAxis = Em.Subtract(PosOffset, Em.Multiply(Axis, Em.Dot(Axis, PosOffset)));
	FValueRef VAxis = Em.Cross(Axis, UAxis);

	// Rotate the orthogonal axes
	FValueRef CosAngle = Em.Cos(Angle);
	FValueRef SinAngle = Em.Sin(Angle);
	FValueRef R = Em.Add(Em.Multiply(UAxis, CosAngle), Em.Multiply(VAxis, SinAngle));

	// Return the offset from the original position to the rotated position.  The original position in this context
	// is the pre-rotation axis vector.
	Em.Output(0, Em.Subtract(R, UAxis));
}

void UMaterialExpressionRotator::Build(FMaterialEmitter& Em)
{
	// Compatibility mode: a connected input with no value gives no value, like legacy INDEX_NONE.
	FValueRef TimeValue = Em.InputDefault(&Time, [&Em]
	{
		return Em.GameTime();
	});
	if (!TimeValue)
	{
		return;
	}
	TimeValue = Em.Multiply(TimeValue, Em.ConstantFloat(Speed));

	FValueRef BaseCoordinate = Em.InputDefault(&Coordinate, [&Em, this]
	{
		return Em.TexCoord(ConstCoordinate);
	});
	if (!BaseCoordinate)
	{
		return;
	}
	BaseCoordinate = Em.Subtract(BaseCoordinate, Em.ConstantFloat2({ CenterX, CenterY }));

	FValueRef CosValue = Em.Cos(TimeValue);
	FValueRef SinValue = Em.Sin(TimeValue);

	FValueRef Arg1;
	FValueRef Arg2;
	TOptional<MIR::FPrimitive> TimeType = TimeValue.IsNotPoison() ? TimeValue->Type.AsPrimitive() : TOptional<MIR::FPrimitive>{};
	if (Em.IsCompatibilityMode() && TimeType && TimeType->NumComponents() == 2)
	{
		// Compatibility mode: with a float2 time the legacy rows AppendVector(cos, -sin) and AppendVector(sin, cos) are float4,
		// and the dot product with the zero-extended float2 offset only picks up their cos/sin halves.
		FValueRef U = Em.Subscript(BaseCoordinate, 0);
		FValueRef V = Em.Subscript(BaseCoordinate, 1);
		Arg1 = Em.Add(Em.Add(Em.Multiply(Em.Subscript(CosValue, 0), U), Em.Multiply(Em.Subscript(CosValue, 1), V)), Em.ConstantFloat(CenterX));
		Arg2 = Em.Add(Em.Add(Em.Multiply(Em.Subscript(SinValue, 0), U), Em.Multiply(Em.Subscript(SinValue, 1), V)), Em.ConstantFloat(CenterY));
	}
	else
	{
		Arg1 = Em.Add(Em.Subtract(Em.Multiply(CosValue, Em.Subscript(BaseCoordinate, 0)), Em.Multiply(SinValue, Em.Subscript(BaseCoordinate, 1))), Em.ConstantFloat(CenterX));		// cos*U - sin*V + CenterX
		Arg2 = Em.Add(Em.Add     (Em.Multiply(SinValue, Em.Subscript(BaseCoordinate, 0)), Em.Multiply(CosValue, Em.Subscript(BaseCoordinate, 1))), Em.ConstantFloat(CenterY));		// sin*U + cos*V + CenterY
	}

	TOptional<MIR::FPrimitive> BaseType = BaseCoordinate->Type.AsPrimitive();
	if (BaseType && BaseType->NumColumns >= 3)
	{
		Em.Output(0, Em.Vector3(Arg1, Arg2, Em.Subscript(BaseCoordinate, 2)));
	}
	else
	{
		Em.Output(0, Em.Vector2(Arg1, Arg2));
	}
}

void UMaterialExpressionSkyAtmosphereAerialPerspective::Build(FMaterialEmitter& Em)
{
	FValueRef PositionValue = Em.WorldPositionOrDefault(Em.TryInput(&WorldPosition), WorldPositionOriginType);
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, PositionValue));
}

void UMaterialExpressionSkyAtmosphereLightDirection::Build(FMaterialEmitter& Em)
{
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, Em.ConstantInt(LightIndex)));
}

void UMaterialExpressionSkyAtmosphereLightDiskLuminance::Build(FMaterialEmitter& Em)
{
	FValueRef CosHalfDiskRadius = Em.TryInput(&DiskAngularDiameterOverride);
	if (CosHalfDiskRadius)
	{
		// Convert from apex angle (angular diameter) to cosine of the disk radius.
		CosHalfDiskRadius = Em.Cos(Em.Multiply(Em.ConstantFloat(0.5f * float(UE_PI) / 180.0f), CosHalfDiskRadius));
	}
	else
	{
		CosHalfDiskRadius = Em.ConstantFloat(-1.0f);
	}
	// Emit EnergyConservationForOverridenDiscAngle as an bool constant so that it lowers to a literal 'true'/'false', in order to benefit from compiler optimisation.
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, Em.ConstantInt(LightIndex), CosHalfDiskRadius, Em.ConstantBool(EnergyConservationForOverridenDiscAngle)));
}

void UMaterialExpressionSkyAtmosphereLightIlluminance::Build(FMaterialEmitter& Em)
{
	FValueRef PositionValue = Em.WorldPositionOrDefault(Em.TryInput(&WorldPosition), WorldPositionOriginType);
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, PositionValue, Em.ConstantInt(LightIndex)));
}

void UMaterialExpressionSkyAtmosphereLightIlluminanceOnGround::Build(FMaterialEmitter& Em)
{
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, Em.ConstantInt(LightIndex)));
}

void UMaterialExpressionSkyAtmosphereViewLuminance::Build(FMaterialEmitter& Em)
{
	FValueRef WorldDirectionValue = Em.TryInput(&WorldDirection);
	if (!WorldDirectionValue)
	{
		WorldDirectionValue = Em.Multiply(Em.ConstantFloat(-1.0f), Em.CameraVector());
	}
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, WorldDirectionValue));
}

void UMaterialExpressionSkyLightEnvMapSample::Build(FMaterialEmitter& Em)
{
	if (Material && Material->bIsSky)
	{
		UE_LOGF(LogMaterial, Warning, "Using SkyLightEnvMapSample from a IsSky material can result in visual artifact. For instance, if the previous frame capture was super bright, it might leak onto a new frame, e.g. transtion from menu to game.");
	}

	FValueRef DirectionValue = Em.InputDefaultFloat3(&Direction, FVector3f(0.0f, 0.0f, 1.0f));
	FValueRef RoughnessValue = Em.InputDefaultFloat(&Roughness, 0.0f);

	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, DirectionValue, RoughnessValue));
}

void UMaterialExpressionSphereMask::Build(FMaterialEmitter& Em)
{
	FValueRef Arg1 = Em.Input(&A);
	FValueRef Arg2 = Em.Input(&B);

	// 1.0f / max(0.00001f, Radius)
	FValueRef ArgInvRadius = Em.Divide(Em.ConstantFloat(1.0f), Em.Max(Em.ConstantFloat(0.00001f), Em.InputDefaultFloat(&Radius, AttenuationRadius)));

	// 1.0f / max(0.00001fp4, 1.0f - Hardness)
	FValueRef ArgInvHardness = Em.Divide(Em.ConstantFloat(1.0f), Em.Max(Em.ConstantFloat(0.00001f), Em.Subtract(Em.ConstantFloat(1.0f), Em.InputDefaultFloat(&Hardness, HardnessPercent * 0.01f))));

	FValueRef Distance = Em.Length(Em.Subtract(Arg1, Arg2));
	FValueRef NormalizeDistance = Em.Multiply(Distance, ArgInvRadius);
	FValueRef NegNormalizedDistance = Em.Subtract(Em.ConstantFloat(1.0f), NormalizeDistance);
	FValueRef MaskUnclamped = Em.Multiply(NegNormalizedDistance, ArgInvHardness);
	Em.Output(0, Em.Saturate(MaskUnclamped));
}

// Returns whether the character is an ASCII decimal digit.
// Deliberately not FChar::IsDigit, since shader pipeline works with ASCII only source.
static bool IsAsciiDigit(TCHAR Ch)
{
	return Ch >= TEXT('0') && Ch <= TEXT('9');
}

// Returns whether the character is an ASCII letter or digit. 
static bool IsAsciiAlnum(TCHAR Ch)
{
	return IsAsciiDigit(Ch)
		|| (Ch >= TEXT('a') && Ch <= TEXT('z'))
		|| (Ch >= TEXT('A') && Ch <= TEXT('Z'));
}

// Takes a description user string and turns it into a valid C/HLSL identifier.
static FString DescriptionToIdentifier(FStringView Source)
{
	FString Out;
	Out.Reserve(Source.Len());
	// Append an underscore if the source starts by a digit
	if (!Source.IsEmpty() && IsAsciiDigit(Source[0]))
	{
		Out.AppendChar('_');
	}
	for (TCHAR Ch : Source)
	{
		Out.AppendChar(IsAsciiAlnum(Ch) ? Ch : '_');
	}
	return Out;
}

// Custom material output to MIR type conversion.
static MIR::FType CustomMaterialOutputTypeToMIR(FMaterialEmitter& Em, ECustomMaterialOutputType Type)
{
	switch (Type) 
	{
		case CMOT_Float1: return MIR::FType::MakeFloatScalar();
		case CMOT_Float2: return MIR::FType::MakeFloatVector(2);
		case CMOT_Float3: return MIR::FType::MakeFloatVector(3);
		case CMOT_Float4: return MIR::FType::MakeFloatVector(4);
		case CMOT_MaterialAttributes: return Em.GetMaterialAttributesType();
		default: UE_MIR_UNREACHABLE();
	}
}

void UMaterialExpressionCustom::Build(FMaterialEmitter& Em)
{
	using UE::MaterialTranslatorUtils::FCustomHLSLSceneTextureRef;

	// Convert the description to a valid HLSL identifier
	FString Name = DescriptionToIdentifier(Description);

	// Fixup scene texture identifiers, and scan for inline scene-texture helper calls. Each scanned ref becomes a
	// synthetic input-only param below so analyze sets NEEDS_SCENE_TEXTURES + UsedSceneTextures for it.
	TArray<int8> SceneTextureInfo;
	TArray<FCustomHLSLSceneTextureRef> ScannedSceneTextureRefs;
	FString FixedCode = UE::MaterialTranslatorUtils::CustomExpressionSceneTextureInputFixup(this, *Code, SceneTextureInfo, ScannedSceneTextureRefs);

	// Sized to hold an argument for every input-only parameter (expression inputs + synthetic scene-texture refs)
	// plus every input-output parameter (additional outputs, declared "inout" and passed a zero argument below).
	MIR::TTemporaryArray<MIR::FValueRef> InputArgs { Inputs.Num() + ScannedSceneTextureRefs.Num() + AdditionalOutputs.Num() };

	// Prepare a description of the user-defined HLSL function for the emitter.
	MIR::FFunctionHLSLDesc FuncDesc;
	FuncDesc.Name = Name;
	FuncDesc.ReturnType = CustomMaterialOutputTypeToMIR(Em, OutputType);
	FuncDesc.bPure = bPure;
	FuncDesc.Code = FixedCode;
	if (FuncDesc.Code.IsEmpty())
	{
		FuncDesc.Code = Code;
	}
	FuncDesc.Preamble = Preamble;

	// Turn each expression input into an input-only parameter.
	for (int32 i = 0; i < Inputs.Num(); ++i)
	{
		FCustomInput const& Input = Inputs[i];

		if (Input.InputName.IsNone())
		{
			// Ignore this input parameters with "None" name.
			continue;
		}
		
		// Read the input argument
		InputArgs[FuncDesc.NumInputOnlyParams] = Em.CustomHLSLTextureInput(Em.Input(&Input.Input));
		UE_MIR_CHECK(Em, InputArgs[FuncDesc.NumInputOnlyParams]);

		// Compatibility mode: like legacy, a connected input with no value gives the node no value.
		if (!InputArgs[FuncDesc.NumInputOnlyParams])
		{
			return;
		}

		// Is this argument an unused scene texture sample?
		if (SceneTextureInfo.IsValidIndex(i) && SceneTextureInfo[i] == -1)
		{
			// If this parameter samples an unused scene texture, skip the parameter, but still
			// make sure the scene-texture sample is analyzed.
			InputArgs[FuncDesc.NumInputOnlyParams] = Em.Nop(InputArgs[FuncDesc.NumInputOnlyParams]);
		}
		
		// Declare an input-only parameter
		if (!FuncDesc.PushInputOnlyParameter(Input.InputName, InputArgs[FuncDesc.NumInputOnlyParams]->Type))
		{
			UE_MIR_ERROR(Em, TEXT("Too many input/output pins. Custom expressions can have at most %d combined."), MIR::MaxNumFunctionParameters);
		}
	}

	// Append an unused int param per scene texture the code reads, so the analysis marks it used.
	for (int32 i = 0; i < ScannedSceneTextureRefs.Num(); ++i)
	{
		InputArgs[FuncDesc.NumInputOnlyParams] = MaterialTranslation::EmitCustomHLSLSceneTextureUse(Em, ScannedSceneTextureRefs[i]);

		FName SyntheticName(*FString::Printf(TEXT("__MIR_SceneTextureRef_%d"), i));
		if (!FuncDesc.PushInputOnlyParameter(SyntheticName, InputArgs[FuncDesc.NumInputOnlyParams]->Type))
		{
			UE_MIR_ERROR(Em, TEXT("Too many input/output pins. Custom expressions can have at most %d combined."), MIR::MaxNumFunctionParameters);
		}
	}

	// Turn each expression additional output into an input-output parameter.  Declaring output parameters "inout"
	// and zero initializing their value lets custom HLSL code optionally leave some outputs unset without producing
	// uninitialized values, which will fail DXC validation.
	for (FCustomOutput const& AdditionalOutput : AdditionalOutputs)
	{
		// Ignore output parameters with "None" name.
		if (AdditionalOutput.OutputName.IsNone())
		{
			continue;
		}

		const MIR::FType OutputParamType = CustomMaterialOutputTypeToMIR(Em, AdditionalOutput.OutputType);

		// The argument slot for this input-output parameter (the input-only parameters precede it).
		const uint32 ArgIndex = FuncDesc.NumInputOnlyParams + FuncDesc.NumInputOutputParams;

		if (!FuncDesc.PushInputOutputParameter(AdditionalOutput.OutputName, OutputParamType))
		{
			UE_MIR_ERROR(Em, TEXT("Too many input/output pins. Custom expressions can have at most %d combined."), MIR::MaxNumFunctionParameters);
		}

		// Zero initialize the incoming argument value.
		InputArgs[ArgIndex] = Em.ConstantDefault(OutputParamType);
	}

	// Generate the array of additional defines
	MIR::TTemporaryArray<MIR::FFunctionHLSLDefine> Defines{ AdditionalDefines.Num() };
	for (int32 i = 0; i < AdditionalDefines.Num(); ++i)
	{
		if (AdditionalDefines[i].DefineName.IsEmpty())
		{
			UE_MIR_ERROR(Em, TEXT("Define with index '%d' has no valid name."), i);
		}

		if (AdditionalDefines[i].DefineValue.IsEmpty())
		{
			UE_MIR_ERROR(Em, TEXT("Define with index '%d' has no valid value."), i);
		}

		Defines[i] = { AdditionalDefines[i].DefineName, AdditionalDefines[i].DefineValue };
	}
	FuncDesc.Defines = Defines;

	// Generate the array of additional includes
	MIR::TTemporaryArray<FStringView> Includes{ IncludeFilePaths.Num() };
	for (int32 i = 0; i < IncludeFilePaths.Num(); ++i)
	{
		if (IncludeFilePaths[i].IsEmpty())
		{
			UE_MIR_ERROR(Em, TEXT("Include with index '%d' has no valid value."), i);
		}

		Includes[i] = IncludeFilePaths[i];
	}

	FuncDesc.Includes = Includes;

	// Declare the HLSL function with the description we generated
	MIR::FFunction* Func = Em.FunctionHLSL(FuncDesc);

	// Pass arguments for every input parameter: the input-only parameters followed by the input-output parameters
	// (the latter carrying the zero-initialized incoming values prepared above).
	FValueRef Call = Em.Call(Func, { InputArgs.GetData(), (int32)Func->NumInputAndOutputParams });

	// Output the call return value through the first output pin
	Em.Output(0, Call);

	// Output the additional outputs through subsequent output pins
	for (uint32 i = 0; i < Func->GetNumOutputParameters(); ++i)
	{
		Em.Output(i + 1, Em.CallParameterOutput(Call, i));
	}
}

void UMaterialExpressionBounds::Build(FMaterialEmitter& Em)
{
	// Select between 3 different sets of 4 outputs (half, full, min, max), depending on bounds type.  Check that enum matches order in BaseMaterialExpressions.ini.
	static_assert(MEILB_InstanceLocal == 0);
	static_assert(MEILB_ObjectLocal == 1);
	static_assert(MEILB_PreSkinnedLocal == 2);

	int32 OutputOffset = Type * 4;
	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, OutputOffset + 0));
	Em.Output(1, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, OutputOffset + 1));
	Em.Output(2, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, OutputOffset + 2));
	Em.Output(3, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, OutputOffset + 3));
}

void UMaterialExpressionBumpOffset::Build(FMaterialEmitter& Em)
{
	FValueRef HeightRatioArg = Em.Cast(Em.InputDefaultFloat(&HeightRatioInput, HeightRatio), MIR::FType::MakeFloatScalar());

	FValueRef TexCoordArg = Em.InputDefault(&Coordinate, [&Em, this]
	{
		return Em.TexCoord(ConstCoordinate);
	});

	Em.Output(0,
		Em.Add(
			Em.Multiply(
				Em.Swizzle(MaterialTranslation::EmitTransformVector(Em, Em.CameraVector(), MCB_World, MCB_Tangent, false, nullptr, nullptr), MIR::FSwizzleMask(MIR::EVectorComponent::X, MIR::EVectorComponent::Y)),
				Em.Add(
					Em.Multiply(
						HeightRatioArg,
						Em.Cast(Em.Input(&Height), MIR::FType::MakeFloatScalar())
					),
					Em.Multiply(Em.ConstantFloat(-ReferencePlane), HeightRatioArg)
				)
			),
			TexCoordArg
		)
	);
}

void UMaterialExpressionDynamicParameter::Build(FMaterialEmitter& Em)
{
	FValueRef Result = Em.DynamicParameter(ParameterIndex, FVector4f(DefaultValue.R, DefaultValue.G, DefaultValue.B, DefaultValue.A));
	UE_MIR_CHECK(Em, Result);

	Em.Output(0, Em.Subscript(Result, 0));
	Em.Output(1, Em.Subscript(Result, 1));
	Em.Output(2, Em.Subscript(Result, 2));
	Em.Output(3, Em.Subscript(Result, 3));
	Em.Output(4, Em.Swizzle(Result, MIR::FSwizzleMask::XYZ()));		// RGB
	Em.Output(5, Result);											// RGBA
}

void UMaterialExpressionNoise::Build(FMaterialEmitter& Em)
{
	FValueRef PositionInputValue = Em.TryInput(&Position);

	// Compatibility mode: a connected position with no value gives no value, like legacy INDEX_NONE.
	if (Em.IsValueMissing(&Position, PositionInputValue))
	{
		return;
	}

	FValueRef PositionInput = Em.WorldPositionOrDefault(PositionInputValue, WorldPositionOriginType);

	if (WorldPositionOriginType == EPositionOrigin::CameraRelative)
	{
		// LWC_TODO: add support for translated world positions in the corresponding HLSL function
		PositionInput = MaterialTranslation::EmitTransformVector(Em, PositionInput, MCB_TranslatedWorld, MCB_World, true, {}, {});
	}

	MaterialTranslation::FNoiseParams Params;
	Params.Function = NoiseFunction;
	Params.Quality = Quality;
	Params.Levels = Levels;
	Params.LevelScale = LevelScale;
	Params.bTurbulence = bTurbulence;
	Params.Scale = Scale;
	Params.OutputMin = OutputMin;
	Params.OutputMax = OutputMax;
	Params.bTiling = bTiling;
	Params.RepeatSize = static_cast<float>(RepeatSize);
	const FValueRef FilterWidthValue = Em.InputDefaultFloat(&FilterWidth, 0.0f);
	if (Em.IsValueMissing(&FilterWidth, FilterWidthValue))
	{
		return;
	}
	Em.Output(0, MaterialTranslation::EmitNoise(Em, PositionInput, FilterWidthValue, Params));
}

void UMaterialExpressionVectorNoise::Build(FMaterialEmitter& Em)
{
	FValueRef PositionInputValue = Em.TryInput(&Position);

	// Compatibility mode: a connected position with no value gives no value, like legacy INDEX_NONE.
	if (Em.IsValueMissing(&Position, PositionInputValue))
	{
		return;
	}

	FValueRef PositionInput = Em.WorldPositionOrDefault(PositionInputValue, WorldPositionOriginType);

	if (WorldPositionOriginType == EPositionOrigin::CameraRelative)
	{
		// LWC_TODO: add support for translated world positions in the corresponding HLSL function
		PositionInput = MaterialTranslation::EmitTransformVector(Em, PositionInput, MCB_TranslatedWorld, MCB_World, true, {}, {});
	}

	Em.Output(0, MaterialTranslation::EmitVectorNoise(Em, PositionInput, NoiseFunction, Quality, bTiling, static_cast<float>(TileSize)));
}

void UMaterialExpressionPanner::Build(FMaterialEmitter& Em)
{
	FValueRef TimeArg = Em.TryInput(&Time);
	if (TimeArg)
	{
		TimeArg = Em.Cast(TimeArg, MIR::FType::MakeFloatScalar());
	}
	else if (!Em.IsCompatibilityMode() || !Em.IsInputConnected(&Time))
	{
		// A connected time with no value keeps no value in the compatibility mode, like legacy INDEX_NONE.
		TimeArg = Em.GameTime();
	}

	FValueRef SpeedVectorArg = Em.InputDefaultFloat2(&Speed, FVector2f(SpeedX, SpeedY));

	// TODO:  When preshaders get implemented, the original translator generates a unique "PeriodicHint" preshader op for this expression,
	//        which attempts to do math at higher precision to avoid accuracy issues as GameTime increases.  We'll want to add that logic here,
	//        or consider making preshader math involving game time automatically run at high precision across the board (naturally solving
	//        precision issues even outside this specific expression).

	SpeedVectorArg = Em.Multiply(TimeArg, SpeedVectorArg);
	if (bFractionalPart)
	{
		SpeedVectorArg = Em.Frac(SpeedVectorArg);
	}

	FValueRef TexCoordArg = Em.InputDefault(&Coordinate, [&Em, this]
	{
		return Em.TexCoord((int32)ConstCoordinate);
	});

	Em.Output(0, Em.Add(SpeedVectorArg, TexCoordArg));
}

void UMaterialExpressionParticlePositionWS::Build(FMaterialEmitter& Em)
{
	int32 ExternalCodeIndex = OriginType == EPositionOrigin::Absolute ? 0 : 1;
	MIR::FType ResultType = OriginType == EPositionOrigin::Absolute ? MIR::FType::MakeDoubleVector(3) : MIR::FType::MakeFloatVector(3);

	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, ExternalCodeIndex));
}

void UMaterialExpressionPerInstanceCustomData::Build(FMaterialEmitter& Em)
{
	FValueRef DataIndexArgument = Em.ConstantInt(DataIndex);
	FValueRef DefaultArgument = Em.InputDefaultFloat(&DefaultValue, ConstDefaultValue);

	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, DataIndexArgument, DefaultArgument));
}

void UMaterialExpressionPerInstanceCustomData3Vector::Build(FMaterialEmitter& Em)
{
	FValueRef DataIndexArgument = Em.ConstantInt(DataIndex);
	FValueRef DefaultArgument = Em.InputDefaultFloat3(&DefaultValue, FVector3f(ConstDefaultValue.R, ConstDefaultValue.G, ConstDefaultValue.B));

	Em.Output(0, MaterialExpressionExternalCodeBase_EmitExtern(Em, *this, 0, DataIndexArgument, DefaultArgument));
}

void UMaterialExpressionPreviousFrameSwitch::Build(FMaterialEmitter& Em)
{
	FValueRef CurrentFrameValue;
	FValueRef PreviousFrameValue;
	if (Em.IsCompatibilityMode())
	{
		// Compatibility mode: legacy silently drops unconnected nodes instead of erroring.  Because this is passed through Em.Branch
		// below, we need to return zero instead of Poison, because the latter will eliminate connected nodes paired with unconnected, by
		// forcing the entire Branch result to Poison.  This won't necessarily produce identical results if fed through downstream math,
		// but works for the sample material where the error was produced, where it's connected directly to a material output.  To make
		// this work identically, we would need to separately translate entire material outputs for each previous frame state (where a
		// switch is present), as the legacy translator does, and adding that doesn't seem worthwhile to solve this rare error.
		CurrentFrameValue = Em.TryInput(&CurrentFrame);
		PreviousFrameValue = Em.TryInput(&PreviousFrame);
		CurrentFrameValue = CurrentFrameValue ? CurrentFrameValue : Em.ConstantZero(MIR::EScalarKind::Float);
		PreviousFrameValue = PreviousFrameValue ? PreviousFrameValue : Em.ConstantZero(MIR::EScalarKind::Float);
	}
	else
	{
		CurrentFrameValue = Em.Input(&CurrentFrame);
		PreviousFrameValue = Em.Input(&PreviousFrame);
	}
	UE_MIR_CHECK(Em, CurrentFrameValue, PreviousFrameValue);

	Em.Output(0, Em.Branch(Em.IsPreviousFrame(), PreviousFrameValue, CurrentFrameValue));
}

void UMaterialExpressionHairAttributes::Build(FMaterialEmitter& Em)
{
	const FValueRef Attributes = Em.HairAttributes(bUseTangentSpace);
	for (int32 Index = 0; Index < MaterialTranslation::GetHairAttributesAggregate()->Attributes.Num(); ++Index)
	{
		Em.Output(Index, Em.Subscript(Attributes, Index));
	}
}

void UMaterialExpressionHairColor::Build(FMaterialEmitter& Em)
{
	const FValueRef MelaninValue = Em.InputDefaultFloat(&Melanin, 0.5f);
	const FValueRef RednessValue = Em.InputDefaultFloat(&Redness, 0.0f);
	const FValueRef DyeColorValue = Em.InputDefaultFloat3(&DyeColor, FVector3f(1.f, 1.f, 1.f));
	Em.Output(0, Em.HairColor(MelaninValue, RednessValue, DyeColorValue));
}

void UMaterialExpressionMapARPassthroughCameraUV::Build(FMaterialEmitter& Em)
{
	FValueRef UV = Em.Input(&Coordinates);
	UE_MIR_CHECK(Em, UV);
	Em.Output(0, Em.MapARPassthroughCameraUV(UV));
}

void UMaterialExpressionSwitch::Build(FMaterialEmitter& Em)
{
	FValueRef CompiledDefault = Em.InputDefaultFloat(&Default, ConstDefault);
	UE_MIR_CHECK(Em, CompiledDefault);

	// If no other inputs, just return the default
	if (Inputs.Num() == 0)
	{
		Em.Output(0, CompiledDefault);
		return;
	}

	// Only the "x" component of the switch value is used.
	FValueRef CompiledSwitchValue = Em.InputDefaultFloat(&SwitchValue, ConstSwitchValue);
	UE_MIR_CHECK(Em, CompiledSwitchValue);

	// Compatibility mode: like legacy, a connected input with no value gives the switch no value.
	if (!CompiledDefault || !CompiledSwitchValue)
	{
		return;
	}

	if (CompiledSwitchValue->Type.IsVector())
	{
		CompiledSwitchValue = Em.Subscript(CompiledSwitchValue, 0);
	}

	// Compile the inputs.
	TArray<FValueRef> CompiledInputs;
	CompiledInputs.SetNumUninitialized(Inputs.Num());

	for (int32 i = 0; i < Inputs.Num(); i++)
	{
		CompiledInputs[i] = Em.Input(&Inputs[i].Input);
		UE_MIR_CHECK(Em, CompiledInputs[i]);	// Make sure inputs are connected.
		if (!CompiledInputs[i])
		{
			return;
		}
	}

	// Compatibility mode: the legacy translator compiles the switch once per material attribute, so when mixed with
	// MaterialAttributes inputs a primitive input stands in for every attribute.
	if (Em.IsCompatibilityMode())
	{
		bool bHasMaterialAttributesInput = Em.IsMaterialAttributes(CompiledDefault->Type);
		for (const FValueRef& CompiledInput : CompiledInputs)
		{
			bHasMaterialAttributesInput |= Em.IsMaterialAttributes(CompiledInput->Type);
		}

		if (bHasMaterialAttributesInput)
		{
			if (CompiledDefault->Type.IsPrimitive())
			{
				CompiledDefault = BroadcastPrimitiveToMaterialAttributes(Em, CompiledDefault);
			}
			for (FValueRef& CompiledInput : CompiledInputs)
			{
				if (CompiledInput->Type.IsPrimitive())
				{
					CompiledInput = BroadcastPrimitiveToMaterialAttributes(Em, CompiledInput);
				}
			}
		}
	}

	// Get common type of inputs.  Done as a separate loop, to avoid spurious errors for unconnected inputs, which otherwise also produce "No common type" errors.
	MIR::FType CommonType = CompiledDefault->Type;
	for (int32 i = 0; i < Inputs.Num(); i++)
	{
		UE_MIR_CHECK(Em, Em.GetCommonType(CommonType, CompiledInputs[i]->Type, CommonType));	// Make sure inputs have a valid common type.
	}

	// If the switch value is a constant, we can directly pass the corresponding input as the result.
	const MIR::FConstant* CompiledSwitchValueConstant = CompiledSwitchValue->As<MIR::FConstant>();
	if (CompiledSwitchValueConstant)
	{
		int32 InputIndex = 0;
		switch (CompiledSwitchValue->Type.AsPrimitive()->ScalarKind)
		{
		case MIR::EScalarKind::Boolean:	InputIndex = CompiledSwitchValueConstant->Boolean ? 1 : 0;  break;
		case MIR::EScalarKind::Integer:		InputIndex = CompiledSwitchValueConstant->Integer;  break;
		case MIR::EScalarKind::Float:	InputIndex = FMath::FloorToInt(CompiledSwitchValueConstant->Float);  break;
		case MIR::EScalarKind::Double:	InputIndex = (int32)FMath::FloorToInt(CompiledSwitchValueConstant->Double);  break;
		default:  UE_MIR_UNREACHABLE();
		}

		if (Inputs.IsValidIndex(InputIndex))
		{
			Em.Output(0, Em.Cast(CompiledInputs[InputIndex], CommonType));
		}
		else
		{
			Em.Output(0, Em.Cast(CompiledDefault, CommonType));
		}
		return;
	}

	// Floor the switch value if it's a float, to prepare for comparisons.
	if (CompiledSwitchValue->Type.IsAnyFloat())
	{
		CompiledSwitchValue = Em.Floor(CompiledSwitchValue);
	}

	// Generate a switch statement as a chain of if..else branches.  We scan backwards, so the comparisons end up in order,
	// factoring in that each Branch is a parent of the previous Branch, and so the last Branch added is the first that gets
	// executed.  The first previous Branch (final else case) starts out as the default.
	FValueRef PreviousBranch = Em.Cast(CompiledDefault, CommonType);

	for (int32 i = Inputs.Num() - 1; i >= 0; i--)
	{
		PreviousBranch = Em.Branch(Em.Equals(CompiledSwitchValue, Em.ConstantInt(i)), Em.Cast(CompiledInputs[i], CommonType), PreviousBranch);
	}

	Em.Output(0, PreviousBranch);
}

void UMaterialExpressionTangentOutput::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.CastToFloat(Em.Input(&Input), 3);
	Em.SetCustomOutputs(TEXTVIEW("TangentOutput"), { &InputValue, 1 }, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionBentNormalCustomOutput::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.CastToFloat(Em.Input(&Input), 3);
	Em.SetCustomOutputs(TEXTVIEW("BentNormal"), { &InputValue, 1 }, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionClearCoatNormalCustomOutput::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.CastToFloat(Em.Input(&Input), 3);
	Em.SetCustomOutputs(TEXTVIEW("ClearCoatBottomNormal"), { &InputValue, 1 }, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionFirstPersonOutput::Build(FMaterialEmitter& Em)
{
	FValueRef InputValue = Em.CastToFloat(Em.InputDefaultFloat(&FirstPersonInterpolationAlpha, ConstFirstPersonInterpolationAlpha), 1);
	Em.SetCustomOutputs(TEXTVIEW("FirstPersonOutput"), { &InputValue, 1 }, EMaterialOutputFrequency::PerVertex);
	FMaterialModuleData::Get(Em.GetModule()).CompilationOutput.bModifiesMeshPosition = true;
}

void UMaterialExpressionMainDirectionalLight::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.MainDirectionalLightIlluminance());
	Em.Output(1, Em.MainDirectionalLightDirection());
}

void UMaterialExpressionMotionVectorWorldOffsetOutput::Build(FMaterialEmitter& Em)
{
	// Compatibility mode: legacy silently drops unconnected nodes instead of erroring.
	FValueRef SourceValue = Em.IsCompatibilityMode() ? Em.TryInput(&Input) : Em.Input(&Input);
	FValueRef InputValue = Em.CastToFloat(SourceValue, 3);
	Em.SetCustomOutputs(TEXTVIEW("MotionVectorWorldOffsetOutput"), { &InputValue, 1 }, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionTemporalResponsivenessOutput::Build(FMaterialEmitter& Em)
{
	// Compatibility mode: legacy silently drops unconnected nodes instead of erroring.
	FValueRef SourceValue = Em.IsCompatibilityMode() ? Em.TryInput(&Input) : Em.Input(&Input);
	FValueRef InputValue = Em.CastToFloat(SourceValue, 1);
	Em.SetCustomOutputs(TEXTVIEW("TemporalResponsivenessOutput"), { &InputValue, 1 }, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionOutlineLerp::Build(FMaterialEmitter& Em)
{
	FString Error;
	if (!ValidatePlacement(Error))
	{
		Em.Output(0, Em.Error(Error));
		return;
	}

	const FValueRef Zero = Em.ConstantFloat(0.0f);
	const FValueRef One = Em.ConstantFloat(1.0f);
	const FValueRef Epsilon = Em.ConstantFloat(0.001f);

	const FValueRef S = Em.CastToFloat(Em.Input(&SceneColor), 3);
	const FValueRef M = Em.Saturate(Em.CastToFloat(Em.Input(&Outline), 1));

	const UE::Math::TVector4<float> LuminanceFactorsDefault(LuminanceFactors.R, LuminanceFactors.G, LuminanceFactors.B, LuminanceFactors.A);
	const FValueRef LuminanceFactorsUniform = Em.NamedPrimitiveUniform(GetLuminanceFactorsParameterName(), Em.ConstantFloat4(LuminanceFactorsDefault));
	const FValueRef LuminanceFactorsParameter = Em.Swizzle(LuminanceFactorsUniform, MIR::FSwizzleMask::XYZ());
	const FValueRef DesaturationFractionParameter = Em.NamedPrimitiveUniform(GetDesaturationFractionParameterName(), Em.ConstantFloat(DesaturationFraction));
	const FValueRef LineScaleMaxParameter = Em.Max(Em.NamedPrimitiveUniform(GetLineScaleMaxParameterName(), Em.ConstantFloat(LineScaleMax)), Epsilon);
	const FValueRef FocusFadeRadiusParameter = Em.NamedPrimitiveUniform(GetFocusFadeRadiusParameterName(), Em.ConstantFloat(FocusFadeRadius));

	const FValueRef LineScaleInput = Em.CastToFloat(Em.InputDefaultFloat(&LineScale, ConstLineScale), 1);
	const FValueRef K = Em.Max(Em.Min(LineScaleInput, LineScaleMaxParameter), Zero);

	const FValueRef Gray = Em.Dot(S, LuminanceFactorsParameter);
	const FValueRef B = Em.Multiply(K, Em.Lerp(S, Gray, DesaturationFractionParameter));
	const FValueRef Full = Em.Max(Em.Lerp(B, S, M), Zero);

	const FValueRef Depth = MaterialTranslation::EmitSceneDepthSample(Em, {}, false);
	const FValueRef CocRadius = Em.ExternFromMaterialDecl(GetDefault<UMaterialExpressionDepthOfFieldFunction>()->ExternalCodeIdentifiers[0],
		{ Depth, Em.ConstantInt((MIR::TInteger)TDOF_CircleOfConfusionRadius) });
	const FValueRef Unfocused = Em.Saturate(Em.Divide(Em.Abs(CocRadius), Em.Max(FocusFadeRadiusParameter, Epsilon)));
	const FValueRef Sharp = Em.Select(Em.GreaterThan(FocusFadeRadiusParameter, Zero), Em.Subtract(One, Unfocused), One);

	// The line goes through the upscaler's outline path unless Bypass is set; the focus fade only scales the baked color.
	const FValueRef BypassValue = Em.CastToFloat(Em.InputDefaultFloat(&Bypass, 0.0f), 1);
	const FValueRef PathShare = Em.Select(Em.GreaterThanOrEquals(BypassValue, Em.ConstantFloat(0.5f)), Zero, One);
	const FValueRef LineShare = Em.Multiply(PathShare, Em.Subtract(One, M));
	const FValueRef Baked = Em.Max(Em.Lerp(S, Full, Em.Subtract(One, Em.Multiply(Sharp, PathShare))), Zero);
	const FValueRef SideM = Em.Subtract(One, LineShare);
	const FValueRef SideC = Em.Saturate(Em.Multiply(LineShare, Em.Divide(K, LineScaleMaxParameter)));
	const FValueRef SideResponsive = Em.Saturate(Em.CastToFloat(Em.InputDefaultFloat(&Responsive, 0.0f), 1));

	const FValueRef SideOutputs[4] = { Baked, SideM, SideC, SideResponsive };
	Em.SetCustomOutputs(TEXTVIEW("OutlineLerpOutput"), SideOutputs, EMaterialOutputFrequency::PerPixel);
	Em.Output(0, Full);
}

void UMaterialExpressionSingleLayerWaterMaterialOutput::Build(FMaterialEmitter& Em)
{
	FValueRef ScatteringCoefficientsValue = Em.TryInput(&ScatteringCoefficients);
	FValueRef AbsorptionCoefficientsValue = Em.TryInput(&AbsorptionCoefficients);
	FValueRef PhaseGValue = Em.TryInput(&PhaseG);

	// Compatibility mode: like legacy, the defaults only replace disconnected inputs (a connected input with no value
	// gets no getter), and the error tests connectivity.
	const bool bCompatibility = Em.IsCompatibilityMode();
	bool bHasScatteringCoefficients = bCompatibility ? Em.IsInputConnected(&ScatteringCoefficients) : (bool)ScatteringCoefficientsValue;
	const bool bHasAbsorptionCoefficients = bCompatibility ? Em.IsInputConnected(&AbsorptionCoefficients) : (bool)AbsorptionCoefficientsValue;
	const bool bHasPhaseG = bCompatibility ? Em.IsInputConnected(&PhaseG) : (bool)PhaseGValue;

	if (!bHasScatteringCoefficients && !bHasAbsorptionCoefficients && !bHasPhaseG && !Substrate::IsSubstrateEnabled())
	{
		// This node has no output pins to forward the error through: flow it out of the first
		// custom output slot instead, so it reports when the custom output is analyzed.
		ScatteringCoefficientsValue = Em.Error(TEXTVIEW("No inputs to Single Layer Water Material."));
		bHasScatteringCoefficients = true;
	}

	// Generates function names GetSingleLayerWaterMaterialOutput{index} used in BasePixelShader.usf.
	FValueRef OutputValues[] = 
	{
		bHasScatteringCoefficients ? Em.CastToFloat(ScatteringCoefficientsValue, 3) : Em.ConstantFloat3({ 0.f, 0.f, 0.f }),
		bHasAbsorptionCoefficients ? Em.CastToFloat(AbsorptionCoefficientsValue, 3) : Em.ConstantFloat3({ 0.f, 0.f, 0.f }),
		bHasPhaseG ? Em.CastToFloat(PhaseGValue, 1) : Em.ConstantFloat(0.f),
		Em.CastToFloat(Em.InputDefaultFloat(&ColorScaleBehindWater, 1.f), 1),
	};
	Em.SetCustomOutputs(TEXTVIEW("SingleLayerWaterMaterialOutput"), OutputValues, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionSubsurfaceMediumMaterialOutput::Build(FMaterialEmitter& Em)
{
	FValueRef OutputValues[] =
	{
		Em.CastToFloat(Em.TryInput(&MeanFreePath), 3),
		Em.CastToFloat(Em.TryInput(&ScatteringDistribution), 1),
	};
	Em.SetCustomOutputs(TEXTVIEW("SubsurfaceMediumMaterialOutput"), OutputValues, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionThinTranslucentMaterialOutput::Build(FMaterialEmitter& Em)
{
	FValueRef OutputValues[] =
	{
		Em.CastToFloat(Em.InputDefaultFloat3(&TransmittanceColor, {0.5f, 0.5f, 0.5f}), 3),
		Em.CastToFloat(Em.InputDefaultFloat(&SurfaceCoverage, 1.0f), 1),
	};
	Em.SetCustomOutputs(TEXTVIEW("ThinTranslucentMaterialOutput"), OutputValues, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionVolumetricAdvancedMaterialOutput::Build(FMaterialEmitter& Em)
{
	FValueRef OutputValues[] =
	{
		Em.CastToFloat(Em.InputDefaultFloat(&PhaseG, ConstPhaseG), 1),
		Em.CastToFloat(Em.InputDefaultFloat(&PhaseG2, ConstPhaseG2), 1),
		Em.CastToFloat(Em.InputDefaultFloat(&PhaseBlend, ConstPhaseBlend), 1),
		Em.CastToFloat(Em.InputDefaultFloat(&MultiScatteringContribution, ConstMultiScatteringContribution), 1),
		Em.CastToFloat(Em.InputDefaultFloat(&MultiScatteringOcclusion, ConstMultiScatteringOcclusion), 1),
		Em.CastToFloat(Em.InputDefaultFloat(&MultiScatteringEccentricity, ConstMultiScatteringEccentricity), 1),
		Em.CastToFloat(Em.InputDefaultFloat4(&ConservativeDensity, FVector4f{ 1.0f, 1.0f, 1.0f, 0.0f }), 4),
	};

	// ConservativeDensity (index 6) is read in the cloud ray march loop, so its getter must evaluate it in its own entry point rather than reading a cached field.
	const bool DedicatedEntryPointFlags[] = { false, false, false, false, false, false, true };
	Em.SetCustomOutputs(TEXTVIEW("VolumetricAdvancedMaterialOutput"), OutputValues, EMaterialOutputFrequency::PerPixel, DedicatedEntryPointFlags);

	FMaterialModuleData::FVolumetricAdvancedOutput& Settings = FMaterialModuleData::Get(Em.GetModule()).VolumetricAdvancedOutputs.FindOrAdd(this);
	Settings.bEvaluatePhaseOncePerSample = GetEvaluatePhaseOncePerSample();
	Settings.bGrayScaleMaterial = bGrayScaleMaterial;
	Settings.bRayMarchVolumeShadow = bRayMarchVolumeShadow;
	Settings.bClampMultiScatteringContribution = bClampMultiScatteringContribution;
	Settings.bConservativeDensity = ConservativeDensity.IsConnected();
	Settings.bGroundContribution = bGroundContribution;
	Settings.MultiScatteringApproximationOctaveCount = GetMultiScatteringApproximationOctaveCount();
}

void UMaterialExpressionAbsorptionMediumMaterialOutput::Build(FMaterialEmitter& Em)
{
	FValueRef OutputValues[] =
	{
		Em.CastToFloat(Em.InputDefaultFloat3(&TransmittanceColor, { 1.0f, 1.0f, 1.0f }), 3),
	};
	Em.SetCustomOutputs(TEXTVIEW("AbsorptionMediumMaterialOutput"), OutputValues, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionDecalDerivative::Build(FMaterialEmitter& Em)
{
	UE_MIR_CHECK(Em, Em.CheckMaterialDomainIsAnyOf({ MD_DeferredDecal }));

	Em.Output(0, Em.DecalDDX());
	Em.Output(1, Em.DecalDDY());
}

void UMaterialExpressionDecalMipmapLevel::Build(FMaterialEmitter& Em)
{
	UE_MIR_CHECK(Em, Em.CheckMaterialDomainIsAnyOf({ MD_DeferredDecal }));

	FValueRef TextureSizeValue = Em.CastToFloat(Em.InputDefaultFloat2(&TextureSize, { ConstWidth, ConstHeight }), 2);
	BuildMaterialExpressionExternalCodeBase(Em, *this, TextureSizeValue);
}

void UMaterialExpressionDepthOfFieldFunction::Build(FMaterialEmitter& Em)
{
	FValueRef DepthValue = Em.CastToFloat(Em.TryInput(&Depth), 1);

	// Compatibility mode: like legacy, only a disconnected depth uses the pixel depth.
	if (!DepthValue && !Em.IsValueMissing(&Depth, DepthValue))
	{
		DepthValue = Em.PixelDepth();
	}

	UE_MIR_CHECK(Em, DepthValue);
	BuildMaterialExpressionExternalCodeBase(Em, *this, DepthValue, Em.ConstantInt((MIR::TInteger)FunctionValue));
}

void UMaterialExpressionDistanceCullFade::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.DistanceCullFade());
}

void UMaterialExpressionGIReplace::Build(FMaterialEmitter& Em)
{
	FValueRef DefaultValue = Em.Input(&Default);
	UE_MIR_CHECK(Em, DefaultValue);

	// Lightmass computes static indirect lighting. Otherwise StaticIndirect is unused, but still built like the legacy
	// translator does, so errors in it fail the material.
	FValueRef StaticIndirectValue = Em.InputDefault(&StaticIndirect, DefaultValue);
	if (Em.IsLightmassExport())
	{
		Em.Output(0, StaticIndirectValue);
		return;
	}

	FValueRef LocalDynamicIndirectValue = Em.InputDefault(&DynamicIndirect, DefaultValue);
	FValueRef GIReplaceStateValue = Em.GIReplaceState();

	Em.Output(0, Em.Branch(GIReplaceStateValue, LocalDynamicIndirectValue, DefaultValue));
}

void UMaterialExpressionHsvToRgb::Build(FMaterialEmitter& Em)
{
    FValueRef InputValue = Em.CastToFloatKind(Em.Input(&Input));

	// Legacy passes scalar and 2D inputs through unconverted
	if (Em.IsCompatibilityMode() && InputValue.IsNotPoison() && InputValue->Type.IsPrimitive() && InputValue->Type.GetPrimitive().NumComponents() < 3)
	{
		Em.Output(0, InputValue);
		return;
	}

	const bool bInputIsColumnVector = InputValue.IsNotPoison() && InputValue->Type.GetPrimitive().IsColumnVector();
	if (bInputIsColumnVector)
	{
		InputValue = Em.Transpose(InputValue);
	}
	
	InputValue = Em.CheckIsVector(InputValue, 3, 4);
	if (InputValue.IsNullOrPoison())
	{
		Em.Output(0, InputValue);
		return;
	}

    MIR::FPrimitive Primitive = *InputValue->Type.AsPrimitive();

    FValueRef H = Em.Subscript(InputValue, 0);
    FValueRef S = Em.Subscript(InputValue, 1);
    FValueRef V = Em.Subscript(InputValue, 2);

    FValueRef One   = Em.ConstantFloat(1.0f);
    FValueRef Two   = Em.ConstantFloat(2.0f);
    FValueRef Three = Em.ConstantFloat(3.0f);
    FValueRef Four  = Em.ConstantFloat(4.0f);
    FValueRef Six   = Em.ConstantFloat(6.0f);

    FValueRef HTimesSix = Em.Multiply(H, Six);

    // R = abs(H * 6 - 3) - 1;
    FValueRef R = Em.Subtract(Em.Abs(Em.Subtract(HTimesSix, Three)), One);

    // G = 2 - abs(H * 6 - 2);
    FValueRef G = Em.Subtract(Two, Em.Abs(Em.Subtract(HTimesSix, Two)));

    // B = 2 - abs(H * 6 - 4);
    FValueRef B = Em.Subtract(Two, Em.Abs(Em.Subtract(HTimesSix, Four)));

    // RGB = saturate(float3(R, G, B));
    FValueRef RGB = Em.Saturate(Em.Vector3(R, G, B));

    // RGB = ((RGB - 1) * S + 1) * V;
    RGB = Em.Multiply(
        Em.Add(Em.Multiply(Em.Subtract(RGB, One), S), One),
        V
    );

    if (Primitive.NumComponents() == 4)
    {
        RGB = Em.Vector4(RGB, Em.Subscript(InputValue, 3));
    }

	if (bInputIsColumnVector)
    {
        RGB = Em.Transpose(RGB);
    }

    Em.Output(0, RGB);
}

void UMaterialExpressionMaterialProxyReplace::Build(FMaterialEmitter& Em)
{
	// Material bakes render the input meant for flattened material proxies, such as HLODs.
	Em.Output(0, Em.Input(Em.IsMaterialExport() ? &MaterialProxy : &Realtime));
}

void UMaterialExpressionPathTracingBufferTexture::Build(FMaterialEmitter& Em)
{
	Em.OutputsWithComponentMask(MaterialTranslation::EmitPathTracingBufferTextureSample(Em, PathTracingBufferTextureId, Em.TryInput(&Coordinates)));
}

void UMaterialExpressionPostVolumeUserFlagTest::Build(FMaterialEmitter& Em)
{
	FValueRef BitIndexValue = Em.TryInput(&BitIndex); 

	// Compatibility mode: like legacy, only a disconnected bit index uses the constant.
	if (!BitIndexValue && !Em.IsValueMissing(&BitIndex, BitIndexValue))
	{
		BitIndexValue = Em.ConstantInt(ConstBitIndex);
	}

	Em.Output(0, Em.PostVolumeUserFlagTest(BitIndexValue));
}

void UMaterialExpressionPreSkinnedLocalBounds::Build(FMaterialEmitter& Em)
{
	UE_MIR_CHECK(Em, Em.CheckMaterialDomainIsAnyOf( { MD_Surface, MD_Volume }));

	Em.Output(0, Em.PreSkinnedLocalBoundsHalf()); // Half extents
	Em.Output(1, Em.PreSkinnedLocalBoundsFull()); // Full extents
	Em.Output(2, Em.PreSkinnedLocalBoundsMin());  // Min point
	Em.Output(3, Em.PreSkinnedLocalBoundsMax());  // Max point
}

static void EmitRayOrPathTracingQualitySwitch(FMaterialEmitter& Em, FValueRef IsTraced, FValueRef NormalValue, FValueRef TracedValue)
{
	if (!NormalValue && !TracedValue)
	{
		// Compatibility mode: like legacy, inputs with no value give no value.
		if (Em.IsCompatibilityMode())
		{
			return;
		}
		UE_MIR_ERROR(Em, TEXT("Neither Normal nor PathTraced inputs are provided."));
	}

	FValueRef OutputValue;
	if (!NormalValue)
	{
		OutputValue = TracedValue;
	}
	else if (!TracedValue)
	{
		OutputValue = NormalValue;
	}
	else
	{
		OutputValue = Em.Branch(IsTraced, TracedValue, NormalValue);
	}

	Em.Output(0, OutputValue);
}

void UMaterialExpressionRayTracingQualitySwitch::Build(FMaterialEmitter& Em)
{
	FValueRef NormalValue = Em.TryInput(&Normal);
	FValueRef RayTracedValue = FDataDrivenShaderPlatformInfo::GetSupportsRayTracing(Em.GetShaderPlatform()) ? Em.TryInput(&RayTraced) : FValueRef{};
	EmitRayOrPathTracingQualitySwitch(Em, Em.IsRayTracingQuality(), NormalValue, RayTracedValue);
}

void UMaterialExpressionPathTracingQualitySwitch::Build(FMaterialEmitter& Em)
{
	FValueRef NormalValue = Em.TryInput(&Normal);
	FValueRef PathTracedValue = Em.TryInput(&PathTraced);
	EmitRayOrPathTracingQualitySwitch(Em, Em.IsPathTracingQuality(), NormalValue, PathTracedValue);
}

void UMaterialExpressionPathTracingRayTypeSwitch::Build(FMaterialEmitter& Em)
{
	FValueRef MainValue = Em.Input(&Main);
	UE_MIR_CHECK(Em, MainValue);

	// compile all arguments (its ok if some of these are not connected, the will default to using Main)
	FValueRef ShadowValue = Em.TryInput(&Shadow);
	FValueRef DiffuseValue = Em.TryInput(&IndirectDiffuse);
	FValueRef SpecularValue = Em.TryInput(&IndirectSpecular);
	FValueRef VolumeValue = Em.TryInput(&IndirectVolume);

	// The later ray types take precedence, like the legacy translator.
	using EPathTracingRayType = FMaterialEmitter::EPathTracingRayType;
	FValueRef OutputValue;
	OutputValue = Em.Branch(Em.IsPathTracingRayType(EPathTracingRayType::Shadow), ShadowValue ? ShadowValue : MainValue, MainValue);
	OutputValue = Em.Branch(Em.IsPathTracingRayType(EPathTracingRayType::IndirectDiffuse), DiffuseValue ? DiffuseValue : MainValue, OutputValue);
	OutputValue = Em.Branch(Em.IsPathTracingRayType(EPathTracingRayType::IndirectSpecular), SpecularValue ? SpecularValue : MainValue, OutputValue);
	OutputValue = Em.Branch(Em.IsPathTracingRayType(EPathTracingRayType::IndirectVolume), VolumeValue ? VolumeValue : MainValue, OutputValue);

	Em.Output(0, OutputValue);
}

void UMaterialExpressionBindlessSwitch::Build(FMaterialEmitter& Em)
{
	// Compatibility mode: legacy compiles the selected input unchecked, so a missing value just propagates.
	const bool bCompatibility = Em.IsCompatibilityMode();
	FValueRef OutputValue;
	switch (FShaderPlatformConfig::GetBindlessConfiguration(Em.GetShaderPlatform()))
	{
		// With RayTracing only ray tracing shaders are bindless, and the material is translated once for all shaders, so
		// take Default, like legacy, which never translates at a ray tracing frequency.
		case ERHIBindlessConfiguration::Disabled:
		case ERHIBindlessConfiguration::RayTracing:
			OutputValue = bCompatibility ? Em.TryInput(&Default) : Em.Input(&Default);
			break;
		case ERHIBindlessConfiguration::Minimal:
		case ERHIBindlessConfiguration::All:
			OutputValue = bCompatibility ? Em.TryInput(&Bindless) : Em.Input(&Bindless);
			break;
	}
	Em.Output(0, OutputValue);
}

// Reads the physics field Target, of the type OutputType (see MaterialTranslation::EmitPhysicsField).
static FValueRef EmitPhysicsFieldOfType(FMaterialEmitter& Em, FValueRef InWorldPosition, EFieldOutputType OutputType, int32 Target, bool bSample)
{
	// TODO: add physics field sampling to mobile
	if (Em.GetFeatureLevel() == ERHIFeatureLevel::ES3_1)
	{
		return OutputType == Field_Output_Vector ? Em.ConstantFloat3({ 0.0f, 0.0f, 0.0f }) : Em.ConstantFloat(0.0f);
	}
	if (const FValueRef Error = Em.CheckFeatureLevelIsAtLeast(ERHIFeatureLevel::SM5))
	{
		return Error;
	}

	// LWC_TODO: LWC aware physics field
	const FValueRef Position = Em.Cast(InWorldPosition ? InWorldPosition : Em.WorldPosition(WPT_Default), MIR::FType::MakeFloatVector(3));
	const TCHAR* Code = OutputType == Field_Output_Vector
		? (bSample ? TEXT("MatPhysicsField_SamplePhysicsVectorField($0, $1)") : TEXT("MatPhysicsField_EvalPhysicsVectorField($0, $1)"))
		: OutputType == Field_Output_Scalar
		? (bSample ? TEXT("MatPhysicsField_SamplePhysicsScalarField($0, $1)") : TEXT("MatPhysicsField_EvalPhysicsScalarField($0, $1)"))
		: (bSample ? TEXT("MatPhysicsField_SamplePhysicsIntegerField($0, $1)") : TEXT("MatPhysicsField_EvalPhysicsIntegerField($0, $1)"));
	const MIR::EExternSimpleType Type = OutputType == Field_Output_Vector ? MIR::EExternSimpleType::Float3 : MIR::EExternSimpleType::Float1;
	return Em.Extern<MIR::FExternSimpleHLSL>({ Type, Code }, Position, Em.ConstantInt(Target));
}

FValueRef MaterialTranslation::EmitPhysicsField(FMaterialEmitter& Em, FValueRef WorldPosition, EFieldVectorType Target, bool bSample)
{
	return EmitPhysicsFieldOfType(Em, WorldPosition, Field_Output_Vector, Target, bSample);
}

FValueRef MaterialTranslation::EmitPhysicsField(FMaterialEmitter& Em, FValueRef WorldPosition, EFieldScalarType Target, bool bSample)
{
	return EmitPhysicsFieldOfType(Em, WorldPosition, Field_Output_Scalar, Target, bSample);
}

FValueRef MaterialTranslation::EmitPhysicsField(FMaterialEmitter& Em, FValueRef WorldPosition, EFieldIntegerType Target, bool bSample)
{
	return EmitPhysicsFieldOfType(Em, WorldPosition, Field_Output_Integer, Target, bSample);
}

// Position defaults to the pixel's.
template <typename TFieldTarget>
static FValueRef EmitProcessPhysicsField(FMaterialEmitter& Em, FExpressionInput* PositionInput, EPositionOrigin PositionOriginType, TFieldTarget Target, const bool bSampleField)
{
	FValueRef PositionValue = Em.TryInput(PositionInput);

	// Compatibility mode: a connected position with no value gives no value, like legacy INDEX_NONE, but on mobile, where the
	// field reads zero whatever the position.
	if (Em.IsValueMissing(PositionInput, PositionValue) && Em.GetFeatureLevel() != ERHIFeatureLevel::ES3_1)
	{
		return {};
	}

	// LWC_TODO: support translated-world coordinates
	if (PositionValue && PositionOriginType == EPositionOrigin::CameraRelative)
	{
		PositionValue = MaterialTranslation::EmitTransformVector(Em, PositionValue, MCB_TranslatedWorld, MCB_World, true, {}, {});
	}
	else if (!PositionValue && PositionOriginType == EPositionOrigin::CameraRelative)
	{
		PositionValue = MaterialTranslation::EmitTransformVector(Em, Em.WorldPosition(WPT_CameraRelative), MCB_TranslatedWorld, MCB_World, true, {}, {});
	}
	return MaterialTranslation::EmitPhysicsField(Em, PositionValue, Target, bSampleField);
}

void UMaterialExpressionSamplePhysicsIntegerField::Build(FMaterialEmitter& Em)
{
	Em.Output(0, EmitProcessPhysicsField(Em, &WorldPosition, WorldPositionOriginType, FieldTarget.GetValue(), true));
}

void UMaterialExpressionSamplePhysicsScalarField::Build(FMaterialEmitter& Em)
{
	Em.Output(0, EmitProcessPhysicsField(Em, &WorldPosition, WorldPositionOriginType, FieldTarget.GetValue(), true));
}

void UMaterialExpressionSamplePhysicsVectorField::Build(FMaterialEmitter& Em)
{
	Em.Output(0, EmitProcessPhysicsField(Em, &WorldPosition, WorldPositionOriginType, FieldTarget.GetValue(), true));
}

void UMaterialExpressionEvalPhysicsIntegerField::Build(FMaterialEmitter& Em)
{
	Em.Output(0, EmitProcessPhysicsField(Em, &WorldPosition, WorldPositionOriginType, FieldTarget.GetValue(), false));
}

void UMaterialExpressionEvalPhysicsScalarField::Build(FMaterialEmitter& Em)
{
	Em.Output(0, EmitProcessPhysicsField(Em, &WorldPosition, WorldPositionOriginType, FieldTarget.GetValue(), false));
}

void UMaterialExpressionEvalPhysicsVectorField::Build(FMaterialEmitter& Em)
{
	Em.Output(0, EmitProcessPhysicsField(Em, &WorldPosition, WorldPositionOriginType, FieldTarget.GetValue(), false));
}

void UMaterialExpressionSobol::Build(FMaterialEmitter& Em)
{
	const FValueRef CellValue = Em.InputDefaultFloat2(&Cell, { 0.f, 0.f });
	const FValueRef IndexValue = Em.InputDefaultInt(&Index, ConstIndex);
	const FValueRef SeedValue = Em.InputDefaultFloat2(&Seed, { (float)ConstSeed.X, (float)ConstSeed.Y });
	Em.Output(0, MaterialTranslation::EmitSobol(Em, CellValue, IndexValue, SeedValue));
}

void UMaterialExpressionSpeedTree::Build(FMaterialEmitter& Em)
{
	FValueRef GeometryValue = Em.InputDefaultInt(&GeometryInput, GeometryType);
	FValueRef WindValue = Em.InputDefaultInt(&WindInput, WindType);
	FValueRef LODValue = Em.InputDefaultInt(&LODInput, LODType);
	FValueRef ExtraBendValue = Em.TryInput(&ExtraBendWS);

	// Compatibility mode: like legacy, connectivity enables the extra bend, and a connected input with no value bends by zero.
	const bool bUseExtraBend = Em.IsCompatibilityMode() ? Em.IsInputConnected(&ExtraBendWS) : (bool)ExtraBendValue;
	Em.Output(0, Em.SpeedTree(GeometryValue, WindValue, LODValue, BillboardThreshold, bUseExtraBend, ExtraBendValue, bAccurateWindVelocities));
}

void UMaterialExpressionSRGBColorToWorkingColorSpace::Build(FMaterialEmitter& Em)
{
	FValueRef ColorValue = Em.Input(&Input);
	UE_MIR_CHECK(Em, ColorValue);
	if (ColorValue)
	{
		Em.Output(0, Em.SRGBColorToWorkingColorSpace(ColorValue));
	}
}

void UMaterialExpressionTemporalSobol::Build(FMaterialEmitter& Em)
{
	const FValueRef IndexValue = Em.InputDefaultInt(&Index, ConstIndex);
	const FValueRef SeedValue = Em.InputDefaultFloat2(&Seed, { (float)ConstSeed.X, (float)ConstSeed.Y });
	Em.Output(0, MaterialTranslation::EmitTemporalSobol(Em, IndexValue, SeedValue));
}

void UMaterialExpressionNeuralNetworkInput::Build(FMaterialEmitter& Em)
{
	int32 CodeInput = INDEX_NONE;
	bool bUseTextureAsInput = NeuralIndexType == ENeuralIndexType::NIT_TextureIndex;

	FValueRef CoordinatesValue = Em.TryInput(&Coordinates);

	// Compatibility mode: like legacy, only a disconnected input uses the viewport UV.
	if (Em.IsCompatibilityMode() ? Em.IsInputConnected(&Coordinates) : (bool)CoordinatesValue)
	{
		if (bUseTextureAsInput)
		{
			CoordinatesValue = Em.Swizzle(CoordinatesValue, MIR::FSwizzleMask { MIR::EVectorComponent::Y, MIR::EVectorComponent::Z, MIR::EVectorComponent::W });
			CoordinatesValue = Em.Vector4(Em.ConstantFloat(-1.0f), CoordinatesValue);
		}
	}
	else
	{
		FValueRef ViewportUV = Em.ViewportUV();
		float     BatchIndex = bUseTextureAsInput ? -1.0f : 0.0f;
		CoordinatesValue     = Em.Vector4(Em.ConstantFloat2({ BatchIndex, 0.0f }), ViewportUV);
	}

	FValueRef OutputValues[] =
	{
		CoordinatesValue, 
		Em.CastToFloat(Em.InputDefaultFloat3(&Input0, { 0.5f, 0.5f, 0.5f }), 3), 
		Em.CastToFloat(Em.InputDefaultFloat(&Mask, 1.0f), 1)
	};

	Em.SetCustomOutputs(TEXTVIEW("NeuralInput"), OutputValues, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionNeuralNetworkOutput::Build(FMaterialEmitter& Em)
{
	UE_MIR_CHECK(Em, Em.CheckMaterialDomainIsAnyOf({ MD_PostProcess }));

	FValueRef ViewportUV = Em.CastToFloat(Em.TryInput(&Coordinates), 2);
	UE_MIR_CHECK(Em, ViewportUV);

	FValueRef BufferIndex = ViewportUV;

	if (!ViewportUV)
	{
		ViewportUV = Em.ViewportUV();
		BufferIndex = Em.Vector(Em.ConstantFloat2({ 0.0f, 0.0f }), ViewportUV);
	}

	BufferIndex = Em.CastToFloat(BufferIndex, 4);

	struct FNeuralNetworkOutputExtern
	{
		const TCHAR* Code;

		MIR::FExternInfo GetInfo() const
		{
			return {
				.Name = TEXT("NeuralNetworkOutputExtern"),
				.Type = MIR::FType::MakeFloatVector(4),
				.Flags = MIR::EExternFlags::Inline | MIR::EExternFlags::ZeroDifferentials | MIR::EExternFlags::Pure,
				.EstimatedTextureSamples = 1,
			};
		}

		void Analyze(MIR::FExternAnalysisContext& Context)
		{
			FMaterialModuleData::Get(*Context.Module).CompilationOutput.bUsedWithNeuralNetworks = true;
		}

		void ToHLSL(MIR::FExternPrinterHLSL& Printer) const
		{
			Printer << Code;
		}
	};
	
	Em.Output(0, Em.Extern<FNeuralNetworkOutputExtern>({ TEXT("NeuralTextureOutput(Parameters, $0)") }, ViewportUV));
	Em.Output(1, Em.Extern<FNeuralNetworkOutputExtern>({ TEXT("NeuralBufferOutput(Parameters, $0)") }, BufferIndex));
}

void UMaterialExpressionVertexInterpolator::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.VertexInterpolator(Em.Input(&Input)));
}

#endif // WITH_EDITOR
