// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Math/Box2D.h"
#include "Misc/Guid.h"
#include "Templates/Function.h"
#include "Tools/TattooBuilder/CharacterEditTattooBuilderTool.h"

class UCharacterTattooBuilderConfig;
class UCharacterTattooBuilderSurfaceData;
struct FCharacterTattooBuilderState;
struct FCharacterTattooBuilderOutputSettings;
struct FCharacterTattooBuilderSurfaceConfig;
struct FCharacterTattooBuilderUVPlacement;

namespace UE::CharacterEditTools::Tattoo
{
	/** Resolves a surface's data for the current body (the tool passes its own resolver). */
	using FSurfaceDataResolver = TFunctionRef<const UCharacterTattooBuilderSurfaceData*(const FCharacterTattooBuilderSurfaceConfig&)>;

	/**
	 * UV-layer issues of InState on the current body (ambiguous overlaps). Stamp issues are added by the stamp resolver.
	 * Adds to OutIssues (keyed by layer id); never removes entries. Overlaps are sampled at each surface's map size: its
	 * InSamplingResolutions entry (pixels, for maps made at another size), else its InOutputSettings override, else the config's.
	 */
	void ComputeUVLayerIssues(const FCharacterTattooBuilderState& InState, TNotNull<const UCharacterTattooBuilderConfig*> InConfig,
		FSurfaceDataResolver InResolveSurfaceData, TMap<FGuid, FCharacterTattooBuilderLayerIssue>& OutIssues,
		const TMap<FName, FCharacterTattooBuilderOutputSettings>* InOutputSettings = nullptr, const TMap<FName, int32>* InSamplingResolutions = nullptr);

	/** Prototype reference.validate_recipe footprint test (inclusive AABB vs region). Exposed for tests and the canvas overlay. */
	bool TouchesRegion(const FCharacterTattooBuilderUVPlacement& InPlacement, const FBox2f& InRegion);
}
