// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MeshMaterialShader.h: Mesh material shader definitions.
=============================================================================*/

#pragma once

#include "CoreMinimal.h"
#include "MaterialShaderType.h"
#include "RenderUtils.h"
#include "Shader.h"

#define UE_API RENDERASSETS_API

class FMaterial;
class FMaterialShaderMapId;
class FShaderCommonCompileJob;
class FShaderCompileJob;
class FMaterialUniformView;
class FVertexFactoryType;
class FMeshMaterialShader;
enum class EShaderCompileJobPriority : uint8;

struct FMeshMaterialShaderPermutationParameters : public FMaterialShaderPermutationParameters
{
	// Type of vertex factory to compile.
	const FVertexFactoryType* VertexFactoryType;

	FMeshMaterialShaderPermutationParameters(EShaderPlatform InPlatform, const FMaterialShaderParameters& InMaterialParameters, const FVertexFactoryType* InVertexFactoryType, int32 InPermutationId, EShaderPermutationFlags InFlags)
		: FMaterialShaderPermutationParameters(InPlatform, InMaterialParameters, InPermutationId, InFlags)
		, VertexFactoryType(InVertexFactoryType)
	{}
};

/**
 * Whether a mesh material shader should be compiled with USING_VARIABLE_RATE_SHADING.
 * Masked and pixel depth offset materials are excluded because their PSOs never enable hardware VRS (see ShouldMaterialAllowHardwareVariableRateShading).
 * On some platforms the define slightly changes the SV_Position.zw seen by the pixel shader, which pixel depth offset and opacity masks can depend on.
 * A pass compiled without it, such as the velocity pass, can then write a different depth or clip different pixels, and the base pass depth test fails.
 */
inline bool ShouldCompileWithHardwareVariableRateShading(const FMaterialShaderPermutationParameters& Parameters)
{
	return HardwareVariableRateShadingSupportedByPlatform(Parameters.Platform)
		&& Parameters.MaterialParameters.bAllowVariableRateShading
		&& !Parameters.MaterialParameters.bIsMasked
		&& !Parameters.MaterialParameters.bHasPixelDepthOffsetConnected;
}

struct FVertexFactoryShaderPermutationParameters
{
	const FShaderType* ShaderType;
	const FVertexFactoryType* VertexFactoryType;
	FMaterialShaderParameters MaterialParameters;
	EShaderPlatform Platform;
	EShaderPermutationFlags Flags;

	FVertexFactoryShaderPermutationParameters(
		EShaderPlatform InPlatform,
		const FMaterialShaderParameters& InMaterialParameters,
		const FVertexFactoryType* InVertexFactoryType,
		const FShaderType* InShaderType,
		EShaderPermutationFlags InFlags
		)
		: ShaderType(InShaderType)
		, VertexFactoryType(InVertexFactoryType)
		, MaterialParameters(InMaterialParameters)
		, Platform(InPlatform)
		, Flags(InFlags)
	{}
};

/**
 * A shader meta type for material-linked shaders which use a vertex factory.
 */
class FMeshMaterialShaderType : public FShaderType
{
public:
	struct CompiledShaderInitializerType : FMaterialShaderType::CompiledShaderInitializerType
	{
		const FVertexFactoryType* VertexFactoryType;
		CompiledShaderInitializerType(
			const FShaderType* InType,
			int32 PermutationId,
			const FShaderCompilerOutput& CompilerOutput,
			const FMaterialUniformView& InUniforms,
			uint64 InMaterialShaderMapHash,
			const FString& InDebugDescription,
			const FShaderPipelineType* InShaderPipeline,
			const FVertexFactoryType* InVertexFactoryType
			):
			FMaterialShaderType::CompiledShaderInitializerType(InType,PermutationId,CompilerOutput,InUniforms,InMaterialShaderMapHash,InShaderPipeline,InVertexFactoryType,InDebugDescription),
			VertexFactoryType(InVertexFactoryType)
		{}
	};

	IMPLEMENT_SHADER_TYPE_CONSTRUCTOR(FMeshMaterialShaderType, EShaderTypeForDynamicCast::MeshMaterial, TEXT("mesh material shader"));

#if WITH_EDITOR
	/**
	 * Enqueues a compilation for a new shader of this type.
	 * @param Platform - The platform to compile for.
	 * @param Material - The material to link the shader with.
	 * @param VertexFactoryType - The vertex factory to compile with.
	 */
	UE_API void BeginCompileShader(
		EShaderCompileJobPriority Priority,
		uint32 ShaderMapJobId,
		int32 PermutationId,
		EShaderPlatform Platform,
		EShaderPermutationFlags PermutationFlags,
		const FMaterial* Material,
		const FMaterialCompilationOutput& CompilationOutput,
		FSharedShaderCompilerEnvironment* MaterialEnvironment,
		const FVertexFactoryType* VertexFactoryType,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs,
		const FString& DebugGroupName,
		const TCHAR* DebugDescription,
		const TCHAR* DebugExtension
		) const;

	UE_API static void BeginCompileShaderPipeline(
		EShaderCompileJobPriority Priority,
		uint32 ShaderMapJobId,
		int32 PermutationId,
		EShaderPlatform Platform,
		EShaderPermutationFlags PermutationFlags,
		const FMaterial* Material,
		const FMaterialCompilationOutput& CompilationOutput,
		FSharedShaderCompilerEnvironment* MaterialEnvironment,
		const FVertexFactoryType* VertexFactoryType,
		const FShaderPipelineType* ShaderPipeline,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs,
		const FString& DebugGroupName,
		const TCHAR* DebugDescription,
		const TCHAR* DebugExtension
		);
#endif // WITH_EDITOR

	/**
	 * Checks if the shader type should be cached for a particular platform, material, and vertex factory type.
	 * @param Platform - The platform to check.
	 * @param Material - The material to check.
	 * @param VertexFactoryType - The vertex factory type to check.
	 * @return True if this shader type should be cached.
	 */
	UE_API bool ShouldCompilePermutation(EShaderPlatform Platform, const FMaterialShaderParameters& MaterialParameters, const FVertexFactoryType* VertexFactoryType, int32 PermutationId, EShaderPermutationFlags Flags) const;

	UE_API static bool ShouldCompileVertexFactoryPermutation(EShaderPlatform Platform, const FMaterialShaderParameters& MaterialParameters, const FVertexFactoryType* VertexFactoryType, const FShaderType* ShaderType, EShaderPermutationFlags Flags);

	UE_API static bool ShouldCompileVertexFactoryPipeline(const FShaderPipelineType* ShaderPipelineType, EShaderPlatform Platform, const FMaterialShaderParameters& MaterialParameters, const FVertexFactoryType* VertexFactoryType, EShaderPermutationFlags Flags);

	UE_API static bool ShouldCompilePipeline(const FShaderPipelineType* ShaderPipelineType, EShaderPlatform Platform, const FMaterialShaderParameters& MaterialParameters, const FVertexFactoryType* VertexFactoryType, EShaderPermutationFlags Flags);

#if WITH_EDITOR
	/**
	 * Sets up the environment used to compile an instance of this shader type.
	 * @param Platform - Platform to compile for.
	 * @param Environment - The shader compile environment that the function modifies.
	 */
	UE_API void SetupCompileEnvironment(EShaderPlatform Platform, const FMaterialShaderParameters& MaterialParameters, const FVertexFactoryType* VertexFactoryType, int32 PermutationId, EShaderPermutationFlags PermutationFlags, FShaderCompilerEnvironment& Environment) const;
#endif // WITH_EDITOR
};

#undef UE_API
