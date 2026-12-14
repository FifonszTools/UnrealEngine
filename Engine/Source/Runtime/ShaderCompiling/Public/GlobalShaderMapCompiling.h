// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "ProfilingDebugging/CookStats.h"
#include "RHIDefinitions.h"
#include "Shader.h"
#include "ShaderCompilerCore.h"
#include "ShaderCompilerJobTypes.h"

class FGlobalShaderMap;
class FGlobalShaderMapId;
class FGlobalShaderType;
class ITargetPlatform;
namespace UE::DerivedData { struct FCacheKey; }

#define UE_API SHADERCOMPILING_API

UE_API bool AreShaderErrorsFatal();
UE_API bool CreateShadersOnLoad();
extern UE_API int32 GCreateShadersOnLoad;

extern UE_API const ITargetPlatform* GGlobalShaderTargetPlatform[SP_NumPlatforms];
extern UE_API FGlobalShaderMap* GGlobalShaderMap_DeferredDeleteCopy[SP_NumPlatforms];

/** Loads the global shader map some other way than the cache file (ODSC). Called by CompileGlobalShaderMap while the platform has no map. */
extern UE_API void (*GLoadGlobalShaderMapHook)(EShaderPlatform Platform);

/**
 * The start of CompileGlobalShaderMap, for a caller that loads the map from a cooked global shader cache: drops the map on
 * a refresh, gives a platform that must not render an empty map, and lets ODSC load it. True if the platform still has
 * no map, for the caller to fill with LoadGlobalShaderMapFromArchive, or with CompileGlobalShaderMap if it has no cache.
 * CompileGlobalShaderMap itself never reads the cache file: EngineRuntime's LoadGlobalShaderMap reads it.
 */
UE_API bool BeginLoadGlobalShaderMap(EShaderPlatform Platform, bool bRefreshShaderMap);

/** Fills the global shader map of Platform, which has none, with the shaders read from Ar, a cooked global shader cache. */
UE_API void LoadGlobalShaderMapFromArchive(EShaderPlatform Platform, FArchive& Ar);

/** Path of the cooked global shader cache file for Platform, relative to the root directory: SaveGlobalShaderFile writes it. */
UE_API FString GetGlobalShaderCacheFilename(EShaderPlatform Platform);

/** Fatal error if GGlobalShaderMap[Platform] lacks a global shader or pipeline that Platform compiles. */
UE_API void VerifyCookedGlobalShaders(EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags);

/** Frees the global shader map of the running feature level, on exit. */
UE_API void ShutdownGlobalShaderMap();

#if WITH_EDITOR
class FGlobalShaderTypeCompiler
{
public:
	/**
	* Enqueues compilation of a shader of this type.
	*/
	UE_API static void BeginCompileShader(const FGlobalShaderType* ShaderType, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, TArray<FShaderCommonCompileJobPtr>& NewJobs);

	/**
	* Enqueues compilation of a shader pipeline of this type.
	*/
	UE_API static void BeginCompileShaderPipeline(EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FShaderPipelineType* ShaderPipeline, TArray<FShaderCommonCompileJobPtr>& NewJobs);

	/** Either returns an equivalent existing shader of this type, or constructs a new instance. */
	static FShader* FinishCompileShader(const FGlobalShaderType* ShaderType, const FShaderCompileJob& CompileJob, const FShaderPipelineType* ShaderPipelineType);
};
#endif // WITH_EDITOR

/** Returns whether all global shader types containing the substring are complete and ready for rendering. if type name is null, check everything */
extern UE_API bool IsGlobalShaderMapComplete(const TCHAR* TypeNameSubstring = nullptr);
extern UE_API bool IsGlobalShaderMapComplete(const TCHAR* TypeNameSubstring, FGlobalShaderMap* GlobalShaderMap, EShaderPlatform Platform, FString* FailureReason = nullptr);

#if WITH_EDITORONLY_DATA
/** Returns the delegate triggered when global shaders compilation jobs start. */
DECLARE_MULTICAST_DELEGATE(FOnGlobalShadersCompilation);
extern UE_API FOnGlobalShadersCompilation& GetOnGlobalShaderCompilation();
#endif // WITH_EDITORONLY_DATA

/**
* Makes sure all global shaders are loaded and/or compiled for the passed in platform.
* Note: if compilation is needed, this only kicks off the compile.
*
* @param	Platform						Platform to verify global shaders for
* @param	bLoadedFromCacheFile			Load the shaders from cache, will error out and not compile shaders if missing
* @param	OutdatedShaderTypes				Optional list of shader types, will trigger compilation job for shader types found in this list even if the map already has the shader.
* @param	OutdatedShaderPipelineTypes		Optional list of shader pipeline types, will trigger compilation job for shader pipeline types found in this list even if the map already has the pipeline.
*/
extern UE_API void VerifyGlobalShaders(EShaderPlatform Platform, bool bLoadedFromCacheFile, const TArray<const FShaderType*>* OutdatedShaderTypes = nullptr, const TArray<const FShaderPipelineType*>* OutdatedShaderPipelineTypes = nullptr);
extern UE_API void VerifyGlobalShaders(EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, bool bLoadedFromCacheFile, const TArray<const FShaderType*>* OutdatedShaderTypes = nullptr, const TArray<const FShaderPipelineType*>* OutdatedShaderPipelineTypes = nullptr, const FShaderCompilerFlags& InExtraCompilerFlags = {});

/**
* Begins recompiling the specified global shader types, and flushes their bound shader states.
* FinishRecompileGlobalShaders must be called after this and before using the global shaders for anything.
*/
extern UE_API void BeginRecompileGlobalShaders(const TArray<const FShaderType*>& OutdatedShaderTypes, const TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, EShaderPlatform ShaderPlatform, const ITargetPlatform* TargetPlatform = nullptr, const FShaderCompilerFlags& InExtraCompilerFlags = {});

/** Finishes recompiling global shaders.  Must be called after BeginRecompileGlobalShaders. */
extern UE_API void FinishRecompileGlobalShaders();

#if WITH_EDITOR
/** Called by the shader compiler to process completed global shader jobs. */
extern UE_API void ProcessCompiledGlobalShaders(const TArray<FShaderCommonCompileJobPtr>& CompilationResults);

/** Serializes a global shader map to an archive (used with recompiling shaders for a remote console) */
extern UE_API void SaveGlobalShadersForRemoteRecompile(FArchive& Ar, EShaderPlatform ShaderPlatform);

extern UE_API void CompileGlobalShaderMapForRemote(const TArray<const FShaderType*>& OutdatedShaderTypes, const TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, const EShaderPlatform ShaderPlatform, const ITargetPlatform* TargetPlatform, const ITargetPlatform* GlobalShaderMapTargetPlatform, TArray<uint8>* OutArray, const FShaderCompilerFlags& InExtraCompilerFlags = {});

extern UE_API FUtf8String GetGlobalShaderMapKeyString(const FGlobalShaderMapId& ShaderMapId, EShaderPlatform Platform, TArray<FShaderTypeDependency> const& Dependencies);
extern UE_API UE::DerivedData::FCacheKey GetGlobalShaderMapKey(const FGlobalShaderMapId& ShaderMapId, EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, TArray<FShaderTypeDependency> const& Dependencies);
extern UE_API UE::FSharedString GetGlobalShaderMapName(const FGlobalShaderMapId& ShaderMapId, EShaderPlatform Platform, const FString& Key);
#endif // WITH_EDITOR

/**
* Saves the global shader map as a file for the target platform.
* @return the name of the file written
*/
extern UE_API FString SaveGlobalShaderFile(EShaderPlatform Platform, FString SavePath, class ITargetPlatform* TargetPlatform = nullptr);

extern UE_API void CompileGlobalShaderMap(bool bRefreshShaderMap=false);
extern UE_API void CompileGlobalShaderMap(ERHIFeatureLevel::Type InFeatureLevel, bool bRefreshShaderMap=false);
extern UE_API void CompileGlobalShaderMap(EShaderPlatform Platform, bool bRefreshShaderMap = false);
extern UE_API void CompileGlobalShaderMap(EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, bool bRefreshShaderMap);

extern UE_API const FGuid& GetGlobalShaderMapDDCGuid();
extern UE_API bool ShouldDumpShaderDDCKeys();
extern UE_API void DumpShaderDDCKeyToFile(const EShaderPlatform InPlatform, bool bWithEditor, const TCHAR* DebugGroupName, const FString& DDCKey);

#if ENABLE_COOK_STATS
namespace GlobalShaderCookStats
{
	extern UE_API FCookStats::FDDCResourceUsageStats UsageStats;
	extern UE_API int32 ShadersCompiled;
}
#endif

#undef UE_API
