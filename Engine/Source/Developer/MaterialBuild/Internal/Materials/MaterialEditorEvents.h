// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/Material.h"
#include "Materials/MaterialInterfaceEditorEvents.h"
#include "Templates/Function.h"

#include "MaterialEditorEvents.generated.h"

#define UE_API MATERIALBUILD_API

#if WITH_EDITOR
/**
 * The editor build steps of UMaterial's Serialize and PostLoad: upgrading legacy data, loading the expressions and building
 * the cached expression data. The fixups that need Engine's expression classes go through IMaterialBuildEngineHost.
 */
UPARTIAL(UMaterial)
struct FMaterialEditorEvents : public FMaterialInterfaceEditorEvents
{
	GENERATED_BODY()

	virtual void SerializeEditor(FArchive& Ar) override;
	virtual void SerializeEditorOnly(FArchive& Ar) override;
	virtual void PostLoadEditorOnlyPre() override;
	virtual void PostLoadEditorOnlyExpressions() override;
	virtual void PostLoadEditorPrePropagate() override;
	virtual void PostLoadEditorPostPropagate() override;
	virtual void PostLoadEditorPostCollections() override;
	virtual void UpdateCachedExpressionData() override;
	virtual void AnalyzeCachedExpressionData(FMaterialCachedExpressionData& CachedData, const FMaterialLayersFunctions* LayersOverrides) override;
	virtual void ValidateCachedExpressionData(FMaterialCachedExpressionData& CachedData) override;
	virtual void AppendReferencedTextureGuids(TArray<FGuid>& OutGuids) const override;
	virtual uint64 GetForceRecompileTextureIdsHash() const override;
	virtual void RemoveForcedDynamicStaticSwitches(FStaticParameterSet& InOutParameters, EShaderPlatform ShaderPlatform) const override;

	/**
	 * Sets bUsedWithVolumetricCloud on a volume material saved before UE5MainVer had the flag, from the cloud expressions that
	 * ForEachExpression visits, and mutates the DDC key when the flag is set. Both engine hosts call it from their
	 * post-propagate fixups with their own expression walk.
	 */
	UE_API void UpdateUsedWithVolumetricCloud(int32 UE5MainVer, TFunctionRef<void(TFunctionRef<bool(UMaterialExpression*)>)> ForEachExpression);

private:
	/** Rewires a material saved with diffuse and specular color inputs to base color, metallic and specular through the ConvertFromDiffSpec function. */
	void BackwardsCompatibilityInputConversion();

	/** Turns the removed runtime virtual texture domain into a surface material with a runtime virtual texture output. */
	void BackwardsCompatibilityVirtualTextureOutputConversion();

	/** Maps the removed decal blend modes onto a blend mode and the inputs it reads. Only for decals saved before RemoveDecalBlendMode. */
	void BackwardsCompatibilityDecalConversion();
};
#endif // WITH_EDITOR

#undef UE_API
