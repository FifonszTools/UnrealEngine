// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/IMaterialHost.h"
#include "ShowFlags/EditorShowFlags.h"

#include "ComponentRecreateRenderStateContext.h"
#include "Components/ComponentInterfaces.h"
#include "Components/PrimitiveComponent.h"
#include "ContentStreaming.h"
#include "Curves/CurveLinearColor.h"
#include "Curves/CurveLinearColorAtlas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/NeuralProfile.h"
#include "Engine/SpecularProfile.h"
#include "Engine/SubsurfaceProfile.h"
#include "Engine/Texture.h"
#include "Engine/TextureCollection.h"
#include "Engine/TextureStreamingTypes.h"
#include "Engine/ToonProfile.h"
#include "Engine/World.h"
#include "EngineModule.h"
#include "GameFramework/Actor.h"
#include "GlobalShaderMapCompiling.h"
#include "IndirectVirtualTextureDefinitions.h"
#include "LocalVertexFactory.h"
#include "MaterialCache/IMaterialCacheFieldProvider.h"
#include "MaterialCache/IMaterialCacheTagProvider.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialCookDeterminism.h"
#include "Materials/MaterialEngineData.h"
#include "Materials/MaterialExpressionHostImpl.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionHostImpl.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunctionMaterialLayerBlend.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInstanceDynamicEngineData.h"
#include "Materials/MaterialInstanceEngineData.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInterfaceEngineData.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialSharedPrivate.h"
#include "Materials/MaterialTracing.h"
#include "Materials/MaterialUpdateContext.h"
#include "MaterialShader.h"
#include "MaterialShared.h"
#include "ObjectCacheContext.h"
#include "PipelineStateCache.h"
#include "PSOPrecache.h"
#include "PSOPrecacheMaterial.h"
#include "PSOPrecacheSettings.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "SceneManagement.h"
#include "SceneProxies/DecalSceneProxy.h"
#include "SceneView.h"
#include "ShaderCompiler.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "Streaming/SimpleStreamableAssetManager.h"
#include "TextureResource.h"
#include "UnrealEngine.h"
#include "UObject/UObjectIterator.h"
#include "VT/RuntimeVirtualTexture.h"

#if WITH_ODSC
#include "ODSC/ODSCManager.h"
#endif

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#include "Materials/MaterialFunctionBuildData.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "Materials/MaterialInterfaceBuildData.h"
#endif

#if WITH_EDITOR
#include "Cooker/CookEvents.h"
#include "Editor/IEditorEngineProvider.h"
#include "MaterialAsyncCacheTracker.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "Misc/PackageAccessTracking.h"
#include "ObjectCacheEventSink.h"
#include "Rendering/StaticLightingSystemInterface.h"
#include "TextureCompiler.h"
#include "UObject/ICookInfo.h"
#endif

extern TAutoConsoleVariable<int32> CVarStreamingUseMaterialData;

namespace UE::Materials::Private
{

extern uint64 ComputeExternalCodeReferencesHash(const FMaterialCachedExpressionData& CachedData);

extern void PopulateEngineParametersForProxyImpl(const UMaterialInstance& Instance, FMaterialInstanceParameterSet& OutParameterSet);
extern bool HasAnyEngineParameterOverrideImpl(const UMaterialInstance& Instance);
extern bool AreEngineParameterOverridesValueRedundantImpl(const UMaterialInstance& Instance, bool& bInOutHasAnyOverride);
extern void ClearEngineParameterValuesImpl(UMaterialInstance& Instance, EMaterialInstanceClearParameterFlag Flags);
extern bool AreEngineParameterOverridesEquivalentImpl(const UMaterialInstance& A, const UMaterialInstance& B);
extern bool AreEngineNonParameterOverridesRedundantImpl(const UMaterialInstance& Instance, const UMaterialInterface& Parent);
extern bool AreEngineRenderRelevantNonParameterOverridesRedundantImpl(const UMaterialInstance& Instance, const UMaterialInterface& Parent);
extern bool GetEngineParameterOverrideValueImpl(const UMaterialInstance& Instance, EMaterialParameterType Type, const FMemoryImageMaterialParameterInfo& ParameterInfo, FMaterialParameterMetadata& OutResult);
extern void ApplyEngineParameterOverridesImpl(const UMaterialInstance& Instance, EMaterialParameterType Type, TArrayView<const int32> LayerIndexRemap, bool bSetOverride, TSet<FMaterialParameterInfo, DefaultKeyFuncs<FMaterialParameterInfo>, TInlineSetAllocator<32>>& OverridenParameters, TMap<FMaterialParameterInfo, FMaterialParameterMetadata>& OutParameters);
extern void ReserveEngineParameterValuesImpl(UMaterialInstance& Instance, EMaterialParameterType Type, int32 Capacity);
extern void AddEngineParameterValueImpl(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags Flags);
extern void SetEngineParameterValueImpl(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags Flags);
extern void PostLoadEngineParameterValuesImpl(UMaterialInstance& Instance);
extern void FixupLegacyMaterialSubsurfaceProfileImpl(UMaterial& Material);
extern void FixupLegacyMaterialInstanceSerializeImpl(UMaterialInstance& Instance, FArchive& Ar);
extern void PropagateInstanceToonProfilesImpl(UMaterialInstance& Instance);
extern void AddEngineParameterResourceSizeImpl(const UMaterialInstance& Instance, FResourceSizeEx& CumulativeResourceSize);
extern void CopyEngineUniformParametersImpl(UMaterialInstance& Dst, const UMaterialInstance& Source);
extern void CheckEngineUniformParametersEmptyImpl(const UMaterialInstance& Instance);
extern void RegisterFallbackProxyDependentImpl(const UE::MaterialInstance::FRenderProxyDependencyContext& Context, const UMaterialInstance& Instance);
extern void FlushComponentFallbackProxyDependentsImpl(UMaterialInstance& Instance);
extern void PurgeFallbackProxyDependentsImpl(const UMaterialInstance& Instance);
extern void MarkFallbackProxyDependentDirtyImpl(UObject& Dependent);

#if WITH_EDITORONLY_DATA
extern const UClass* GetMaterialEditorOnlyDataClassImpl();
extern UMaterialEditorOnlyData* CastToMaterialEditorOnlyDataImpl(UObject* Object);
extern void DeclareMaterialConstructClassesImpl(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass);
extern void Material_SerializeEditorOnlyImpl(UMaterial& Material, FArchive& Ar);
extern void Material_PostLoadEditorOnlyPreImpl(UMaterial& Material);
extern void Material_PostLoadEditorOnlyExpressionsImpl(UMaterial& Material);
extern bool Material_UpdateLightmassTextureTrackingImpl(UMaterial& Material);
extern void Material_AppendReferencedTextureGuidsImpl(const UMaterial& Material, TArray<FGuid>& OutGuids);
extern bool Material_IterateDependentFunctionsImpl(const UMaterial& Material, TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate);
extern void Material_AddBuildDataReferencedObjectsImpl(UMaterial& Material, FReferenceCollector& Collector);
extern bool Material_IsFrontMaterialConnectedImpl(const UMaterial& Material, bool bCheckRefractionMismatch);
extern bool MaterialInstance_ConsumeLegacySavedCachedDataFlagImpl(UMaterialInstance& Instance);
extern void MaterialInstance_SerializeLegacyOverrideFlagImpl(UMaterialInstance& Instance, FArchive& Ar);
extern void MaterialInstance_ClearFinalStashImpl(UMaterialInstance& Instance);
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
extern void FMaterialResource_GatherCustomOutputExpressionsImpl(const FMaterialResource& Resource, TArray<UMaterialExpressionCustomOutput*>& OutCustomOutputs);
extern void FMaterialResource_GatherExpressionsForCustomInterpolatorsImpl(const FMaterialResource& Resource, TArray<UMaterialExpression*>& OutExpressions);

extern void MaterialInterface_AnalyzeMaterialCompilationInCallbackImpl(UMaterialInterface& Material, TFunctionRef<void(FMaterialCompiler*)> InCompilationCallback, FMaterialAnalysisResult& OutResult);
extern void MaterialInterface_AnalyzeMaterialCustomOutputImpl(UMaterialInterface& Material, UMaterialExpressionCustomOutput* InCustomOutput, int32 InOutputIndex, FMaterialAnalysisResult& OutResult);
extern void MaterialInterface_AnalyzeMaterialPropertyExImpl(UMaterialInterface& Material, EMaterialProperty InProperty, FMaterialAnalysisResult& OutResult);

extern void SwapEngineLayerParameterIndicesImpl(UMaterialInstance& Instance, int32 OriginalIndex, int32 NewIndex);
extern void RemoveEngineLayerParameterIndexImpl(UMaterialInstance& Instance, int32 Index);
extern void RemapEngineLayerParameterIndicesImpl(UMaterialInstance& Instance, TArrayView<const int32> InRemapLayerIndices);
extern void FixupLegacyFontParameterNamesImpl(UMaterialInstance& Instance);
extern void AnalyzeMaterialCachedExpressionDataImpl(FMaterialCachedExpressionData& CachedData, UMaterial& Material, const FMaterialLayersFunctions* LayersOverrides);
extern void ValidateMaterialCachedExpressionDataImpl(FMaterialCachedExpressionData& CachedData, const UMaterialInterface& Material);
extern void BeginCompileMeshMaterialShaderImpl(const FMeshMaterialShaderType& ShaderType, EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FVertexFactoryType* VertexFactoryType, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);
extern void BeginCompileMeshMaterialShaderPipelineImpl(EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FVertexFactoryType* VertexFactoryType, const FShaderPipelineType* ShaderPipeline, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);
extern FShader* FinishCompileMeshMaterialShaderImpl(const FMeshMaterialShaderType& ShaderType, const FMaterialUniformView& Uniforms, uint64 MaterialShaderMapHash, const FShaderCompileJob& CurrentJob, const FShaderPipelineType* ShaderPipelineType, const FString& InDebugDescription);
extern void BeginCompileMaterialShaderImpl(const FMaterialShaderType& ShaderType, EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);
extern void BeginCompileMaterialShaderPipelineImpl(EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FShaderPipelineType* ShaderPipeline, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension);
extern FShader* FinishCompileMaterialShaderImpl(const FMaterialShaderType& ShaderType, const FMaterialUniformView& Uniforms, uint64 MaterialShaderMapHash, const FShaderCompileJob& CurrentJob, const FShaderPipelineType* ShaderPipelineType, const FString& InDebugDescription);
extern void AppendShaderMapIdKeyStringImpl(const FMaterialShaderMapId& ShaderMapId, FUtf8StringBuilderBase& KeyString, bool bIncludeSourceAndMaterialState, bool bIncludeKeyStringShaderDependencies);
extern void GetAllOutdatedShaderMapTypesImpl(TArray<const FShaderType*>& OutdatedShaderTypes, TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, TArray<const FVertexFactoryType*>& OutdatedFactoryTypes);
extern void LoadShaderMapFromDDCImpl(const FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, EShaderPlatform InPlatform, const ITargetPlatform* TargetPlatform, TRefCountPtr<FMaterialShaderMap>& InOutShaderMap, FString& OutDDCKeyDesc);
extern TSharedRef<FMaterialShaderMapAsyncLoadContext> BeginLoadShaderMapFromDDCImpl(const FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, EShaderPlatform InPlatform, const ITargetPlatform* TargetPlatform, TRefCountPtr<FMaterialShaderMap>& InShaderMap, FString& OutDDCKeyDesc);
extern void SaveShaderMapToDDCImpl(FMaterialShaderMap& ShaderMap, const FConservativeShaderParameters& ShaderParameters);
extern FMaterialShaderMap* FindCompilingShaderMapImpl(uint32 CompilingId);
extern uint32 AcquireShaderMapCompilingIdImpl(FMaterialShaderMap& ShaderMap, const TRefCountPtr<FSharedShaderCompilerEnvironment>& InMaterialEnvironment);
extern void ReleaseShaderMapCompilingIdImpl(FMaterialShaderMap& ShaderMap);
extern void AddShaderMapCompilingDependencyImpl(FMaterialShaderMap& ShaderMap, FMaterial* Material);
extern void RemoveShaderMapCompilingDependencyImpl(FMaterialShaderMap& ShaderMap, FMaterial* Material);
extern void CheckReleaseShaderMapCompilingIdImpl(FMaterialShaderMap& ShaderMap);
extern int32 SubmitShaderMapCompileJobsImpl(const FMaterialShaderMap& ShaderMap, uint32 CompilingShaderMapId, const FMaterial* Material, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, EShaderCompileJobPriority InPriority);
extern void CompileShaderMapImpl(FMaterialShaderMap& ShaderMap, FMaterial* Material, const FMaterialShaderMapId& InShaderMapId, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, const FMaterialCompilationOutput& InMaterialCompilationOutput, EShaderPlatform InPlatform, EMaterialShaderPrecompileMode PrecompileMode);
extern FShader* ProcessShaderMapCompilationResultsForSingleJobImpl(FMaterialShaderMap& ShaderMap, FShaderCompileJob* SingleJob, const FShaderPipelineType* ShaderPipeline, uint64 MaterialShaderMapHash);
extern void AppendShaderMapCompileStateDebugInfoImpl(const FMaterialShaderMap& ShaderMap, FStringBuilderBase& OutDebugInfo);
extern void ProcessShaderMapCompilationResultsImpl(FMaterialShaderMap& ShaderMap, const TArray<TRefCountPtr<FShaderCommonCompileJob>>& InCompilationResults, int32& InOutJobIndex, float& TimeBudget);
extern void FMaterial_AddShaderMapIDsWithUnfinishedCompilationImpl(FMaterial& Material, TArray<int32>& ShaderMapIds);
extern bool FMaterial_IsCompilationFinishedImpl(const FMaterial& Material);
extern void FMaterial_CancelSupersededPendingCacheImpl(FMaterial& Material);
extern void FMaterial_CancelCompilationImpl(FMaterial& Material);
extern void FMaterial_FinishCompilationImpl(FMaterial& Material);
extern void FMaterial_FinishCompilationBatchImpl(const TCHAR* MaterialName, const TArray<FMaterial*>& MaterialsToCompile);
extern void FMaterial_SetCompilingShaderMapImpl(FMaterial& Material, FMaterialShaderMap* InMaterialShaderMap);
extern bool FMaterial_ReleaseGameThreadCompilingShaderMapImpl(FMaterial& Material);
extern bool FMaterial_TryMakeCookedShaderMapCompilableImpl(FMaterial& Material, FString& OutFailureReason);
extern void FMaterial_SetupMaterialEnvironmentImpl(const FMaterial& Material, TConstArrayView<FShaderParametersMetadata*> InUniformBufferStructs, const FMaterialUniformView& InUniforms, FShaderCompilerEnvironment& OutEnvironment);
extern FString FMaterial_GetUniqueAssetNameImpl(const FMaterial& Material, const FMaterialShaderMapId& ShaderMapId);
extern void FMaterial_BeginCacheShadersImpl(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback);
extern bool FMaterial_ValidateCacheAttemptImpl(const FMaterial& Material);
extern bool FMaterial_FinishCacheShadersImpl(const FMaterial& Material);
extern void FMaterial_CacheGivenTypesImpl(FMaterial& Material, const TArray<const FVertexFactoryType*>& VFTypes, const TArray<const FShaderPipelineType*>& PipelineTypes, const TArray<const FShaderType*>& ShaderTypes);
extern bool FMaterial_TranslateImpl(FMaterial& Material, const FMaterialShaderMapId& InShaderMapId, const FStaticParameterSet& InStaticParameters, const ITargetPlatform* InTargetPlatform, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment);
extern bool FMaterial_BeginCompileShaderMapImpl(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, const FStaticParameterSet& StaticParameterSet, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform);
extern void FMaterial_SubmitCompileJobs_GameThreadImpl(FMaterial& Material, EShaderCompileJobPriority Priority);
extern void FMaterial_SubmitCompileJobs_RenderThreadImpl(const FMaterial& Material, EShaderCompileJobPriority Priority);
extern uint64 FMaterial_GetReferencedTexturesHashImpl(const FMaterial& Material);
extern uint64 FMaterial_GetExpressionIncludesHashImpl(const FMaterial& Material);
extern bool FMaterial_GetMaterialExpressionSourceImpl(FMaterial& Material, FString& OutSource);
extern void FMaterial_GetPreshaderStatsImpl(const FMaterial& Material, FPreshaderStats& OutStats);
extern void FMaterial_UpdateEditorLoadedMaterialResourcesImpl(EShaderPlatform InShaderPlatform);
extern void FMaterial_PrepareDestroy_GameThreadImpl(FMaterial& Material);
extern void FMaterial_AppendCompileStateDebugInfoImpl(const FMaterial& Material, FStringBuilderBase& OutDebugInfo);
extern void FMaterial_SubmitOnDemandCompileJobsImpl(const FMaterial& Material, TArray<TRefCountPtr<FShaderCommonCompileJob>>& CompileJobs, const FMaterialShaderMap& ShaderMap);
extern EMaterialTranslateValidationFlags FMaterialResource_GetMaterialTranslateValidationFlagsImpl(const FMaterialResource& Resource);
extern bool FMaterialResource_CheckInValidStateForCompilationImpl(const FMaterialResource& Resource, FMaterialCompiler* Compiler);
extern int32 FMaterialResource_CompilePropertyAndSetMaterialPropertyImpl(const FMaterialResource& Resource, EMaterialProperty Property, FMaterialCompiler* Compiler, EShaderFrequency OverrideShaderFrequency, bool bUsePreviousFrameTime);
extern int32 FMaterialResource_CompileCustomAttributeImpl(const FMaterialResource& Resource, const FGuid& AttributeID, FMaterialCompiler* Compiler);
extern void FMaterialResource_RemoveForcedDynamicStaticSwitchesImpl(const FMaterialResource& Resource, FStaticParameterSet& CompositedStaticParameters, EShaderPlatform Platform);
extern int32 MaterialInterface_CompilePropertyImpl(UMaterialInterface& Material, FMaterialCompiler* Compiler, EMaterialProperty Property, uint32 ForceCastFlags);
extern void MaterialInterface_AnalyzeMaterialTranslationOutputImpl(UMaterialInterface& Material, FMaterialResource* MaterialResource, EShaderPlatform ShaderPlatform, bool ValidationMode, FMaterialAnalysisResult& OutResult);
extern bool MaterialInterface_IsTextureReferencedByPropertyImpl(UMaterialInterface& Material, EMaterialProperty InProperty, const UTexture* InTexture);
extern void Material_SerializeEditorImpl(UMaterial& Material, FArchive& Ar);
extern void Material_PostLoadEditorPrePropagateImpl(UMaterial& Material);
extern void Material_PostLoadEditorPostPropagateImpl(UMaterial& Material);
extern void Material_PostLoadEditorPostCollectionsImpl(UMaterial& Material);
extern void Material_UpdateCachedExpressionDataImpl(UMaterial& Material);
extern bool Material_CanEditChangeImpl(const UMaterial& Material, const FProperty* InProperty);
extern void Material_PostEditChangePropertyImpl(UMaterial& Material, FPropertyChangedEvent& PropertyChangedEvent);
extern bool Material_GetGroupSortPriorityImpl(const UMaterial& Material, const FString& InGroupName, int32& OutSortPriority);
extern bool Material_GetTexturesInPropertyChainImpl(UMaterial& Material, EMaterialProperty InProperty, TArray<UTexture*>& OutTextures, TArray<FName>* OutTextureParamNames, FStaticParameterSet* InStaticParameterSet, ERHIFeatureLevel::Type InFeatureLevel, EMaterialQualityLevel::Type InQuality);
extern int32 Material_CompilePropertyExImpl(UMaterial& Material, FMaterialCompiler* Compiler, const FGuid& AttributeID);
extern bool Material_ShouldForcePlanePreviewImpl(UMaterial& Material);
extern bool Material_SetMaterialUsageEditorImpl(UMaterial& Material, int32 Usage);
extern uint64 Material_GetForceRecompileTextureIdsHashImpl(const UMaterial& Material);
extern void Material_AllMaterialsCacheResourceShadersForRenderingImpl(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders);
extern void Material_PreSaveEditorImpl(UMaterial& Material, FObjectPreSaveContext ObjectSaveContext);
extern void Material_RebuildShadingModelFieldImpl(UMaterial& Material);
extern bool MaterialInstance_UpdateParametersImpl(UMaterialInstance& Instance);
extern void MaterialInstance_SerializeEditorImpl(UMaterialInstance& Instance, FArchive& Ar);
extern void MaterialInstance_SerializeLegacyStaticParametersImpl(UMaterialInstance& Instance, FArchive& Ar);
extern bool MaterialInstance_HasStashedStaticPermutationOverridesImpl(const UMaterialInstance& Instance);
extern bool MaterialInstance_EnforceFinalImpl(UMaterialInstance& Instance);
extern bool MaterialInstance_CanEditChangeImpl(const UMaterialInstance& Instance, const FProperty* InProperty);
extern EDataValidationResult MaterialInstance_IsDataValidImpl(const UMaterialInstance& Instance, FDataValidationContext& Context);
extern void MaterialInstance_ValidateStaticPermutationAllowedImpl(UMaterialInstance& Instance);
extern void MaterialInstance_UpdateStaticPermutationImpl(UMaterialInstance& Instance, const FStaticParameterSet& NewParameters, FMaterialInstanceBasePropertyOverrides& NewBasePropertyOverrides, bool bForceStaticPermutationUpdate, FMaterialUpdateContext* MaterialUpdateContext);
extern void MaterialInstance_PostEditChangePropertyImpl(UMaterialInstance& Instance, FPropertyChangedEvent& PropertyChangedEvent);
extern void MaterialInstance_PreEditUndoImpl(UMaterialInstance& Instance);
extern void MaterialInstance_PostEditUndoImpl(UMaterialInstance& Instance);
extern void MaterialInstance_PostTransactedImpl(UMaterialInstance& Instance, const FTransactionObjectEvent& TransactionEvent);
extern bool MaterialInstance_UpdateLightmassTextureTrackingImpl(UMaterialInstance& Instance);
extern void MaterialInstance_AppendReferencedTextureGuidsImpl(const UMaterialInstance& Instance, TArray<FGuid>& OutGuids);
extern void MaterialInstance_AllMaterialsCacheResourceShadersForRenderingImpl(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders);
extern bool MaterialInstance_SetParentInternalEditorImpl(UMaterialInstance& Instance, UMaterialInterface* NewParent, bool RecacheShaders);
extern void MaterialInstance_PreSaveEditorImpl(UMaterialInstance& Instance, FObjectPreSaveContext ObjectSaveContext);
extern void MaterialInstance_ForceRecompileForRenderingImpl(UMaterialInstance& Instance, EMaterialShaderPrecompileMode CompileMode);
extern void MaterialInstance_SetMaterialUsageEditorImpl(UMaterialInstance& UsageTarget, int32 Usage);
#endif // WITH_EDITOR

static struct FEngineMaterialHost final : IMaterialHost
{
	FEngineMaterialHost()
	{
		SetMaterialHost(this);
	}

	virtual FVector4 GetRuntimeVirtualTextureUniformParameter(const URuntimeVirtualTexture& Texture, int32 Index) override
	{
		return Texture.GetUniformParameter(Index);
	}

	virtual IAllocatedVirtualTexture* GetAllocatedVirtualTexture(const URuntimeVirtualTexture& Texture) override
	{
		return Texture.GetAllocatedVirtualTexture();
	}

	virtual bool IsRuntimeVirtualTextureLayerSRGB(const URuntimeVirtualTexture& Texture, int32 LayerIndex) override
	{
		return Texture.IsLayerSRGB(LayerIndex);
	}

	virtual FVirtualTextureProducerHandle GetRuntimeVirtualTextureProducerHandle(const URuntimeVirtualTexture& Texture) override
	{
		return Texture.GetProducerHandle();
	}

	virtual void GetVirtualTexture2DLayout(const FVirtualTexture2DResource& Resource, FVirtualTextureProducerHandle& OutProducer, uint32& OutTileSize, uint32& OutBorderSize, bool& OutSRGB, FRHISamplerState*& OutSampler) override
	{
		OutProducer = Resource.GetProducerHandle();
		OutTileSize = Resource.GetTileSize();
		OutBorderSize = Resource.GetBorderSize();
		OutSRGB = Resource.bSRGB;
		OutSampler = Resource.SamplerStateRHI;
	}

	virtual URuntimeVirtualTexture* CastToRuntimeVirtualTexture(UObject* Object) override
	{
		return Cast<URuntimeVirtualTexture>(Object);
	}

	virtual UToonProfile* CastToToonProfile(UObject* Object) override
	{
		return Cast<UToonProfile>(Object);
	}

	virtual UFont* CastToFont(UObject* Object) override
	{
		return Cast<UFont>(Object);
	}

#if WITH_EDITORONLY_DATA
	virtual TSoftObjectPtr<UCurveLinearColor> ToCurveLinearColorSoftPtr(const TSoftObjectPtr<UObject>& SoftPtr) override
	{
		UCurveLinearColor* LoadedCurve = Cast<UCurveLinearColor>(SoftPtr.Get());
		return LoadedCurve ? TSoftObjectPtr<UCurveLinearColor>(LoadedCurve) : TSoftObjectPtr<UCurveLinearColor>(SoftPtr.ToSoftObjectPath());
	}

	virtual TSoftObjectPtr<UCurveLinearColorAtlas> ToCurveLinearColorAtlasSoftPtr(const TSoftObjectPtr<UObject>& SoftPtr) override
	{
		UCurveLinearColorAtlas* LoadedAtlas = Cast<UCurveLinearColorAtlas>(SoftPtr.Get());
		return LoadedAtlas ? TSoftObjectPtr<UCurveLinearColorAtlas>(LoadedAtlas) : TSoftObjectPtr<UCurveLinearColorAtlas>(SoftPtr.ToSoftObjectPath());
	}

	virtual TSoftObjectPtr<UObject> FromCurveLinearColorSoftPtr(const TSoftObjectPtr<UCurveLinearColor>& SoftPtr) override
	{
		return SoftPtr;
	}

	virtual TSoftObjectPtr<UObject> FromCurveLinearColorAtlasSoftPtr(const TSoftObjectPtr<UCurveLinearColorAtlas>& SoftPtr) override
	{
		return SoftPtr;
	}
#endif

	virtual UTexture* GetFontPageTexture(const UFont& Font, int32 Page) override
	{
		return Font.Textures.IsValidIndex(Page) ? Font.Textures[Page].Get() : nullptr;
	}

	virtual UObject* AsUObject(URuntimeVirtualTexture* Texture) override
	{
		return Texture;
	}

	virtual FUintVector4 GetMaterialCacheTagUniformData(const FGuid& TagGuid) override
	{
		return GetRendererModule().GetMaterialCacheTagProvider()->GetUniformData(TagGuid).PackedTableUniform;
	}

	virtual FMaterialCacheTagBindingView GetMaterialCacheTagBindingData(const FGuid& TagGuid) override
	{
		FMaterialCacheTagBindingView Out;
		const FMaterialCacheTagBindingData Data = GetRendererModule().GetMaterialCacheTagProvider()->GetBindingData(TagGuid);
		Out.TagBufferSRV = Data.TagBufferSRV;
		Out.PageTableSRV = Data.PageTableSRV;
		Out.PhysicalTextureSRVs.Append(Data.PhysicalTextureSRVs);
		return Out;
	}

	virtual void GetMaterialCacheFieldUniformData(const UMaterialCacheField* Field, FUintVector4 (&OutPackedEntry)[8]) override
	{
		const FMaterialCacheFieldUniformData Data = GetRendererModule().GetMaterialCacheFieldProvider()->GetUniformData(Field);
		static_assert(sizeof(Data.PackedEntry) == sizeof(OutPackedEntry));
		FMemory::Memcpy(OutPackedEntry, Data.PackedEntry, sizeof(OutPackedEntry));
	}

	virtual void AddMaterialCacheTagInvalidationCallback(const FGuid& TagGuid, void (*Callback)(void*), void* Baton) override
	{
		GetRendererModule().GetMaterialCacheTagProvider()->AddTagSceneInvalidationCallback(TagGuid, Callback, Baton);
	}

	virtual void AddMaterialCacheFieldInvalidationCallback(void (*Callback)(void*), void* Baton) override
	{
		GetRendererModule().GetMaterialCacheFieldProvider()->AddFieldInvalidationCallback(Callback, Baton);
	}

	virtual void RemoveMaterialCacheInvalidationCallbacks(void* Baton) override
	{
		IRendererModule& RendererModule = GetRendererModule();
		RendererModule.GetMaterialCacheTagProvider()->RemoveTagSceneInvalidationCallbacks(Baton);
		RendererModule.GetMaterialCacheFieldProvider()->RemoveFieldInvalidationCallbacks(Baton);
	}

	virtual uint32 AllocateMaterialCachePrimitiveTagOffset() override
	{
		return GetRendererModule().GetMaterialCacheTagProvider()->AllocatePrimitiveTagOffset();
	}

	virtual void FreeMaterialCachePrimitiveTagOffset(uint32 TagOffset) override
	{
		GetRendererModule().GetMaterialCacheTagProvider()->FreePrimitiveTagOffset(TagOffset);
	}

	virtual bool IsEngineInitialized() override
	{
		return GEngine != nullptr;
	}

	virtual EMaterialQualityLevel::Type GetCachedMaterialQualityLevel() override
	{
		check(GetCachedScalabilityCVars().bInitialized);
		return GetCachedScalabilityCVars().MaterialQualityLevel;
	}

	virtual ERHIFeatureLevel::Type GetWorldFeatureLevel(const UObject& Object) override
	{
		const UWorld* World = Object.GetWorld();
		return World ? World->GetFeatureLevel() : GMaxRHIFeatureLevel;
	}

	virtual EShaderPlatform GetWorldShaderPlatform(const UObject& Object) override
	{
		const UWorld* World = Object.GetWorld();
		return World ? World->GetShaderPlatform() : GMaxRHIShaderPlatform;
	}

	virtual bool IsSelectionShown(const FSceneView& View) override
	{
		return View.Family && View.Family->EngineShowFlags.As<FEditorShowFlags>().Selection;
	}

	virtual void RecreateAllRenderStates() override
	{
		if (GEngine)
		{
			FGlobalComponentRecreateRenderStateContext RecreateContext;
		}
	}

	virtual bool IsSimpleStreamableAssetManagerEnabled() override
	{
		return FSimpleStreamableAssetManager::IsEnabled();
	}

	virtual void FastForceTextureFullyResident(UTexture& Texture) override
	{
		IStreamingManager::Get().GetRenderAssetStreamingManager().FastForceFullyResident(&Texture);
	}

	virtual void GetWorldGroupSamplerStates(FRHISamplerState*& OutWrap, FRHISamplerState*& OutClamp) override
	{
		OutWrap = Wrap_WorldGroupSettings ? Wrap_WorldGroupSettings->SamplerStateRHI.GetReference() : nullptr;
		OutClamp = Clamp_WorldGroupSettings ? Clamp_WorldGroupSettings->SamplerStateRHI.GetReference() : nullptr;
	}

	virtual bool ShouldCreateShadersOnLoad() override
	{
		return ::CreateShadersOnLoad();
	}

	virtual bool ShouldUseMaterialTextureStreamingData() override
	{
		return ::CVarStreamingUseMaterialData.GetValueOnGameThread() != 0 && CVarStreamingUseNewMetrics.GetValueOnGameThread() != 0;
	}

	virtual bool HasRenderTracePhysicalMaterialOutputs(const UMaterial& Material) override
	{
		return Material.GetPartial<FMaterialEngineData>().GetRenderTracePhysicalMaterialOutputs().Num() > 0;
	}

	virtual void CopyEngineParameters(UMaterialInstanceDynamic& Dst, const UMaterialInstance& Src) override
	{
		FMaterialInstanceDynamicEngineData& EngineData = Dst.GetPartial<FMaterialInstanceDynamicEngineData>();
		const FMaterialInstanceEngineProperties& SrcProps = Src.GetPartial<FMaterialInstanceEngineProperties>();
		for (const FFontParameterValue& It : SrcProps.FontParameterValues)
		{
			EngineData.SetFontParameterValue(It.ParameterInfo.Name, It.FontValue, It.FontPage);
		}

		for (const FTextureCollectionParameterValue& It : SrcProps.TextureCollectionParameterValues)
		{
			EngineData.SetTextureCollectionParameterValue(It.ParameterInfo.Name, It.ParameterValue);
		}
	}

	virtual void CopyEngineParameterOverrides(UMaterialInstanceDynamic& Dst, const UMaterialInstance& Src) override
	{
		FMaterialInstanceEngineProperties& DstProps = Dst.GetPartial<FMaterialInstanceEngineProperties>();
		const FMaterialInstanceEngineProperties& SrcProps = Src.GetPartial<FMaterialInstanceEngineProperties>();
		DstProps.FontParameterValues = SrcProps.FontParameterValues;
		DstProps.TextureCollectionParameterValues = SrcProps.TextureCollectionParameterValues;
	}

	virtual void PopulateEngineParametersForProxy(const UMaterialInstance& Instance, FMaterialInstanceParameterSet& OutParameterSet) override
	{
		PopulateEngineParametersForProxyImpl(Instance, OutParameterSet);
	}

	virtual bool HasAnyEngineParameterOverride(const UMaterialInstance& Instance) override
	{
		return HasAnyEngineParameterOverrideImpl(Instance);
	}

	virtual bool AreEngineParameterOverridesValueRedundant(const UMaterialInstance& Instance, bool& bInOutHasAnyOverride) override
	{
		return AreEngineParameterOverridesValueRedundantImpl(Instance, bInOutHasAnyOverride);
	}

	virtual void ClearEngineParameterValues(UMaterialInstance& Instance, EMaterialInstanceClearParameterFlag Flags) override
	{
		ClearEngineParameterValuesImpl(Instance, Flags);
	}

	virtual bool AreEngineParameterOverridesEquivalent(const UMaterialInstance& A, const UMaterialInstance& B) override
	{
		return AreEngineParameterOverridesEquivalentImpl(A, B);
	}

	virtual bool AreEngineNonParameterOverridesRedundant(const UMaterialInstance& Instance, const UMaterialInterface& Parent) override
	{
		return AreEngineNonParameterOverridesRedundantImpl(Instance, Parent);
	}

	virtual bool AreEngineRenderRelevantNonParameterOverridesRedundant(const UMaterialInstance& Instance, const UMaterialInterface& Parent) override
	{
		return AreEngineRenderRelevantNonParameterOverridesRedundantImpl(Instance, Parent);
	}

	virtual bool GetEngineParameterOverrideValue(const UMaterialInstance& Instance, EMaterialParameterType Type, const FMemoryImageMaterialParameterInfo& ParameterInfo, FMaterialParameterMetadata& OutResult) override
	{
		return GetEngineParameterOverrideValueImpl(Instance, Type, ParameterInfo, OutResult);
	}

	virtual void ApplyEngineParameterOverrides(const UMaterialInstance& Instance, EMaterialParameterType Type, TArrayView<const int32> LayerIndexRemap, bool bSetOverride, TSet<FMaterialParameterInfo, DefaultKeyFuncs<FMaterialParameterInfo>, TInlineSetAllocator<32>>& OverridenParameters, TMap<FMaterialParameterInfo, FMaterialParameterMetadata>& OutParameters) override
	{
		ApplyEngineParameterOverridesImpl(Instance, Type, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters);
	}

	virtual void ReserveEngineParameterValues(UMaterialInstance& Instance, EMaterialParameterType Type, int32 Capacity) override
	{
		ReserveEngineParameterValuesImpl(Instance, Type, Capacity);
	}

	virtual void AddEngineParameterValue(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags Flags) override
	{
		AddEngineParameterValueImpl(Instance, ParameterInfo, Meta, Flags);
	}

	virtual void SetEngineParameterValue(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags Flags) override
	{
		SetEngineParameterValueImpl(Instance, ParameterInfo, Meta, Flags);
	}

	virtual void PostLoadEngineParameterValues(UMaterialInstance& Instance) override
	{
		PostLoadEngineParameterValuesImpl(Instance);
	}

	virtual void FixupLegacyMaterialSubsurfaceProfile(UMaterial& Material) override
	{
		FixupLegacyMaterialSubsurfaceProfileImpl(Material);
	}

	virtual void FixupLegacyMaterialInstanceSerialize(UMaterialInstance& Instance, FArchive& Ar) override
	{
		FixupLegacyMaterialInstanceSerializeImpl(Instance, Ar);
	}

	virtual void PropagateInstanceToonProfiles(UMaterialInstance& Instance) override
	{
		PropagateInstanceToonProfilesImpl(Instance);
	}

	virtual void AddEngineParameterResourceSize(const UMaterialInstance& Instance, FResourceSizeEx& CumulativeResourceSize) override
	{
		AddEngineParameterResourceSizeImpl(Instance, CumulativeResourceSize);
	}

	virtual void CopyEngineUniformParameters(UMaterialInstance& Dst, const UMaterialInstance& Source) override
	{
		CopyEngineUniformParametersImpl(Dst, Source);
	}

	virtual void CheckEngineUniformParametersEmpty(const UMaterialInstance& Instance) override
	{
		CheckEngineUniformParametersEmptyImpl(Instance);
	}

	virtual IAllocatedVirtualTexture* AllocateVirtualTexture(FRHICommandListBase& RHICmdList, const FAllocatedVTDescription& Desc) override
	{
		return GetRendererModule().AllocateVirtualTexture(RHICmdList, Desc);
	}

	virtual void DestroyVirtualTexture(IAllocatedVirtualTexture* AllocatedVT) override
	{
		GetRendererModule().DestroyVirtualTexture(AllocatedVT);
	}

	virtual void AddVirtualTextureProducerDestroyedCallback(const FVirtualTextureProducerHandle& Handle, FVTProducerDestroyedFunction* Function, void* Baton) override
	{
		GetRendererModule().AddVirtualTextureProducerDestroyedCallback(Handle, Function, Baton);
	}

	virtual uint32 RemoveAllVirtualTextureProducerDestroyedCallbacks(const void* Baton) override
	{
		return GetRendererModule().RemoveAllVirtualTextureProducerDestroyedCallbacks(Baton);
	}

	virtual void InvalidatePathTracedOutputForMaterialParameter() override
	{
		GetRendererModule().InvalidatePathTracedOutput(PathTracing::EInvalidateReason::UpdateMaterialParameter);
	}

	virtual void NotifyMaterialFallbackProxiesMaterialized(TConstArrayView<const UMaterialInterface*> Instances, bool bInvalidateDependents) override
	{
		GetRendererModule().NotifyMaterialFallbackProxiesMaterialized(Instances, bInvalidateDependents);
	}

	virtual void RegisterFallbackProxyDependent(const UE::MaterialInstance::FRenderProxyDependencyContext& Context, const UMaterialInstance& Instance) override
	{
		RegisterFallbackProxyDependentImpl(Context, Instance);
	}

	virtual void FlushComponentFallbackProxyDependents(UMaterialInstance& Instance) override
	{
		FlushComponentFallbackProxyDependentsImpl(Instance);
	}

	virtual void PurgeFallbackProxyDependents(const UMaterialInstance& Instance) override
	{
		PurgeFallbackProxyDependentsImpl(Instance);
	}

	virtual void MarkFallbackProxyDependentDirty(UObject& Dependent) override
	{
		MarkFallbackProxyDependentDirtyImpl(Dependent);
	}

	virtual uint64 GetActiveMaterialUpdateTraceID() override
	{
#if UE_RENDER_TRACING_ENABLED
		return FMaterialUpdateContext::GetActiveTraceUpdateID();
#else
		return 0;
#endif
	}

	virtual void TraceMaterialUpdateShaderMapsApplied(uint64 MaterialUpdateID, int32 NumMaterials, TConstArrayView<bool> UpdatedFeatureLevels) override
	{
#if UE_RENDER_TRACING_ENABLED
		RenderTracing::MaterialUpdateShaderMapsApplied(MaterialUpdateID, NumMaterials, UpdatedFeatureLevels);
#endif
	}

	virtual void TraceMaterialUpdateMaterial(uint64 MaterialUpdateID, const FMaterial& Material) override
	{
#if UE_RENDER_TRACING_ENABLED
		RenderTracing::MaterialUpdateMaterial(MaterialUpdateID, Material);
#endif
	}

	virtual void SyncMaterialRenderProxyProfiles(UMaterialInterface& Material, FMaterialRenderProxy& Proxy) override
	{
		const FMaterialShadingModelField MaterialShadingModels = Material.GetShadingModels();
		const FMaterialInterfaceEngineData& EngineData = Material.GetPartial<FMaterialInterfaceEngineData>();

		// For better performance we only update SubsurfaceProfileRT if the feature is used and substrate is not enabled
		// When Substrate is enabled, this is ONLY used as an override for Subsurface Profile on material instance (override all Subsurface Profiles at once for now)
		if (UseSubsurfaceProfile(MaterialShadingModels) && !Substrate::IsSubstrateEnabled())
		{
			USubsurfaceProfile* LocalSubsurfaceProfile = EngineData.GetSubsurfaceProfile_Internal();

			FSubsurfaceProfileStruct Settings;
			if (LocalSubsurfaceProfile)
			{
				Settings = LocalSubsurfaceProfile->Settings;
			}

			FMaterialRenderProxy* InProxy = &Proxy;
			const UE::Materials::FMaterialProfileType* SubsurfaceType = SubsurfaceProfile::GetMaterialProfileType();
			ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxySubsurface)(
			[Settings, LocalSubsurfaceProfile, SubsurfaceType, InProxy](FRHICommandListImmediate& RHICmdList)
			{
				if (LocalSubsurfaceProfile)
				{
					const uint32 AllocationId = GSubsurfaceProfileTextureObject.AddOrUpdateProfile(Settings, LocalSubsurfaceProfile);
					check(AllocationId >= 0 && AllocationId < MAX_SUBSURFACE_PROFILE_COUNT);
				}
				InProxy->SetSubsurfaceProfileRT({ SubsurfaceType, LocalSubsurfaceProfile });
			});
		}

		UMaterial* BaseMaterial = Material.GetMaterial();
		if (BaseMaterial && BaseMaterial->IsPostProcessMaterial())
		{
			struct FEntry
			{
				UNeuralProfile* Profile = nullptr;
				FNeuralProfileStruct Setting;
				FGuid Guid;
			};

			UNeuralProfile* LocalNeuralProfile = EngineData.GetNeuralProfile_Internal();

			if (LocalNeuralProfile)
			{
				FEntry Entry;
				Entry.Profile = LocalNeuralProfile;
				Entry.Setting = LocalNeuralProfile->Settings;
				Entry.Guid = LocalNeuralProfile->Guid;

				FMaterialRenderProxy* InProxy = &Proxy;
				const UE::Materials::FMaterialProfileRef NeuralRef{ NeuralProfile::GetMaterialProfileType(), LocalNeuralProfile };
				ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxyNNEModelData)(
					[NeuralRef, InProxy, Entry, BaseMaterial](FRHICommandListImmediate& RHICmdList)
					{
						const uint32 AllocationId = NeuralProfile::AddOrUpdateProfile(Entry.Profile, Entry.Guid, Entry.Setting);
						check(AllocationId >= 0 && AllocationId < MAX_NEURAL_PROFILE_COUNT);

						BaseMaterial->NeuralProfileId = AllocationId;
						InProxy->SetNeuralProfileRT(NeuralRef);
					});
			}
		}

		if (Substrate::IsSubstrateEnabled())
		{
			FMaterialRenderProxy* InProxy = &Proxy;

			// Specular profiles
			{
				struct FEntry
				{
					USpecularProfile* Profile = nullptr;
					FSpecularProfileStruct Settings;
					const FTextureReference* Texture = nullptr;
					FGuid Guid;
				};
				TArray<FEntry> Entries;
				for (int32 It = 0, Count = EngineData.NumSpecularProfile_Internal(); It < Count; ++It)
				{
					FEntry& Entry = Entries.AddDefaulted_GetRef();
					Entry.Profile = EngineData.GetSpecularProfile_Internal(It);
					if (Entry.Profile)
					{
						Entry.Settings = Entry.Profile->Settings;
						Entry.Guid = Entry.Profile->Guid;
						if (!Entry.Settings.IsProcedural())
						{
							Entry.Texture = &Entry.Profile->Settings.Texture->TextureReference;
						}
					}
				}

				USpecularProfile* SpecularProfileOverride = EngineData.GetSpecularProfileOverride_Internal();
				if (Entries.Num() > 0 || SpecularProfileOverride)
				{
					const UE::Materials::FMaterialProfileType* SpecularType = SpecularProfile::GetMaterialProfileType();
					ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxySpecular)(
					[InProxy, Entries, SpecularProfileOverride, SpecularType](FRHICommandListImmediate& RHICmdList)
					{
						InProxy->ClearSpecularProfileRT();
						for (const FEntry& Entry : Entries)
						{
							// The parameter name exists only once the profile is registered, so resolve it here on the render thread.
							FName ParameterName;
							if (Entry.Profile)
							{
								const uint32 AllocationId = SpecularProfile::AddOrUpdateProfile(Entry.Profile, Entry.Guid, Entry.Settings, Entry.Texture);
								check(AllocationId >= 0 && AllocationId < MAX_SPECULAR_PROFILE_COUNT);
								ParameterName = SpecularProfile::GetSpecularProfileParameterName(Entry.Profile);
							}
							InProxy->AddSpecularProfileRT({ SpecularType, Entry.Profile }, ParameterName);
						}

						if (SpecularProfileOverride)
						{
							const FTextureReference* SPOverrideTexture = nullptr;
							if (!SpecularProfileOverride->Settings.IsProcedural() && SpecularProfileOverride->Settings.Texture)
							{
								SPOverrideTexture = &SpecularProfileOverride->Settings.Texture->TextureReference;
							}

							SpecularProfile::AddOrUpdateProfile(SpecularProfileOverride, SpecularProfileOverride->Guid, SpecularProfileOverride->Settings, SPOverrideTexture);
						}

						InProxy->SetSpecularProfileOverrideRT({ SpecularType, SpecularProfileOverride });
					});
				}
			}

			// Subsurface profiles
			{
				struct FEntry
				{
					USubsurfaceProfile* Profile = nullptr;
					FSubsurfaceProfileStruct Settings;
					FName ParameterName;
				};
				TArray<FEntry> Entries;
				for (int32 It = 0, Count = EngineData.NumSubsurfaceProfileRoot_Internal(); It < Count; ++It)
				{
					FEntry& Entry = Entries.AddDefaulted_GetRef();
					Entry.Profile = EngineData.GetSubsurfaceProfileRoot_Internal(It);
					if (Entry.Profile)
					{
						Entry.Settings = Entry.Profile->Settings;
						Entry.ParameterName = SubsurfaceProfile::CreateSubsurfaceProfileParameterName(Entry.Profile);
					}
				}
				if (Entries.IsEmpty() && EngineData.GetSubsurfaceProfile_Internal() != nullptr)
				{
					FEntry& Entry = Entries.AddDefaulted_GetRef();
					Entry.Profile = EngineData.GetSubsurfaceProfile_Internal();
					if (Entry.Profile)
					{
						Entry.Settings = Entry.Profile->Settings;
						Entry.ParameterName = SubsurfaceProfile::CreateSubsurfaceProfileParameterName(Entry.Profile);
					}
				}

				USubsurfaceProfile* SubsurfaceProfileOverride = EngineData.GetSubsurfaceProfileOverride_Internal();
				FSubsurfaceProfileStruct SubsurfaceProfileOverrideSettings;
				if (SubsurfaceProfileOverride)
				{
					SubsurfaceProfileOverrideSettings = SubsurfaceProfileOverride->Settings;
				}

				const UE::Materials::FMaterialProfileType* SubsurfaceType = SubsurfaceProfile::GetMaterialProfileType();
				ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxySubsurfaceProfiles)(
				[InProxy, Entries, SubsurfaceProfileOverride, SubsurfaceProfileOverrideSettings, SubsurfaceType](FRHICommandListImmediate& RHICmdList)
				{
					InProxy->ClearSubsurfaceProfileRT();
					for (const FEntry& Entry : Entries)
					{
						if (Entry.Profile)
						{
							const uint32 AllocationId = GSubsurfaceProfileTextureObject.AddOrUpdateProfile(Entry.Settings, Entry.Profile);
							check(AllocationId >= 0 && AllocationId < MAX_SUBSURFACE_PROFILE_COUNT);
						}
						InProxy->AddSubsurfaceProfileRT({ SubsurfaceType, Entry.Profile }, Entry.ParameterName);
					}

					if (SubsurfaceProfileOverride)
					{
						GSubsurfaceProfileTextureObject.AddOrUpdateProfile(SubsurfaceProfileOverrideSettings, SubsurfaceProfileOverride);
					}

					InProxy->SetSubsurfaceProfileRT({ SubsurfaceType, SubsurfaceProfileOverride });
				});
			}

			// Toon profiles
			{
				struct FEntry
				{
					UToonProfile* Profile = nullptr;
					FToonProfileStruct Settings;
					FName ParameterName;
					FGuid Guid;
				};
				TArray<FEntry> Entries;
				for (int32 It = 0, Count = EngineData.NumToonProfile_Internal(); It < Count; ++It)
				{
					FEntry& Entry = Entries.AddDefaulted_GetRef();
					const FDefaultToonProfileEntry* ToonProfileEntry = EngineData.GetToonProfileEntry_Internal(It);
					if (ToonProfileEntry && ToonProfileEntry->ToonProfile)
					{
						Entry.Profile = ToonProfileEntry->ToonProfile;
						Entry.Settings = ToonProfileEntry->ToonProfile->Settings;
						Entry.Guid = ToonProfileEntry->ToonProfile->Guid;
						Entry.ParameterName = ToonProfileEntry->ParameterName;
					}
				}

				if (Entries.Num() > 0)
				{
					const UE::Materials::FMaterialProfileType* ToonType = ToonProfile::GetMaterialProfileType();
					ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxyToon)(
						[InProxy, Entries, ToonType](FRHICommandListImmediate& RHICmdList)
						{
							InProxy->ClearToonProfileRT();
							for (const FEntry& Entry : Entries)
							{
								if (Entry.Profile)
								{
									const uint32 AllocationId = ToonProfile::AddOrUpdateProfile(Entry.Profile, Entry.Guid, Entry.Settings);
									check(AllocationId >= 0 && AllocationId < MAX_TOON_PROFILE_COUNT);
								}
								InProxy->AddToonProfileRT({ ToonType, Entry.Profile }, Entry.ParameterName);
							}
						});
				}
			}
		}
	}

	virtual bool IsPSOShaderPreloadingEnabled() override
	{
		return ::IsPSOShaderPreloadingEnabled();
	}

	virtual void PrecachePostLoadPSOs(UMaterialInterface& Material) override
	{
		if (::IsPSOShaderPreloadingEnabled())
		{
			if (Material.IsUIMaterial() || Material.IsDeferredDecal() || Material.IsPostProcessMaterial() || Material.IsLightFunctionMaterial())
			{
				FGraphEventArray Unused;
				PreloadMaterialShaderMap(Material.GetMaterialResource(GMaxRHIShaderPlatform), Unused);
			}
		}
		else if (Material.IsDeferredDecal() || Material.IsUIMaterial() || Material.IsPostProcessMaterial() || Material.IsLightFunctionMaterial())
		{
			TArray<FMaterialPSOPrecacheRequestID> MaterialPSOPrecacheRequestIDs;
			FPSOPrecacheVertexFactoryDataList VertexFactoryDataList;
			VertexFactoryDataList.Add(FPSOPrecacheVertexFactoryData(&FLocalVertexFactory::StaticType));
			if (Material.IsDeferredDecal() && PipelineStateCache::IsPSOPrecachingEnabled())
			{
				VertexFactoryDataList.Add(FDecalSceneProxy::GetBoxPSOPrecacheVertexFactoryData());
			}
			FPSOPrecacheParams PSOPrecacheParams;
			Material.PrecachePSOs(VertexFactoryDataList, PSOPrecacheParams, EPSOPrecachePriority::High, MaterialPSOPrecacheRequestIDs);
		}
	}

	virtual void PrecacheFallbackMaterialPSOs(UMaterialInterface* MaterialInterface) override
	{
		if (!GIsRHIInitialized || (MaterialInterface == nullptr) || !UPSOPrecacheSettingsManager::GetSettings().bAllDefaultMaterialPSOs)
		{
			return;
		}

		if (!PipelineStateCache::IsPSOPrecachingEnabled() && !::IsPSOShaderPreloadingEnabled())
		{
			return;
		}

		TArray<FMaterialPSOPrecacheRequestID> MaterialPrecacheRequestIDs;

		FPSOPrecacheParams PrecachePSOParams;
		PrecachePSOParams.bDefaultMaterial = true;
		PrecachePSOParams.bRequireRTDynamicGeometryUpdate = true;
		FPSOPrecacheVertexFactoryDataList AllVertexFactoryTypes;
		for (TLinkedList<FVertexFactoryType*>::TIterator It(FVertexFactoryType::GetTypeList()); It; It.Next())
		{
			FPSOPrecacheVertexFactoryData VFData;
			VFData.VertexFactoryType = *It;
			AllVertexFactoryTypes.Add(VFData);
		}

		auto PrecachePSOsFn = [&](EComponentMobility::Type Mobility, bool bReverseCulling)
		{
			PrecachePSOParams.Mobility = Mobility;
			PrecachePSOParams.bReverseCulling = bReverseCulling;
			MaterialInterface->PrecachePSOs(AllVertexFactoryTypes, PrecachePSOParams, EPSOPrecachePriority::High, MaterialPrecacheRequestIDs);
		};

		PrecachePSOsFn(EComponentMobility::Static, false);
		PrecachePSOsFn(EComponentMobility::Movable, false);
		PrecachePSOsFn(EComponentMobility::Static, true);
		PrecachePSOsFn(EComponentMobility::Movable, true);
	}

	virtual FMaterialPSOPrecacheRequestID PrecacheMaterialPSOs(ERHIFeatureLevel::Type FeatureLevel, FMaterial* Material, const FPSOPrecacheVertexFactoryData& VertexFactoryData, const FPSOPrecacheParams& PrecachePSOParams, EPSOPrecachePriority Priority, FGraphEventArray& GraphEvents) override
	{
		FMaterialPSOPrecacheParams Params;
		Params.FeatureLevel = FeatureLevel;
		Params.Material = Material;
		Params.VertexFactoryData = VertexFactoryData;
		Params.PrecachePSOParams = PrecachePSOParams;
		return ::PrecacheMaterialPSOs(Params, Priority, GraphEvents);
	}

	virtual void ReleasePSOPrecacheData(TConstArrayView<FMaterialPSOPrecacheRequestID> RequestIDs) override
	{
		TArray<FMaterialPSOPrecacheRequestID> RequestIDsArray(RequestIDs.GetData(), RequestIDs.Num());
		::ReleasePSOPrecacheData(RequestIDsArray);
	}

#if WITH_ODSC
	virtual bool IsODSCActive() override
	{
		return FODSCManager::IsODSCActive();
	}

	virtual FMaterialShaderMap* FindODSCMaterialShaderMap(const FString& MaterialName, const FMaterialShaderMapId& ShaderMapId) override
	{
		return FODSCManager::FindMaterialShaderMap(MaterialName, ShaderMapId);
	}

	virtual void RegisterODSCMaterialShaderMaps(const FString& MaterialName, TConstArrayView<FMaterialShaderMap*> ShaderMaps) override
	{
		TArray<TRefCountPtr<FMaterialShaderMap>> RefShaderMaps;
		RefShaderMaps.Reserve(ShaderMaps.Num());
		for (FMaterialShaderMap* Map : ShaderMaps)
		{
			RefShaderMaps.Add(Map);
		}
		FODSCManager::RegisterMaterialShaderMaps(MaterialName, RefShaderMaps);
	}

	virtual void UnregisterODSCMaterialName(const FMaterial* Material) override
	{
		FODSCManager::UnregisterMaterialName(Material);
	}

	virtual void RegisterODSCMaterialInstance(const UMaterialInstance* Instance) override
	{
		FODSCManager::RegisterMaterialInstance(Instance);
	}

	virtual void UnregisterODSCMaterialInstance(const UMaterialInstance* Instance) override
	{
		FODSCManager::UnregisterMaterialInstance(Instance);
	}

#endif
	virtual void RegisterCookedShaderStats(uint32 NumShaders, float CompileTime, EShaderPlatform Platform, const FString& MaterialPath, const FString& DebugDescription) override
	{
		if (GShaderCompilerStats != nullptr)
		{
			GShaderCompilerStats->RegisterCookedShaders(NumShaders, CompileTime, Platform, MaterialPath, DebugDescription);
		}
	}

#if WITH_EDITOR
	virtual void NotifyMaterialChanged(UMaterialInterface* Material) override
	{
		FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(Material);
	}

	virtual void NotifyReferencedTextureChanged(UMaterialInterface* Material) override
	{
		FObjectCacheEventSink::NotifyReferencedTextureChanged_Concurrent(Material);
	}

	virtual void NotifyMaterialDestroyed(UMaterialInterface* Material) override
	{
		FObjectCacheEventSink::NotifyMaterialDestroyed_Concurrent(Material);
	}

	virtual void OnMaterialInvalidated(FMaterialRenderProxy* Proxy) override
	{
		FStaticLightingSystemInterface::OnMaterialInvalidated.Broadcast(Proxy);
	}

	virtual void QueueLateShaderMaterialRecompile(const FMaterial* Material) override
	{
		::QueueLateShaderMaterialRecompile(Material);
	}

	virtual void FinishTextureCompilation(TArrayView<UTexture*> Textures) override
	{
		FTextureCompilingManager::Get().FinishCompilation(Textures);
	}

	virtual void SubmitRemainingJobsForWorld(UWorld* World, EMaterialShaderPrecompileMode CompileMode) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(UMaterialInterface::SubmitRemainingJobsForWorld);

		TSet<UMaterialInterface*> MaterialsToCache;
		FObjectCacheContextScope ObjectCacheScope;

		for (IPrimitiveComponent* PrimitiveComponentInterface : ObjectCacheScope.GetContext().GetPrimitiveComponents())
		{
			if (World && PrimitiveComponentInterface->GetWorld() != World)
			{
				continue;
			}

			if (PrimitiveComponentInterface->IsRenderStateCreated())
			{
				TObjectCacheIterator<UMaterialInterface> UsedMaterials = ObjectCacheScope.GetContext().GetUsedMaterials(PrimitiveComponentInterface);
				for (UMaterialInterface* MaterialInterface : UsedMaterials)
				{
					if (MaterialInterface && !MaterialInterface->IsComplete())
					{
						MaterialsToCache.Add(MaterialInterface);
					}
				}
			}
		}

		// Add UI and PP Materials.
		for (TObjectIterator<UMaterialInterface> It(/*AdditionalExclusionFlags = */RF_ClassDefaultObject, /*InInternalExclusionFlags = */EInternalObjectFlags::Garbage); It; ++It)
		{
			UMaterial* Material = It->GetMaterial();
			if (Material &&
				(Material->IsUIMaterial() || Material->IsPostProcessMaterial()) &&
				!Material->IsComplete())
			{
				MaterialsToCache.Add(*It);
			}
		}

		if (MaterialsToCache.Num())
		{
			FMaterialUpdateContext UpdateContext(FMaterialUpdateContext::EOptions::SyncWithRenderingThread);
			for (UMaterialInterface* Material : MaterialsToCache)
			{
				UpdateContext.AddMaterialInterface(Material);
				Material->CacheShaders(CompileMode);
			}
		}
	}

	virtual bool IsRunningUserConstructionScript(const UObject& Outer) override
	{
		const AActor* OwningActor = Cast<AActor>(&Outer);
		if (!OwningActor)
		{
			OwningActor = Outer.GetTypedOuter<AActor>();
		}
		return OwningActor && OwningActor->IsRunningUserConstructionScript();
	}

	virtual void UpdateAtlasPositionScalars(TArray<FScalarParameterValue>& ScalarParameterValues) override
	{
		for (FScalarParameterValue& ScalarParam : ScalarParameterValues)
		{
			const FSoftObjectPath& AtlasPath = ScalarParam.AtlasData.Atlas.ToSoftObjectPath();
			const FSoftObjectPath& CurvePath = ScalarParam.AtlasData.Curve.ToSoftObjectPath();
			if (ScalarParam.AtlasData.bIsUsedAsAtlasPosition && !AtlasPath.IsNull() && !CurvePath.IsNull())
			{
				UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED();
				FCookLoadScope EditorOnlyLoadScope(ECookLoadType::EditorOnly);
				UCurveLinearColorAtlas* Atlas = Cast<UCurveLinearColorAtlas>(AtlasPath.TryLoad(nullptr, ELoadFlags(LOAD_NoWarn | LOAD_Quiet)));
				UCurveLinearColor* Curve = Atlas ? Cast<UCurveLinearColor>(CurvePath.TryLoad(nullptr, ELoadFlags(LOAD_NoWarn | LOAD_Quiet))) : nullptr;
				if (Curve && Atlas)
				{
					Curve->ConditionalPostLoad();
					Atlas->ConditionalPostLoad();
					int32 Index = INDEX_NONE;
					if (Atlas->GetCurveIndex(Curve, Index))
					{
						ScalarParam.ParameterValue = (float)Index;
					}
				}
			}
		}
	}

	virtual void RecompileMaterialWithDependents(UMaterialInterface& Material) override
	{
		FMaterialUpdateContext UpdateContext;
		UpdateContext.AddMaterialInterface(&Material);
		Material.ForceRecompileForRendering();
	}

	virtual void SwapEngineLayerParameterIndices(UMaterialInstance& Instance, int32 OriginalIndex, int32 NewIndex) override
	{
		SwapEngineLayerParameterIndicesImpl(Instance, OriginalIndex, NewIndex);
	}

	virtual void RemoveEngineLayerParameterIndex(UMaterialInstance& Instance, int32 Index) override
	{
		RemoveEngineLayerParameterIndexImpl(Instance, Index);
	}

	virtual void RemapEngineLayerParameterIndices(UMaterialInstance& Instance, TArrayView<const int32> InRemapLayerIndices) override
	{
		RemapEngineLayerParameterIndicesImpl(Instance, InRemapLayerIndices);
	}

	virtual void FixupLegacyFontParameterNames(UMaterialInstance& Instance) override
	{
		FixupLegacyFontParameterNamesImpl(Instance);
	}

	virtual bool IsPlayingSessionInEditor() override
	{
		IEditorEngineProvider* EditorEngine = GetEditorEngineProvider();
		return EditorEngine && EditorEngine->IsPlayingSessionInEditor();
	}

	virtual bool TryGetCurveAtlasIndex(UObject* AtlasObject, UObject* CurveObject, int32& OutIndex) override
	{
		UCurveLinearColorAtlas* Atlas = Cast<UCurveLinearColorAtlas>(AtlasObject);
		UCurveLinearColor* Curve = Cast<UCurveLinearColor>(CurveObject);
		if (Atlas && Curve)
		{
			return Atlas->GetCurveIndex(Curve, OutIndex);
		}
		return false;
	}

#endif
} GEngineMaterialHost;

static struct FEngineMaterialBuildHost final : IMaterialBuildHost
{
	FEngineMaterialBuildHost()
	{
		SetMaterialBuildHost(this);
	}

	virtual bool IsMaterialMapDDCEnabled() override
	{
		return ::IsMaterialMapDDCEnabled();
	}

	virtual bool IsShaderCompilationSkipped() override
	{
		return GShaderCompilingManager && GShaderCompilingManager->IsShaderCompilationSkipped();
	}

	virtual bool AreShaderErrorsFatal() override
	{
		return ::AreShaderErrorsFatal();
	}

	virtual void FinishAllShaderCompilation() override
	{
		if (GShaderCompilingManager)
		{
			GShaderCompilingManager->FinishAllCompilation();
		}
	}

	virtual uint64 GetExternalCodeReferencesHash(const FMaterialCachedExpressionData& CachedData) override
	{
		return ComputeExternalCodeReferencesHash(CachedData);
	}

#if WITH_EDITORONLY_DATA
	virtual int32 GetMaterialInterfaceTextureStreamingDataVersion(const UMaterialInterface& Material) override
	{
		return Material.GetPartial<FMaterialInterfaceBuildData>().TextureStreamingDataVersion;
	}

	virtual bool IsMaterialInterfaceTextureStreamingDataSorted(const UMaterialInterface& Material) override
	{
		return Material.GetPartial<FMaterialInterfaceBuildData>().bTextureStreamingDataSorted;
	}

	virtual void SetMaterialInterfaceTextureStreamingDataSorted(UMaterialInterface& Material, bool bSorted) override
	{
		Material.GetPartial<FMaterialInterfaceBuildData>().bTextureStreamingDataSorted = bSorted;
	}

	virtual void ResetMaterialInterfaceTextureStreamingDataBuildState(UMaterialInterface& Material, int32 Version) override
	{
		FMaterialInterfaceBuildData& BuildData = Material.GetPartial<FMaterialInterfaceBuildData>();
		BuildData.bTextureStreamingDataSorted = false;
		BuildData.TextureStreamingDataMissingEntries.Empty();
		BuildData.TextureStreamingDataVersion = Version;
	}

	virtual bool GetMaterialInterfaceAssetImportDataJson(const UMaterialInterface& Material, FString& OutJson) override
	{
		const UAssetImportData* AssetImportData = Material.GetPartial<FMaterialInterfaceBuildData>().AssetImportData;
		if (AssetImportData)
		{
			OutJson = AssetImportData->GetSourceData().ToJson();
			return true;
		}
		return false;
	}

	virtual FGuid GetMaterialInterfaceLightingGuid(const UMaterialInterface& Material) override
	{
		return Material.GetPartial<FMaterialInterfaceBuildData>().LightingGuid;
	}

	virtual void SetMaterialInterfaceLightingGuid(UMaterialInterface& Material, const FGuid& Guid) override
	{
		Material.GetPartial<FMaterialInterfaceBuildData>().LightingGuid = Guid;
	}

	virtual const UClass* GetMaterialEditorOnlyDataClass() override
	{
		return GetMaterialEditorOnlyDataClassImpl();
	}

	virtual UMaterialEditorOnlyData* CastToMaterialEditorOnlyData(UObject* Object) override
	{
		return CastToMaterialEditorOnlyDataImpl(Object);
	}

	virtual void DeclareMaterialConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass) override
	{
		DeclareMaterialConstructClassesImpl(OutConstructClasses, SpecificSubclass);
	}

	virtual void Material_SerializeEditorOnly(UMaterial& Material, FArchive& Ar) override
	{
		Material_SerializeEditorOnlyImpl(Material, Ar);
	}

	virtual void Material_PostLoadEditorOnlyPre(UMaterial& Material) override
	{
		Material_PostLoadEditorOnlyPreImpl(Material);
	}

	virtual void Material_PostLoadEditorOnlyExpressions(UMaterial& Material) override
	{
		Material_PostLoadEditorOnlyExpressionsImpl(Material);
	}

	virtual bool Material_UpdateLightmassTextureTracking(UMaterial& Material) override
	{
		return Material_UpdateLightmassTextureTrackingImpl(Material);
	}

	virtual void Material_AppendReferencedTextureGuids(const UMaterial& Material, TArray<FGuid>& OutGuids) override
	{
		Material_AppendReferencedTextureGuidsImpl(Material, OutGuids);
	}

	virtual bool Material_IterateDependentFunctions(const UMaterial& Material, TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate) override
	{
		return Material_IterateDependentFunctionsImpl(Material, Predicate);
	}

	virtual void Material_AddBuildDataReferencedObjects(UMaterial& Material, FReferenceCollector& Collector) override
	{
		Material_AddBuildDataReferencedObjectsImpl(Material, Collector);
	}

	virtual bool Material_IsFrontMaterialConnected(const UMaterial& Material, bool bCheckRefractionMismatch) override
	{
		return Material_IsFrontMaterialConnectedImpl(Material, bCheckRefractionMismatch);
	}

	virtual bool MaterialInstance_ConsumeLegacySavedCachedDataFlag(UMaterialInstance& Instance) override
	{
		return MaterialInstance_ConsumeLegacySavedCachedDataFlagImpl(Instance);
	}

	virtual void MaterialInstance_SerializeLegacyOverrideFlag(UMaterialInstance& Instance, FArchive& Ar) override
	{
		MaterialInstance_SerializeLegacyOverrideFlagImpl(Instance, Ar);
	}

	virtual void MaterialInstance_ClearFinalStash(UMaterialInstance& Instance) override
	{
		MaterialInstance_ClearFinalStashImpl(Instance);
	}

	virtual const UClass* GetMaterialFunctionEditorOnlyDataClass() override { return UMaterialFunctionEditorOnlyData::StaticClass(); }
	virtual UMaterialFunctionEditorOnlyData* CastToMaterialFunctionEditorOnlyData(UMaterialFunctionInterfaceEditorOnlyData* Object) override { return CastChecked<UMaterialFunctionEditorOnlyData>(Object); }
	virtual void MaterialFunction_PreSaveEditorOnly(UMaterialFunction& Function) override { MaterialFunction_PreSaveEditorOnlyImpl(Function); }
	virtual void MaterialFunction_PostLoadEditorOnly(UMaterialFunction& Function) override { MaterialFunction_PostLoadEditorOnlyImpl(Function); }
	virtual TConstArrayView<TObjectPtr<UMaterialExpression>> MaterialFunction_GetExpressions(const UMaterialFunction& Function) override { return MaterialFunction_GetExpressionsImpl(Function); }
	virtual bool MaterialFunction_IsDependent(UMaterialFunction& Function, UMaterialFunctionInterface* OtherFunction) override { return MaterialFunction_IsDependentImpl(Function, OtherFunction); }
	virtual bool MaterialFunction_IterateDependentFunctions(const UMaterialFunction& Function, TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate) override { return MaterialFunction_IterateDependentFunctionsImpl(Function, Predicate); }
	virtual void MaterialFunctionLayerBlend_PostLoadEditorOnly(UMaterialFunctionMaterialLayerBlend& Blend) override { MaterialFunctionLayerBlend_PostLoadEditorOnlyImpl(Blend); }
#endif
#if WITH_EDITOR
	virtual void FMaterialResource_GatherCustomOutputExpressions(const FMaterialResource& Resource, TArray<UMaterialExpressionCustomOutput*>& OutCustomOutputs) override
	{
		FMaterialResource_GatherCustomOutputExpressionsImpl(Resource, OutCustomOutputs);
	}

	virtual void FMaterialResource_GatherExpressionsForCustomInterpolators(const FMaterialResource& Resource, TArray<UMaterialExpression*>& OutExpressions) override
	{
		FMaterialResource_GatherExpressionsForCustomInterpolatorsImpl(Resource, OutExpressions);
	}

	virtual void MaterialInterface_AnalyzeMaterialCompilationInCallback(UMaterialInterface& Material, TFunctionRef<void(FMaterialCompiler*)> InCompilationCallback, FMaterialAnalysisResult& OutResult) override
	{
		MaterialInterface_AnalyzeMaterialCompilationInCallbackImpl(Material, InCompilationCallback, OutResult);
	}

	virtual void MaterialInterface_AnalyzeMaterialCustomOutput(UMaterialInterface& Material, UMaterialExpressionCustomOutput* InCustomOutput, int32 InOutputIndex, FMaterialAnalysisResult& OutResult) override
	{
		MaterialInterface_AnalyzeMaterialCustomOutputImpl(Material, InCustomOutput, InOutputIndex, OutResult);
	}

	virtual void MaterialInterface_AnalyzeMaterialPropertyEx(UMaterialInterface& Material, EMaterialProperty InProperty, FMaterialAnalysisResult& OutResult) override
	{
		MaterialInterface_AnalyzeMaterialPropertyExImpl(Material, InProperty, OutResult);
	}

	virtual void MaterialExpression_ReorderMaterialAttributeInputs(UMaterialExpression& Expression, const FPackageFileVersion& UEVer, int32 RenderObjVer, int32 UE5MainVer) override { MaterialExpression_ReorderMaterialAttributeInputsImpl(Expression, UEVer, RenderObjVer, UE5MainVer); }

	virtual void AnalyzeMaterialCachedExpressionData(FMaterialCachedExpressionData& CachedData, UMaterial& Material, const FMaterialLayersFunctions* LayersOverrides) override
	{
		AnalyzeMaterialCachedExpressionDataImpl(CachedData, Material, LayersOverrides);
	}

	virtual void ValidateMaterialCachedExpressionData(FMaterialCachedExpressionData& CachedData, const UMaterialInterface& Material) override
	{
		ValidateMaterialCachedExpressionDataImpl(CachedData, Material);
	}

	virtual void MaterialFunction_SerializeEditor(UMaterialFunction& Function, FArchive& Ar) override { MaterialFunction_SerializeEditorImpl(Function, Ar); }
	virtual void MaterialFunction_PostEditChangeProperty(UMaterialFunction& Function, FPropertyChangedEvent& PropertyChangedEvent) override { MaterialFunction_PostEditChangePropertyImpl(Function, PropertyChangedEvent); }
	virtual void MaterialFunction_UpdateDependentFunctionCandidates(UMaterialFunction& Function) override { Function.GetPartial<FMaterialFunctionBuildData>().UpdateDependentFunctionCandidates(); }
	virtual void MaterialFunction_RefreshCallNodesForCook(UMaterialFunction& Function) override { MaterialFunction_RefreshCallNodesForCookImpl(Function); }
	virtual UMaterialInterface* MaterialFunction_GetPreviewMaterial(UMaterialFunction& Function) override { return MaterialFunction_GetPreviewMaterialImpl(Function); }
	virtual void MaterialFunction_UpdateInputOutputTypes(UMaterialFunction& Function) override { MaterialFunction_UpdateInputOutputTypesImpl(Function); }
	virtual void MaterialFunction_UpdateFromFunctionResource(UMaterialFunction& Function) override { MaterialFunction_UpdateFromFunctionResourceImpl(Function); }
	virtual void MaterialFunction_GetInputsAndOutputs(const UMaterialFunction& Function, TArray<FFunctionExpressionInput>& OutInputs, TArray<FFunctionExpressionOutput>& OutOutputs) override { MaterialFunction_GetInputsAndOutputsImpl(Function, OutInputs, OutOutputs); }
	virtual bool MaterialFunction_ValidateFunctionUsage(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output) override { return MaterialFunction_ValidateFunctionUsageImpl(Function, Compiler, Output); }
	virtual int32 MaterialFunction_Compile(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output) override { return MaterialFunction_CompileImpl(Function, Compiler, Output); }
	virtual void MaterialFunction_LinkIntoCaller(UMaterialFunction& Function, const TArray<FFunctionExpressionInput>& CallerInputs) override { MaterialFunction_LinkIntoCallerImpl(Function, CallerInputs); }
	virtual void MaterialFunction_UnlinkFromCaller(UMaterialFunction& Function) override { MaterialFunction_UnlinkFromCallerImpl(Function); }
	virtual bool MaterialFunction_HasFlippedCoordinates(const UMaterialFunction& Function) override { return MaterialFunction_HasFlippedCoordinatesImpl(Function); }

	virtual void BeginCompileMeshMaterialShader(const FMeshMaterialShaderType& ShaderType, EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FVertexFactoryType* VertexFactoryType, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension) override
	{
		BeginCompileMeshMaterialShaderImpl(ShaderType, Priority, ShaderMapJobId, PermutationId, Platform, PermutationFlags, Material, CompilationOutput, MaterialEnvironment, VertexFactoryType, NewJobs, DebugGroupName, DebugDescription, DebugExtension);
	}

	virtual void BeginCompileMeshMaterialShaderPipeline(EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FVertexFactoryType* VertexFactoryType, const FShaderPipelineType* ShaderPipeline, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension) override
	{
		BeginCompileMeshMaterialShaderPipelineImpl(Priority, ShaderMapJobId, PermutationId, Platform, PermutationFlags, Material, CompilationOutput, MaterialEnvironment, VertexFactoryType, ShaderPipeline, NewJobs, DebugGroupName, DebugDescription, DebugExtension);
	}

	virtual FShader* FinishCompileMeshMaterialShader(const FMeshMaterialShaderType& ShaderType, const FMaterialUniformView& Uniforms, uint64 MaterialShaderMapHash, const FShaderCompileJob& CurrentJob, const FShaderPipelineType* ShaderPipelineType, const FString& InDebugDescription) override
	{
		return FinishCompileMeshMaterialShaderImpl(ShaderType, Uniforms, MaterialShaderMapHash, CurrentJob, ShaderPipelineType, InDebugDescription);
	}

	virtual void BeginCompileMaterialShader(const FMaterialShaderType& ShaderType, EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, int32 PermutationId, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension) override
	{
		BeginCompileMaterialShaderImpl(ShaderType, Priority, ShaderMapJobId, PermutationId, Material, CompilationOutput, MaterialEnvironment, Platform, PermutationFlags, NewJobs, DebugGroupName, DebugDescription, DebugExtension);
	}

	virtual void BeginCompileMaterialShaderPipeline(EShaderCompileJobPriority Priority, uint32 ShaderMapJobId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FMaterial* Material, const FMaterialCompilationOutput& CompilationOutput, FSharedShaderCompilerEnvironment* MaterialEnvironment, const FShaderPipelineType* ShaderPipeline, TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs, const FString& DebugGroupName, const TCHAR* DebugDescription, const TCHAR* DebugExtension) override
	{
		BeginCompileMaterialShaderPipelineImpl(Priority, ShaderMapJobId, Platform, PermutationFlags, Material, CompilationOutput, MaterialEnvironment, ShaderPipeline, NewJobs, DebugGroupName, DebugDescription, DebugExtension);
	}

	virtual FShader* FinishCompileMaterialShader(const FMaterialShaderType& ShaderType, const FMaterialUniformView& Uniforms, uint64 MaterialShaderMapHash, const FShaderCompileJob& CurrentJob, const FShaderPipelineType* ShaderPipelineType, const FString& InDebugDescription) override
	{
		return FinishCompileMaterialShaderImpl(ShaderType, Uniforms, MaterialShaderMapHash, CurrentJob, ShaderPipelineType, InDebugDescription);
	}

	virtual void AppendShaderMapIdKeyString(const FMaterialShaderMapId& ShaderMapId, FUtf8StringBuilderBase& KeyString, bool bIncludeSourceAndMaterialState, bool bIncludeKeyStringShaderDependencies) override
	{
		AppendShaderMapIdKeyStringImpl(ShaderMapId, KeyString, bIncludeSourceAndMaterialState, bIncludeKeyStringShaderDependencies);
	}

	virtual bool IsDeserializingMaterialShaderMapOnCompletion() override
	{
		return ::IsDeserializingMaterialShaderMapOnCompletion();
	}

	virtual FRWLock* GetDeserializingMaterialShaderMapsLock() override
	{
#if ALLOW_SHADERMAP_DEBUG_DATA
		return &::GetDeserializingMaterialShaderMapsLock();
#else
		return nullptr;
#endif
	}

	virtual void GetAllOutdatedShaderMapTypes(TArray<const FShaderType*>& OutdatedShaderTypes, TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, TArray<const FVertexFactoryType*>& OutdatedFactoryTypes) override
	{
		GetAllOutdatedShaderMapTypesImpl(OutdatedShaderTypes, OutdatedShaderPipelineTypes, OutdatedFactoryTypes);
	}

	virtual void LoadShaderMapFromDDC(const FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, EShaderPlatform InPlatform, const ITargetPlatform* TargetPlatform, TRefCountPtr<FMaterialShaderMap>& InOutShaderMap, FString& OutDDCKeyDesc) override
	{
		LoadShaderMapFromDDCImpl(Material, ShaderMapId, InPlatform, TargetPlatform, InOutShaderMap, OutDDCKeyDesc);
	}

	virtual TSharedRef<FMaterialShaderMapAsyncLoadContext> BeginLoadShaderMapFromDDC(const FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, EShaderPlatform InPlatform, const ITargetPlatform* TargetPlatform, TRefCountPtr<FMaterialShaderMap>& InShaderMap, FString& OutDDCKeyDesc) override
	{
		return BeginLoadShaderMapFromDDCImpl(Material, ShaderMapId, InPlatform, TargetPlatform, InShaderMap, OutDDCKeyDesc);
	}

	virtual void SaveShaderMapToDDC(FMaterialShaderMap& ShaderMap, const FConservativeShaderParameters& ShaderParameters) override
	{
		SaveShaderMapToDDCImpl(ShaderMap, ShaderParameters);
	}

	virtual FMaterialShaderMap* FindCompilingShaderMap(uint32 CompilingId) override
	{
		return FindCompilingShaderMapImpl(CompilingId);
	}

	virtual uint32 AcquireShaderMapCompilingId(FMaterialShaderMap& ShaderMap, const TRefCountPtr<FSharedShaderCompilerEnvironment>& InMaterialEnvironment) override
	{
		return AcquireShaderMapCompilingIdImpl(ShaderMap, InMaterialEnvironment);
	}

	virtual void ReleaseShaderMapCompilingId(FMaterialShaderMap& ShaderMap) override
	{
		ReleaseShaderMapCompilingIdImpl(ShaderMap);
	}

	virtual void AddShaderMapCompilingDependency(FMaterialShaderMap& ShaderMap, FMaterial* Material) override
	{
		AddShaderMapCompilingDependencyImpl(ShaderMap, Material);
	}

	virtual void RemoveShaderMapCompilingDependency(FMaterialShaderMap& ShaderMap, FMaterial* Material) override
	{
		RemoveShaderMapCompilingDependencyImpl(ShaderMap, Material);
	}

	virtual void CheckReleaseShaderMapCompilingId(FMaterialShaderMap& ShaderMap) override
	{
		CheckReleaseShaderMapCompilingIdImpl(ShaderMap);
	}

	virtual int32 SubmitShaderMapCompileJobs(const FMaterialShaderMap& ShaderMap, uint32 CompilingShaderMapId, const FMaterial* Material, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, EShaderCompileJobPriority InPriority) override
	{
		return SubmitShaderMapCompileJobsImpl(ShaderMap, CompilingShaderMapId, Material, MaterialEnvironment, InPriority);
	}

	virtual void CompileShaderMap(FMaterialShaderMap& ShaderMap, FMaterial* Material, const FMaterialShaderMapId& InShaderMapId, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, const FMaterialCompilationOutput& InMaterialCompilationOutput, EShaderPlatform InPlatform, EMaterialShaderPrecompileMode PrecompileMode) override
	{
		CompileShaderMapImpl(ShaderMap, Material, InShaderMapId, MaterialEnvironment, InMaterialCompilationOutput, InPlatform, PrecompileMode);
	}

	virtual FShader* ProcessShaderMapCompilationResultsForSingleJob(FMaterialShaderMap& ShaderMap, FShaderCompileJob* SingleJob, const FShaderPipelineType* ShaderPipeline, uint64 MaterialShaderMapHash) override
	{
		return ProcessShaderMapCompilationResultsForSingleJobImpl(ShaderMap, SingleJob, ShaderPipeline, MaterialShaderMapHash);
	}

	virtual void AppendShaderMapCompileStateDebugInfo(const FMaterialShaderMap& ShaderMap, FStringBuilderBase& OutDebugInfo) override
	{
		AppendShaderMapCompileStateDebugInfoImpl(ShaderMap, OutDebugInfo);
	}

	virtual void ProcessShaderMapCompilationResults(FMaterialShaderMap& ShaderMap, const TArray<TRefCountPtr<FShaderCommonCompileJob>>& InCompilationResults, int32& InOutJobIndex, float& TimeBudget) override
	{
		ProcessShaderMapCompilationResultsImpl(ShaderMap, InCompilationResults, InOutJobIndex, TimeBudget);
	}

	virtual void FMaterial_AddShaderMapIDsWithUnfinishedCompilation(FMaterial& Material, TArray<int32>& ShaderMapIds) override
	{
		FMaterial_AddShaderMapIDsWithUnfinishedCompilationImpl(Material, ShaderMapIds);
	}

	virtual bool FMaterial_IsCompilationFinished(const FMaterial& Material) override
	{
		return FMaterial_IsCompilationFinishedImpl(Material);
	}

	virtual void FMaterial_CancelSupersededPendingCache(FMaterial& Material) override
	{
		FMaterial_CancelSupersededPendingCacheImpl(Material);
	}

	virtual void FMaterial_CancelCompilation(FMaterial& Material) override
	{
		FMaterial_CancelCompilationImpl(Material);
	}

	virtual void FMaterial_FinishCompilation(FMaterial& Material) override
	{
		FMaterial_FinishCompilationImpl(Material);
	}

	virtual void FMaterial_FinishCompilationBatch(const TCHAR* MaterialName, const TArray<FMaterial*>& MaterialsToCompile) override
	{
		FMaterial_FinishCompilationBatchImpl(MaterialName, MaterialsToCompile);
	}

	virtual void FMaterial_SetCompilingShaderMap(FMaterial& Material, FMaterialShaderMap* InMaterialShaderMap) override
	{
		FMaterial_SetCompilingShaderMapImpl(Material, InMaterialShaderMap);
	}

	virtual bool FMaterial_ReleaseGameThreadCompilingShaderMap(FMaterial& Material) override
	{
		return FMaterial_ReleaseGameThreadCompilingShaderMapImpl(Material);
	}

	virtual bool FMaterial_TryMakeCookedShaderMapCompilable(FMaterial& Material, FString& OutFailureReason) override
	{
		return FMaterial_TryMakeCookedShaderMapCompilableImpl(Material, OutFailureReason);
	}

	virtual void FMaterial_SetupMaterialEnvironment(const FMaterial& Material, TConstArrayView<FShaderParametersMetadata*> InUniformBufferStructs, const FMaterialUniformView& InUniforms, FShaderCompilerEnvironment& OutEnvironment) override
	{
		FMaterial_SetupMaterialEnvironmentImpl(Material, InUniformBufferStructs, InUniforms, OutEnvironment);
	}

	virtual FString FMaterial_GetUniqueAssetName(const FMaterial& Material, const FMaterialShaderMapId& ShaderMapId) override
	{
		return FMaterial_GetUniqueAssetNameImpl(Material, ShaderMapId);
	}

	virtual void FMaterial_BeginCacheShaders(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback) override
	{
		FMaterial_BeginCacheShadersImpl(Material, ShaderMapId, PrecompileMode, TargetPlatform, MoveTemp(CompletionCallback));
	}

	virtual bool FMaterial_ValidateCacheAttempt(const FMaterial& Material) override
	{
		return FMaterial_ValidateCacheAttemptImpl(Material);
	}

	virtual bool FMaterial_FinishCacheShaders(const FMaterial& Material) override
	{
		return FMaterial_FinishCacheShadersImpl(Material);
	}

	virtual void FMaterial_CacheGivenTypes(FMaterial& Material, const TArray<const FVertexFactoryType*>& VFTypes, const TArray<const FShaderPipelineType*>& PipelineTypes, const TArray<const FShaderType*>& ShaderTypes) override
	{
		FMaterial_CacheGivenTypesImpl(Material, VFTypes, PipelineTypes, ShaderTypes);
	}

	virtual bool FMaterial_Translate(FMaterial& Material, const FMaterialShaderMapId& InShaderMapId, const FStaticParameterSet& InStaticParameters, const ITargetPlatform* InTargetPlatform, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment) override
	{
		return FMaterial_TranslateImpl(Material, InShaderMapId, InStaticParameters, InTargetPlatform, OutCompilationOutput, OutMaterialEnvironment);
	}

	virtual bool FMaterial_BeginCompileShaderMap(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, const FStaticParameterSet& StaticParameterSet, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform) override
	{
		return FMaterial_BeginCompileShaderMapImpl(Material, ShaderMapId, StaticParameterSet, PrecompileMode, TargetPlatform);
	}

	virtual void FMaterial_SubmitCompileJobs_GameThread(FMaterial& Material, EShaderCompileJobPriority Priority) override
	{
		FMaterial_SubmitCompileJobs_GameThreadImpl(Material, Priority);
	}

	virtual void FMaterial_SubmitCompileJobs_RenderThread(const FMaterial& Material, EShaderCompileJobPriority Priority) override
	{
		FMaterial_SubmitCompileJobs_RenderThreadImpl(Material, Priority);
	}

	virtual uint64 FMaterial_GetReferencedTexturesHash(const FMaterial& Material) override
	{
		return FMaterial_GetReferencedTexturesHashImpl(Material);
	}

	virtual uint64 FMaterial_GetExpressionIncludesHash(const FMaterial& Material) override
	{
		return FMaterial_GetExpressionIncludesHashImpl(Material);
	}

	virtual bool FMaterial_GetMaterialExpressionSource(FMaterial& Material, FString& OutSource) override
	{
		return FMaterial_GetMaterialExpressionSourceImpl(Material, OutSource);
	}

	virtual void FMaterial_GetPreshaderStats(const FMaterial& Material, FPreshaderStats& OutStats) override
	{
		FMaterial_GetPreshaderStatsImpl(Material, OutStats);
	}

	virtual void FMaterial_UpdateEditorLoadedMaterialResources(EShaderPlatform InShaderPlatform) override
	{
		FMaterial_UpdateEditorLoadedMaterialResourcesImpl(InShaderPlatform);
	}

	virtual void FMaterial_PrepareDestroy_GameThread(FMaterial& Material) override
	{
		FMaterial_PrepareDestroy_GameThreadImpl(Material);
	}

	virtual void FMaterial_AppendCompileStateDebugInfo(const FMaterial& Material, FStringBuilderBase& OutDebugInfo) override
	{
		FMaterial_AppendCompileStateDebugInfoImpl(Material, OutDebugInfo);
	}

	virtual void FMaterial_SubmitOnDemandCompileJobs(const FMaterial& Material, TArray<TRefCountPtr<FShaderCommonCompileJob>>& CompileJobs, const FMaterialShaderMap& ShaderMap) override
	{
		FMaterial_SubmitOnDemandCompileJobsImpl(Material, CompileJobs, ShaderMap);
	}

	virtual EMaterialTranslateValidationFlags FMaterialResource_GetMaterialTranslateValidationFlags(const FMaterialResource& Resource) override
	{
		return FMaterialResource_GetMaterialTranslateValidationFlagsImpl(Resource);
	}

	virtual bool FMaterialResource_CheckInValidStateForCompilation(const FMaterialResource& Resource, FMaterialCompiler* Compiler) override
	{
		return FMaterialResource_CheckInValidStateForCompilationImpl(Resource, Compiler);
	}

	virtual int32 FMaterialResource_CompilePropertyAndSetMaterialProperty(const FMaterialResource& Resource, EMaterialProperty Property, FMaterialCompiler* Compiler, EShaderFrequency OverrideShaderFrequency, bool bUsePreviousFrameTime) override
	{
		return FMaterialResource_CompilePropertyAndSetMaterialPropertyImpl(Resource, Property, Compiler, OverrideShaderFrequency, bUsePreviousFrameTime);
	}

	virtual int32 FMaterialResource_CompileCustomAttribute(const FMaterialResource& Resource, const FGuid& AttributeID, FMaterialCompiler* Compiler) override
	{
		return FMaterialResource_CompileCustomAttributeImpl(Resource, AttributeID, Compiler);
	}

	virtual void FMaterialResource_RemoveForcedDynamicStaticSwitches(const FMaterialResource& Resource, FStaticParameterSet& CompositedStaticParameters, EShaderPlatform Platform) override
	{
		FMaterialResource_RemoveForcedDynamicStaticSwitchesImpl(Resource, CompositedStaticParameters, Platform);
	}

	virtual void AsyncCache_FinishPendingFor(const UMaterialInterface& Interface) override
	{
		FMaterialAsyncCacheTracker::Get().FinishPendingFor(Interface);
	}

	virtual bool AsyncCache_HasPendingShaderMaps(const UMaterialInterface& Interface) override
	{
		const FMaterialAsyncCacheTracker& Tracker = FMaterialAsyncCacheTracker::Get();
		// The per-material queries only work on the game thread. Elsewhere, conservatively report pending while anything is.
		return IsInGameThread()
			? (Tracker.HasPendingDependency(Interface) || Tracker.IsDerivedDataDeferred(Interface))
			: Tracker.GetNumPending() > 0;
	}

	virtual bool AsyncCache_HasPendingDependency(const UMaterialInterface& Interface) override
	{
		return FMaterialAsyncCacheTracker::Get().HasPendingDependency(Interface);
	}

	virtual bool AsyncCache_IsPending(const FMaterial& Material) override
	{
		return FMaterialAsyncCacheTracker::Get().IsPending(Material);
	}

	virtual bool AsyncCache_DeferShaderMapDerivedData(UMaterialInterface& Interface, bool* bOutKeepCurrent) override
	{
		FMaterialAsyncCacheTracker& Tracker = FMaterialAsyncCacheTracker::Get();
		if (Tracker.DeferShaderMapDerivedData(Interface))
		{
			if (bOutKeepCurrent)
			{
				*bOutKeepCurrent = false;
			}
			return true;
		}
		if (bOutKeepCurrent)
		{
			*bOutKeepCurrent = Tracker.HasPendingDependency(Interface);
		}
		return false;
	}

	virtual void AsyncCache_CancelForEdit(const UObject& Object) override
	{
		FMaterialAsyncCacheTracker::Get().CancelForEdit(Object);
	}

	virtual bool AsyncCache_PrepareForResourceCache(UMaterialInterface& Interface, bool bCanRegenerateBaseId) override
	{
		return FMaterialAsyncCacheTracker::Get().PrepareForResourceCache(Interface, bCanRegenerateBaseId);
	}

	virtual void AsyncCache_NotifyResourcesCached(const UMaterialInterface& Interface) override
	{
		FMaterialAsyncCacheTracker::Get().NotifyResourcesCached(Interface);
	}

	virtual bool AsyncCache_EnterAllowPendingScope() override
	{
		return FMaterialAsyncCacheTracker::Get().EnterAllowPendingScope();
	}

	virtual void AsyncCache_LeaveAllowPendingScope(bool bActive) override
	{
		FMaterialAsyncCacheTracker::Get().LeaveAllowPendingScope(bActive);
	}

	virtual bool AsyncCache_EnterResourceCacheScope(const UMaterialInterface& Owner) override
	{
		return FMaterialAsyncCacheTracker::Get().EnterResourceCacheScope(Owner);
	}

	virtual void AsyncCache_LeaveResourceCacheScope(const UMaterialInterface& Owner, bool bAddedOwner) override
	{
		FMaterialAsyncCacheTracker::Get().LeaveResourceCacheScope(Owner, bAddedOwner);
	}

	virtual void RecordMaterialDependenciesForCook(UE::Cook::FCookEventContext& CookContext, TConstArrayView<FMaterialResourceForCooking> Resources) override
	{
		UE::MaterialInterface::Private::RecordMaterialDependenciesForCook(CookContext, Resources);
	}

	virtual void HashMaterialStaticClassDependenciesForCook(FAppendToClassSchemaContext& Context) override
	{
		UE::MaterialInterface::Private::HashMaterialStaticClassDependenciesForCook(Context);
	}

	virtual int32 MaterialInterface_CompileProperty(UMaterialInterface& Material, FMaterialCompiler* Compiler, EMaterialProperty Property, uint32 ForceCastFlags) override
	{
		return MaterialInterface_CompilePropertyImpl(Material, Compiler, Property, ForceCastFlags);
	}

	virtual void MaterialInterface_AnalyzeMaterialTranslationOutput(UMaterialInterface& Material, FMaterialResource* MaterialResource, EShaderPlatform ShaderPlatform, bool ValidationMode, FMaterialAnalysisResult& OutResult) override
	{
		MaterialInterface_AnalyzeMaterialTranslationOutputImpl(Material, MaterialResource, ShaderPlatform, ValidationMode, OutResult);
	}

	virtual bool MaterialInterface_IsTextureReferencedByProperty(UMaterialInterface& Material, EMaterialProperty InProperty, const UTexture* InTexture) override
	{
		return MaterialInterface_IsTextureReferencedByPropertyImpl(Material, InProperty, InTexture);
	}

	virtual void MaterialFunctionInterface_ForceRecompileForRendering(UMaterialFunctionInterface& Function, FMaterialUpdateContext& UpdateContext, UMaterial* InPreviewMaterial) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(UMaterialFunctionInterface::ForceRecompileForRendering);

		//@todo - recreate guid only when needed, not when a comment changes
		Function.StateId = CookDeterminism::NewGuid(Function.GetPathName(), CookDeterminism::ESeed::Compile);

		// Go through all materials in memory and recompile them if they use this function
		for (TObjectIterator<UMaterialInterface> It(/*AdditionalExclusionFlags = */RF_ClassDefaultObject, /*InInternalExclusionFlags = */EInternalObjectFlags::Garbage); It; ++It)
		{
			UMaterialInterface* CurrentMaterialInterface = *It;
			if (CurrentMaterialInterface == InPreviewMaterial)
			{
				continue;
			}

			bool bRecompile = false;

			// Preview materials often use expressions for rendering that are not in their Expressions array,
			// And therefore their MaterialFunctionInfos are not up to date.
			// However we don't want to trigger this if the Material is a preview material itself. This can now be the case with thumbnail preview materials for material functions.
			if (InPreviewMaterial && !InPreviewMaterial->bIsPreviewMaterial)
			{
				UMaterial* CurrentMaterial = Cast<UMaterial>(CurrentMaterialInterface);
				if (CurrentMaterial && CurrentMaterial->bIsPreviewMaterial)
				{
					bRecompile = true;
				}
			}

			if (!bRecompile)
			{
				UMaterialFunctionInterface* Self = &Function;
				CurrentMaterialInterface->IterateDependentFunctions(
					[Self, &bRecompile](UMaterialFunctionInterface* InFunction)
					{
						if (InFunction == Self)
						{
							bRecompile = true;
							return false;
						}
						return true;
					});
			}

			if (bRecompile)
			{
				// Propagate the change to this material
				UpdateContext.AddMaterialInterface(CurrentMaterialInterface);
				CurrentMaterialInterface->ForceRecompileForRendering(EMaterialShaderPrecompileMode::None);
			}
		}
	}

	virtual void Material_SerializeEditor(UMaterial& Material, FArchive& Ar) override
	{
		Material_SerializeEditorImpl(Material, Ar);
	}

	virtual void Material_PostLoadEditorPrePropagate(UMaterial& Material) override
	{
		Material_PostLoadEditorPrePropagateImpl(Material);
	}

	virtual void Material_PostLoadEditorPostPropagate(UMaterial& Material) override
	{
		Material_PostLoadEditorPostPropagateImpl(Material);
	}

	virtual void Material_PostLoadEditorPostCollections(UMaterial& Material) override
	{
		Material_PostLoadEditorPostCollectionsImpl(Material);
	}

	virtual void Material_UpdateCachedExpressionData(UMaterial& Material) override
	{
		Material_UpdateCachedExpressionDataImpl(Material);
	}

	virtual bool Material_CanEditChange(const UMaterial& Material, const FProperty* InProperty) override
	{
		return Material_CanEditChangeImpl(Material, InProperty);
	}

	virtual void Material_PostEditChangeProperty(UMaterial& Material, FPropertyChangedEvent& PropertyChangedEvent) override
	{
		Material_PostEditChangePropertyImpl(Material, PropertyChangedEvent);
	}

	virtual bool Material_GetGroupSortPriority(const UMaterial& Material, const FString& InGroupName, int32& OutSortPriority) override
	{
		return Material_GetGroupSortPriorityImpl(Material, InGroupName, OutSortPriority);
	}

	virtual bool Material_GetTexturesInPropertyChain(UMaterial& Material, EMaterialProperty InProperty, TArray<UTexture*>& OutTextures, TArray<FName>* OutTextureParamNames, FStaticParameterSet* InStaticParameterSet, ERHIFeatureLevel::Type InFeatureLevel, EMaterialQualityLevel::Type InQuality) override
	{
		return Material_GetTexturesInPropertyChainImpl(Material, InProperty, OutTextures, OutTextureParamNames, InStaticParameterSet, InFeatureLevel, InQuality);
	}

	virtual int32 Material_CompilePropertyEx(UMaterial& Material, FMaterialCompiler* Compiler, const FGuid& AttributeID) override
	{
		return Material_CompilePropertyExImpl(Material, Compiler, AttributeID);
	}

	virtual bool Material_ShouldForcePlanePreview(UMaterial& Material) override
	{
		return Material_ShouldForcePlanePreviewImpl(Material);
	}

	virtual bool Material_SetMaterialUsageEditor(UMaterial& Material, int32 Usage) override
	{
		return Material_SetMaterialUsageEditorImpl(Material, Usage);
	}

	virtual uint64 Material_GetForceRecompileTextureIdsHash(const UMaterial& Material) override
	{
		return Material_GetForceRecompileTextureIdsHashImpl(Material);
	}

	virtual void Material_AllMaterialsCacheResourceShadersForRendering(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders) override
	{
		Material_AllMaterialsCacheResourceShadersForRenderingImpl(bUpdateProgressDialog, bCacheAllRemainingShaders);
	}

	virtual void Material_PreSaveEditor(UMaterial& Material, FObjectPreSaveContext ObjectSaveContext) override
	{
		Material_PreSaveEditorImpl(Material, ObjectSaveContext);
	}

	virtual void Material_RebuildShadingModelField(UMaterial& Material) override
	{
		Material_RebuildShadingModelFieldImpl(Material);
	}

	virtual bool MaterialInstance_UpdateParameters(UMaterialInstance& Instance) override
	{
		return MaterialInstance_UpdateParametersImpl(Instance);
	}

	virtual void MaterialInstance_SerializeEditor(UMaterialInstance& Instance, FArchive& Ar) override
	{
		MaterialInstance_SerializeEditorImpl(Instance, Ar);
	}

	virtual void MaterialInstance_SerializeLegacyStaticParameters(UMaterialInstance& Instance, FArchive& Ar) override
	{
		MaterialInstance_SerializeLegacyStaticParametersImpl(Instance, Ar);
	}

	virtual bool MaterialInstance_HasStashedStaticPermutationOverrides(const UMaterialInstance& Instance) override
	{
		return MaterialInstance_HasStashedStaticPermutationOverridesImpl(Instance);
	}

	virtual bool MaterialInstance_EnforceFinal(UMaterialInstance& Instance) override
	{
		return MaterialInstance_EnforceFinalImpl(Instance);
	}

	virtual bool MaterialInstance_CanEditChange(const UMaterialInstance& Instance, const FProperty* InProperty) override
	{
		return MaterialInstance_CanEditChangeImpl(Instance, InProperty);
	}

	virtual EDataValidationResult MaterialInstance_IsDataValid(const UMaterialInstance& Instance, FDataValidationContext& Context) override
	{
		return MaterialInstance_IsDataValidImpl(Instance, Context);
	}

	virtual void MaterialInstance_ValidateStaticPermutationAllowed(UMaterialInstance& Instance) override
	{
		MaterialInstance_ValidateStaticPermutationAllowedImpl(Instance);
	}

	virtual void MaterialInstance_UpdateStaticPermutation(UMaterialInstance& Instance, const FStaticParameterSet& NewParameters, FMaterialInstanceBasePropertyOverrides& NewBasePropertyOverrides, bool bForceStaticPermutationUpdate, FMaterialUpdateContext* MaterialUpdateContext) override
	{
		MaterialInstance_UpdateStaticPermutationImpl(Instance, NewParameters, NewBasePropertyOverrides, bForceStaticPermutationUpdate, MaterialUpdateContext);
	}

	virtual void MaterialInstance_PostEditChangeProperty(UMaterialInstance& Instance, FPropertyChangedEvent& PropertyChangedEvent) override
	{
		MaterialInstance_PostEditChangePropertyImpl(Instance, PropertyChangedEvent);
	}

	virtual void MaterialInstance_PreEditUndo(UMaterialInstance& Instance) override
	{
		MaterialInstance_PreEditUndoImpl(Instance);
	}

	virtual void MaterialInstance_PostEditUndo(UMaterialInstance& Instance) override
	{
		MaterialInstance_PostEditUndoImpl(Instance);
	}

	virtual void MaterialInstance_PostTransacted(UMaterialInstance& Instance, const FTransactionObjectEvent& TransactionEvent) override
	{
		MaterialInstance_PostTransactedImpl(Instance, TransactionEvent);
	}

	virtual bool MaterialInstance_UpdateLightmassTextureTracking(UMaterialInstance& Instance) override
	{
		return MaterialInstance_UpdateLightmassTextureTrackingImpl(Instance);
	}

	virtual void MaterialInstance_AppendReferencedTextureGuids(const UMaterialInstance& Instance, TArray<FGuid>& OutGuids) override
	{
		MaterialInstance_AppendReferencedTextureGuidsImpl(Instance, OutGuids);
	}

	virtual void MaterialInstance_AllMaterialsCacheResourceShadersForRendering(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders) override
	{
		MaterialInstance_AllMaterialsCacheResourceShadersForRenderingImpl(bUpdateProgressDialog, bCacheAllRemainingShaders);
	}

	virtual bool MaterialInstance_SetParentInternalEditor(UMaterialInstance& Instance, UMaterialInterface* NewParent, bool RecacheShaders) override
	{
		return MaterialInstance_SetParentInternalEditorImpl(Instance, NewParent, RecacheShaders);
	}

	virtual void MaterialInstance_PreSaveEditor(UMaterialInstance& Instance, FObjectPreSaveContext ObjectSaveContext) override
	{
		MaterialInstance_PreSaveEditorImpl(Instance, ObjectSaveContext);
	}

	virtual void MaterialInstance_ForceRecompileForRendering(UMaterialInstance& Instance, EMaterialShaderPrecompileMode CompileMode) override
	{
		MaterialInstance_ForceRecompileForRenderingImpl(Instance, CompileMode);
	}

	virtual void MaterialInstance_SetMaterialUsageEditor(UMaterialInstance& UsageTarget, int32 Usage) override
	{
		MaterialInstance_SetMaterialUsageEditorImpl(UsageTarget, Usage);
	}

	virtual void RegenerateMICParameterStateId(UMaterialInstanceConstant& MIC) override
	{
		MIC.GetPartial<FMaterialInstanceConstantBuildData>().ParameterStateId = FGuid::NewGuid();
	}

	virtual uint32 GetMICParameterStateIdCRC(const UMaterialInstanceConstant& MIC, uint32 CurrentCRC) override
	{
		return FCrc::TypeCrc32(MIC.GetPartial<FMaterialInstanceConstantBuildData>().ParameterStateId, CurrentCRC);
	}

	virtual int32 MaterialCompiler_Error(FMaterialCompiler& Compiler, const TCHAR* Message) override { return MaterialCompiler_ErrorImpl(Compiler, Message); }
	virtual FSubstrateOperator* MaterialExpression_SubstrateTopologyFromCompiler(UMaterialExpression& Expression, FMaterialCompiler& Compiler, UMaterialExpression* Parent, int32 OutputIndex) override { return MaterialExpression_SubstrateTopologyFromCompilerImpl(Expression, Compiler, Parent, OutputIndex); }
	virtual void MaterialExpression_BuildUnsupported(UMaterialExpression& Expression, FMaterialEmitter& Emitter) override { MaterialExpression_BuildUnsupportedImpl(Expression, Emitter); }
	virtual int32 ExpressionInput_Compile(FExpressionInput& Input, FMaterialCompiler& Compiler) override { return ExpressionInput_CompileImpl(Input, Compiler); }
	virtual int32 MaterialInput_CompileWithDefault(FMaterialAttributesInput& Input, FMaterialCompiler& Compiler, const FGuid& AttributeID) override { return MaterialInput_CompileWithDefaultImpl(Input, Compiler, AttributeID); }
	virtual bool IsExpressionClassPermitted(const UClass& Class) override { return IsExpressionClassPermittedImpl(Class); }
	virtual bool MaterialExpression_TraceReroute(const UMaterialExpression& Expression, FExpressionInput& OutInput) override { return MaterialExpression_TraceRerouteImpl(Expression, OutInput); }
	virtual void MaterialExpression_PostEditChangeProperty(UMaterialExpression& Expression, FPropertyChangedEvent& PropertyChangedEvent) override { MaterialExpression_PostEditChangePropertyImpl(Expression, PropertyChangedEvent); }
	virtual bool MaterialExpression_GetGraphNodeTitle(const UMaterialExpression& Expression, FString& OutTitle) override { return MaterialExpression_GetGraphNodeTitleImpl(Expression, OutTitle); }
#endif
} GEngineMaterialBuildHost;

} // namespace UE::Materials::Private
