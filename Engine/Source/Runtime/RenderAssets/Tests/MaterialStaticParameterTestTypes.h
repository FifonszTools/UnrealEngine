// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialLayersFunctions.h"

#include "MaterialStaticParameterTestTypes.generated.h"

#if WITH_TESTS

/**
 * The tagged layout an older static parameter set was saved with: the layer stack as a whole FMaterialLayersFunctions,
 * editor-only data included, under the name the runtime part has now. MaterialStaticParameterTypesTests.cpp loads it.
 */
USTRUCT()
struct FMaterialStaticParameterLegacyTestSet
{
	GENERATED_BODY()

	UPROPERTY()
	FMaterialLayersFunctions MaterialLayers;

	UPROPERTY()
	bool bHasMaterialLayers = false;
};

#endif // WITH_TESTS
