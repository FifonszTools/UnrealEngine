// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTranslation.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#endif // WITH_EDITOR

#include "MaterialBuildExpressionTranslation.generated.h"

class FMaterialCompiler;
class FMaterialEmitter;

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

UPARTIAL(UMaterialExpressionMultiply)
struct FMaterialExpressionMultiplyTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;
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
