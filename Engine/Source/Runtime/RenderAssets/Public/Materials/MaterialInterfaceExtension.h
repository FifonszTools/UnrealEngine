// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialInterface.h"

#include "MaterialInterfaceExtension.generated.h"

class FArchive;
class FMaterialRenderProxy;
class UMaterialInstance;

namespace UE::Materials
{
	class FMaterialProfileType;
}

/**
 * Per-material work on data that a module above RenderAssets adds to materials. Reach it with GetPartial<FMaterialInterfaceExtension>().
 * These defaults are for materials without such data: their overrides are redundant and equivalent, they have no render trace outputs
 * and no toon profile type, and every notification does nothing. The module that adds the data overrides them in partials of UMaterial and UMaterialInstance that derive
 * from this one.
 */
UPARTIAL(UMaterialInterface)
struct FMaterialInterfaceExtension
{
	GENERATED_BODY()

	virtual ~FMaterialInterfaceExtension() = default;

	/** True when the instance's extension overrides that reach the renderer match those of Parent. */
	virtual bool AreRenderRelevantExtensionOverridesRedundant(const UMaterialInterface& Parent) const { return true; }
	/** True when the instance's extension overrides that never reach the renderer match those of Parent. */
	virtual bool AreNonRenderExtensionOverridesRedundant(const UMaterialInterface& Parent) const { return true; }
	/** True when the instance's extension overrides are the same as those of Other. */
	virtual bool AreExtensionOverridesEquivalent(const UMaterialInstance& Other) const { return true; }
	/** The profile type the render proxy resolves toon profile parameters with, null without a renderer that has one. */
	virtual const UE::Materials::FMaterialProfileType* GetToonProfileType() const { return nullptr; }
	/** Caches the toon profiles of the instance's parent, with this instance's toon profile parameters applied. */
	virtual void PropagateInstanceToonProfiles() {}
	/** True when the material writes render trace outputs. */
	virtual bool HasRenderTraceOutputs() const { return false; }
	/** Sends the profiles the material uses to Proxy on the render thread. */
	virtual void SyncRenderProxyProfiles(FMaterialRenderProxy& Proxy) {}
	/** Fixes up extension data loaded from an older version, at the point where the material serializes its own data. */
	virtual void SerializeLegacyExtensionData(FArchive& Ar) {}

#if WITH_EDITOR
	/** The material's settings or parameters changed in the editor. */
	virtual void OnEditorMaterialChanged() {}
	/** The textures the material references changed in the editor. */
	virtual void OnEditorReferencedTexturesChanged() {}
	/** Recompiles the material for rendering, with everything that renders with it. */
	virtual void RecompileWithDependents() {}
#endif
};
