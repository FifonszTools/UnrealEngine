// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "MaterialReferencedTextures.generated.h"

class UObject;
class UTextureCollection;

#if WITH_EDITORONLY_DATA

// The textures and texture collections of a translation that owns its texture index space, such as a layer translation.
// The texture indices it stores in the uniform expression set and in preshaders point into these arrays.
USTRUCT()
struct FMaterialReferencedTextures
{
	GENERATED_BODY()

	// Texture-like objects (textures, sparse volume textures, etc), in the order they were first resolved.
	UPROPERTY()
	TArray<TObjectPtr<UObject>> Textures;

	// Texture collections, in the order they were first resolved.
	UPROPERTY()
	TArray<TObjectPtr<UTextureCollection>> TextureCollections;

	// Returns the index of the texture, appending it if needed. INDEX_NONE if it is null.
	int32 FindOrAddTexture(UObject* InTexture);

	// Returns the index of the texture collection, appending it if needed. INDEX_NONE if it is null.
	int32 FindOrAddTextureCollection(UTextureCollection* InTextureCollection);
};

#endif // WITH_EDITORONLY_DATA
