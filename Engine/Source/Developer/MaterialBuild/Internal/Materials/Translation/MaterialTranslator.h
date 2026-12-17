// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Materials/Translation/MaterialTranslateParams.h"
#include "Templates/FunctionFwd.h"
#include "Templates/RefCounting.h"

#define UE_API MATERIALBUILD_API

class FMaterialCompilationOutput;
struct FSharedShaderCompilerEnvironment;

namespace MaterialTranslation
{

// Builds HLSL for the given material, using either the MIR or legacy path based on
// Params.ShaderMapId->bUsingNewHLSLGenerator. The legacy translator is Engine's, reached through
// IMaterialBuildEngineHost::TranslateMaterialToHLSLLegacy; it is never cancelled.
// Populates OutCompilationOutput and OutMaterialEnvironment (including the generated Material.ush) when it succeeds.
UE_API EMaterialTranslationResult TranslateMaterialToHLSL(const FTranslateMaterialParams& Params, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment);

// Translates Material for ShaderMapId through TranslateMaterialToHLSL, reporting errors on the material. Outside a cook, the
// material's insights are replaced with this translation's when the material writes insights and the editor displays its
// shader platform (or the material captures insights on any platform).
UE_API bool TranslateMaterial(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, const FStaticParameterSet& StaticParameters, const ITargetPlatform* TargetPlatform, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment);

// Caches every owner of an editor bulk recompile (preview platform switch, quality change), typically one UMaterial
// or UMaterialInstance each, with their translation DDC lookups batched.
// The first NumLeadingOwners (default materials) are cached completely before the rest begin.
UE_API void CacheMaterialsForBulkRecompile(int32 NumOwners, int32 NumLeadingOwners, TFunctionRef<void(int32 OwnerIndex)> BeginOwner, TFunctionRef<void(int32 OwnerIndex)> FinishOwner);

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
