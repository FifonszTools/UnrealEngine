// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "MaterialValueType.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionError.generated.h"

UENUM(ScriptPackage=Engine)
enum class EMaterialExpressionErrorType : uint8
{
	Unknown,
	Bool1,
	Bool2,
	Bool3,
	Bool4,
	Integer1,
	Integer2,
	Integer3,
	Integer4,
	Float1,
	Float2,
	Float3,
	Float4,
	LWC1,
	LWC2,
	LWC3,
	LWC4,
	MaterialAttributes,
};

#if WITH_EDITOR
/** Emits an analysis error when translated by the new material translator. */
UCLASS(MinimalAPI, CollapseCategories, HideCategories=Object, meta=(NewMaterialTranslator), ScriptPackage=Engine)
class UMaterialExpressionError : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category=MaterialExpressionError, meta=(MultiLine=true))
	FString Message = TEXT("Invalid material graph path.");

	UPROPERTY(EditAnywhere, Category=MaterialExpressionError)
	EMaterialExpressionErrorType Type = EMaterialExpressionErrorType::Unknown;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR

