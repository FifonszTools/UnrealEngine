// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/StringBuilder.h"
#include "RHIShaderPlatform.h"
#include "Templates/RefCounting.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR

class FMaterial;
class FMaterialCompilationOutput;
class FMaterialShaderMap;
class FMaterialShaderMapId;
class FMaterialShaderType;
class FMaterialUniformView;
class FMeshMaterialShaderType;
class FShader;
class FShaderCommonCompileJob;
class FShaderCompileJob;
class FShaderPipelineType;
class FVertexFactoryType;
class ITargetPlatform;

enum class EMaterialShaderPrecompileMode;
enum class EShaderCompileJobPriority : uint8;
enum class EShaderPermutationFlags : uint32;

struct FConservativeShaderParameters;
struct FMaterialShaderMapAsyncLoadContext;
struct FSharedShaderCompilerEnvironment;

/**
 * The FMaterialShaderMap and material shader type bodies the files of MaterialBuild call one another's: the shader map's
 * compile and cache in MaterialShaderMapBuild.cpp, the mesh material shader jobs in MeshMaterialShaderBuild.cpp. The ones
 * other modules call are in Materials/MaterialShaderMapBuild.h.
 */
namespace UE::MaterialBuild
{

/**
 * Begins loading the shader map for Material from the derived data cache. If InShaderMap is valid, loads only the shaders
 * it lacks. Sets OutDDCKeyDesc to a description of the key, for debugging.
 */
TSharedRef<FMaterialShaderMapAsyncLoadContext> BeginLoadShaderMapFromDDC(const FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, TRefCountPtr<FMaterialShaderMap>& InShaderMap, FString& OutDDCKeyDesc);

/** Saves ShaderMap to the derived data cache. */
void SaveShaderMapToDDC(FMaterialShaderMap& ShaderMap, const FConservativeShaderParameters& ShaderParameters);

/** The shader map compiling under CompilingId, or null. */
FMaterialShaderMap* FindCompilingShaderMap(uint32 CompilingId);

/** Releases the compiling id of ShaderMap, which then can't be found by it. */
void ReleaseShaderMapCompilingId(FMaterialShaderMap& ShaderMap);

/** Releases the compiling id of ShaderMap, cancelling its jobs, once no material and no external code depend on it. */
void CheckReleaseShaderMapCompilingId(FMaterialShaderMap& ShaderMap);

/** Records that Material waits for ShaderMap to compile. */
void AddShaderMapCompilingDependency(FMaterialShaderMap& ShaderMap, FMaterial* Material);

/** Records that Material no longer waits for ShaderMap, and releases its compiling id when nothing else does. */
void RemoveShaderMapCompilingDependency(FMaterialShaderMap& ShaderMap, FMaterial* Material);

/** Submits the compile jobs of ShaderMap for Material. Returns how many it submitted. */
int32 SubmitShaderMapCompileJobs(const FMaterialShaderMap& ShaderMap, uint32 CompilingShaderMapId, const FMaterial* Material, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, EShaderCompileJobPriority Priority);

/** Compiles the shaders of Material for ShaderMapId into ShaderMap. */
void CompileShaderMap(FMaterialShaderMap& ShaderMap, FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, const FMaterialCompilationOutput& MaterialCompilationOutput, EShaderPlatform Platform, EMaterialShaderPrecompileMode PrecompileMode);

/** Appends the compile state of ShaderMap to OutDebugInfo, for reports of stalled cooks. */
void AppendShaderMapCompileStateDebugInfo(const FMaterialShaderMap& ShaderMap, FStringBuilderBase& OutDebugInfo);

/** The bodies of FMaterialShaderType::BeginCompileShader and BeginCompileShaderPipeline. */
void BeginCompileMaterialShader(const FMaterialShaderType& ShaderType, EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);
void BeginCompileMaterialShaderPipeline(EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FShaderPipelineType* ShaderPipeline, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);

/** The bodies of FMeshMaterialShaderType::BeginCompileShader and BeginCompileShaderPipeline. */
void BeginCompileMeshMaterialShader(const FMeshMaterialShaderType& ShaderType, EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FVertexFactoryType* VertexFactoryType, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);
void BeginCompileMeshMaterialShaderPipeline(EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FVertexFactoryType* VertexFactoryType, const FShaderPipelineType* ShaderPipeline, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);

/** Creates the shader of ShaderType that CurrentJob compiled, or returns an equivalent existing one. */
FShader* FinishCompileMaterialShader(const FMaterialShaderType& ShaderType, const FMaterialUniformView& Uniforms, uint64 MaterialShaderMapHash, const FShaderCompileJob& CurrentJob, const FShaderPipelineType* ShaderPipelineType, const FString& DebugDescription);
FShader* FinishCompileMeshMaterialShader(const FMeshMaterialShaderType& ShaderType, const FMaterialUniformView& Uniforms, uint64 MaterialShaderMapHash, const FShaderCompileJob& CurrentJob, const FShaderPipelineType* ShaderPipelineType, const FString& DebugDescription);

} // namespace UE::MaterialBuild

#endif // WITH_EDITOR
