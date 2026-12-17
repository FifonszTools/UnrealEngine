// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "UObject/ObjectPtr.h"

#if WITH_EDITOR

#define UE_API MATERIALBUILD_API

class UMaterial;
class UMaterialExpression;
class UMaterialFunctionInterface;
class UMaterialInterface;
struct FMaterialCachedExpressionData;
struct FMaterialLayersFunctions;

namespace UE::MaterialBuild
{
	/**
	 * Fills CachedData from Expressions, a material's graph, and from the functions and layers they use. LayersOverrides
	 * replaces the layers of the graph's layers expression, e.g. with a material instance's; null keeps them. The caller
	 * sets which material properties are connected first.
	 */
	UE_API void AnalyzeMaterialCachedExpressionData(FMaterialCachedExpressionData& CachedData, TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions, const FMaterialLayersFunctions* LayersOverrides);

	/** Fills CachedData from Material's graph: the connected material properties, then the analysis of its expressions above. */
	UE_API void AnalyzeMaterialGraphCachedExpressionData(FMaterialCachedExpressionData& CachedData, UMaterial& Material, const FMaterialLayersFunctions* LayersOverrides);

	/**
	 * Adds to CachedData what Functions reference, and the functions they call: the functions, parameter collections and
	 * external code, as for functions a material calls. Not the parameters they declare, for functions that are not part
	 * of a material graph.
	 */
	UE_API void AnalyzeFunctionReferences(FMaterialCachedExpressionData& CachedData, TConstArrayView<TObjectPtr<UMaterialFunctionInterface>> Functions);

	/** Checks the consistency of CachedData, and drops the include file paths that name no shader source file. Material names the material in warnings. */
	UE_API void ValidateMaterialCachedExpressionData(FMaterialCachedExpressionData& CachedData, const UMaterialInterface& Material);

	/** Whether r.Material.PedanticErrorChecksEnabled is set: material analysis and translation then report more errors. */
	UE_API bool IsPedanticErrorChecksEnabled();
}

#undef UE_API

#endif // WITH_EDITOR
