// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/NameTypes.h"

#define UE_API RENDERASSETS_API

// The Outline Lerp material expression writes its properties as parameters of the owning material, and the upscaler
// reads them back at render time in cooked games. The expression class is editor-only, so the names live apart from it.
namespace UE::Materials::OutlineLerp
{
	UE_API FName GetLuminanceFactorsParameterName();
	UE_API FName GetDesaturationFractionParameterName();
	UE_API FName GetLineScaleMaxParameterName();
	UE_API FName GetFocusFadeRadiusParameterName();
}

#undef UE_API
