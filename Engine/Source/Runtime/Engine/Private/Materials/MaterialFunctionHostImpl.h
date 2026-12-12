// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Templates/Function.h"

class FArchive;
class FMaterialCompiler;
class UMaterialFunction;
class UMaterialFunctionInterface;
class UMaterialFunctionMaterialLayerBlend;
class UMaterialInterface;
struct FFunctionExpressionInput;
struct FFunctionExpressionOutput;
struct FPropertyChangedEvent;

// The parts of UMaterialFunction that read its expression graph. They are defined in MaterialExpressions.cpp, next to the
// expression types they use, and the Engine material build host forwards to them.
namespace UE::Materials::Private
{
#if WITH_EDITORONLY_DATA
	void MaterialFunction_PreSaveEditorOnlyImpl(UMaterialFunction& Function);
	void MaterialFunction_PostLoadEditorOnlyImpl(UMaterialFunction& Function);
	bool MaterialFunction_IsDependentImpl(UMaterialFunction& Function, UMaterialFunctionInterface* OtherFunction);
	bool MaterialFunction_IterateDependentFunctionsImpl(const UMaterialFunction& Function, TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate);
	void MaterialFunctionLayerBlend_PostLoadEditorOnlyImpl(UMaterialFunctionMaterialLayerBlend& Blend);
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
	void MaterialFunction_SerializeEditorImpl(UMaterialFunction& Function, FArchive& Ar);
	void MaterialFunction_PostEditChangePropertyImpl(UMaterialFunction& Function, FPropertyChangedEvent& PropertyChangedEvent);
	void MaterialFunction_RefreshCallNodesForCookImpl(UMaterialFunction& Function);
	UMaterialInterface* MaterialFunction_GetPreviewMaterialImpl(UMaterialFunction& Function);
	void MaterialFunction_UpdateInputOutputTypesImpl(UMaterialFunction& Function);
	void MaterialFunction_UpdateFromFunctionResourceImpl(UMaterialFunction& Function);
	void MaterialFunction_GetInputsAndOutputsImpl(const UMaterialFunction& Function, TArray<FFunctionExpressionInput>& OutInputs, TArray<FFunctionExpressionOutput>& OutOutputs);
	bool MaterialFunction_ValidateFunctionUsageImpl(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output);
	int32 MaterialFunction_CompileImpl(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output);
	void MaterialFunction_LinkIntoCallerImpl(UMaterialFunction& Function, const TArray<FFunctionExpressionInput>& CallerInputs);
	void MaterialFunction_UnlinkFromCallerImpl(UMaterialFunction& Function);
	bool MaterialFunction_HasFlippedCoordinatesImpl(const UMaterialFunction& Function);
#endif // WITH_EDITOR
}
