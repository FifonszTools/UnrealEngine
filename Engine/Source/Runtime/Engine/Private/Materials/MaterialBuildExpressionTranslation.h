// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "Materials/MaterialExpressionAbs.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionAntialiasedTextureMask.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionCameraVectorWS.h"
#include "Materials/MaterialExpressionClamp.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCosine.h"
#include "Materials/MaterialExpressionDivide.h"
#include "Materials/MaterialExpressionDotProduct.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"
#include "Materials/MaterialExpressionFloor.h"
#include "Materials/MaterialExpressionFrac.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionMax.h"
#include "Materials/MaterialExpressionMin.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionNormalize.h"
#include "Materials/MaterialExpressionOneMinus.h"
#include "Materials/MaterialExpressionPanner.h"
#include "Materials/MaterialExpressionPixelNormalWS.h"
#include "Materials/MaterialExpressionPower.h"
#include "Materials/MaterialExpressionReroute.h"
#include "Materials/MaterialExpressionSaturate.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSine.h"
#include "Materials/MaterialExpressionSmoothStep.h"
#include "Materials/MaterialExpressionStep.h"
#include "Materials/MaterialExpressionSubtract.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureObject.h"
#include "Materials/MaterialExpressionTextureObjectParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameterCube.h"
#include "Materials/MaterialExpressionTextureSampleParameterSubUV.h"
#include "Materials/MaterialExpressionTextureSampleTranslation.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionTranslation.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#endif // WITH_EDITOR

#include "MaterialBuildExpressionTranslation.generated.h"

class FMaterialCompiler;
class FMaterialEmitter;
struct FSubstrateMaterialInfo;
struct FSubstrateOperator;
struct FSubstrateTranslatorDataInterface;

// The legacy translation of MaterialBuild's expression classes, which needs Engine's legacy compiler. The bodies are in
// MaterialExpressions.cpp.

#if WITH_EDITOR

UPARTIAL(UMaterialExpressionAbs)
struct FMaterialExpressionAbsTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionAdd)
struct FMaterialExpressionAddTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionAppendVector)
struct FMaterialExpressionAppendVectorTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionClamp)
struct FMaterialExpressionClampTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionComponentMask)
struct FMaterialExpressionComponentMaskTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionConstant)
struct FMaterialExpressionConstantTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionConstant3Vector)
struct FMaterialExpressionConstant3VectorTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionCosine)
struct FMaterialExpressionCosineTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionMax)
struct FMaterialExpressionMaxTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionMin)
struct FMaterialExpressionMinTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionPanner)
struct FMaterialExpressionPannerTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionSine)
struct FMaterialExpressionSineTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionSmoothStep)
struct FMaterialExpressionSmoothStepTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionStep)
struct FMaterialExpressionStepTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionTime)
struct FMaterialExpressionTimeTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionDivide)
struct FMaterialExpressionDivideTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionDotProduct)
struct FMaterialExpressionDotProductTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionExternalCodeBase)
struct FMaterialExpressionExternalCodeBaseTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionCameraVectorWS)
struct FMaterialExpressionCameraVectorWSTranslation : public FMaterialExpressionExternalCodeBaseTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionFresnel)
struct FMaterialExpressionFresnelTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionNormalize)
struct FMaterialExpressionNormalizeTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionPixelNormalWS)
struct FMaterialExpressionPixelNormalWSTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionFloor)
struct FMaterialExpressionFloorTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionFrac)
struct FMaterialExpressionFracTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionFunctionInput)
struct FMaterialExpressionFunctionInputTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GatherSubstrateMaterialInfo(FSubstrateMaterialInfo& SubstrateMaterialInfo, int32 OutputIndex) override;

private:
	/** Compiles the input's Preview connection, or its PreviewValue when Preview is not connected. */
	int32 CompilePreviewValue(FMaterialCompiler* Compiler);
};

UPARTIAL(UMaterialExpressionFunctionOutput)
struct FMaterialExpressionFunctionOutputTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionLinearInterpolate)
struct FMaterialExpressionLinearInterpolateTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionMaterialFunctionCall)
struct FMaterialExpressionMaterialFunctionCallTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GatherSubstrateMaterialInfo(FSubstrateMaterialInfo& SubstrateMaterialInfo, int32 OutputIndex) override;
	virtual FSubstrateOperator* SubstrateGenerateMaterialTopologyTree(FSubstrateTranslatorDataInterface& SubstrateTranslatorData, UMaterialExpression* Parent, int32 OutputIndex) override;

	/**
	 * Links the called function's inputs to the call's inputs and enters the call's parameter scope. Compiler may be null
	 * when only marching the graph, e.g. to gather the Substrate topology. Undo with UnlinkFunctionFromCaller.
	 */
	void LinkFunctionIntoCaller(FMaterialCompiler* Compiler);
	void UnlinkFunctionFromCaller(FMaterialCompiler* Compiler);

	/** Enters and leaves the call's parameter scope in Compiler, for layer and blend calls. Does nothing for a null Compiler or a global call. */
	void PushParameterOwner(FMaterialCompiler* Compiler);
	void PopParameterOwner(FMaterialCompiler* Compiler);
};

UPARTIAL(UMaterialExpressionMultiply)
struct FMaterialExpressionMultiplyTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionNamedRerouteDeclaration)
struct FMaterialExpressionNamedRerouteDeclarationTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionNamedRerouteUsage)
struct FMaterialExpressionNamedRerouteUsageTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionOneMinus)
struct FMaterialExpressionOneMinusTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionPower)
struct FMaterialExpressionPowerTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionReroute)
struct FMaterialExpressionRerouteTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionSaturate)
struct FMaterialExpressionSaturateTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionScalarParameter)
struct FMaterialExpressionScalarParameterTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionSubtract)
struct FMaterialExpressionSubtractTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionTextureCoordinate)
struct FMaterialExpressionTextureCoordinateTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionTextureObject)
struct FMaterialExpressionTextureObjectTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

/**
 * The legacy translation of UMaterialExpressionTextureSampleParameter and its subclasses. The subclasses' own Compile
 * overrides check their inputs and then call this one.
 */
UPARTIAL(UMaterialExpressionTextureSampleParameter)
struct FMaterialExpressionTextureSampleParameterTranslation : public FMaterialExpressionTextureSampleTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

// The subclasses of UMaterialExpressionTextureSampleParameter, after the translation they override.

UPARTIAL(UMaterialExpressionAntialiasedTextureMask)
struct FMaterialExpressionAntialiasedTextureMaskTranslation : public FMaterialExpressionTextureSampleParameterTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionTextureObjectParameter)
struct FMaterialExpressionTextureObjectParameterTranslation : public FMaterialExpressionTextureSampleParameterTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionTextureSampleParameterCube)
struct FMaterialExpressionTextureSampleParameterCubeTranslation : public FMaterialExpressionTextureSampleParameterTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionTextureSampleParameterSubUV)
struct FMaterialExpressionTextureSampleParameterSubUVTranslation : public FMaterialExpressionTextureSampleParameterTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionVectorParameter)
struct FMaterialExpressionVectorParameterTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

#endif // WITH_EDITOR
