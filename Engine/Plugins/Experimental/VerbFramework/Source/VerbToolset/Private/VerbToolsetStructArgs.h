// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StructUtils/InstancedStruct.h"
#include "StructUtils/StructView.h"
#include "Templates/Function.h"
#include "VerbToolsetTypes.h"

namespace UE::VerbToolset
{
	/**
	 * A typed view of Memory, whose type is Struct; Struct must be BaseStructT or a child of it.
	 */
	template <typename BaseStructT>
	TConstStructView<BaseStructT> MakeConstStructView(const UScriptStruct* Struct, const uint8* Memory)
	{
		checkf(!Struct || Struct->IsChildOf(BaseStructT::StaticStruct()), TEXT("Struct type must be a child of the view's base type."));
		TConstStructView<BaseStructT> View;
		View.SetStructData(Struct, Memory);
		return View;
	}

	/**
	 * Checks an FInstancedStruct tool argument: not empty, a child of BaseStruct, and (when bAllowBase is false) not BaseStruct
	 * itself. Raises the tool error and returns false otherwise. ArgumentName names the argument in the error.
	 */
	bool ValidateStructArgument(const FInstancedStruct& Argument, const UScriptStruct* BaseStruct, const TCHAR* ArgumentName, bool bAllowBase);

	/** Fields at most this many per struct are ablated. */
	inline constexpr int32 MaxAblatedFieldsPerStruct = 32;

	/**
	 * Counterfactual: for each top-level property of Struct (at most MaxAblatedFieldsPerStruct) whose value differs from the
	 * type default, copies the struct, resets that property to its default and calls Evaluate on the copy. Appends one
	 * influence per differing property, with bFlipsVerdict when Evaluate(copy) != bBaseline. No recursion into nested structs.
	 */
	void AblateFields(FConstStructView Struct, const TCHAR* Owner, bool bBaseline,
		TFunctionRef<bool(FConstStructView /*Copy*/)> Evaluate, TArray<FVerbFieldInfluence>& OutInfluences);
}
