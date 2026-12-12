// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Translation of the physics field reads. Free functions rather than FMaterialEmitter members, so that the emitter does
// not depend on the Chaos field types.

#pragma once

#if WITH_EDITOR

#include "MIR/MIRValues.h"

#define UE_API ENGINE_API

class FMaterialEmitter;
enum EFieldIntegerType : int;
enum EFieldScalarType : int;
enum EFieldVectorType : int;

namespace MaterialTranslation
{

// The physics field Target at WorldPosition (absolute, float3), the pixel's if null: sampled from the field's texture
// if bSample, otherwise evaluated. A vector field is a float3, the others a float. Zero on mobile.
UE_API MIR::FValueRef EmitPhysicsField(FMaterialEmitter& Em, MIR::FValueRef WorldPosition, EFieldVectorType Target, bool bSample);
UE_API MIR::FValueRef EmitPhysicsField(FMaterialEmitter& Em, MIR::FValueRef WorldPosition, EFieldScalarType Target, bool bSample);
UE_API MIR::FValueRef EmitPhysicsField(FMaterialEmitter& Em, MIR::FValueRef WorldPosition, EFieldIntegerType Target, bool bSample);

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
