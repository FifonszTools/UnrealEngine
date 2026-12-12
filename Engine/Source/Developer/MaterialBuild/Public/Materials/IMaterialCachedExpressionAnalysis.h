// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

class UMaterialExpression;
class UMaterialFunctionInterface;
enum EMaterialParameterAssociation : int;
struct FMaterialCachedExpressionData;
struct FMaterialLayersFunctions;
struct FMaterialParameterInfo;
struct FMaterialParameterMetadata;

/**
 * The analysis that fills a material's cached expression data from the expressions of its graph, as an expression's
 * UMaterialExpression::AnalyzeCachedData sees it: the data, where in the material the expression is, and the walks into
 * the functions and layers the expression uses.
 */
class IMaterialCachedExpressionAnalysis
{
public:
	/** The cached expression data the analysis fills. */
	virtual FMaterialCachedExpressionData& GetData() = 0;

	/** Whether the expressions being analyzed belong to the material, a layer or a blend. */
	virtual EMaterialParameterAssociation GetAssociation() const = 0;

	/** The index of the layer or blend the expressions belong to; INDEX_NONE for the material's own. */
	virtual int32 GetParameterIndex() const = 0;

	/** Adds a parameter that Source declares, like the analysis adds the parameter of a parameter expression. */
	virtual void AddParameter(const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& ParameterMeta, UMaterialExpression& Source) = 0;

	/** Analyzes the expressions of Function and of the functions it uses, as the material's own. Null analyzes nothing. */
	virtual void AnalyzeFunction(UMaterialFunctionInterface* Function) = 0;

	/** Analyzes the expressions of the functions of each layer and blend in LayerFunctions. */
	virtual void AnalyzeLayerFunctions(const FMaterialLayersFunctions& LayerFunctions) = 0;

	/** The layers that replace those of the material's layers expression, e.g. a material instance's; null when none do. */
	virtual const FMaterialLayersFunctions* GetLayerOverrides() const = 0;

	/**
	 * Whether a function call analyzes the function it calls. False inside a function's analysis, which analyzes the
	 * functions that function depends on itself.
	 */
	virtual bool ShouldUpdateFunctionExpressions() const = 0;

protected:
	~IMaterialCachedExpressionAnalysis() = default;
};

#endif // WITH_EDITOR
