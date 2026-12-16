// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Materials/MaterialDefinitions.h"

#define UE_API RENDERSCENE_API

class FMaterial;
class UMaterialInterface;
enum EMaterialDomain : int;
struct FMaterialShaderParameters;

namespace Nanite
{

/** Whether Nanite can render a material with this blend mode: opaque and masked, plus translucent when r.Nanite.AllowTranslucency is on. */
UE_API bool IsSupportedBlendMode(EBlendMode Mode);
UE_API bool IsSupportedBlendMode(const FMaterial& In);
UE_API bool IsSupportedBlendMode(const FMaterialShaderParameters& In);
UE_API bool IsSupportedBlendMode(const UMaterialInterface& In);

/** Whether Nanite can render a material of this domain: surface materials only. */
UE_API bool IsSupportedMaterialDomain(EMaterialDomain Domain);

/** Whether Nanite can render these shading models: all but single layer water. */
UE_API bool IsSupportedShadingModel(FMaterialShadingModelField ShadingModelField);

} // namespace Nanite

#undef UE_API
