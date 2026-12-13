// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "MIR/MIRCommon.h"

#define UE_API MATERIALBUILD_API

class FMaterial;
class FMaterialCompilationOutput;
class ITargetPlatform;
struct FShaderCompilerEnvironment;
struct FStaticParameterSet;

// Used to translate a generated Material MIR module into the material HLSL shader.
struct FMaterialIRToHLSLTranslation
{
	// HLSL stores vertex interpolators in at most sixteen float2 pages.
	static constexpr int32 NumVertexInterpolatorSlotsPerPage = 2;
	static constexpr int32 MaxNumVertexInterpolatorPages = 16;
	static_assert(NumVertexInterpolatorSlotsPerPage == 2, "Material HLSL vertex interpolator pages must match float2 TexCoords.");

	// The Material IR module, which contains the intermediate representation of the material graph.
	const MIR::FModule* Module{};

	// The material being translated.
	const FMaterial* Material{};
	
	// The set of static parameters assignements.
	const FStaticParameterSet* StaticParameters{};
	
	// The translation target platform.
	const ITargetPlatform* TargetPlatform{};

	// Optional destination for LWC usage stats.
	class FMaterialCompilationOutput* LWCUsageOutput{};

	// Executes the translation process, filling the material shader template parameters in OutShaderParameters and configuring OutEnvironment for shader compilation.
	// After this call, interpolate the MaterialTemplate shader with the list of parameters to get the final HLSL shader.
	// Exported for Engine's material translation test harness.
	UE_API void Run(TMap<FString, FString>& OutShaderParameters, FShaderCompilerEnvironment& OutEnvironment);
};

#undef UE_API

#endif // #if WITH_EDITOR
