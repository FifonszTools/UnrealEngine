// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"

class FMaterialCompiler;
class FMaterialEmitter;
class UClass;
class UMaterialExpression;
struct FExpressionInput;
struct FGuid;
struct FMaterialAttributesInput;
struct FPackageFileVersion;
struct FPropertyChangedEvent;
struct FSubstrateOperator;

// The parts of the UMaterialExpression and expression input bodies that need the legacy material compiler, the material
// IR emitter, the material editor graph, the expression settings or a concrete expression class. They are defined in
// MaterialExpressionHostImpl.cpp, and the Engine material build host forwards to them.
namespace UE::Materials::Private
{
#if WITH_EDITOR
	void MaterialExpression_ReorderMaterialAttributeInputsImpl(UMaterialExpression& Expression, const FPackageFileVersion& UEVer, int32 RenderObjVer, int32 UE5MainVer);
	int32 MaterialCompiler_ErrorImpl(FMaterialCompiler& Compiler, const TCHAR* Message);
	FSubstrateOperator* MaterialExpression_SubstrateTopologyFromCompilerImpl(UMaterialExpression& Expression, FMaterialCompiler& Compiler, UMaterialExpression* Parent, int32 OutputIndex);
	void MaterialExpression_BuildUnsupportedImpl(UMaterialExpression& Expression, FMaterialEmitter& Emitter);
	int32 ExpressionInput_CompileImpl(FExpressionInput& Input, FMaterialCompiler& Compiler);
	int32 MaterialInput_CompileWithDefaultImpl(FMaterialAttributesInput& Input, FMaterialCompiler& Compiler, const FGuid& AttributeID);
	bool IsExpressionClassPermittedImpl(const UClass& Class);
	void MaterialExpression_PostEditChangePropertyImpl(UMaterialExpression& Expression, FPropertyChangedEvent& PropertyChangedEvent);
	bool MaterialExpression_GetGraphNodeTitleImpl(const UMaterialExpression& Expression, FString& OutTitle);
#endif // WITH_EDITOR
}
