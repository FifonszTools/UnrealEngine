// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialExpressionCustomOutput.h"
#include "MaterialValueType.h"

#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#endif
#include "MaterialExpressionPhysicalMaterialOutput.generated.h"

#define UE_API RENDERTRACE_API

class UPhysicalMaterial;

#if WITH_EDITOR
/** Structure linking a material expression input with a physical material. For use by UMaterialExpressionPhysicalMaterialOutput. */
USTRUCT()
struct FPhysicalMaterialTraceInput
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, Category = PhysicalMaterial)
	TObjectPtr<UPhysicalMaterial> PhysicalMaterial;

	UPROPERTY(meta = (RequiredInput = "true"))
	FExpressionInput Input;

	FPhysicalMaterialTraceInput()
		: PhysicalMaterial(nullptr)
	{}
};

/** 
 * Custom output node to write out physical material weights.
 */
UCLASS(MinimalAPI, collapsecategories, hidecategories=Object)
class UMaterialExpressionPhysicalMaterialOutput : public UMaterialExpressionCustomOutput
{
	GENERATED_UCLASS_BODY()

	/** Array of physical material inputs. */
	UPROPERTY(EditAnywhere, Category = PhysicalMaterial)
	TArray<FPhysicalMaterialTraceInput> Inputs;

	UE_API const UPhysicalMaterial* GetInputMaterialFromMap(int32 Index) const;
	UE_API void FillMaterialNames();

	//~ Begin UObject Interface
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	UE_API virtual void PostLoad() override;
	//~ End UObject Interface

	//~ Begin UMaterialExpression Interface
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	UE_DEPRECATED_OVERRIDE(5.5, "Use FExpressionInputIterator instead or GetInput() directly.")
	UE_API virtual TArrayView<FExpressionInput*> GetInputsView() override;
	UE_API virtual FExpressionInput* GetInput(int32 InputIndex) override;
	UE_API virtual FName GetInputName(int32 InputIndex) const override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override { return MCT_Float; }
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void Build(FMaterialEmitter& Emitter) override;
	//~ End UMaterialExpression Interface

	//~ Begin UMaterialExpressionCustomOutput Interface
	UE_API virtual int32 GetNumOutputs() const override;
	virtual FString GetFunctionName() const override { return TEXT("GetRenderTracePhysicalMaterial"); }
	//~ End UMaterialExpressionCustomOutput Interface
};
#endif // WITH_EDITOR

#undef UE_API
