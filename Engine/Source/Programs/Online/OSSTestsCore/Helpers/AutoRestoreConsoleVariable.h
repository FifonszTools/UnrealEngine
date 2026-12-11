// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Optional.h"
#include "Templates/UnrealTemplate.h"
#include "TestHarness.h"

#include <type_traits>

/**
 * Sets a console variable and restores its original value and set-by priority on destruction or explicit Reset, so a variable
 * left at its default still reads as SetByConstructor afterwards.
 * Sets and restores at SetBy. A set below the variable's current priority is ignored, so pass ECVF_SetByConsole when a value a
 * developer typed into the console must not override the test's.
 * Setting a variable that is not registered fails the test, rather than leaving it to run against its current value.
 */
template<typename T, EConsoleVariableFlags SetBy = ECVF_SetByCode>
class TAutoRestoreConsoleVariable
{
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
		SetValue(InValue);
	}

	~TAutoRestoreConsoleVariable()
	{
		Reset();
	}

	void Reset()
	{
		if (InitialValue.IsSet())
		{
			if (IConsoleVariable* Variable = FindVariable())
			{
				WriteValue(*Variable, InitialValue.GetValue());
				Variable->SetFlags(static_cast<EConsoleVariableFlags>((Variable->GetFlags() & ~ECVF_SetByMask) | InitialSetBy));
			}
			InitialValue.Reset();
		}
	}

	/** Writes NewValue; the first call records the value and priority to restore. */
	void SetValue(const T& NewValue)
	{
		if (IConsoleVariable* Variable = FindVariable())
		{
			if (!InitialValue.IsSet())
			{
				InitialSetBy = static_cast<EConsoleVariableFlags>(Variable->GetFlags() & ECVF_SetByMask);
				InitialValue.Emplace(ReadValue(*Variable));
			}
			WriteValue(*Variable, NewValue);
		}
	}

private:
	IConsoleVariable* FindVariable() const
	{
		IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(VarName, false);
		// CHECK, not REQUIRE: Reset runs from the destructor, where throwing would terminate the run
		CHECK_MESSAGE(TCHAR_TO_ANSI(*FString::Printf(TEXT("Console variable %s is not registered"), VarName)), Variable != nullptr);
		return Variable;
	}

	static T ReadValue(const IConsoleVariable& Variable)
	{
		if constexpr (std::is_same_v<T, FString>)
		{
			// GetString formats a float with %g, which keeps six significant digits; %.9g round-trips every float.
			return Variable.IsVariableFloat() ? FString::Printf(TEXT("%.9g"), Variable.GetFloat()) : Variable.GetString();
		}
		else if constexpr (std::is_same_v<T, bool>)
		{
			return Variable.GetBool();
		}
		else if constexpr (std::is_same_v<T, int32>)
		{
			return Variable.GetInt();
		}
		else if constexpr (std::is_same_v<T, float>)
		{
			return Variable.GetFloat();
		}
		else
		{
			static_assert(sizeof(T) == 0, "TAutoRestoreConsoleVariable: unsupported type");
		}
	}

	static void WriteValue(IConsoleVariable& Variable, const T& NewValue)
	{
		if constexpr (std::is_same_v<T, FString>)
		{
			Variable.Set(*NewValue, SetBy);
		}
		else
		{
			Variable.Set(NewValue, SetBy);
		}
	}

	TOptional<T> InitialValue;
	EConsoleVariableFlags InitialSetBy = ECVF_SetByConstructor;
	const TCHAR* VarName;
};
