// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/Translation/MaterialEmitter.h"

namespace UE::Water
{
	/** Call a Water shader function with the sample position and water zone for this mesh. */
	MIR::FValueRef EmitWaterSample(FMaterialEmitter& Em, const FExpressionInput& Position, FStringView Name, MIR::FType ReturnType, const TCHAR* Code);
}
