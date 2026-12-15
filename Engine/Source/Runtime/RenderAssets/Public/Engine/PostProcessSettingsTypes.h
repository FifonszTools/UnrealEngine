// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

/**
 * Enums that FPostProcessSettings fields use.
 * They use ScriptPackage=Engine, so their script paths stay /Script/Engine.
 */

#include "UObject/ObjectMacros.h"

#include "PostProcessSettingsTypes.generated.h"

// Note: Must match r.DynamicGlobalIlluminationMethod, this is used in URendererSettings
UENUM(ScriptPackage=Engine)
namespace EDynamicGlobalIlluminationMethod
{
	enum Type : int
	{
		/** No dynamic Global Illumination method will be used. Global Illumination can still be baked into lightmaps. */
		None,

		/** Use Lumen Global Illumination for all lights, emissive materials casting light and SkyLight Occlusion.  Requires 'Generate Mesh Distance Fields' enabled for Software Ray Tracing and 'Support Hardware Ray Tracing' enabled for Hardware Ray Tracing. */
		Lumen,

		/** Use a plugin for Global Illumination */
		Plugin UMETA(DisplayName="Plugin"),
	};
}

// Note: Must match r.ReflectionMethod, this is used in URendererSettings
UENUM(ScriptPackage=Engine)
namespace EReflectionMethod
{
	enum Type : int
	{
		/** No global reflection method will be used. Reflections can still come from Reflection Captures, Planar Reflections or a Skylight placed in the level. */
		None,

		/** Use Lumen Reflections, which supports Screen / Software / Hardware Ray Tracing together and integrates with Lumen Global Illumination for rough reflections and Global Illumination seen in reflections. */
		Lumen,

		/** Standalone Screen Space Reflections.  Low cost, but limited by screen space information. */
		ScreenSpace UMETA(DisplayName="Screen Space"),
	};
}
