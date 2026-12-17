// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Materials/MaterialLayerPalette.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Guid.h"

class FMaterialShaderMapId;
class UMaterialInstance;

#if WITH_EDITOR

namespace UE::MaterialLayers
{
	/**
	 * Appends what identifies the code of InPalette to InOutIds, for FMaterialShaderMapId::ReferencedFunctions:
	 * a marker holding the entry counts, then per entry the state id of its base function and of the functions that one calls
	 * and a hash of the overrides along its instance chain that change its code: static switches and component masks, and
	 * the parameter collections and texture collections overrides bind, and the address modes, kind and aspect ratio of the
	 * textures texture overrides bind.
	 * The state ids of the entry instances are left out, so that an edit of their values never recompiles the palette.
	 * Reads the entry objects, so it runs on the game thread.
	 */
	ENGINE_API void AppendPaletteIds(FMaterialLayerPalette const& InPalette, TArray<FGuid>& InOutIds);

	/**
	 * Adds what identifies the code of InPalette to InOutId: AppendPaletteIds into its referenced functions, and the parameter
	 * collections and external code the entries and the functions they call reference, which the cached expression data of
	 * the material does not hold. Game thread only.
	 */
	ENGINE_API void AppendPaletteToShaderMapId(FMaterialLayerPalette const& InPalette, FMaterialShaderMapId& InOutId);

	/**
	 * Returns whether InPalette can be declared on InInstance, with the reasons it cannot in OutErrors: the instance is final, its
	 * parent chain allows static permutations, no entry is null, each is a final instance of the right class (layer / blend), and
	 * none is listed twice.
	 */
	ENGINE_API bool ValidatePalette(UMaterialInstance const& InInstance, FMaterialLayerPalette const& InPalette, TArray<FText>& OutErrors);

	/**
	 * Declares InPalette on InOutInstance, sorted (SortPaletteEntries), and updates its static permutation. An empty palette
	 * removes it. A palette ValidatePalette rejects is not declared, the instance is left unchanged and the reasons are added
	 * to OutErrors. Returns whether the palette was declared. Game thread only.
	 */
	ENGINE_API bool SetMaterialLayerPalette(UMaterialInstance& InOutInstance, FMaterialLayerPalette const& InPalette, TArray<FText>& OutErrors);
}

#endif // WITH_EDITOR
