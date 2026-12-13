// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Utf8String.h"
#include "CoreTypes.h"
#include "Misc/Guid.h"
#include "RHIShaderPlatform.h"

#if WITH_EDITOR

#define UE_API MATERIALBUILD_API

class FMaterialKeyGeneratorContext;
class FMaterialShaderMapId;
struct FConservativeShaderParameters;
struct FStaticParameterSet;

/** Creates the derived data cache key string of a material shader map. */
extern UE_API FUtf8String GetMaterialShaderMapKeyString(
	const FMaterialShaderMapId& ShaderMapId,
	const FConservativeShaderParameters& ShaderParameters,
	EShaderPlatform Platform,
	bool bIncludeKeyStringShaderDependencies = true);

/** Emits the key of a material shader map, or saves or loads the fields it is made from. Exported for MaterialBuild's low level tests. */
extern UE_API void RecordOrEmitMaterialShaderMapKey(
	FMaterialKeyGeneratorContext& Context,
	FMaterialShaderMapId& ShaderMapId,
	FConservativeShaderParameters& ShaderParameters);

// Alternate arguments for RecordOrEmitMaterialShaderMapKey: Support being called with const&
// when emitting or saving.
void RecordOrEmitMaterialShaderMapKey(
	FMaterialKeyGeneratorContext& Context,
	const FMaterialShaderMapId& ShaderMapId,
	const FConservativeShaderParameters& ShaderParameters);

UE_API void RecordAndEmitMaterialShaderMapId(
	FMaterialKeyGeneratorContext& Context,
	FMaterialShaderMapId& ShaderMapId);

namespace UE::MaterialBuild
{
	/**
	 * Puts back the static switches FMaterialBuildData::RemoveForcedDynamicStaticSwitches removed from a shader map id. Call
	 * it on an id copied from a MIR translation before translating with the legacy translator, which reads every switch as
	 * static.
	 */
	UE_API void RestoreForcedDynamicStaticSwitches(FMaterialShaderMapId& InOutId, const FStaticParameterSet& UnfilteredParameters);
}

/**
 * Version of the MIR translation, part of the shader map key when MIR translates. Bump it when changing anything that
 * affects what MIR serializes into its DDC entries.
 */
extern UE_API const FGuid GMaterialIRTranslationDDCVersion;

/** Default of the r.MPC.MaxCollectionsPerMaterial project setting. */
inline constexpr int32 DefaultMaxNumParameterCollectionsPerMaterial = 2;

/**
 * Maximum number of parameter collections a material compiled for the given platform may reference.
 * Each collection binds its own constant buffer, so the value must stay within the platform's constant buffer slots left over by engine code.
 */
UE_API int32 GetMaxNumParameterCollectionsPerMaterial(EShaderPlatform ShaderPlatform);

#undef UE_API

#endif // WITH_EDITOR
