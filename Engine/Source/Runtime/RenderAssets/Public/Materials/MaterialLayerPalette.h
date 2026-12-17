// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/Function.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "MaterialLayerPalette.generated.h"

class UMaterialFunctionInterface;

/**
 * The templates a dynamic layers material can run: final layer and blend function instances, declared on a
 * final material instance. Each entry is a case of the dispatch code of the material, so the palette is part of the
 * static parameters of the instance and of its shader map id.
 * Entries are UMaterialFunctionMaterialLayerInstance (Layers) and UMaterialFunctionMaterialLayerBlendInstance (Blends),
 * typed by their base class as this module cannot name them.
 */
USTRUCT()
struct FMaterialLayerPalette
{
	GENERATED_BODY()

	/** Final layer function instances, one case of the dispatch code each. */
	UPROPERTY()
	TArray<TObjectPtr<UMaterialFunctionInterface>> Layers;

	/** Final blend function instances, one case of the dispatch code each. */
	UPROPERTY()
	TArray<TObjectPtr<UMaterialFunctionInterface>> Blends;

	bool IsEmpty() const
	{
		return Layers.IsEmpty() && Blends.IsEmpty();
	}

	RENDERASSETS_API bool operator==(FMaterialLayerPalette const& InOther) const;

	bool operator!=(FMaterialLayerPalette const& InOther) const
	{
		return !(*this == InOther);
	}

	friend RENDERASSETS_API uint32 GetTypeHash(FMaterialLayerPalette const& InPalette);

	/** Calls ConditionalPostLoad on each entry. */
	RENDERASSETS_API void ConditionalPostLoadEntries() const;

#if WITH_EDITORONLY_DATA
	/**
	 * Calls InPredicate on the functions each entry calls, then on the entry, layers first. Stops and returns false as soon
	 * as InPredicate does. Each entry is a case of the dispatch code, so these are functions the material depends on.
	 */
	RENDERASSETS_API bool IterateDependentFunctions(TFunctionRef<bool(UMaterialFunctionInterface*)> InPredicate) const;
#endif
};

namespace UE::MaterialLayers
{
	/**
	 * Sorts the layers and the blends by full path name ignoring case, null entries last, so that the order entries were
	 * authored in never changes the shader map id.
	 */
	RENDERASSETS_API void SortPaletteEntries(FMaterialLayerPalette& InOutPalette);
}
