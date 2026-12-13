// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Set.h"
#include "Hash/ShaderHash.h"
#include "RHIDefinitions.h"
#include "Templates/Function.h"

#define UE_API RENDERASSETS_API

class FMaterial;
class FMaterialShaderMapId;
class FShaderType;
class FShaderPipelineType;
class FVertexFactoryType;
struct FMaterialShaderParameters;
enum class EShaderPermutationFlags : uint32;
enum EShaderPlatform : uint16;

class FShaderLayoutEntry
{
public:
	FShaderLayoutEntry() : ShaderType(nullptr), PermutationId(0) {}
	FShaderLayoutEntry(FShaderType* InShaderType, int32 InPermutationId) : ShaderType(InShaderType), PermutationId(InPermutationId) {}

	FShaderType* ShaderType;
	int32 PermutationId;
};

class FShaderMapLayout
{
public:
	EShaderPlatform Platform;
	TArray<FShaderLayoutEntry> Shaders;
	TArray<FShaderPipelineType*> ShaderPipelines;
};

class FMeshMaterialShaderMapLayout : public FShaderMapLayout
{
public:
	explicit FMeshMaterialShaderMapLayout(FVertexFactoryType* InVertexFactoryType) : VertexFactoryType(InVertexFactoryType) {}

	FVertexFactoryType* VertexFactoryType;
};

class FMaterialShaderMapLayout : public FShaderMapLayout
{
public:
	TArray<FMeshMaterialShaderMapLayout> MeshShaderMaps;
	FShaderHash ShaderMapHash;
#if WITH_EDITOR
	/** Only available if AllowShaderCompiling(). Includes all of ShaderMapHash, plus hash of the shader source files. */
	FShaderHash ShaderCompileHash;
#endif
};

/**
 * Helper class to identify and remove shader types that are going to be used by the pipelines.
 * Standalone shaders of that type should no longer be required, but removing them from the shadermap layout is a bigger endeavour.
 */
class FPipelinedShaderFilter
{
	TSet<const FShaderType*> PipelinedShaderTypes;
	bool bAnyTypesExcluded = false;

public:
	UE_API FPipelinedShaderFilter(EShaderPlatform ShaderPlatform, TArray<FShaderPipelineType*> Pipelines, const FMaterialShaderMapId& ShaderMapId);

	inline bool IsPipelinedType(const FShaderType* Type) const
	{
		return bAnyTypesExcluded ? PipelinedShaderTypes.Contains(Type) : false;
	}
};

UE_API const FMaterialShaderMapLayout& AcquireMaterialShaderMapLayout(EShaderPlatform Platform, EShaderPermutationFlags Flags, const FMaterialShaderParameters& MaterialParameters);

/**
 * Visits every shader of Layout that UE::MaterialBuild::SubmitShaderMapCompileJobs compiles for Material: the shaders and
 * pipelines Material caches, each pipeline stage with its pipeline, and each standalone shader unless a pipeline that
 * optimizes unused outputs replaces it.
 */
UE_API void ForEachShaderInMaterialShaderMapLayout(
	const FMaterial& Material,
	EShaderPlatform Platform,
	const FMaterialShaderMapLayout& Layout,
	const FMaterialShaderMapId& ShaderMapId,
	TFunctionRef<void(const FVertexFactoryType* VertexFactoryType, const FShaderType* ShaderType, const FShaderPipelineType* PipelineType, int32 PermutationId)> Visitor);

#undef UE_API
