// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderCompiler.h: Platform independent shader compilation definitions.
=============================================================================*/

#pragma once

#include "Templates/RefCounting.h"
#include "MaterialQualityLevel.h"
#include "HAL/PlatformProcess.h"
#include "ShaderCore.h"
#include "ShaderCompilerCore.h"
#include "ShaderCompilerJobTypes.h"
#include "Shader.h"
#include "HAL/RunnableThread.h"
#include "HAL/Runnable.h"
#include "Templates/Atomic.h"
#include "Templates/UniquePtr.h"
#include "Templates/DontCopy.h"
#include "HAL/ThreadSafeCounter.h"
#include "RHIDefinitions.h"
#include "GBufferInfo.h"
#include "ShaderMaterial.h"
#include "Math/Interval.h"
#include "Misc/ScopeRWLock.h"
#include "IAssetCompilingManager.h"
#include "Containers/ArrayView.h"
#include "Containers/HashTable.h"
#include "Containers/List.h"
#include "Containers/Deque.h"
#include "Hash/Blake3.h"
#include "Hash/CityHash.h"
#include "SceneTypes.h"
#include "UObject/StrongObjectPtr.h"
#include "ShaderCompileJobManager.h"
#include "GlobalBeginCompileShader.h"
#include "GlobalShaderMapCompiling.h"
#include "ShaderGenerationUtil.h"

#if WITH_EDITOR
#include "Materials/MaterialShaderCompileJobManager.h"
#endif

#include <atomic>

#define UE_API ENGINE_API

class FAsyncCompilationNotification;
class FCbObjectView;
class FCbWriter;
class FVertexFactoryType;
class IDistributedBuildController;
class FMaterialShaderMap;
class FShaderCompileJob;
struct FShaderCompilerStats;
class FShaderKeyGenerator;
class FShaderPipelineCompileJob;
class UMaterialInterface;
class FJsonObject;
struct FAnalyticsEventAttribute;

namespace UE { class FShaderCompileDerivedDataBuildThreadRunnable; }

/**
 * Returns true if we should compile shaders that are only compiled in on demand shader compilation
 * modes and not stored in cooked shader maps. This can be useful for debug shaders.
 */
extern UE_API bool ShouldCompileODSCOnlyShaders();

/**
 * The shader compile job manager as an asset compiling manager. In the editor it updates the primitives and viewports that
 * use materials whose shader maps changed.
 */
class FShaderCompilingManager
#if WITH_EDITOR
	: public FMaterialShaderCompileJobManager
#else
	: public FShaderCompileJobManager
#endif
	, IAssetCompilingManager
{
public:
	UE_API FShaderCompilingManager();
	UE_API ~FShaderCompilingManager();

	/** Get the name of the asset type this compiler handles */
	UE_API static FName GetStaticAssetTypeName();

	UE_API void FinishAllCompilation() override;

	/**
	 * Shutdown the shader compiler manager, this will shutdown immediately and not process any more shader compile requests.
	 */
	UE_API void Shutdown() override;

	/** Returns whether async compiling is happening, pending material caches included. Hides the FShaderCompileJobManager version. */
	bool IsCompiling() const
	{
		return FShaderCompileJobManager::IsCompiling() || GetNumPendingMaterialCaches() > 0;
	}

	/** Returns the number of material resources whose shader caching is waiting on asynchronous work before it can finish. */
	UE_API int32 GetNumPendingMaterialCaches() const;

	/** Marks the render state of the primitives using any of UpdatedMaterials dirty. MaterialUpdateID is the render tracing ID of the update, or 0. */
	UE_API void PropagateMaterialInterfaceChangesToPrimitives(TArrayView<UMaterialInterface*> UpdatedMaterials, uint64 MaterialUpdateID);

	/** Finish the material caches whose asynchronous work completed, then process the compiled shader maps. Hide the FShaderCompileJobManager versions. */
	UE_API void ProcessAsyncResults(float TimeSlice, bool bBlockOnGlobalShaderCompletion);
	UE_API void ProcessAsyncResults(bool bLimitExecutionTime, bool bBlockOnGlobalShaderCompletion);

private:
	FName GetAssetTypeName() const override;
	FTextFormat GetAssetNameFormat() const override;
	TArrayView<FName> GetDependentTypeNames() const override;
	int32 GetNumRemainingAssets() const override;
	void ProcessAsyncTasks(bool bLimitExecutionTime = false) override;
	void ProcessAsyncTasks(const AssetCompilation::FProcessAsyncTaskParams& Params) override;

#if WITH_EDITOR
	void OnMaterialShaderMapsUpdated(TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>>& MaterialsToUpdate) override;
	void OnGlobalShadersCompiled() override;
#else
	/** Material shader maps are only finalized in the editor. */
	void ProcessCompiledShaderMaps(TMap<int32, FShaderMapFinalizeResults>& CompiledShaderMaps, float TimeBudget) override {}
#endif
	void UpdateNumRemainingAssets() override;
	int64 GetQueuedAssetMemory() const override;

	/** Propagate the completed compile to primitives that might be using the materials compiled. MaterialUpdateID is the render tracing ID of the update, or 0. */
	void PropagateMaterialChangesToPrimitives(TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>>& MaterialsToUpdate, uint64 MaterialUpdateID);

	/** Used to show a notification accompanying progress. */
	TUniquePtr<FAsyncCompilationNotification> Notification;

	/** Last value of GetNumRemainingAssets */
	int32 LastNumRemainingAssets = 0;

#if WITH_EDITOR
	TMap<FString, FDelegateHandle> DirectoryWatcherHandles;
#endif // WITH_EDITOR
};

/** The global shader compiling thread manager. */
extern UE_API FShaderCompilingManager* GShaderCompilingManager;

extern void GetOutdatedShaderTypes(TArray<const FShaderType*>& OutdatedShaderTypes, TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, TArray<const FVertexFactoryType*>& OutdatedFactoryTypes);

/** Implementation of the 'recompileshaders' console command.  Recompiles shaders at runtime based on various criteria. */
extern bool RecompileShaders(const TCHAR* Cmd, FOutputDevice& Ar);

/** Precreates compute PSOs for global shaders. Separate from Compile/VerifyGlobalShaders to avoid blocking loads. */
extern UE_API void PrecacheComputePipelineStatesForGlobalShaders(ERHIFeatureLevel::Type FeatureLevel, const ITargetPlatform* TargetPlatform);

/**
* Forces a recompile of the global shaders.
*/
extern UE_API void RecompileGlobalShaders();

/**
* Recompiles global shaders and material shaders
* rebuilds global shaders and also
* clears the cooked platform data for all materials if there is a global shader change detected
* can be slow
*/
extern UE_API bool RecompileChangedShadersForPlatform(const FString& PlatformName);

/** Serializes a global shader map to an archive (used with recompiling shaders for a remote console) */
extern UE_API void LoadGlobalShadersForRemoteRecompile(FArchive& Ar, EShaderPlatform ShaderPlatform);

struct FODSCRequestPayload
{
	/** The shader platform to compile for. */
	EShaderPlatform ShaderPlatform;

	/** Which feature level to compile for. */
	ERHIFeatureLevel::Type FeatureLevel;

	/** Which material quality level to compile for. */
	EMaterialQualityLevel::Type QualityLevel;

	/** Which material do we compile for?. */
	FString MaterialName;

	/** The vertex factory type name to compile shaders for. */
	FString VertexFactoryName;

	/** The name of the pipeline to compile shaders for. */
	FString PipelineName;

	/** An array of shader type names for each stage in the Pipeline. */
	TArray<FString> ShaderTypeNames;

	/** The permutation ID to compile. */
	int32 PermutationId;

	/** A hash of the above information to uniquely identify a Request. */
	FString RequestHash;

	FODSCRequestPayload() {};
	UE_API FODSCRequestPayload(
		EShaderPlatform InShaderPlatform,
		ERHIFeatureLevel::Type InFeatureLevel,
		EMaterialQualityLevel::Type InQualityLevel,
		const FString& InMaterialName,
		const FString& InVertexFactoryName,
		const FString& InPipelineName,
		const TArray<FString>& InShaderTypeNames,
		int32 InPermutationId,
		const FString& InRequestHash
	);

	/**
	* Serializes FODSCRequestPayload value from or into this archive.
	*
	* @param Ar The archive to serialize to.
	* @param Value The value to serialize.
	* @return The archive.
	*/
	UE_API friend FArchive& operator<<(FArchive& Ar, FODSCRequestPayload& Elem);
};

enum class ODSCRecompileCommand
{
	None,
	Changed,
	Global,
	Material,
	SingleShader,
	ResetMaterialCache
};

extern UE_API const TCHAR* ODSCCmdEnumToString(ODSCRecompileCommand Cmd);

struct FShaderRecompileData
{
	/** The platform name to compile for. */
	FString PlatformName;

	/** Shader platform */
	EShaderPlatform ShaderPlatform = SP_NumPlatforms;

	ERHIFeatureLevel::Type FeatureLevel = ERHIFeatureLevel::SM5;

	EMaterialQualityLevel::Type QualityLevel = EMaterialQualityLevel::High;

	/** Additional compiler flags for debugging, e.g. for ODSC shader requests to skip optimizations for individual shaders or enable bindless during development. */
	FShaderCompilerFlags ExtraCompilerFlags = FShaderCompilerFlags();

	/** All filenames that have been changed during the shader compilation. */
	TArray<FString>* ModifiedFiles = nullptr;

	/** Mesh materials, returned to the caller.  */
	TArray<uint8>* MeshMaterialMaps = nullptr;

	/** Materials to load. */
	TArray<FString> MaterialsToLoad;

	/** The names of shader type file names to compile shaders for. */
	FString ShaderTypesToLoad;

	/** What type of shaders to recompile. All, Changed, Global, or Material? */
	ODSCRecompileCommand CommandType = ODSCRecompileCommand::Changed;

	/** Global shader map, returned to the caller.  */
	TArray<uint8>* GlobalShaderMap = nullptr;

	/** On-demand shader compiler payload.  */
	TArray<FODSCRequestPayload> ShadersToRecompile;

	/** Optional Array of the loaded materials  */
	TArray<TStrongObjectPtr<UMaterialInterface>>* LoadedMaterialsToRecompile = nullptr;

	/**
	 * Skips closing the file handles of the packages of the materials that were compiled and skips requesting a garbage collection.
	 * Set it when the process also edits those materials, where either would disturb open assets and unsaved changes.
	 */
	bool bPreserveLoadedState = false;

#if WITH_EDITOR
	TFunction<UMaterialInterface*(const FString&)> ODSCCustomLoadMaterial;
#endif

	/** Default constructor. */
	FShaderRecompileData() {};

	/** Recompile all the changed shaders for the current platform. */
	UE_API FShaderRecompileData(const FString& InPlatformName, TArray<FString>* OutModifiedFiles, TArray<uint8>* OutMeshMaterialMaps, TArray<uint8>* OutGlobalShaderMap);

	/** For recompiling just global shaders. */
	UE_API FShaderRecompileData(const FString& InPlatformName, EShaderPlatform InShaderPlatform, ODSCRecompileCommand InCommandType, TArray<FString>* OutModifiedFiles, TArray<uint8>* OutMeshMaterialMaps, TArray<uint8>* OutGlobalShaderMap);

	UE_API friend FArchive& operator<<(FArchive& Ar, FShaderRecompileData& Elem);
};

#if WITH_EDITOR

/**
* Recompiles global shaders
*
* @param Args					Arguments and configuration for issuing recompiles.
* @param OutputDirectory		The directory the compiled data will be stored to
**/
extern UE_API void RecompileShadersForRemote(FShaderRecompileData& Args, const FString& OutputDirectory);

/** Frees resources and finalizes artifacts created during the cook of the given platforms.
 *  PlatformMetadataDirs, when supplied, is parallel to TargetPlatforms and gives each platform's cooked
 *  metadata directory so shader symbol info manifests can be mirrored there for publishing. */
extern UE_API void ShutdownShaderCompilers(TConstArrayView<const ITargetPlatform*> TargetPlatforms,
	TConstArrayView<FString> PlatformMetadataDirs = TConstArrayView<FString>());

/**
 * Opts in to late shader registration (see GAllowLateShaderRegistration in ShaderCore.h), for hosts that load modules when a
 * workload needs them. Call before RHI initialization. Shader data a module registers late is committed as the module
 * loads. In a process that can render, its global shaders are fetched or compiled before StartupModule, or for a source
 * directory the module maps in StartupModule, once that is mapped; binaries loaded without a module load event are only
 * processed at the end of the frame, and modules started while another is being processed are waited for afterwards.
 * Materials recompile when first drawn with a late type, so fetch late material shaders through FMaterial::TryGetShaders:
 * until the recompile, a shader map without the type counts as complete and the fatal-if-missing GetShader path asserts.
 * Only rendering resources gain late types: shader maps cached for cooking or other platforms, and materials without a
 * UMaterialInterface, keep the shaders they were compiled with until they are next rebuilt.
 * Ignored, with a warning, in processes that do not allow shader compiling.
 * Late types are added to the engine's type lists, name maps and sorted arrays, which have no lock, when committed, and
 * only once their shader source can be read. Load late modules on the game thread while no other thread reads them: no
 * rendering or asynchronous shader map loading in flight. The end-of-frame commit flushes both first.
 */
extern UE_API void EnableLateShaderRegistration();
#endif // WITH_EDITOR


/**
* Handles serializing in MeshMaterialMaps or GlobalShaderMap from a CookOnTheFly command and applying them to the in-memory shadermaps.
*
* @param MeshMaterialMaps				Byte array that contains the serialized material shadermap from across the network.
* @param MaterialsToLoad				The materials contained in the MeshMaterialMaps
* @param GlobalShaderMap				Byte array that contains the serialized global shadermap from across the network.
* @param ShaderPlatform				The shader platform the shadermaps were requested for.
**/
extern UE_API void ProcessCookOnTheFlyShaders(bool bReloadGlobalShaders, const TArray<uint8>& MeshMaterialMaps, const TArray<FString>& MaterialsToLoad, const TArray<uint8>& GlobalShaderMap, EShaderPlatform ShaderPlatform);

#undef UE_API
