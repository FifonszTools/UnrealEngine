// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialAttributeDefinitions.h"

#define UE_API ENGINE_API

class UMaterialExpression;
class UMaterialExpressionCustomOutput;
class UMaterialInterface;
enum EMaterialShadingModel : int;
struct FMaterialShadingModelField;
template <typename T> struct TObjectPtr;

/**
 * Material property to attribute data mappings, with the parts that need the material compiler, the expressions or a material.
 * The definitions themselves are in RenderAssets' FMaterialAttributeDefinitions.
 */
class FMaterialAttributeDefinitionMap : public FMaterialAttributeDefinitions
{
public:
	/** Sets the blend function and custom output expression classes of the definitions, which are Engine types. Called at engine pre-init. */
	static void RegisterEngineParts();

#if WITH_EDITORONLY_DATA
	/** Compiles the default value of a material attribute */
	static UE_API int32 CompileDefaultValue(const FMaterialAttributeDefinition& Attribute, FMaterialCompiler* Compiler);

	/** Compiles the default expression for a material attribute */
	static UE_API int32 CompileDefaultExpression(FMaterialCompiler* Compiler, EMaterialProperty Property);

	/** Compiles the default expression for a material attribute */
	static UE_API int32 CompileDefaultExpression(FMaterialCompiler* Compiler, const FGuid& AttributeID);
#endif // WITH_EDITORONLY_DATA

	/** Returns the display name of a material attribute, accounting for overrides based on properties of a given material */
	static UE_API FText GetDisplayNameForMaterial(EMaterialProperty Property, const UMaterialInterface* Material);

	/** Returns the display name of a material attribute, accounting for overrides based on properties of a given material */
	static UE_API FText GetDisplayNameForMaterial(const FGuid& AttributeID, const UMaterialInterface* Material);

#if WITH_EDITOR
	/** Returns a bitmask of all attributes/properties that are set via Set/MakeMaterialAttribute expressions, taking material function calls into account */
	static UE_API uint64 GetConnectedMaterialAttributesBitmask(TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions);
	/** Returns a bitmask of all attributes/properties that are set via Set/MakeMaterialAttribute expressions, taking material function calls into account */
	static UE_API uint64 GetConnectedMaterialAttributesBitmask(TConstArrayView<UMaterialExpression*> Expressions);
	/** Returns a bitmask of all supported custom output attributes in the given array of custom output expressions */
	static UE_API uint64 GetCustomOutputNodesBitmask(TConstArrayView<UMaterialExpressionCustomOutput*> Expressions);
#endif

private:
	// Helper functions to determine display name based on shader model, material domain, etc.
	static FText GetAttributeOverrideForMaterialInLock(const FGuid& AttributeID, const UMaterialInterface* Material);
	static FString GetPinNameFromShadingModelFieldInLock(FMaterialShadingModelField InShadingModels,
		const TArray<TKeyValuePair<EMaterialShadingModel, FString>>& InCustomShadingModelPinNames,
		const FString& InDefaultPinName);

#if WITH_EDITOR
	template<typename ExpressionsArrayType>
	static uint64 GetConnectedMaterialAttributesBitmask_Internal(const ExpressionsArrayType& Expressions);
#endif
};

#undef UE_API
