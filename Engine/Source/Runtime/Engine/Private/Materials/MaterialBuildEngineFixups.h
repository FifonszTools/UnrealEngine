// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

class FProperty;
class UMaterial;
class UMaterialEditorOnlyData;
class UMaterialExpression;
class UMaterialInstance;
struct FMaterialCachedExpressionData;

namespace UE::Materials::Private
{

/**
 * Material build steps that need Engine expression classes or Engine material data: legacy content fixups, the Substrate
 * conversion and shading-model walk, the material property edit rules and the instance parameter classes.
 * The rest of the material build reaches Engine-only code through these functions only.
 */
struct FMaterialBuildEngineFixups
{
#if WITH_EDITOR
	/** Sets bUsedWithVolumetricCloud on volume materials saved before the flag existed. */
	static void UpdateUsedWithVolumetricCloud(UMaterial& Material);

	/** Rewires materials authored with diffuse and specular color inputs to base color, metallic and specular. */
	static void BackwardsCompatibilityInputConversion(UMaterial& Material);

	/** Turns the removed runtime virtual texture domain into a surface material with a runtime virtual texture output. */
	static void BackwardsCompatibilityVirtualTextureOutputConversion(UMaterial& Material);

	/** Maps the removed decal blend modes onto blend mode and inputs. Only for decals saved before RemoveDecalBlendMode. */
	static void BackwardsCompatibilityDecalConversion(UMaterial& Material);

	/** Upgrades Substrate slab nodes saved before the subsurface type and glint density changes. */
	static void ConvertLegacySubstrateSlabs(UMaterial& Material, int32 FortMainVer);

	static bool ConvertToSubstrate(UMaterial& Material, bool bAllowEmptyMaterialUpdate, bool bRequestedByUser);
	static bool IsMaterialAlreadyConvertedToSubstrate(const UMaterial* InMaterial, const UMaterialEditorOnlyData* InEditorOnly);
	static bool ShouldAllowSubstrateReset(const UMaterialEditorOnlyData* EditorOnly);

	/** Replaces the inputs gathered by Substrate nodes in the connected mask with the ones the Substrate tree reads. */
	static void UpdateSubstratePropertyConnectedMask(UMaterialEditorOnlyData* EditorOnly, FMaterialCachedExpressionData* CachedExpressionData);

	/** Recomputes the material's shading models, and with Substrate its domain, from the graph. */
	static void RebuildShadingModelField(UMaterial& Owner);

	static bool CanEditChange(const UMaterial& Material, const FProperty* InProperty);
	static bool ShouldForcePlanePreview(UMaterial& Material);
	static bool IsRefractionPinPluggedIn(UMaterial& Material, const UMaterialEditorOnlyData* EditorOnly);

	/** The Engine load steps of IMaterialBuildEngineHost: attribute pin reorder, legacy content fixups, and the post-propagate Substrate and volumetric cloud fixups. */
	static void ReorderMaterialAttributeInputs(UMaterial& Material);
	static void ApplyLegacyPostLoadFixups(UMaterial& Material, bool bNeedsDecalFix);
	static void ApplyPostPropagateFixups(UMaterial& Material);

	/** Sets the sampler type of the texture expressions among Expressions from their texture's compression settings. */
	static void FixTextureSamplerTypes(TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions);

	/** Resolves every parameter override of the instance against the parameters of its base material. Returns whether any changed. */
	static bool UpdateParameterSets(UMaterialInstance& Instance, UMaterial* ParentMaterial);
#endif // WITH_EDITOR
};

} // namespace UE::Materials::Private
