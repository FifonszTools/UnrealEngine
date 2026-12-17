// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/EnumAsByte.h"
#include "RHIDefinitions.h"

#define UE_API RHI_API

#ifndef USE_STATIC_FEATURE_LEVEL_ENUMS
#define USE_STATIC_FEATURE_LEVEL_ENUMS 0
#endif

/**
 * The RHI's feature level indicates what level of support can be relied upon.
 * Note: these are named after graphics API's like ES3 but a feature level can be used with a different API (eg ERHIFeatureLevel::ES3.1 on D3D11)
 * As long as the graphics API supports all the features of the feature level (eg no ERHIFeatureLevel::SM5 on OpenGL ES3.1)
 */
namespace ERHIFeatureLevel
{
	enum Type : int
	{
		/** Feature level defined by the core capabilities of OpenGL ES2. Deprecated */
		ES2_REMOVED,

		/** Feature level defined by the core capabilities of OpenGL ES3.1 & Metal/Vulkan. */
		ES3_1,

		/**
		 * Feature level defined by the capabilities of DX10 Shader Model 4.
		 * SUPPORT FOR THIS FEATURE LEVEL HAS BEEN ENTIRELY REMOVED.
		 */
		SM4_REMOVED,

		/**
		 * Feature level defined by the capabilities of DX11 Shader Model 5.
		 *   Compute shaders with shared memory, group sync, UAV writes, integer atomics
		 *   Indirect drawing
		 *   Pixel shaders with UAV writes
		 *   Cubemap arrays
		 *   Read-only depth or stencil views (eg read depth buffer as SRV while depth test and stencil write)
		 * Tessellation is not considered part of Feature Level SM5 and has a separate capability flag.
		 */
		SM5,

		/**
		 * Feature level defined by the capabilities of DirectX 12 hardware feature level 12_2 with Shader Model 6.5
		 *   Raytracing Tier 1.1
		 *   Mesh and Amplification shaders
		 *   Variable rate shading
		 *   Sampler feedback
		 *   Resource binding tier 3
		 */
		SM6,

		Num
	};
};

struct FGenericStaticFeatureLevel
{
	inline FGenericStaticFeatureLevel(const ERHIFeatureLevel::Type InFeatureLevel) : FeatureLevel(InFeatureLevel) {}
	inline FGenericStaticFeatureLevel(const TEnumAsByte<ERHIFeatureLevel::Type> InFeatureLevel) : FeatureLevel(InFeatureLevel) {}

	inline operator ERHIFeatureLevel::Type() const
	{
		return FeatureLevel;
	}

	inline bool operator == (const ERHIFeatureLevel::Type Other) const
	{
		return Other == FeatureLevel;
	}

	inline bool operator != (const ERHIFeatureLevel::Type Other) const
	{
		return Other != FeatureLevel;
	}

	inline bool operator <= (const ERHIFeatureLevel::Type Other) const
	{
		return FeatureLevel <= Other;
	}

	inline bool operator < (const ERHIFeatureLevel::Type Other) const
	{
		return FeatureLevel < Other;
	}

	inline bool operator >= (const ERHIFeatureLevel::Type Other) const
	{
		return FeatureLevel >= Other;
	}

	inline bool operator > (const ERHIFeatureLevel::Type Other) const
	{
		return FeatureLevel > Other;
	}

private:
	ERHIFeatureLevel::Type FeatureLevel;
};

#if USE_STATIC_FEATURE_LEVEL_ENUMS
#include COMPILED_PLATFORM_HEADER(StaticFeatureLevel.inl)
#else
using FStaticFeatureLevel = FGenericStaticFeatureLevel;
#endif

// The maximum feature level available on this system
extern UE_API ERHIFeatureLevel::Type GMaxRHIFeatureLevel;

// The feature level target used by RFLS when not using GMaxRHIFeatureLevel.
extern UE_API ERHIFeatureLevel::Type GRuntimeFeatureLevelOverride;

/**
 * Whether GRuntimeFeatureLevelOverride can still be dropped during boot. It locks once an engine starts, because from then on
 * the engine draws at the override's feature level. Locking is one-way and happens on the game thread.
 */
class FRuntimeFeatureLevelOverrideState
{
public:
	/** True once an engine has started using the boot feature-level override. */
	static UE_API bool IsLocked();

	/** Locks the boot feature-level override. Called once by the engine as it starts. */
	static UE_API void Lock();
};

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
// Whether RFLS may promote the boot feature level; latched on first call because RHI selection runs before [ConsoleVariables] apply.
extern UE_API bool RHIIsRuntimeFeatureLevelSwitchAllowedAtBoot();
#endif

#undef UE_API
