// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Rack/AudioToolkitAnalyzerRackUnit.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

namespace UE::Audio::WidgetToolkit::AnalyzerRackBuiltInUnits
{
	// The unit types the module registers, one per toolkit panel.
	UE_API FAudioToolkitAnalyzerRackUnitType MakeLoudnessUnitType();
	UE_API FAudioToolkitAnalyzerRackUnitType MakeMeterUnitType();
	UE_API FAudioToolkitAnalyzerRackUnitType MakeVectorscopeUnitType();
}

#undef UE_API
