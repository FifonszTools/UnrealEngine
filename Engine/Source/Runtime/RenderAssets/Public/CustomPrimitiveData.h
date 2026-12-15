// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"

#include "CustomPrimitiveData.generated.h"

/** How much custom data a primitive can pass to its materials. FCustomPrimitiveData has the same limits. */
struct FCustomPrimitiveDataLimits
{
	static constexpr int32 NumCustomPrimitiveDataFloat4s = 9; // Must match NUM_CUSTOM_PRIMITIVE_DATA in SceneData.ush
	static constexpr int32 NumCustomPrimitiveDataFloats = NumCustomPrimitiveDataFloat4s * 4;
};

/** Custom primitive data payload. */
USTRUCT(ScriptPackage=Engine)
struct FCustomPrimitiveData
{
	GENERATED_USTRUCT_BODY()

	inline bool operator==(const FCustomPrimitiveData& Other) const
	{
		return Data == Other.Data;
	}

	static constexpr int32 NumCustomPrimitiveDataFloat4s = FCustomPrimitiveDataLimits::NumCustomPrimitiveDataFloat4s;
	static constexpr int32 NumCustomPrimitiveDataFloats = FCustomPrimitiveDataLimits::NumCustomPrimitiveDataFloats;

	UPROPERTY(EditAnywhere, Category=Rendering)
	TArray<float> Data;
};
