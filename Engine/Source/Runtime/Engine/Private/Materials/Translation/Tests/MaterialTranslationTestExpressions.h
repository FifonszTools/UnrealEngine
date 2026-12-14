// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/Function.h"
#if WITH_EDITOR
#include "Materials/MaterialExpressionCustomOutput.h"
#endif
#include "MaterialTranslationTestExpressions.generated.h"

class FMaterialEmitter;

#if WITH_EDITOR
// A custom output that runs a function of the test when built, letting translation tests emit values no material
// expression emits, such as tuples. Hidden from the material editor.
// Note: a UCLASS cannot be inside #if WITH_DEV_AUTOMATION_TESTS (UHT restriction).
UCLASS(Transient, HideCategories = Object, meta = (Private))
class UMaterialExpressionTranslationTestOutput : public UMaterialExpressionCustomOutput
{
	GENERATED_BODY()

public:
#if WITH_EDITOR
	TFunction<void(FMaterialEmitter&)> BuildFunction;

	virtual void Build(FMaterialEmitter& Emitter) override;
#endif
	virtual FString GetFunctionName() const override { return TEXT("TranslationTestOutput"); }
};

// A test output with an input its build function can read, to evaluate another expression as the translator does.
UCLASS(Transient, HideCategories = Object, meta = (Private))
class UMaterialExpressionTranslationTestInputOutput : public UMaterialExpressionTranslationTestOutput
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FExpressionInput Input;
};
#endif // WITH_EDITOR
