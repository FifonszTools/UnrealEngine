// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"

namespace UE::VerseCodeModel::Tests
{

/** Sets vce.CodeModel.RegenerateBySplicing for a scope: given a bool, to its default, 2, when enabled, and to 0 otherwise. */
struct FScopedRegenerateBySplicing
{
	explicit FScopedRegenerateBySplicing(bool bEnabled)
		: FScopedRegenerateBySplicing(bEnabled ? 2 : 0)
	{
	}

	explicit FScopedRegenerateBySplicing(int32 Value)
		: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("vce.CodeModel.RegenerateBySplicing")))
		, PreviousValue(Variable != nullptr ? Variable->GetInt() : 0)
	{
		Set(Value);
	}

	~FScopedRegenerateBySplicing()
	{
		Set(PreviousValue);
	}

	FScopedRegenerateBySplicing(const FScopedRegenerateBySplicing&) = delete;
	FScopedRegenerateBySplicing& operator=(const FScopedRegenerateBySplicing&) = delete;

private:
	void Set(int32 Value) const
	{
		if (Variable != nullptr)
		{
			// At the priority the variable was last set with: a lower one is ignored, as after a set from the console.
			Variable->Set(Value, EConsoleVariableFlags(Variable->GetFlags() & ECVF_SetByMask));
		}
	}

	IConsoleVariable* Variable;

	int32 PreviousValue;
};

} // namespace UE::VerseCodeModel::Tests
