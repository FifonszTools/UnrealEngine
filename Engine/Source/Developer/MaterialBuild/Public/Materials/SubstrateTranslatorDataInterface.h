// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Misc/Guid.h"

class UMaterialExpression;
struct FExpressionInput;
struct FMaterialShadingModelField;
struct FScalarMaterialInput;
struct FSubstrateOperator;

// This interface is needed so that the SubstrateTranslatorData can be passed around in material expression
struct FSubstrateTranslatorDataInterface
{
	virtual void Errorf(const FString& Format) = 0;

	virtual FMaterialShadingModelField GetMaterialShadingModels() = 0;


	virtual FGuid SubstrateTreeStackGetPathUniqueId() = 0;
	virtual FGuid SubstrateTreeStackGetParentPathUniqueId() = 0;
	virtual bool GetSubstrateTreeOutOfStackDepthOccurred() = 0;

	virtual int32 SubstrateThicknessStackGetThicknessIndex() = 0;
	virtual int32 SubstrateThicknessStackPush(class UMaterialExpression* Expression, FScalarMaterialInput* Input) = 0;
	virtual int32 SubstrateThicknessStackPush(class UMaterialExpression* Expression, FExpressionInput* Input) = 0;
	virtual void SubstrateThicknessStackPop() = 0;
	struct FSubstrateThicknessExpression
	{
		FExpressionInput* ExpressionInput = nullptr;
		FScalarMaterialInput* MaterialInput = nullptr;
	};
	virtual FSubstrateThicknessExpression* SubstrateThicknessStackGetExpression(int32 Index) = 0;

	virtual FGuid SubstrateTreeStackPush(UMaterialExpression* Expression, uint32 InputIndex) = 0;
	virtual void SubstrateTreeStackPop() = 0;

	virtual FSubstrateOperator& SubstrateCompilationRegisterOperator(int32 OperatorType, FGuid SubstrateExpressionGuid, FGuid ChildMaterialExpressionGuid, class UMaterialExpression* Parent, FGuid SubstrateParentExpressionGuid, bool bUseParameterBlending = false) = 0;
	virtual FSubstrateOperator& SubstrateGetDefaultBSDFOperator(FGuid MaterialExpressionGuid, class UMaterialExpression* Parent) = 0;
	virtual FSubstrateOperator& SubstrateCompilationGetOperator(FGuid SubstrateExpressionGuid) = 0;
	virtual FSubstrateOperator* SubstrateCompilationGetOperatorFromIndex(int32 OperatorIndex) = 0;

	virtual class FMaterialCompiler* GetCompilerLegacy() = 0;

	virtual void PushFunction(class FMaterialFunctionCompileState* FunctionState) = 0;
	virtual void PopFunction() = 0;
};
