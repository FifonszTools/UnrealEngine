// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Guid.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionLoop.generated.h"

namespace MIR { struct FValueRef; }

#if WITH_EDITOR
// A loop with fold semantics. It runs Count iterations, each computing the value of the next iteration (Next) from the
// current one, starting with Init, and outputs the value after the last iteration. The optional Condition, checked at
// the end of each iteration, stops the loop when false.
// The loop body is made of the expressions between the Loop Iteration expressions referencing this loop, which provide
// the current iteration index and value, and the Next and Condition inputs. Values computed in the body can only leave
// the loop through this expression.
UCLASS(MinimalAPI, CollapseCategories, HideCategories=Object, meta=(NewMaterialTranslator, DevelopmentStatus="Experimental"))
class UMaterialExpressionLoop : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	// The number of iterations, which must be a constant converted to an integer scalar.
	UPROPERTY(meta=(RequiredInput="false", ToolTip="Defaults to 'ConstCount' if not specified"))
	FExpressionInput Count;

	// The value of the first iteration. Its type is the type of the loop.
	UPROPERTY(meta=(RequiredInput="false", ToolTip="Defaults to 'ConstInit' as a float4 if not specified"))
	FExpressionInput Init;

	// The value of the next iteration, cast to the type of the iteration value.
	UPROPERTY(meta=(RequiredInput="true"))
	FExpressionInput Next;

	// Optional condition the loop continues only while true, checked at the end of each iteration.
	UPROPERTY(meta=(RequiredInput="false"))
	FExpressionInput Condition;

	// The number of iterations, used when the Count input is not connected.
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLoop, meta=(OverridingInputProperty="Count", ClampMin="0"))
	int32 ConstCount = 1;

	// The value of all the components of the first iteration when the Init input is not connected, in which case the
	// loop iterates over float4 values.
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLoop, meta=(OverridingInputProperty="Init"))
	float ConstInit = 0.0f;

	// Identifies this loop, so that Loop Iteration expressions copied along with it keep referencing the copy.
	UPROPERTY()
	FGuid LoopGuid;

	//~ Begin UObject Interface
	virtual void PostInitProperties() override;
	virtual void PostLoad() override;
	virtual void PostDuplicate(bool bDuplicateForPIE) override;
	//~ End UObject Interface

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override;
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual void PostCopyNode(const TArray<UMaterialExpression*>& CopiedExpressions) override;
	//~ End UMaterialExpression Interface

	// Returns the iteration value of this loop, emitting it the first time it is called in the current subgraph context.
	// Called by this loop and by its loop iterations, whichever builds first.
	MIR::FValueRef GetIterationValue(FMaterialEmitter& Em);

private:
	// Generates the loop GUID if it isn't valid yet, or unconditionally if bForceGeneration is set.
	void UpdateLoopGuid(bool bForceGeneration, bool bAllowMarkingPackageDirty);
};

// Provides the Index and Value of the current iteration of the loop it references. Only valid in that loop's body.
// Create it from the context menu of a Loop expression.
UCLASS(MinimalAPI, CollapseCategories, HideCategories=Object, meta=(NewMaterialTranslator, DevelopmentStatus="Experimental", Private))
class UMaterialExpressionLoopIteration : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	// The loop this provides the current iteration of.
	UPROPERTY()
	TObjectPtr<UMaterialExpressionLoop> Loop;

	// The GUID of the referenced loop, to find it again when copied.
	UPROPERTY()
	FGuid LoopGuid;

	// Makes this reference the given loop.
	ENGINE_API void SetLoop(UMaterialExpressionLoop* InLoop);

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual void PostCopyNode(const TArray<UMaterialExpression*>& CopiedExpressions) override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
