// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/MemStack.h"
#include "Misc/NotNull.h"
#include "Script/UAFScriptComponent.h"
#include "Templates/Function.h"

class FProperty;
class UScriptStruct;
struct FUAFAssetInstance;
struct FUAFFunctionArgument;

namespace UE::UAF::Private
{
	// Counts a RigVM function call or native function call evaluating on this thread, including nested and re-entrant ones.
	// Going deeper than FUAFFunctionCall::MaxCallDepth aborts every call on this thread until the outermost one returns.
	class FScopedFunctionCallDepth
	{
	public:
		// InGetDebugName names the call in the warning, and only runs when the call goes too deep.
		explicit FScopedFunctionCallDepth(TFunctionRef<FString()> InGetDebugName);
		~FScopedFunctionCallDepth();

		FScopedFunctionCallDepth(const FScopedFunctionCallDepth&) = delete;
		FScopedFunctionCallDepth& operator=(const FScopedFunctionCallDepth&) = delete;

		// Whether a call on this thread went too deep since the outermost call started.
		[[nodiscard]] static bool IsAborted();
	};

	// The argument and result values one function call owns, on the FMemStack. Destroyed with this, in the order they were added.
	class FFunctionCallValueStorage
	{
	public:
		~FFunctionCallValueStorage();

		// Allocates and initializes a value, destroyed with this.
		void* AllocateValue(TNotNull<const FProperty*> InProperty);
		void* AllocateStruct(TNotNull<const UScriptStruct*> InStruct);

	private:
		// A value, destroyed through Property, or through Struct when Property is null.
		struct FValue
		{
			const FProperty* Property = nullptr;
			const UScriptStruct* Struct = nullptr;
			void* Memory = nullptr;
		};

		// Declared first, so the memory it owns is freed only after the values in it are destroyed.
		FMemMark Mark{ FMemStack::Get() };

		TArray<FValue, TInlineAllocator<8>> Values;
	};

	// Resolves a call's arguments into values of their bindables' own types, and holds the values until it is destroyed.
	// The function call converts each value into its input's type.
	class FResolvedArguments
	{
	public:
		// Resolves InArgument against InInstance and adds it as the input of the same name.
		// Returns false when the argument has no value, has no type, or is a bindable that arguments don't support.
		// Reports why under InCallerName, or doesn't when InCallerName is null.
		// Keep in step with FBindableValueBase::GetBindableValueType.
		bool Add(const FUAFFunctionArgument& InArgument, FUAFAssetInstance& InInstance, const TCHAR* InCallerName);

		TConstArrayView<FFunctionArg> GetInputs() const
		{
			return Inputs;
		}

	private:
		FFunctionCallValueStorage ValueStorage;

		TArray<FFunctionArg, TInlineAllocator<8>> Inputs;
	};
}
