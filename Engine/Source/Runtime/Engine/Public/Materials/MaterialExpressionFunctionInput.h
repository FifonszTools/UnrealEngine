// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Misc/Guid.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionFunctionInput.generated.h"

#define UE_API ENGINE_API

class FMaterialCompiler;
class UMaterialAggregate;
struct FPropertyChangedEvent;

/** Supported input types */
UENUM(BlueprintType)
enum EFunctionInputType : int
{
	FunctionInput_Scalar UMETA(DisplayName = "Scalar"),
	FunctionInput_Vector2 UMETA(DisplayName = "Vector2"),
	FunctionInput_Vector3 UMETA(DisplayName = "Vector3"),
	FunctionInput_Vector4 UMETA(DisplayName = "Vector4"),
	FunctionInput_Texture2D UMETA(DisplayName = "Texture2D"),
	FunctionInput_TextureCube UMETA(DisplayName = "TextureCube"),
	FunctionInput_Texture2DArray UMETA(DisplayName = "Texture2DArray"),
	FunctionInput_VolumeTexture UMETA(DisplayName = "VolumeTexture"),
	FunctionInput_StaticBool UMETA(DisplayName = "StaticBool"),
	FunctionInput_MaterialAttributes UMETA(DisplayName = "MaterialAttributes"),
	FunctionInput_TextureExternal UMETA(DisplayName = "TextureExternal"),
	FunctionInput_Bool UMETA(DisplayName = "Bool"),
	FunctionInput_Substrate UMETA(DisplayName = "Substrate"),
	FunctionInput_Aggregate UMETA(DisplayName = "Aggregate"),
	FunctionInput_MAX UMETA(DisplayName = "NULL"),
};
#define EXPECTED_NUM_INPUT_TYPES 14

/** Supported input types */
UENUM()
enum EBlendInputRelevance : int
{
	/**
	 * No explicit role, the default for every function input.
	 * On a layer, the first input set to None receives the layer payload (the data flowing through the layer stack).
	 * On a blend, when no inputs are set to Blend Bottom and Blend Top, the first two payload typed inputs set to None are used in that order.
	 * Any other input set to None is an ordinary function input and uses its preview value.
	 */
	General UMETA(DisplayName = "None"),
	/** Blend functions only: receives the layer being blended on top. */
	Top UMETA(DisplayName = "Blend Top"),
	/** Blend functions only: receives the result of the layers below. */
	Bottom UMETA(DisplayName = "Blend Bottom"),
	/** Layers and blends: receives the read-only data a Material Attribute Layers node passes to every layer and blend. Appended so stored values keep their meaning. */
	ReadOnly UMETA(DisplayName = "Read Only")
};

#if WITH_EDITOR
UCLASS(hidecategories=object, MinimalAPI)
class UMaterialExpressionFunctionInput : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	/** Used for previewing when editing the function, or when bUsePreviewValueAsDefault is enabled. */
	UPROPERTY(meta=(RequiredInput = "false"))
	FExpressionInput Preview;

	/** The input's name, which will be drawn on the connector in function call expressions that use this function. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=MaterialExpressionFunctionInput)
	FName InputName;

	/** The input's description, which will be used as a tooltip on the connector in function call expressions that use this function. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionFunctionInput)
	FString Description;

	/** Id of this input, used to maintain references through name changes. */
	UPROPERTY()
	FGuid Id;

	/** 
	 * Type of this input.  
	 * Input code chunks will be cast to this type, and a compiler error will be emitted if the cast fails.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=MaterialExpressionFunctionInput)
	TEnumAsByte<enum EFunctionInputType> InputType;

	/**
	 * User aggregate carried by this input when InputType is Aggregate. Requires the new material translator.
	 * The value is kept when InputType changes, so check InputType before reading it, or call GetInputAggregate().
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=MaterialExpressionFunctionInput, meta=(EditCondition="InputType == EFunctionInputType::FunctionInput_Aggregate", EditConditionHides))
	TObjectPtr<UMaterialAggregate> InputAggregate;

	/** Value used to preview this input when editing the material function. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=MaterialExpressionFunctionInput, meta=(OverridingInputProperty = "Preview"))
	FVector4f PreviewValue;

	/** Whether to use the preview value or texture as the default value for this input. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=MaterialExpressionFunctionInput)
	uint32 bUsePreviewValueAsDefault:1;

	/** Controls where the input is displayed relative to the other inputs. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category=MaterialExpression)
	int32 SortPriority;

	/** Role of this input when the function is used as a material layer or layer blend. Ignored for any other function. */
	UPROPERTY(EditAnywhere, Category = MaterialExpressionFunctionInput, meta = (DisplayName = "Layer Input Role"))
	TEnumAsByte<enum EBlendInputRelevance> BlendInputRelevance = EBlendInputRelevance::General;

	/** 
	* These create and delete new FExpression objects on the heap, but are public to allow creation and removal from external systems. 
	* Use the corresponding pop and push to manage internal behaviour of EffectivePreviews within this class.
	*/
	FExpressionInput* AddNewEffectivePreviewDuringCompile(FExpressionInput& InEffectivePreview);
	void RemoveLastEffectivePreviewDuringCompile();

	//~ Begin UObject Interface.
	virtual void PostLoad() override;
	virtual void PostDuplicate(bool bDuplicateForPIE) override;
	virtual void PostEditImport() override;
	virtual void PreEditChange(FProperty* PropertyAboutToChange) override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	//~ End UObject Interface.

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual int32 CompilePreview(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;


	virtual bool IsResultSubstrateMaterial(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual void GatherSubstrateMaterialInfo(FSubstrateMaterialInfo& SubstrateMaterialInfo, int32 OutputIndex) override;
	virtual FSubstrateOperator* SubstrateGenerateMaterialTopologyTree(struct FSubstrateTranslatorDataInterface& SubstrateTranslatorData, class UMaterialExpression* Parent, int32 OutputIndex) override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override;
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual bool IsAllowedIn(const UObject* MaterialOrFunction) const override;
	//~ End UMaterialExpression Interface

	/** Generate the Id for this input. */
	UE_API void ConditionallyGenerateId(bool bForce);

	/** Returns the user aggregate this input carries, or null when InputType is not Aggregate or no aggregate is set. */
	UE_API UMaterialAggregate* GetInputAggregate() const;

	UE_API static FString GetInputTypeDisplayName(EFunctionInputType InputType);
	UE_API static EMaterialValueType GetMaterialTypeFromInputType(EFunctionInputType InputType);
	UE_API static EFunctionInputType GetInputTypeFromMaterialType(EMaterialValueType MaterialType);
	/** Validate InputName.  Must be called after InputName is changed to prevent duplicate inputs. */
	UE_API void ValidateName();

private:
	/** Helper function which compiles this expression for previewing. */
	int32 CompilePreviewValue(FMaterialCompiler* Compiler);

	/** Stashed data between a Pre/PostEditChange event */
	FName InputNameBackup;

	/** Cascading preview inputs to use when compiling from another material and/or function */
	TArray<FExpressionInput*> EffectivePreviewDuringCompile;

	/** Push and pop management of the effective previews should be restricted to internal functions only to avoid memory leaks. */
	void PushEffectivePreviewDuringCompile(FExpressionInput* InEffectivePreview);
	FExpressionInput* PopEffectivePreviewDuringCompile();
};
#endif // WITH_EDITOR

#undef UE_API
