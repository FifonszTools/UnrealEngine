// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "GenericPlatform/GenericPlatformProperties.h"


/**
 * Implements Wasm platform properties.
 */
struct FWasmPlatformProperties
	: public FGenericPlatformProperties
{
	static constexpr inline const char* GetPhysicsFormat()
	{
		return "PhysXGeneric";
	}

	static constexpr inline bool HasEditorOnlyData()
	{
		return false;
	}

	static constexpr inline const char* PlatformName()
	{
		return "Wasm";
	}

	static constexpr inline const char* IniPlatformName()
	{
		return "Wasm";
	}

	static constexpr inline const TCHAR* GetRuntimeSettingsClassName()
	{
		return TEXT("/Script/WasmPlatformEditor.WasmTargetSettings");
	}

	static constexpr inline bool RequiresCookedData()
	{
		return true;
	}

	static inline bool SupportsBuildTarget(EBuildTargetType BuildTarget)
	{
		return (BuildTarget == EBuildTargetType::Game);
	}

	static constexpr inline bool SupportsHighQualityLightmaps()
	{
		return false;
	}

	static constexpr inline bool SupportsTextureStreaming()
	{
		return false;
	}

	static constexpr inline bool HasFixedResolution()
	{
		return false;
	}

	static constexpr inline bool AllowsFramerateSmoothing()
	{
		return false;
	}

	static constexpr inline bool SupportsWindowedMode()
	{
		return true;
	}

	static constexpr inline bool IsWindowSizedByHost()
	{
		return true;
	}

	static constexpr inline bool SupportsAudioStreaming()
	{
		return true;
	}
};

#ifdef PROPERTY_HEADER_SHOULD_DEFINE_TYPE
typedef FWasmPlatformProperties FPlatformProperties;
#endif
