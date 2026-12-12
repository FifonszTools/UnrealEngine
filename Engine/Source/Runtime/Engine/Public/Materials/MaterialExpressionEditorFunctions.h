// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionEditorFunctions.generated.h"

#define UE_API ENGINE_API

class FMaterialCompiler;
class FProperty;
class UObject;

#if WITH_EDITOR

/**
 * How the material editor shows a material expression's properties on its graph node and edits them there. An expression
 * class changes this with a partial of its own class that derives from this one and overrides the functions; that partial
 * is constructed in place of this one in the class and its subclasses. Get it with GetPartial<FMaterialExpressionEditorFunctions>().
 */
UPARTIAL(UMaterialExpression)
struct FMaterialExpressionEditorFunctions
{
	GENERATED_BODY()

	// Out of line and exported so the vtable is emitted in Engine, where partials in other modules link to it on every ABI
	UE_API virtual ~FMaterialExpressionEditorFunctions();

	/** The properties shown as extra input pins after the expression's explicit inputs (ShowAsInputPin, EditAnywhere). */
	UE_API virtual TArray<FProperty*> GetPropertyInputs() const;

	/** The properties behind an input pin: those whose OverridingInputProperty names the pin's input, or the property input itself. */
	UE_API virtual TArray<FProperty*> GetInputPinProperty(int32 PinIndex);

	/** The enum of an input pin backed by a byte property, used as the pin's sub-category object. */
	UE_API virtual UObject* GetInputPinSubCategoryObject(int32 PinIndex);

	/** The values of the properties behind an input pin, formatted as the pin's default-value string. */
	UE_API virtual FString GetInputPinDefaultValue(int32 PinIndex);

	/** Writes a pin's default-value string into the properties behind it, clamped to their ClampMin/ClampMax. */
	UE_API virtual void PinDefaultValueChanged(int32 PinIndex, const FString& DefaultValue);

	/** Sends a property change for Property, then refreshes the expression's graph node. */
	UE_API virtual void ForcePropertyValueChanged(FProperty* Property, bool bUpdatePreview = true);

	/** Rebuilds the expression's graph node and, if asked, its preview. */
	UE_API virtual void RefreshNode(bool bUpdatePreview = true);

	/** The height of the expression's node in the material editor, in pixels. */
	UE_API virtual int32 GetHeight() const;
};

namespace UE::Materials
{
	/** Reports a compile error prefixed with the expression's description or caption, and returns the compiler's error code. */
	UE_API int32 CompilerError(const UMaterialExpression& Expression, FMaterialCompiler* Compiler, const TCHAR* pcMessage);
}

#endif // WITH_EDITOR

#undef UE_API
