// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "Containers/ArrayView.h"
#include "Internationalization/Text.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

#define UE_API MATERIALBUILD_API

class UMaterialAggregate;
class UMaterialFunctionInterface;
struct FFunctionExpressionInput;

namespace UE::MaterialLayers
{
	/** The data a Material Attribute Layers node passes to its layer and blend functions. */
	struct FLayerSignature
	{
		/** Null means MaterialAttributes. Callers store null for MaterialAttributes, not the MaterialAttributes aggregate. */
		TObjectPtr<UMaterialAggregate const> Payload;
		/** Null means the node passes no read-only data. */
		TObjectPtr<UMaterialAggregate const> ReadOnly;
	};

	/** The input tagged ReadOnly, or null. With several tagged inputs returns the first in FunctionInputs order. */
	UE_API FFunctionExpressionInput* FindReadOnlyInput(TArrayView<FFunctionExpressionInput> InOutFunctionInputs);

	/** The first input that is not tagged ReadOnly, or null. This is FunctionInputs[0] for every function without a read-only input. */
	UE_API FFunctionExpressionInput* FindLayerPayloadInput(TArrayView<FFunctionExpressionInput> InOutFunctionInputs);

	/** The inputs of a blend function that receive the bottom and top payloads, either null when the function has none for it. */
	struct FBlendPayloadInputs
	{
		FFunctionExpressionInput* Bottom = nullptr;
		FFunctionExpressionInput* Top = nullptr;
	};

	/**
	 * The payload inputs of a blend function, from the inputs GetInputsAndOutputs returns. Inputs tagged Bottom and Top come
	 * first, then the untagged payload inputs in order. A read-only input is never a payload input.
	 */
	UE_API FBlendPayloadInputs ResolveBlendPayloadInputs(TArrayView<FFunctionExpressionInput> InOutFunctionInputs);

	/** True when InFunction can be used as a layer (or a blend) under a node with InSignature. A null function matches. OutError names the mismatch. */
	UE_API bool MatchesSignature(UMaterialFunctionInterface* InFunction, FLayerSignature const& InSignature, bool bInIsBlend, FText& OutError);

	/** Necessary condition from asset registry package dependencies of a candidate's root function. False only when the candidate cannot match. */
	UE_API bool CanPackageMatchSignature(TConstArrayView<FName> InRootFunctionDependencies, FLayerSignature const& InSignature);
}

#undef UE_API

#endif // WITH_EDITOR
