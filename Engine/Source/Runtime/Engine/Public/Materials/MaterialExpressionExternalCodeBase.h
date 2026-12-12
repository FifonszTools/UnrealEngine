// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif

#include "MaterialExpressionExternalCodeBase.generated.h"

#define UE_API ENGINE_API

#if WITH_EDITOR
UCLASS(abstract, hidecategories=Object, MinimalAPI)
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
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;
	//~ End UMaterialExpression Interface

};
#endif // WITH_EDITOR

#undef UE_API
