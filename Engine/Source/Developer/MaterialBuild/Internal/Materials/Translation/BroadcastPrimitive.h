// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "MIR/MIRCommon.h"

class FMaterialEmitter;

#define UE_API MATERIALBUILD_API

namespace MaterialTranslation
{

// Broadcasts a primitive value to the float slots of a MaterialAttributes value, leaving non-float slots (e.g. ShadingModel, FrontMaterial)
// and custom outputs at their defaults. This mirrors the legacy translator, which compiles the graph once per attribute, so a primitive
// value flowing where MaterialAttributes are expected stands in for every attribute.
UE_API MIR::FValueRef BroadcastPrimitiveToMaterialAttributes(FMaterialEmitter& Em, MIR::FValueRef Value);

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
