// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/NameTypes.h"

struct FRigVMFunction;

namespace UE::UAF
{
	struct FNativeFunction;
}

/**
 * The RigVM section of the native functions: pure, stateless RigVM struct units, gathered from the RigVM registry.
 * A binding calls a unit's FRigVMFunction statically, with memory handles that point at its arguments and its result.
 */
namespace UE::UAF::RigVMNativeFunctions
{
	/** The id a binding stores for InFunction: RigVM_ and the unit's struct name without its RigVMFunction_ prefix. */
	[[nodiscard]] UAF_API FName GetFunctionId(const FRigVMFunction& InFunction);

	/**
	 * Makes the native function that calls InFunction. Returns false when a binding can't call it: it isn't a struct unit, takes a
	 * context other than FRigVMExecuteContext, writes anything but one result, or has an argument no bindable can hold.
	 */
	[[nodiscard]] UAF_API bool MakeNativeFunction(const FRigVMFunction& InFunction, FNativeFunction& OutFunction);
}
