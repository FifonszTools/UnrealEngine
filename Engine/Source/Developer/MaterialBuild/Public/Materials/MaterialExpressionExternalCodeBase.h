// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif

#include "MaterialExpressionExternalCodeBase.generated.h"

#define UE_API MATERIALBUILD_API

#if WITH_EDITOR
namespace MIR { struct FValueRef; }

UCLASS(abstract, hidecategories=Object, MinimalAPI, Partial, ScriptPackage=Engine)
class UMaterialExpressionExternalCodeBase : public UMaterialExpression
{
	GENERATED_BODY()

public:
	/**
	 * List of identifiers of the external HLSL code this expression inserts into the material shader.
	 * If the number of elements is 1, the single element will always be used. Otherwise, OutputIndex selects the respective identifier.
	 */
	UPROPERTY(Config)
	TArray<FName> ExternalCodeIdentifiers;

	//~ Begin UMaterialExpression Interface
	UE_API virtual void Build(FMaterialEmitter& Emitter) override;
	UE_API virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;
	//~ End UMaterialExpression Interface

protected:
	// Emits the external code declaration the identifier at Index names, called with Arguments. Index must be in range.
	UE_API MIR::FValueRef EmitExternalCode(FMaterialEmitter& Emitter, int32 Index, TConstArrayView<MIR::FValueRef> Arguments = {}) const;

	// Outputs the external code declarations this expression names, each called with Arguments. With one identifier, every output
	// reads its value; otherwise output N reads identifier N, and a count that differs from the outputs is reported as an error.
	UE_API void BuildExternalCode(FMaterialEmitter& Emitter, TConstArrayView<MIR::FValueRef> Arguments = {});
};
#endif // WITH_EDITOR

#undef UE_API
