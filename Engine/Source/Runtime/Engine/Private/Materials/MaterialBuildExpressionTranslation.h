// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionReroute.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTranslation.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#endif // WITH_EDITOR

#include "MaterialBuildExpressionTranslation.generated.h"

class FMaterialCompiler;
class FMaterialEmitter;
struct FSubstrateMaterialInfo;
struct FSubstrateOperator;
struct FSubstrateTranslatorDataInterface;

// The translation of MaterialBuild's expression classes, which needs the legacy compiler and the material IR emitter; both are
// Engine's. The Compile bodies are in MaterialExpressions.cpp and the Build bodies in MaterialExpressionsToMIR.cpp.

#if WITH_EDITOR

UPARTIAL(UMaterialExpressionConstant)
struct FMaterialExpressionConstantTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
};

UPARTIAL(UMaterialExpressionConstant3Vector)
struct FMaterialExpressionConstant3VectorTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
};

UPARTIAL(UMaterialExpressionFunctionInput)
struct FMaterialExpressionFunctionInputTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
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
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
};

UPARTIAL(UMaterialExpressionMaterialFunctionCall)
struct FMaterialExpressionMaterialFunctionCallTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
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
	virtual void Build(FMaterialEmitter& Emitter) override;
};

UPARTIAL(UMaterialExpressionNamedRerouteDeclaration)
struct FMaterialExpressionNamedRerouteDeclarationTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
};

UPARTIAL(UMaterialExpressionNamedRerouteUsage)
struct FMaterialExpressionNamedRerouteUsageTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
};

UPARTIAL(UMaterialExpressionReroute)
struct FMaterialExpressionRerouteTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
};

UPARTIAL(UMaterialExpressionScalarParameter)
struct FMaterialExpressionScalarParameterTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
};

UPARTIAL(UMaterialExpressionVectorParameter)
struct FMaterialExpressionVectorParameterTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void Build(FMaterialEmitter& Emitter) override;
};

#endif // WITH_EDITOR
