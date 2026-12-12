// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "LandscapeMaterialConstants.h"
#include "MaterialValueType.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#endif
#include "MaterialExpressionLandscapeGrassOutput.generated.h"

#define UE_API LANDSCAPE_API

class ULandscapeGrassType;
struct FPropertyChangedEvent;

#if WITH_EDITOR
USTRUCT()
struct FGrassInput
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, Category = Grass)
	FName Name;

	UPROPERTY(EditAnywhere, Category = Grass)
	TObjectPtr<ULandscapeGrassType> GrassType;

	UPROPERTY(meta = (RequiredInput = "true"))
	FExpressionInput Input;

	FGrassInput()
	: GrassType(nullptr)
	{}
	
	FGrassInput(FName InName)
	: Name(InName)
	, GrassType(nullptr)
	{}
};

UCLASS(collapsecategories, hidecategories=Object, MinimalAPI)
class UMaterialExpressionLandscapeGrassOutput : public UMaterialExpressionCustomOutput
{
	GENERATED_UCLASS_BODY()

	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void Build(FMaterialEmitter& Em) override;
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	UE_DEPRECATED_OVERRIDE(5.5, "Use FExpressionInputIterator instead or GetInput() directly.")
	UE_API virtual TArrayView<FExpressionInput*> GetInputsView() override;
	UE_API virtual FExpressionInput* GetInput(int32 InputIndex) override;
	UE_API virtual FName GetInputName(int32 InputIndex) const override;
	UE_API void ValidateInputName(FGrassInput& Input) const;

	//~ Begin UObject Interface
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	//~ End UObject Interface

	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override { return MCT_Float; }

	virtual int32 GetNumOutputs() const override { return GrassTypes.Num(); }
	virtual int32 GetMaxOutputs() const override { return UE::Landscape::MaxGrassTypes; };
	virtual FString GetFunctionName() const override { return TEXT("GetGrassWeight"); }

	UPROPERTY(EditAnywhere, Category = UMaterialExpressionLandscapeGrassOutput)
	TArray<FGrassInput> GrassTypes;

private:
	static UE_API FName PinDefaultName;
};
#endif // WITH_EDITOR

#undef UE_API



