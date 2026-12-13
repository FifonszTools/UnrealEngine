// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/Array.h"
#include "UObject/NameTypes.h"

class UScriptStruct;

// What the editor needs to edit a configurable math node (Add, Subtract, Multiply, Divide) without the private
// configuration header. The configuration keeps its operand pairing in VariantSelections and its operand count in
// SubInterfaceCounts, under the names below.
namespace Metasound::Experimental::ConfigurableMathNodeOptions
{
	// One operand pairing a math node supports.
	struct FPairing
	{
		// The data type, or "<Primary> by <Operand>" for mixed types.
		FName DisplayName;

		// Selection for the primary operand and Out, see GetPrimaryVariantName().
		FName Primary;

		// Selection for the additional operands, see GetOperandVariantName().
		FName Operand;
	};

	METASOUNDEXPERIMENTALRUNTIME_API FName GetOperandsSubInterfaceName();
	METASOUNDEXPERIMENTALRUNTIME_API FName GetPrimaryVariantName();
	METASOUNDEXPERIMENTALRUNTIME_API FName GetOperandVariantName();

	// The configuration structs of the math nodes.
	METASOUNDEXPERIMENTALRUNTIME_API TArray<const UScriptStruct*> GetConfigurationStructs();

	// The pairings the node configured by InConfigurationStruct supports, in chooser order. Empty for any other struct.
	METASOUNDEXPERIMENTALRUNTIME_API TArray<FPairing> GetPairings(const UScriptStruct& InConfigurationStruct);
} // namespace Metasound::Experimental::ConfigurableMathNodeOptions

#endif // WITH_EDITOR
