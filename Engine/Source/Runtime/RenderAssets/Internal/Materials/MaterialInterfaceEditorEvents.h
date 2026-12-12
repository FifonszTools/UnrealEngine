// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Guid.h"

#include "MaterialInterfaceEditorEvents.generated.h"

#define UE_API RENDERASSETS_API

class FArchive;

#if WITH_EDITORONLY_DATA
/**
 * The editor build steps that UMaterial::Serialize and UMaterial::PostLoad run between their own steps. A partial PostLoad
 * runs after the owner's whole PostLoad, too late for these, so the owner calls them where they belong.
 * These defaults leave a material without its editor build: no cached expression data is built when it loads.
 * MaterialBuild overrides them in a partial of UMaterial that derives from this one.
 */
UPARTIAL(UMaterialInterface)
struct FMaterialInterfaceEditorEvents
{
	GENERATED_BODY()

	virtual ~FMaterialInterfaceEditorEvents() = default;

	/**
	 * Reads or skips the editor data of the archive and records the load fixups its versions need. Runs in Serialize, before
	 * the runtime version fixups. The default asserts on archives with such data, which it can't read.
	 */
	UE_API virtual void SerializeEditor(FArchive& Ar);

	/** Upgrades legacy editor-only data being loaded. Runs at the end of Serialize. The default asserts on data that needs upgrading. */
	UE_API virtual void SerializeEditorOnly(FArchive& Ar);

	/** Moves legacy inputs, expressions and groups into the editor-only data. First step of PostLoad's editor build. */
	virtual void PostLoadEditorOnlyPre() {}

	/** Post loads the expressions, which the following steps read. */
	virtual void PostLoadEditorOnlyExpressions() {}

	/** Drops expressions whose class is missing and applies the load fixups that come before the material proxy is updated. */
	virtual void PostLoadEditorPrePropagate() {}

	/** Builds the cached expression data, which PostLoad requires right after this. */
	virtual void PostLoadEditorPostPropagate() {}

	/** Applies the load fixups that come after the parameter collections are loaded and before the shaders are cached. */
	virtual void PostLoadEditorPostCollections() {}

	/** Builds the cached expression data from the expressions, unless it was loaded. */
	virtual void UpdateCachedExpressionData() {}

	/** Appends the lighting guids of the textures the material used when its shaders were last cached. */
	virtual void AppendReferencedTextureGuids(TArray<FGuid>& OutGuids) const {}
};
#endif // WITH_EDITORONLY_DATA

#undef UE_API
