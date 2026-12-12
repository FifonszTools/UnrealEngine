// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/IMaterialHost.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/IMaterialCookHost.h"
#include "Materials/IMaterialEditorOnlyDataHost.h"

#include "MaterialCacheDefinitions.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInterfaceEditorOnlyData.h"
#include "MaterialShared.h"
#include "RHI.h"
#include "RHIStaticStates.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/RenderingObjectVersion.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "UObject/UE5ReleaseStreamObjectVersion.h"
#include "VirtualTexturing.h"
#if WITH_EDITOR
#include "UObject/ObjectMacros.h"
#endif

namespace UE::Materials
{

#if WITH_EDITOR
struct FNullMaterialShaderMapAsyncLoadContext final : FMaterialShaderMapAsyncLoadContext
{
	virtual bool IsReady() const override { return true; }
	virtual TRefCountPtr<FMaterialShaderMap> Get() override { return nullptr; }
};
#endif

// Safe no-op hosts for processes running without Engine / shader compilation / cooking.
static struct FDefaultMaterialHost final : IMaterialHost
{
	virtual FVector4 GetRuntimeVirtualTextureUniformParameter(const URuntimeVirtualTexture&, int32) override { return FVector4::Zero(); }
	virtual IAllocatedVirtualTexture* GetAllocatedVirtualTexture(const URuntimeVirtualTexture&) override { return nullptr; }
	virtual bool IsRuntimeVirtualTextureLayerSRGB(const URuntimeVirtualTexture&, int32) override { return false; }
	virtual FVirtualTextureProducerHandle GetRuntimeVirtualTextureProducerHandle(const URuntimeVirtualTexture&) override { return FVirtualTextureProducerHandle(); }

	virtual void GetVirtualTexture2DLayout(const FVirtualTexture2DResource&, FVirtualTextureProducerHandle& OutProducer, uint32& OutTileSize, uint32& OutBorderSize, bool& OutSRGB, FRHISamplerState*& OutSampler) override
	{
		OutProducer = FVirtualTextureProducerHandle();
		OutTileSize = 0;
		OutBorderSize = 0;
		OutSRGB = false;
		OutSampler = nullptr;
	}

	virtual URuntimeVirtualTexture* CastToRuntimeVirtualTexture(UObject*) override { return nullptr; }
	virtual UToonProfile* CastToToonProfile(UObject*) override { return nullptr; }
	virtual UFont* CastToFont(UObject*) override { return nullptr; }
#if WITH_EDITORONLY_DATA
	virtual TSoftObjectPtr<UCurveLinearColor> ToCurveLinearColorSoftPtr(const TSoftObjectPtr<UObject>& SoftPtr) override { return TSoftObjectPtr<UCurveLinearColor>(SoftPtr.ToSoftObjectPath()); }
	virtual TSoftObjectPtr<UCurveLinearColorAtlas> ToCurveLinearColorAtlasSoftPtr(const TSoftObjectPtr<UObject>& SoftPtr) override { return TSoftObjectPtr<UCurveLinearColorAtlas>(SoftPtr.ToSoftObjectPath()); }
	virtual TSoftObjectPtr<UObject> FromCurveLinearColorSoftPtr(const TSoftObjectPtr<UCurveLinearColor>& SoftPtr) override { return TSoftObjectPtr<UObject>(SoftPtr.ToSoftObjectPath()); }
	virtual TSoftObjectPtr<UObject> FromCurveLinearColorAtlasSoftPtr(const TSoftObjectPtr<UCurveLinearColorAtlas>& SoftPtr) override { return TSoftObjectPtr<UObject>(SoftPtr.ToSoftObjectPath()); }
#endif

	virtual UTexture* GetFontPageTexture(const UFont&, int32) override { return nullptr; }
	virtual UObject* AsUObject(URuntimeVirtualTexture*) override { return nullptr; }

	virtual FUintVector4 GetMaterialCacheTagUniformData(const FGuid&) override { return FUintVector4(ForceInitToZero); }
	virtual FMaterialCacheTagBindingView GetMaterialCacheTagBindingData(const FGuid&) override { return FMaterialCacheTagBindingView(); }
	virtual void GetMaterialCacheFieldUniformData(const UMaterialCacheField*, FUintVector4 (&OutPackedEntry)[8]) override
	{
		for (FUintVector4& Entry : OutPackedEntry)
		{
			Entry = FUintVector4(ForceInitToZero);
		}
	}
	virtual void AddMaterialCacheTagInvalidationCallback(const FGuid&, void (*)(void*), void*) override {}
	virtual void AddMaterialCacheFieldInvalidationCallback(void (*)(void*), void*) override {}
	virtual void RemoveMaterialCacheInvalidationCallbacks(void*) override {}
	virtual uint32 AllocateMaterialCachePrimitiveTagOffset() override { return MATERIAL_CACHE_FIELD_INVALID_TAG; }
	virtual void FreeMaterialCachePrimitiveTagOffset(uint32) override {}

	virtual bool IsEngineInitialized() override { return false; }
	virtual EMaterialQualityLevel::Type GetCachedMaterialQualityLevel() override { return EMaterialQualityLevel::High; }
	virtual ERHIFeatureLevel::Type GetWorldFeatureLevel(const UObject&) override { return GMaxRHIFeatureLevel; }
	virtual EShaderPlatform GetWorldShaderPlatform(const UObject&) override { return GMaxRHIShaderPlatform; }
	virtual bool IsSelectionShown(const FSceneView&) override { return false; }
	virtual void RecreateAllRenderStates() override {}
	virtual bool IsSimpleStreamableAssetManagerEnabled() override { return false; }
	virtual void FastForceTextureFullyResident(UTexture&) override {}
	virtual void GetWorldGroupSamplerStates(FRHISamplerState*& OutWrap, FRHISamplerState*& OutClamp) override
	{
		if (GIsRHIInitialized)
		{
			OutWrap = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
			OutClamp = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		}
		else
		{
			OutWrap = nullptr;
			OutClamp = nullptr;
		}
	}
	virtual bool ShouldCreateShadersOnLoad() override { return false; }
	virtual bool ShouldUseMaterialTextureStreamingData() override { return false; }
	virtual bool HasRenderTracePhysicalMaterialOutputs(const UMaterial&) override { return false; }
	virtual void CopyEngineParameters(UMaterialInstanceDynamic&, const UMaterialInstance&) override {}
	virtual void CopyEngineParameterOverrides(UMaterialInstanceDynamic&, const UMaterialInstance&) override {}

	virtual void PopulateEngineParametersForProxy(const UMaterialInstance&, FMaterialInstanceParameterSet&) override {}
	virtual bool HasAnyEngineParameterOverride(const UMaterialInstance&) override { return false; }
	virtual bool AreEngineParameterOverridesValueRedundant(const UMaterialInstance&, bool&) override { return true; }
	virtual void ClearEngineParameterValues(UMaterialInstance&, EMaterialInstanceClearParameterFlag) override {}
	virtual bool AreEngineParameterOverridesEquivalent(const UMaterialInstance&, const UMaterialInstance&) override { return true; }
	virtual bool AreEngineNonParameterOverridesRedundant(const UMaterialInstance&, const UMaterialInterface&) override { return true; }
	virtual bool AreEngineRenderRelevantNonParameterOverridesRedundant(const UMaterialInstance&, const UMaterialInterface&) override { return true; }
	virtual bool GetEngineParameterOverrideValue(const UMaterialInstance&, EMaterialParameterType, const FMemoryImageMaterialParameterInfo&, FMaterialParameterMetadata&) override { return false; }
	virtual void ApplyEngineParameterOverrides(
		const UMaterialInstance&,
		EMaterialParameterType,
		TArrayView<const int32>,
		bool,
		TSet<FMaterialParameterInfo, DefaultKeyFuncs<FMaterialParameterInfo>, TInlineSetAllocator<32>>&,
		TMap<FMaterialParameterInfo, FMaterialParameterMetadata>&) override {}
	virtual void ReserveEngineParameterValues(UMaterialInstance&, EMaterialParameterType, int32) override {}
	virtual void AddEngineParameterValue(UMaterialInstance&, const FMaterialParameterInfo&, const FMaterialParameterMetadata&, EMaterialSetParameterValueFlags) override {}
	virtual void SetEngineParameterValue(UMaterialInstance&, const FMaterialParameterInfo&, const FMaterialParameterMetadata&, EMaterialSetParameterValueFlags) override {}
	virtual void PostLoadEngineParameterValues(UMaterialInstance&) override {}
	virtual void FixupLegacyMaterialSubsurfaceProfile(UMaterial&) override {}
	virtual void FixupLegacyMaterialInstanceSerialize(UMaterialInstance&, FArchive&) override {}
	virtual void PropagateInstanceToonProfiles(UMaterialInstance&) override {}
	virtual void AddEngineParameterResourceSize(const UMaterialInstance&, FResourceSizeEx&) override {}
	virtual void CopyEngineUniformParameters(UMaterialInstance&, const UMaterialInstance&) override {}
	virtual void CheckEngineUniformParametersEmpty(const UMaterialInstance&) override {}

	virtual IAllocatedVirtualTexture* AllocateVirtualTexture(FRHICommandListBase&, const FAllocatedVTDescription&) override { return nullptr; }
	virtual void DestroyVirtualTexture(IAllocatedVirtualTexture*) override {}
	virtual void AddVirtualTextureProducerDestroyedCallback(const FVirtualTextureProducerHandle&, FVTProducerDestroyedFunction*, void*) override {}
	virtual uint32 RemoveAllVirtualTextureProducerDestroyedCallbacks(const void*) override { return 0; }
	virtual void InvalidatePathTracedOutputForMaterialParameter() override {}
	virtual void NotifyMaterialFallbackProxiesMaterialized(TConstArrayView<const UMaterialInterface*>, bool) override {}

	virtual void RegisterFallbackProxyDependent(const UE::MaterialInstance::FRenderProxyDependencyContext&, const UMaterialInstance&) override {}
	virtual void FlushComponentFallbackProxyDependents(UMaterialInstance&) override {}
	virtual void PurgeFallbackProxyDependents(const UMaterialInstance&) override {}
	virtual void MarkFallbackProxyDependentDirty(UObject&) override {}

	virtual uint64 GetActiveMaterialUpdateTraceID() override { return 0; }
	virtual void TraceMaterialUpdateShaderMapsApplied(uint64, int32, TConstArrayView<bool>) override {}
	virtual void TraceMaterialUpdateMaterial(uint64, const FMaterial&) override {}

	virtual void SyncMaterialRenderProxyProfiles(UMaterialInterface&, FMaterialRenderProxy&) override {}

	virtual bool IsPSOShaderPreloadingEnabled() override { return false; }
	virtual void PrecachePostLoadPSOs(UMaterialInterface&) override {}
	virtual void PrecacheFallbackMaterialPSOs(UMaterialInterface*) override {}
	virtual FMaterialPSOPrecacheRequestID PrecacheMaterialPSOs(ERHIFeatureLevel::Type, FMaterial*, const FPSOPrecacheVertexFactoryData&, const FPSOPrecacheParams&, EPSOPrecachePriority, FGraphEventArray&) override { return INDEX_NONE; }
	virtual void ReleasePSOPrecacheData(TConstArrayView<FMaterialPSOPrecacheRequestID>) override {}
#if WITH_ODSC
	virtual bool IsODSCActive() override { return false; }
	virtual FMaterialShaderMap* FindODSCMaterialShaderMap(const FString&, const FMaterialShaderMapId&) override { return nullptr; }
	virtual void RegisterODSCMaterialShaderMaps(const FString&, TConstArrayView<FMaterialShaderMap*>) override {}
	virtual void UnregisterODSCMaterialName(const FMaterial*) override {}
	virtual void RegisterODSCMaterialInstance(const UMaterialInstance*) override {}
	virtual void UnregisterODSCMaterialInstance(const UMaterialInstance*) override {}
#endif
	virtual void RegisterCookedShaderStats(uint32, float, EShaderPlatform, const FString&, const FString&) override {}

#if WITH_EDITOR
	virtual void NotifyMaterialChanged(UMaterialInterface*) override {}
	virtual void NotifyReferencedTextureChanged(UMaterialInterface*) override {}
	virtual void NotifyMaterialDestroyed(UMaterialInterface*) override {}
	virtual void OnMaterialInvalidated(FMaterialRenderProxy*) override {}
	virtual void QueueLateShaderMaterialRecompile(const FMaterial*) override {}
	virtual void FinishTextureCompilation(TArrayView<UTexture*>) override {}
	virtual void SubmitRemainingJobsForWorld(UWorld*, EMaterialShaderPrecompileMode) override {}
	virtual bool IsRunningUserConstructionScript(const UObject&) override { return false; }
	virtual void UpdateAtlasPositionScalars(TArray<FScalarParameterValue>&) override {}
	virtual void RecompileMaterialWithDependents(UMaterialInterface&) override {}
	virtual void SwapEngineLayerParameterIndices(UMaterialInstance&, int32, int32) override {}
	virtual void RemoveEngineLayerParameterIndex(UMaterialInstance&, int32) override {}
	virtual void RemapEngineLayerParameterIndices(UMaterialInstance&, TArrayView<const int32>) override {}
	virtual void FixupLegacyFontParameterNames(UMaterialInstance&) override {}
	virtual bool IsPlayingSessionInEditor() override { return false; }
	virtual bool TryGetCurveAtlasIndex(UObject*, UObject*, int32&) override { return false; }
#endif
} GDefaultMaterialHost;

static IMaterialHost* GMaterialHost = &GDefaultMaterialHost;

void SetMaterialHost(IMaterialHost* Host)
{
	GMaterialHost = Host ? Host : &GDefaultMaterialHost;
}

IMaterialHost& GetMaterialHost()
{
	return *GMaterialHost;
}

// Default build host: IsMaterialMapDDCEnabled() returns false so a process without a build host never attempts PostLoad compilation.
static struct FDefaultMaterialBuildHost final : IMaterialBuildHost
{
	virtual bool IsMaterialMapDDCEnabled() override { return false; }
	virtual bool IsShaderCompilationSkipped() override { return true; }
	virtual bool AreShaderErrorsFatal() override { return false; }
	virtual void FinishAllShaderCompilation() override {}

	virtual uint64 GetExternalCodeReferencesHash(const FMaterialCachedExpressionData&) override { return 0; }

#if WITH_EDITORONLY_DATA
	virtual int32 GetMaterialInterfaceTextureStreamingDataVersion(const UMaterialInterface&) override { return 1; /* MATERIAL_TEXTURE_STREAMING_DATA_VERSION */ }
	virtual bool IsMaterialInterfaceTextureStreamingDataSorted(const UMaterialInterface&) override { return true; }
	virtual void SetMaterialInterfaceTextureStreamingDataSorted(UMaterialInterface&, bool) override {}
	virtual void ResetMaterialInterfaceTextureStreamingDataBuildState(UMaterialInterface&, int32) override {}
	virtual bool GetMaterialInterfaceAssetImportDataJson(const UMaterialInterface&, FString&) override { return false; }
	virtual FGuid GetMaterialInterfaceLightingGuid(const UMaterialInterface&) override { return FGuid(); }
	virtual void SetMaterialInterfaceLightingGuid(UMaterialInterface&, const FGuid&) override {}

	virtual void Material_SerializeEditorOnly(UMaterial& Material, FArchive& Ar) override
	{
		// Only legacy loading of old MD_Volume materials needs the build host; modern saves and CDO DeclareCustomVersions serialize nothing here.
		checkf(!Ar.IsLoading() || Material.MaterialDomain != MD_Volume || Ar.CustomVer(FRenderingObjectVersion::GUID) >= FRenderingObjectVersion::VolumeExtinctionBecomesRGB,
			TEXT("Material_SerializeEditorOnly requires a registered IMaterialBuildHost when loading legacy volume materials"));
	}
	virtual void Material_PostLoadEditorOnlyPre(UMaterial&) override {}
	virtual void Material_PostLoadEditorOnlyExpressions(UMaterial&) override {}
	virtual bool Material_UpdateLightmassTextureTracking(UMaterial&) override { return false; }
	virtual void Material_AppendReferencedTextureGuids(const UMaterial&, TArray<FGuid>&) override {}
	virtual bool Material_IterateDependentFunctions(const UMaterial&, TFunctionRef<bool(UMaterialFunctionInterface*)>) override { return true; }
	virtual void Material_AddBuildDataReferencedObjects(UMaterial&, FReferenceCollector&) override {}
	virtual bool Material_IsFrontMaterialConnected(const UMaterial&, bool) override { return false; }

	virtual bool MaterialInstance_ConsumeLegacySavedCachedDataFlag(UMaterialInstance&) override { return false; }
	virtual void MaterialInstance_SerializeLegacyOverrideFlag(UMaterialInstance&, FArchive&) override
	{
		checkf(false, TEXT("MaterialInstance_SerializeLegacyOverrideFlag requires a registered IMaterialBuildHost"));
	}
	virtual void MaterialInstance_ClearFinalStash(UMaterialInstance&) override {}

	virtual void MaterialFunction_PreSaveEditorOnly(UMaterialFunction&) override {}
	virtual void MaterialFunction_PostLoadEditorOnly(UMaterialFunction&) override {}
	virtual bool MaterialFunction_IsDependent(UMaterialFunction& Function, UMaterialFunctionInterface* OtherFunction) override { return OtherFunction == &Function; }
	virtual bool MaterialFunction_IterateDependentFunctions(const UMaterialFunction&, TFunctionRef<bool(UMaterialFunctionInterface*)>) override { return true; }
	virtual void MaterialFunctionLayerBlend_PostLoadEditorOnly(UMaterialFunctionMaterialLayerBlend&) override {}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
	virtual void FMaterialResource_GatherCustomOutputExpressions(const FMaterialResource&, TArray<UMaterialExpressionCustomOutput*>&) override {}
	virtual void FMaterialResource_GatherExpressionsForCustomInterpolators(const FMaterialResource&, TArray<UMaterialExpression*>&) override {}

	virtual void MaterialInterface_AnalyzeMaterialCompilationInCallback(UMaterialInterface&, TFunctionRef<void(FMaterialCompiler*)>, FMaterialAnalysisResult&) override {}
	virtual void MaterialInterface_AnalyzeMaterialCustomOutput(UMaterialInterface&, UMaterialExpressionCustomOutput*, int32, FMaterialAnalysisResult&) override {}
	virtual void MaterialInterface_AnalyzeMaterialPropertyEx(UMaterialInterface&, EMaterialProperty, FMaterialAnalysisResult&) override {}

	virtual void MaterialExpression_ReorderMaterialAttributeInputs(UMaterialExpression&, const FPackageFileVersion&, int32, int32) override {}

	virtual void AnalyzeMaterialCachedExpressionData(FMaterialCachedExpressionData&, UMaterial&, const FMaterialLayersFunctions*) override {}
	virtual void ValidateMaterialCachedExpressionData(FMaterialCachedExpressionData&, const UMaterialInterface&) override {}

	virtual void MaterialFunction_SerializeEditor(UMaterialFunction&, FArchive&) override {}
	virtual void MaterialFunction_PostEditChangeProperty(UMaterialFunction&, FPropertyChangedEvent&) override {}
	virtual void MaterialFunction_UpdateDependentFunctionCandidates(UMaterialFunction&) override {}
	virtual void MaterialFunction_RefreshCallNodesForCook(UMaterialFunction&) override {}
	virtual UMaterialInterface* MaterialFunction_GetPreviewMaterial(UMaterialFunction&) override { return nullptr; }
	virtual void MaterialFunction_UpdateInputOutputTypes(UMaterialFunction&) override {}
	virtual void MaterialFunction_UpdateFromFunctionResource(UMaterialFunction&) override {}
	virtual void MaterialFunction_GetInputsAndOutputs(const UMaterialFunction&, TArray<FFunctionExpressionInput>&, TArray<FFunctionExpressionOutput>&) override {}
	virtual bool MaterialFunction_ValidateFunctionUsage(UMaterialFunction&, FMaterialCompiler*, const FFunctionExpressionOutput&) override { return true; }
	virtual int32 MaterialFunction_Compile(UMaterialFunction&, FMaterialCompiler*, const FFunctionExpressionOutput&) override { return INDEX_NONE; }
	virtual void MaterialFunction_LinkIntoCaller(UMaterialFunction&, const TArray<FFunctionExpressionInput>&) override {}
	virtual void MaterialFunction_UnlinkFromCaller(UMaterialFunction&) override {}
	virtual bool MaterialFunction_HasFlippedCoordinates(const UMaterialFunction&) override { return false; }

	virtual void BeginCompileMeshMaterialShader(
		const FMeshMaterialShaderType&,
		EShaderCompileJobPriority,
		uint32,
		int32,
		EShaderPlatform,
		EShaderPermutationFlags,
		const FMaterial*,
		const FMaterialCompilationOutput&,
		FSharedShaderCompilerEnvironment*,
		const FVertexFactoryType*,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>&,
		const FString&,
		const TCHAR*,
		const TCHAR*) override {}

	virtual void BeginCompileMeshMaterialShaderPipeline(
		EShaderCompileJobPriority,
		uint32,
		int32,
		EShaderPlatform,
		EShaderPermutationFlags,
		const FMaterial*,
		const FMaterialCompilationOutput&,
		FSharedShaderCompilerEnvironment*,
		const FVertexFactoryType*,
		const FShaderPipelineType*,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>&,
		const FString&,
		const TCHAR*,
		const TCHAR*) override {}

	virtual FShader* FinishCompileMeshMaterialShader(
		const FMeshMaterialShaderType&,
		const FMaterialUniformView&,
		uint64,
		const FShaderCompileJob&,
		const FShaderPipelineType*,
		const FString&) override { return nullptr; }

	virtual void BeginCompileMaterialShader(
		const FMaterialShaderType&,
		EShaderCompileJobPriority,
		uint32,
		int32,
		const FMaterial*,
		const FMaterialCompilationOutput&,
		FSharedShaderCompilerEnvironment*,
		EShaderPlatform,
		EShaderPermutationFlags,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>&,
		const FString&,
		const TCHAR*,
		const TCHAR*) override {}

	virtual void BeginCompileMaterialShaderPipeline(
		EShaderCompileJobPriority,
		uint32,
		EShaderPlatform,
		EShaderPermutationFlags,
		const FMaterial*,
		const FMaterialCompilationOutput&,
		FSharedShaderCompilerEnvironment*,
		const FShaderPipelineType*,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>&,
		const FString&,
		const TCHAR*,
		const TCHAR*) override {}

	virtual FShader* FinishCompileMaterialShader(
		const FMaterialShaderType&,
		const FMaterialUniformView&,
		uint64,
		const FShaderCompileJob&,
		const FShaderPipelineType*,
		const FString&) override { return nullptr; }

	virtual void AppendShaderMapIdKeyString(const FMaterialShaderMapId&, FUtf8StringBuilderBase&, bool, bool) override {}
	virtual bool IsDeserializingMaterialShaderMapOnCompletion() override { return false; }
	virtual FRWLock* GetDeserializingMaterialShaderMapsLock() override { return nullptr; }
	virtual void GetAllOutdatedShaderMapTypes(TArray<const FShaderType*>&, TArray<const FShaderPipelineType*>&, TArray<const FVertexFactoryType*>&) override {}
	virtual void LoadShaderMapFromDDC(const FMaterial*, const FMaterialShaderMapId&, EShaderPlatform, const ITargetPlatform*, TRefCountPtr<FMaterialShaderMap>&, FString&) override {}
	virtual TSharedRef<FMaterialShaderMapAsyncLoadContext> BeginLoadShaderMapFromDDC(const FMaterial*, const FMaterialShaderMapId&, EShaderPlatform, const ITargetPlatform*, TRefCountPtr<FMaterialShaderMap>&, FString&) override { return MakeShared<FNullMaterialShaderMapAsyncLoadContext>(); }
	virtual void SaveShaderMapToDDC(FMaterialShaderMap&, const FConservativeShaderParameters&) override {}
	virtual FMaterialShaderMap* FindCompilingShaderMap(uint32) override { return nullptr; }
	virtual uint32 AcquireShaderMapCompilingId(FMaterialShaderMap&, const TRefCountPtr<FSharedShaderCompilerEnvironment>&) override { return 0; }
	virtual void ReleaseShaderMapCompilingId(FMaterialShaderMap&) override {}
	virtual void AddShaderMapCompilingDependency(FMaterialShaderMap&, FMaterial*) override {}
	virtual void RemoveShaderMapCompilingDependency(FMaterialShaderMap&, FMaterial*) override {}
	virtual void CheckReleaseShaderMapCompilingId(FMaterialShaderMap&) override {}
	virtual int32 SubmitShaderMapCompileJobs(const FMaterialShaderMap&, uint32, const FMaterial*, const TRefCountPtr<FSharedShaderCompilerEnvironment>&, EShaderCompileJobPriority) override { return 0; }
	virtual void CompileShaderMap(FMaterialShaderMap&, FMaterial*, const FMaterialShaderMapId&, const TRefCountPtr<FSharedShaderCompilerEnvironment>&, const FMaterialCompilationOutput&, EShaderPlatform, EMaterialShaderPrecompileMode) override {}
	virtual FShader* ProcessShaderMapCompilationResultsForSingleJob(FMaterialShaderMap&, FShaderCompileJob*, const FShaderPipelineType*, uint64) override { return nullptr; }
	virtual void AppendShaderMapCompileStateDebugInfo(const FMaterialShaderMap&, FStringBuilderBase&) override {}
	virtual void ProcessShaderMapCompilationResults(FMaterialShaderMap&, const TArray<TRefCountPtr<FShaderCommonCompileJob>>&, int32&, float&) override {}

	virtual void FMaterial_AddShaderMapIDsWithUnfinishedCompilation(FMaterial&, TArray<int32>&) override {}
	virtual bool FMaterial_IsCompilationFinished(const FMaterial&) override { return true; }
	virtual void FMaterial_CancelSupersededPendingCache(FMaterial&) override {}
	virtual void FMaterial_CancelCompilation(FMaterial&) override {}
	virtual void FMaterial_FinishCompilation(FMaterial&) override {}
	virtual void FMaterial_FinishCompilationBatch(const TCHAR*, const TArray<FMaterial*>&) override {}
	virtual void FMaterial_SetCompilingShaderMap(FMaterial&, FMaterialShaderMap*) override {}
	virtual bool FMaterial_ReleaseGameThreadCompilingShaderMap(FMaterial&) override { return false; }
	virtual bool FMaterial_TryMakeCookedShaderMapCompilable(FMaterial&, FString&) override { return false; }
	virtual void FMaterial_SetupMaterialEnvironment(const FMaterial&, TConstArrayView<FShaderParametersMetadata*>, const FMaterialUniformView&, FShaderCompilerEnvironment&) override {}
	virtual FString FMaterial_GetUniqueAssetName(const FMaterial&, const FMaterialShaderMapId&) override { return FString(); }
	virtual void FMaterial_BeginCacheShaders(FMaterial&, const FMaterialShaderMapId&, EMaterialShaderPrecompileMode, const ITargetPlatform*, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback) override
	{
		if (CompletionCallback)
		{
			CompletionCallback(false);
		}
	}
	virtual bool FMaterial_ValidateCacheAttempt(const FMaterial&) override { return true; }
	virtual bool FMaterial_FinishCacheShaders(const FMaterial&) override { return false; }
	virtual void FMaterial_CacheGivenTypes(FMaterial&, const TArray<const FVertexFactoryType*>&, const TArray<const FShaderPipelineType*>&, const TArray<const FShaderType*>&) override {}
	virtual bool FMaterial_Translate(FMaterial&, const FMaterialShaderMapId&, const FStaticParameterSet&, const ITargetPlatform*, FMaterialCompilationOutput&, TRefCountPtr<FSharedShaderCompilerEnvironment>&) override { return false; }
	virtual bool FMaterial_BeginCompileShaderMap(FMaterial&, const FMaterialShaderMapId&, const FStaticParameterSet&, EMaterialShaderPrecompileMode, const ITargetPlatform*) override { return false; }
	virtual void FMaterial_SubmitCompileJobs_GameThread(FMaterial&, EShaderCompileJobPriority) override {}
	virtual void FMaterial_SubmitCompileJobs_RenderThread(const FMaterial&, EShaderCompileJobPriority) override {}
	virtual uint64 FMaterial_GetReferencedTexturesHash(const FMaterial&) override { return 0; }
	virtual uint64 FMaterial_GetExpressionIncludesHash(const FMaterial&) override { return 0; }
	virtual bool FMaterial_GetMaterialExpressionSource(FMaterial&, FString&) override { return false; }
	virtual void FMaterial_GetPreshaderStats(const FMaterial&, FPreshaderStats&) override {}
	virtual void FMaterial_UpdateEditorLoadedMaterialResources(EShaderPlatform) override {}
	virtual void FMaterial_PrepareDestroy_GameThread(FMaterial&) override {}
	virtual void FMaterial_AppendCompileStateDebugInfo(const FMaterial&, FStringBuilderBase&) override {}
	virtual void FMaterial_SubmitOnDemandCompileJobs(const FMaterial&, TArray<TRefCountPtr<FShaderCommonCompileJob>>&, const FMaterialShaderMap&) override {}

	virtual EMaterialTranslateValidationFlags FMaterialResource_GetMaterialTranslateValidationFlags(const FMaterialResource&) override { return static_cast<EMaterialTranslateValidationFlags>(0); }
	virtual bool FMaterialResource_CheckInValidStateForCompilation(const FMaterialResource&, FMaterialCompiler*) override { return true; }
	virtual int32 FMaterialResource_CompilePropertyAndSetMaterialProperty(const FMaterialResource&, EMaterialProperty, FMaterialCompiler*, EShaderFrequency, bool) override { return INDEX_NONE; }
	virtual int32 FMaterialResource_CompileCustomAttribute(const FMaterialResource&, const FGuid&, FMaterialCompiler*) override { return INDEX_NONE; }
	virtual void FMaterialResource_RemoveForcedDynamicStaticSwitches(const FMaterialResource&, FStaticParameterSet&, EShaderPlatform) override {}

	virtual void AsyncCache_FinishPendingFor(const UMaterialInterface&) override {}
	virtual bool AsyncCache_HasPendingShaderMaps(const UMaterialInterface&) override { return false; }
	virtual bool AsyncCache_HasPendingDependency(const UMaterialInterface&) override { return false; }
	virtual bool AsyncCache_IsPending(const FMaterial&) override { return false; }
	virtual bool AsyncCache_DeferShaderMapDerivedData(UMaterialInterface&, bool* bOutKeepCurrent) override
	{
		if (bOutKeepCurrent)
		{
			*bOutKeepCurrent = false;
		}
		return false;
	}
	virtual void AsyncCache_CancelForEdit(const UObject&) override {}
	virtual bool AsyncCache_PrepareForResourceCache(UMaterialInterface&, bool) override { return false; }
	virtual void AsyncCache_NotifyResourcesCached(const UMaterialInterface&) override {}
	virtual bool AsyncCache_EnterAllowPendingScope() override { return false; }
	virtual void AsyncCache_LeaveAllowPendingScope(bool) override {}
	virtual bool AsyncCache_EnterResourceCacheScope(const UMaterialInterface&) override { return false; }
	virtual void AsyncCache_LeaveResourceCacheScope(const UMaterialInterface&, bool) override {}
	virtual void RecordMaterialDependenciesForCook(UE::Cook::FCookEventContext&, TConstArrayView<FMaterialResourceForCooking>) override {}
	virtual void HashMaterialStaticClassDependenciesForCook(FAppendToClassSchemaContext&) override {}

	virtual int32 MaterialInterface_CompileProperty(UMaterialInterface&, FMaterialCompiler*, EMaterialProperty, uint32) override { return INDEX_NONE; }
	virtual void MaterialInterface_AnalyzeMaterialTranslationOutput(UMaterialInterface&, FMaterialResource*, EShaderPlatform, bool, FMaterialAnalysisResult&) override {}
	virtual bool MaterialInterface_IsTextureReferencedByProperty(UMaterialInterface&, EMaterialProperty, const UTexture*) override { return false; }
	virtual void MaterialFunctionInterface_ForceRecompileForRendering(UMaterialFunctionInterface&, FMaterialUpdateContext&, UMaterial*) override {}

	virtual void Material_SerializeEditor(UMaterial&, FArchive& Ar) override
	{
		// Modern saves and CDO DeclareCustomVersions serialize no additional data here; only legacy archives require the build host.
		const bool bLegacySavedCachedData =
			Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) >= FUE5MainStreamObjectVersion::MaterialSavedCachedData &&
			Ar.CustomVer(FUE5ReleaseStreamObjectVersion::GUID) < FUE5ReleaseStreamObjectVersion::MaterialInterfaceSavedCachedData;
		checkf(!bLegacySavedCachedData && (!Ar.IsLoading() || Ar.UEVer() >= VER_UE4_ADD_LINEAR_COLOR_SAMPLER),
			TEXT("Material_SerializeEditor requires a registered IMaterialBuildHost for legacy material archives"));
	}
	virtual void Material_PostLoadEditorPrePropagate(UMaterial&) override {}
	virtual void Material_PostLoadEditorPostPropagate(UMaterial&) override {}
	virtual void Material_PostLoadEditorPostCollections(UMaterial&) override {}
	virtual void Material_UpdateCachedExpressionData(UMaterial&) override {}
	virtual bool Material_CanEditChange(const UMaterial&, const FProperty*) override { return true; }
	virtual void Material_PostEditChangeProperty(UMaterial&, FPropertyChangedEvent&) override {}
	virtual bool Material_GetGroupSortPriority(const UMaterial&, const FString&, int32&) override { return false; }
	virtual bool Material_GetTexturesInPropertyChain(UMaterial&, EMaterialProperty, TArray<UTexture*>&, TArray<FName>*, FStaticParameterSet*, ERHIFeatureLevel::Type, EMaterialQualityLevel::Type) override { return false; }
	virtual int32 Material_CompilePropertyEx(UMaterial&, FMaterialCompiler*, const FGuid&) override { return INDEX_NONE; }
	virtual bool Material_ShouldForcePlanePreview(UMaterial&) override { return false; }
	virtual bool Material_SetMaterialUsageEditor(UMaterial&, int32) override { return false; }
	virtual uint64 Material_GetForceRecompileTextureIdsHash(const UMaterial&) override { return 0; }
	virtual void Material_AllMaterialsCacheResourceShadersForRendering(bool, bool) override {}
	virtual void Material_PreSaveEditor(UMaterial&, FObjectPreSaveContext) override {}
	virtual void Material_RebuildShadingModelField(UMaterial&) override {}

	virtual bool MaterialInstance_UpdateParameters(UMaterialInstance&) override { return false; }
	virtual void MaterialInstance_SerializeEditor(UMaterialInstance&, FArchive& Ar) override
	{
		// Modern saves and CDO DeclareCustomVersions serialize no additional data here; only legacy loading requires the build host.
		checkf(!Ar.IsLoading() || Ar.CustomVer(FUE5ReleaseStreamObjectVersion::GUID) >= FUE5ReleaseStreamObjectVersion::MaterialLayerStacksAreNotParameters,
			TEXT("MaterialInstance_SerializeEditor requires a registered IMaterialBuildHost for legacy material instance archives"));
	}
	virtual void MaterialInstance_SerializeLegacyStaticParameters(UMaterialInstance&, FArchive&) override
	{
		checkf(false, TEXT("MaterialInstance_SerializeLegacyStaticParameters requires a registered IMaterialBuildHost"));
	}
	virtual bool MaterialInstance_HasStashedStaticPermutationOverrides(const UMaterialInstance&) override { return false; }
	virtual bool MaterialInstance_EnforceFinal(UMaterialInstance&) override { return false; }
	virtual bool MaterialInstance_CanEditChange(const UMaterialInstance&, const FProperty*) override { return true; }
	virtual EDataValidationResult MaterialInstance_IsDataValid(const UMaterialInstance&, FDataValidationContext&) override { return EDataValidationResult::NotValidated; }
	virtual void MaterialInstance_ValidateStaticPermutationAllowed(UMaterialInstance&) override {}
	virtual void MaterialInstance_UpdateStaticPermutation(UMaterialInstance&, const FStaticParameterSet&, FMaterialInstanceBasePropertyOverrides&, bool, FMaterialUpdateContext*) override {}
	virtual void MaterialInstance_PostEditChangeProperty(UMaterialInstance&, FPropertyChangedEvent&) override {}
	virtual void MaterialInstance_PreEditUndo(UMaterialInstance&) override {}
	virtual void MaterialInstance_PostEditUndo(UMaterialInstance&) override {}
	virtual void MaterialInstance_PostTransacted(UMaterialInstance&, const FTransactionObjectEvent&) override {}
	virtual bool MaterialInstance_UpdateLightmassTextureTracking(UMaterialInstance&) override { return false; }
	virtual void MaterialInstance_AppendReferencedTextureGuids(const UMaterialInstance&, TArray<FGuid>&) override {}
	virtual void MaterialInstance_AllMaterialsCacheResourceShadersForRendering(bool, bool) override {}
	virtual bool MaterialInstance_SetParentInternalEditor(UMaterialInstance&, UMaterialInterface*, bool) override { return false; }
	virtual void MaterialInstance_PreSaveEditor(UMaterialInstance&, FObjectPreSaveContext) override {}
	virtual void MaterialInstance_ForceRecompileForRendering(UMaterialInstance&, EMaterialShaderPrecompileMode) override {}
	virtual void MaterialInstance_SetMaterialUsageEditor(UMaterialInstance&, int32) override {}

	virtual void RegenerateMICParameterStateId(UMaterialInstanceConstant&) override {}
	virtual uint32 GetMICParameterStateIdCRC(const UMaterialInstanceConstant&, uint32 CurrentCRC) override { return CurrentCRC; }

	// A material compiler, an emitter and graph nodes only exist with Engine, so the calls that take one are never made here.
	virtual int32 MaterialCompiler_Error(FMaterialCompiler&, const TCHAR*) override { return INDEX_NONE; }
	virtual FSubstrateOperator* MaterialExpression_SubstrateTopologyFromCompiler(UMaterialExpression&, FMaterialCompiler&, UMaterialExpression*, int32) override { return nullptr; }
	virtual void MaterialExpression_BuildUnsupported(UMaterialExpression&, FMaterialEmitter&) override {}
	virtual int32 ExpressionInput_Compile(FExpressionInput&, FMaterialCompiler&) override { return INDEX_NONE; }
	virtual int32 MaterialInput_CompileWithDefault(FMaterialAttributesInput&, FMaterialCompiler&, const FGuid&) override { return INDEX_NONE; }
	virtual bool IsExpressionClassPermitted(const UClass&) override { return true; }
	virtual bool MaterialExpression_TraceReroute(const UMaterialExpression&, FExpressionInput&) override { return false; }
	virtual void MaterialExpression_PostEditChangeProperty(UMaterialExpression&, FPropertyChangedEvent&) override {}
	virtual bool MaterialExpression_GetGraphNodeTitle(const UMaterialExpression&, FString&) override { return false; }
#endif // WITH_EDITOR
} GDefaultMaterialBuildHost;

static IMaterialBuildHost* GMaterialBuildHost = &GDefaultMaterialBuildHost;

void SetMaterialBuildHost(IMaterialBuildHost* Host)
{
	GMaterialBuildHost = Host ? Host : &GDefaultMaterialBuildHost;
}

IMaterialBuildHost& GetMaterialBuildHost()
{
	return *GMaterialBuildHost;
}

#if WITH_EDITORONLY_DATA
static struct FDefaultMaterialEditorOnlyDataHost final : IMaterialEditorOnlyDataHost
{
	virtual const UClass* GetMaterialEditorOnlyDataClass() override { return UMaterialInterfaceEditorOnlyData::StaticClass(); }
	virtual UMaterialEditorOnlyData* CastToMaterialEditorOnlyData(UObject*) override { return nullptr; }
	virtual void DeclareMaterialConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass*) override
	{
		OutConstructClasses.Add(FTopLevelAssetPath(UMaterialInterfaceEditorOnlyData::StaticClass()));
	}

	virtual const UClass* GetMaterialFunctionEditorOnlyDataClass() override { return UMaterialFunctionInterfaceEditorOnlyData::StaticClass(); }
	virtual UMaterialFunctionEditorOnlyData* CastToMaterialFunctionEditorOnlyData(UMaterialFunctionInterfaceEditorOnlyData*) override { return nullptr; }
	virtual TConstArrayView<TObjectPtr<UMaterialExpression>> GetMaterialFunctionExpressions(const UMaterialFunctionEditorOnlyData&) override { return {}; }
} GDefaultMaterialEditorOnlyDataHost;

static IMaterialEditorOnlyDataHost* GMaterialEditorOnlyDataHost = &GDefaultMaterialEditorOnlyDataHost;

void SetMaterialEditorOnlyDataHost(IMaterialEditorOnlyDataHost* Host)
{
	GMaterialEditorOnlyDataHost = Host ? Host : &GDefaultMaterialEditorOnlyDataHost;
}

IMaterialEditorOnlyDataHost& GetMaterialEditorOnlyDataHost()
{
	return *GMaterialEditorOnlyDataHost;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
static struct FDefaultMaterialCookHost final : IMaterialCookHost
{
	virtual void IncrementMaterialCookStat() override {}
	virtual void HashMaterialStaticClassDependenciesForCook(FAppendToClassSchemaContext&) override {}
	virtual void GetCookedCacheMaterialResources(const UMaterialInterface&, TArray<const FMaterialResource*, TInlineAllocator<4>>&) override {}
	virtual void SerializeInlineShaderMapsForCook(UMaterialInterface& Material, FArchive& Ar, TArray<FMaterialResource>& OutLoadedResources) override
	{
		checkf(!Ar.IsCooking(), TEXT("SerializeInlineShaderMapsForCook requires a registered IMaterialCookHost when cooking"));
		UE::MaterialInterface::Private::SerializeInlineShaderMaps(Ar, OutLoadedResources, Material.GetFName());
	}
	virtual void AddCookedMaterialResourceReferences(UMaterial&, FReferenceCollector&) override {}
	virtual void DumpCookedMaterialResourcesDebugInfo(const UMaterialInterface&, FOutputDevice&) override {}

	virtual void Material_OnCookEvent(UMaterial&, UE::Cook::ECookEvent, UE::Cook::FCookEventContext&) override
	{
		checkf(false, TEXT("Material_OnCookEvent requires a registered IMaterialCookHost"));
	}
	virtual void Material_BeginCacheForCookedPlatformData(UMaterial&, const ITargetPlatform*) override
	{
		checkf(false, TEXT("Material_BeginCacheForCookedPlatformData requires a registered IMaterialCookHost"));
	}
	virtual bool Material_IsCachedCookedPlatformDataLoaded(UMaterial&, const ITargetPlatform*) override
	{
		checkf(false, TEXT("Material_IsCachedCookedPlatformDataLoaded requires a registered IMaterialCookHost"));
		return true;
	}
	virtual void Material_ClearCachedCookedPlatformData(UMaterial&, const ITargetPlatform*) override {}
	virtual void Material_ClearAllCachedCookedPlatformData(UMaterial&) override {}
	virtual void Material_SaveShaderStableKeysInner(UMaterial&, const ITargetPlatform*, const FStableShaderKeyAndValue&) override
	{
		checkf(false, TEXT("Material_SaveShaderStableKeysInner requires a registered IMaterialCookHost"));
	}
	virtual void Material_AppendCompileStateDebugInfo(const UMaterial&, FStringBuilderBase&) override {}
	virtual void Material_CacheResourceShadersForCooking(UMaterial&, EShaderPlatform, TArray<FMaterialResourceForCooking>&, const ITargetPlatform*, bool) override
	{
		checkf(false, TEXT("Material_CacheResourceShadersForCooking requires a registered IMaterialCookHost"));
	}

	virtual void MaterialInstance_OnCookEvent(UMaterialInstance&, UE::Cook::ECookEvent, UE::Cook::FCookEventContext&) override
	{
		checkf(false, TEXT("MaterialInstance_OnCookEvent requires a registered IMaterialCookHost"));
	}
	virtual void MaterialInstance_BeginCacheForCookedPlatformData(UMaterialInstance&, const ITargetPlatform*) override
	{
		checkf(false, TEXT("MaterialInstance_BeginCacheForCookedPlatformData requires a registered IMaterialCookHost"));
	}
	virtual bool MaterialInstance_IsCachedCookedPlatformDataLoaded(UMaterialInstance&, const ITargetPlatform*) override
	{
		checkf(false, TEXT("MaterialInstance_IsCachedCookedPlatformDataLoaded requires a registered IMaterialCookHost"));
		return true;
	}
	virtual void MaterialInstance_ClearCachedCookedPlatformData(UMaterialInstance&, const ITargetPlatform*) override {}
	virtual void MaterialInstance_ClearAllCachedCookedPlatformData(UMaterialInstance&) override {}
	virtual void MaterialInstance_SaveShaderStableKeysInner(UMaterialInstance&, const ITargetPlatform*, const FStableShaderKeyAndValue&) override
	{
		checkf(false, TEXT("MaterialInstance_SaveShaderStableKeysInner requires a registered IMaterialCookHost"));
	}
	virtual void MaterialInstance_AppendCompileStateDebugInfo(const UMaterialInstance&, FStringBuilderBase&) override {}
} GDefaultMaterialCookHost;

static IMaterialCookHost* GMaterialCookHost = &GDefaultMaterialCookHost;

void SetMaterialCookHost(IMaterialCookHost* Host)
{
	GMaterialCookHost = Host ? Host : &GDefaultMaterialCookHost;
}

IMaterialCookHost& GetMaterialCookHost()
{
	return *GMaterialCookHost;
}
#endif // WITH_EDITOR

} // namespace UE::Materials
