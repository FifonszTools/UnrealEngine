// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/StringBuilder.h"
#include "RHIShaderPlatform.h"
#include "Templates/Function.h"
#include "Templates/RefCounting.h"

#define UE_API RENDERASSETS_API

#if WITH_EDITOR

class FMaterial;
class FMaterialShaderMap;
class FMaterialShaderMapId;
class FMaterialUniformView;
class FShaderCommonCompileJob;
class FShaderParametersMetadata;
class FShaderPipelineType;
class FShaderType;
class FVertexFactoryType;
class ITargetPlatform;

enum class EMaterialShaderPrecompileMode;
enum class EShaderCompileJobPriority : uint8;

struct FShaderCompilerEnvironment;
struct FStaticParameterSet;

namespace UE::Materials
{

/**
 * The bodies of the FMaterial methods that cache and compile shader maps. Registered by MaterialBuild.
 * Without it nothing compiles: caching reports failure and compilation counts as finished.
 * The bodies that need Engine code (Translate and its users) are on IMaterialBuildHost.
 */
class IMaterialCompileHost
{
public:
	virtual void AddShaderMapIDsWithUnfinishedCompilation(FMaterial& Material, TArray<int32>& ShaderMapIds) = 0;
	virtual bool IsCompilationFinished(const FMaterial& Material) = 0;
	virtual void CancelSupersededPendingCache(FMaterial& Material) = 0;
	virtual void CancelCompilation(FMaterial& Material) = 0;
	virtual void FinishCompilation(FMaterial& Material) = 0;
	virtual void FinishCompilationBatch(const TCHAR* MaterialName, const TArray<FMaterial*>& MaterialsToCompile) = 0;
	virtual void SetCompilingShaderMap(FMaterial& Material, FMaterialShaderMap* InMaterialShaderMap) = 0;
	virtual bool ReleaseGameThreadCompilingShaderMap(FMaterial& Material) = 0;
	virtual bool TryMakeCookedShaderMapCompilable(FMaterial& Material, FString& OutFailureReason) = 0;
	virtual void SetupMaterialEnvironment(const FMaterial& Material, TConstArrayView<FShaderParametersMetadata*> InUniformBufferStructs, const FMaterialUniformView& InUniforms, FShaderCompilerEnvironment& OutEnvironment) = 0;
	virtual FString GetUniqueAssetName(const FMaterial& Material, const FMaterialShaderMapId& ShaderMapId) = 0;
	virtual void BeginCacheShaders(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback) = 0;
	virtual bool ValidateCacheAttempt(const FMaterial& Material) = 0;
	virtual bool FinishCacheShaders(const FMaterial& Material) = 0;
	virtual void CacheGivenTypes(FMaterial& Material, const TArray<const FVertexFactoryType*>& VFTypes, const TArray<const FShaderPipelineType*>& PipelineTypes, const TArray<const FShaderType*>& ShaderTypes) = 0;
	virtual bool BeginCompileShaderMap(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, const FStaticParameterSet& StaticParameterSet, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform) = 0;
	virtual void SubmitCompileJobs_GameThread(FMaterial& Material, EShaderCompileJobPriority Priority) = 0;
	virtual void SubmitCompileJobs_RenderThread(const FMaterial& Material, EShaderCompileJobPriority Priority) = 0;
	virtual uint64 GetReferencedTexturesHash(const FMaterial& Material) = 0;
	virtual uint64 GetExpressionIncludesHash(const FMaterial& Material) = 0;
	virtual void UpdateEditorLoadedMaterialResources(EShaderPlatform InShaderPlatform) = 0;
	virtual void PrepareDestroy_GameThread(FMaterial& Material) = 0;
	virtual void AppendCompileStateDebugInfo(const FMaterial& Material, FStringBuilderBase& OutDebugInfo) = 0;
	virtual void SubmitOnDemandCompileJobs(const FMaterial& Material, TArray<TRefCountPtr<FShaderCommonCompileJob>>& CompileJobs, const FMaterialShaderMap& ShaderMap) = 0;

protected:
	~IMaterialCompileHost() = default;
};

UE_API void SetMaterialCompileHost(IMaterialCompileHost* Host);
IMaterialCompileHost& GetMaterialCompileHost();

} // namespace UE::Materials

#endif // WITH_EDITOR

#undef UE_API
