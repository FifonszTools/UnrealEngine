// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/Material.h"
#include "Materials/MaterialInterfaceEditorEvents.h"

#include "MaterialEditorEvents.generated.h"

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
};
#endif // WITH_EDITOR
