// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_EDITOR

#include "Materials/Translation/ConditionalReplace.h"
#include "MaterialExpressionIO.h"
#include "Materials/Translation/MaterialEmitter.h"

using MIR::FValueRef;

void MaterialTranslation::EmitExternalCodeConditionalReplace(FMaterialEmitter& Em, FName ExternalCodeIdentifier, FExpressionInput& Default, FExpressionInput& Replace,
	EConditionalReplaceNullInput NullInput)
{
	FValueRef DefaultValue = Em.Input(&Default);
	FValueRef ReplaceValue = Em.Input(&Replace);
	UE_MIR_CHECK(Em, DefaultValue, ReplaceValue);

	if (!DefaultValue || !ReplaceValue)
	{
		const bool bUseDefault = DefaultValue && NullInput != EConditionalReplaceNullInput::NoValue;
		const bool bUseReplace = ReplaceValue && NullInput == EConditionalReplaceNullInput::UseOther;
		if (bUseDefault || bUseReplace)
		{
			Em.Output(0, bUseDefault ? DefaultValue : ReplaceValue);
		}
		return;
	}

	MIR::FType CommonType;
	UE_MIR_CHECK(Em, Em.GetCommonType(DefaultValue->Type, ReplaceValue->Type, CommonType));

	DefaultValue = Em.Cast(DefaultValue, CommonType);
	ReplaceValue = Em.Cast(ReplaceValue, CommonType);

	Em.Output(0, Em.Branch(Em.Builtin(ExternalCodeIdentifier), ReplaceValue, DefaultValue));
}

void MaterialTranslation::EmitFalseConditionalReplace(FMaterialEmitter& Em, FExpressionInput& Default, FExpressionInput& Replace)
{
	// Still process both inputs (even though only the false Default input is emitted), so the common type is consistent.
	FValueRef DefaultValue = Em.Input(&Default);
	FValueRef ReplaceValue = Em.Input(&Replace);
	UE_MIR_CHECK(Em, DefaultValue, ReplaceValue);

	// Compatibility mode: legacy only compiles Default here, so Replace having no value does not matter.
	if (!DefaultValue || !ReplaceValue)
	{
		if (DefaultValue)
		{
			Em.Output(0, DefaultValue);
		}
		return;
	}

	MIR::FType CommonType;
	UE_MIR_CHECK(Em, Em.GetCommonType(DefaultValue->Type, ReplaceValue->Type, CommonType));

	DefaultValue = Em.Cast(DefaultValue, CommonType);

	Em.Output(0, DefaultValue);
}

#endif // WITH_EDITOR
