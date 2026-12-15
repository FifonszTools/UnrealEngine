// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "UObject/NameTypes.h"

class FMaterialEmitter;
struct FExpressionInput;

#define UE_API MATERIALBUILD_API

namespace MaterialTranslation
{

// Compatibility mode: what a conditional replace gives when one of its inputs has no value, following the legacy compiler op.
enum class EConditionalReplaceNullInput
{
	NoValue,	// No value, like the legacy GenericSwitch.
	UseDefault,	// Default when Replace has no value, otherwise no value.
	UseOther,	// The input that has a value, if any.
};

// Outputs a branch on the external code ExternalCodeIdentifier between the value of Replace, when it is true, and the value of Default.
// NullInput says what is output when one of the inputs has no value.
UE_API void EmitExternalCodeConditionalReplace(FMaterialEmitter& Em, FName ExternalCodeIdentifier, FExpressionInput& Default, FExpressionInput& Replace,
	EConditionalReplaceNullInput NullInput = EConditionalReplaceNullInput::NoValue);

// Outputs the value of Default, for a conditional replace whose condition is known to be false. Replace is still built, so the
// common type of the inputs is consistent.
UE_API void EmitFalseConditionalReplace(FMaterialEmitter& Em, FExpressionInput& Default, FExpressionInput& Replace);

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
