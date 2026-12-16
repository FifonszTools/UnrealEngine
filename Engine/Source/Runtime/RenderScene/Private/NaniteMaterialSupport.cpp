// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NaniteMaterialSupport.h"
#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"

static TAutoConsoleVariable<int32> CVarNaniteAllowTranslucency(
	TEXT("r.Nanite.AllowTranslucency"),
	0,
	TEXT("Whether to enable support for Nanite translucency."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly);

namespace Nanite
{

bool IsSupportedBlendMode(EBlendMode BlendMode)
{
	static const bool bAllowTranslucent = CVarNaniteAllowTranslucency.GetValueOnAnyThread() != 0;
	return IsOpaqueOrMaskedBlendMode(BlendMode) ||
		(bAllowTranslucent && IsTranslucentOnlyBlendMode(BlendMode)); // GW-TODO: IsTranslucentBlendMode support? (Additive, Modulate, etc?)
}
bool IsSupportedBlendMode(const FMaterialShaderParameters& In)	{ return IsSupportedBlendMode(In.BlendMode); }
bool IsSupportedBlendMode(const FMaterial& In)					{ return IsSupportedBlendMode(In.GetBlendMode()); }
bool IsSupportedBlendMode(const UMaterialInterface& In)			{ return IsSupportedBlendMode(In.GetBlendMode()); }

bool IsSupportedMaterialDomain(EMaterialDomain Domain)
{
	return Domain == EMaterialDomain::MD_Surface;
}

bool IsSupportedShadingModel(FMaterialShadingModelField ShadingModelField)
{
	return !ShadingModelField.HasShadingModel(MSM_SingleLayerWater);
}

} // namespace Nanite
