// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

class FMaterialCompiler;
class UMaterialFunction;
class UMaterialInterface;
struct FFunctionExpressionOutput;
struct FPropertyChangedEvent;

// The parts of UMaterialFunction that need Engine: the preview material, the material graph the editor shows, and the legacy
// translator's compile. They are defined in MaterialExpressions.cpp, and the Engine material build host forwards to them.
// MaterialBuild's FMaterialFunctionEditorEvents reads the rest of the expression graph.
namespace UE::Materials::Private
{
#if WITH_EDITOR
	void MaterialFunction_PostEditChangePropertyImpl(UMaterialFunction& Function, FPropertyChangedEvent& PropertyChangedEvent);
	UMaterialInterface* MaterialFunction_GetPreviewMaterialImpl(UMaterialFunction& Function);
	bool MaterialFunction_ValidateFunctionUsageImpl(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output);
	int32 MaterialFunction_CompileImpl(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output);
#endif // WITH_EDITOR
}
