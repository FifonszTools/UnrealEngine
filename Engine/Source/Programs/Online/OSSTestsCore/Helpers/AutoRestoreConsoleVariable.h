// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "Templates/UnrealTemplate.h"
#include "TestHarness.h"
#include "UObject/NameTypes.h"

#include <atomic>
#include <string>
#include <type_traits>

namespace UE::OSSTestsCore::Private
{
	/** A tag per instance, so nested instances on one variable each unset only their own value. */
	inline FName MakeAutoRestoreConsoleVariableTag()
	{
		static std::atomic<int32> Counter = 0;
		return FName(TEXT("TAutoRestoreConsoleVariable"), ++Counter);
	}
}

/**
 * Sets a console variable at ECVF_SetByTemp until destruction or an explicit Reset. Reset unsets only this instance's value, so
 * the variable goes back to the value and set-by priority the rest of its history gives it: a variable left at its default reads
 * as SetByConstructor again, and a value set at a lower priority in the meantime (code, hotfix, ini) applies afterwards.
 * SetByConsole is the only priority above SetByTemp, so a value set from the console wins over this one and is kept after Reset.
 * Constructing with a value for a variable that is not registered fails the test immediately.
 */
template<typename T>
class TAutoRestoreConsoleVariable
{
	static_assert(std::is_same_v<T, bool> || std::is_same_v<T, int32> || std::is_same_v<T, float> || std::is_same_v<T, FString>,
		"TAutoRestoreConsoleVariable supports bool, int32, float and FString");

public:
	UE_NONCOPYABLE(TAutoRestoreConsoleVariable);

	explicit TAutoRestoreConsoleVariable(const TCHAR* InVarName)
		: VarName(InVarName)
	{
	}

	/** Constructor with the value to set */
	TAutoRestoreConsoleVariable(const TCHAR* InVarName, const T& InValue)
		: VarName(InVarName)
	{
		REQUIRE_MESSAGE(GetNotRegisteredMessage(), FindVariable() != nullptr);
		SetValue(InValue);
	}

	~TAutoRestoreConsoleVariable()
	{
		Reset();
	}

	void Reset()
	{
		if (bIsSet)
		{
			if (IConsoleVariable* Variable = FindVariable())
			{
				Variable->Unset(ECVF_SetByTemp, Tag);
			}
			bIsSet = false;
		}
	}

	/** Replaces this instance's value; other instances and other priorities keep theirs. */
	void SetValue(const T& NewValue)
	{
		IConsoleVariable* Variable = FindVariable();
		CHECK_MESSAGE(GetNotRegisteredMessage(), Variable != nullptr);
		if (Variable)
		{
			if constexpr (std::is_same_v<T, FString>)
			{
				Variable->Set(*NewValue, ECVF_SetByTemp, Tag);
			}
			else
			{
				Variable->Set(NewValue, ECVF_SetByTemp, Tag);
			}
			bIsSet = true;
		}
	}

private:
	IConsoleVariable* FindVariable() const
	{
		return IConsoleManager::Get().FindConsoleVariable(VarName, false);
	}

	std::string GetNotRegisteredMessage() const
	{
		return TCHAR_TO_ANSI(*FString::Printf(TEXT("Console variable %s is not registered"), VarName));
	}

	FName Tag = UE::OSSTestsCore::Private::MakeAutoRestoreConsoleVariableTag();
	const TCHAR* VarName;
	bool bIsSet = false;
};
