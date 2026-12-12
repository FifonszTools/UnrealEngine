// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/ObjectMacros.h"

#include "MaterialDerivativeStatus.generated.h"

/**
* For a node, the known information of the partial derivatives.
* NotAware	- This node is made by a function that has no knowledge of analytic partial derivatives.
* NotValid	- This node is aware of partial derivatives, and knows that one of its source inputs is not partial derivative aware, and therefore its value is not to be used.
* Zero		- This node is aware of partial derivatives, and knows that it's value is zero, as is the case for uniform parameters.
* Valid		- This node is aware of partial derivatives, and knows that it has a calculated value.
**/
UENUM(ScriptPackage=Engine)
enum class EDerivativeStatus : uint8
{
	NotAware,
	NotValid,
	Zero,
	Valid,
};

inline bool IsDerivativeValid(EDerivativeStatus Status)
{
	return Status == EDerivativeStatus::Valid || Status == EDerivativeStatus::Zero;
}
