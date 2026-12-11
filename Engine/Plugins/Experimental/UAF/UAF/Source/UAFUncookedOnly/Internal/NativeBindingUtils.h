// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Internationalization/Text.h"
#include "Param/ParamType.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/NameTypes.h"

struct FBindableValueBase;
struct FPropertyBindingPath;
struct FUAFFunctionArgument;
struct FUAFNativeCall;
struct FUAFPropertyBinding;

namespace UE::UAF
{
	struct FNativeFunction;
}

namespace UE::UAF::UncookedOnly
{
	enum class EBindingValidationResult : uint8;

	/** Editor typing of the calls native bindings make. See UE::UAF::FNativeFunction. */
	struct NativeBindingUtils
	{
		/** The static type of a call's argument: its binding's source type when it is bound, otherwise its bindable's type. */
		static UAFUNCOOKEDONLY_API FAnimNextParamType GetArgumentType(const FUAFFunctionArgument& InArgument);

		/** One argument for each of InFunction's inputs, each with the input's default value. */
		static UAFUNCOOKEDONLY_API TArray<FUAFFunctionArgument> MakeDefaultArguments(const FNativeFunction& InFunction);

		/**
		 * Rebuilds InOutCall's arguments to match its function's inputs.
		 * Keeps each argument that has an input's name and type, unless the input takes only a constant and the argument is bound.
		 * Returns whether the arguments changed. A call whose function isn't registered keeps its arguments.
		 */
		static UAFUNCOOKEDONLY_API bool RegenerateArguments(FUAFNativeCall& InOutCall);

		/**
		 * Validates that InCall's function is registered and its arguments match its inputs.
		 * Sets OutReturnType to what the call returns, when the function is registered and its arguments match.
		 */
		static UAFUNCOOKEDONLY_API EBindingValidationResult ValidateCall(const FUAFNativeCall& InCall, FAnimNextParamType* OutReturnType = nullptr);

		/**
		 * The type InMemberPath reaches in a value of InType, which must be a struct or object for a path that isn't empty.
		 * Invalid when the path doesn't resolve.
		 */
		static UAFUNCOOKEDONLY_API FAnimNextParamType GetMemberType(const FAnimNextParamType& InType, const FPropertyBindingPath& InMemberPath);

		/**
		 * The registered native functions a bindable of InTargetType can bind to, or every one when InTargetType is invalid.
		 * A function qualifies when its return value, or a member of it, converts to InTargetType.
		 * A function whose arguments decide its type always qualifies, because its arguments aren't set yet.
		 * The overloads of a group whose return type is exactly InTargetType hide the group's other overloads.
		 * Leaves out the functions hidden from the picker, and those in GetThreadUnsafeNativeFunctionCategory while
		 * a.UAF.NativeBindings.HideThreadUnsafeFunctions is set.
		 */
		static UAFUNCOOKEDONLY_API void GetFunctionsForType(const FAnimNextParamType& InTargetType, TArray<const FNativeFunction*>& OutFunctions);

		/** The name the editor shows for InFunction. An overload adds its type, as the overloads of a group share a name. */
		static UAFUNCOOKEDONLY_API FText GetDisplayName(const FNativeFunction& InFunction);

		/** Sets the value of InOutCall's argument called InArgumentName to InValue. Returns false when the call has no such argument. */
		static UAFUNCOOKEDONLY_API bool SetArgument(FUAFNativeCall& InOutCall, FName InArgumentName, TInstancedStruct<FBindableValueBase> InValue);

		/**
		 * Sets InOutBinding's SubPropertyPath to InMemberPath, the names of the members from its native call's return value down, and
		 * resolves NativeMemberPath to those members from the type the call returns, so the runtime reads them without a search.
		 * Returns false when a member doesn't resolve. NativeMemberPath is then empty, so the binding doesn't resolve at runtime.
		 */
		static UAFUNCOOKEDONLY_API bool SetMemberPath(FUAFPropertyBinding& InOutBinding, TConstArrayView<FName> InMemberPath);

		/** Whether InBinding's NativeMemberPath resolves to the members its SubPropertyPath names, one for each segment. */
		static UAFUNCOOKEDONLY_API bool IsMemberPathResolved(const FUAFPropertyBinding& InBinding);

		/** Whether a binding that reads InSourceType can set a bindable of InTargetType, the test validation applies. */
		static UAFUNCOOKEDONLY_API bool CanBindToType(const FAnimNextParamType& InSourceType, const FAnimNextParamType& InTargetType);
	};
}
