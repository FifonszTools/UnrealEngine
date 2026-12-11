// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "Misc/Guid.h"
#include "Misc/StringBuilder.h"
#include "RHIDefinitions.h"
#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"
#include "Templates/Function.h"
#include "Templates/RefCounting.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"

#define UE_API RENDERASSETS_API

struct FMaterialShaderMapAsyncLoadContext;

class FArchive;
class FDataValidationContext;
class FMaterial;
class FMaterialCompilationOutput;
class FMaterialCompiler;
class FMaterialEmitter;
class FMaterialResource;
class FMaterialShaderMap;
class FMaterialShaderMapId;
class FMaterialShaderType;
class FMaterialUniformView;
class FMaterialUpdateContext;
class FMeshMaterialShaderType;
class FObjectPreSaveContext;
class FProperty;
class FReferenceCollector;
class FShader;
class FShaderCommonCompileJob;
class FShaderCompileJob;
class FShaderParametersMetadata;
class FShaderPipelineType;
class FShaderType;
class FTransactionObjectEvent;
class FVertexFactoryType;
class ITargetPlatform;
class UClass;
class UMaterial;
class UMaterialEditorOnlyData;
class UMaterialExpression;
class UMaterialExpressionCustomOutput;
class UMaterialFunction;
class UMaterialFunctionEditorOnlyData;
class UMaterialFunctionInterface;
class UMaterialFunctionInterfaceEditorOnlyData;
class UMaterialFunctionMaterialLayerBlend;
class UMaterialInstance;
class UMaterialInstanceConstant;
class UMaterialInterface;
class UObject;
class UTexture;

enum class EDataValidationResult : uint8;
enum class EMaterialShaderPrecompileMode;
enum class EMaterialTranslateValidationFlags : uint32;
enum class EShaderCompileJobPriority : uint8;
enum class EShaderPermutationFlags : uint32;
enum EMaterialProperty : int;
namespace EMaterialQualityLevel { enum Type : uint8; }

struct FAppendToClassSchemaContext;
struct FConservativeShaderParameters;
struct FExpressionInput;
struct FFunctionExpressionInput;
struct FFunctionExpressionOutput;
struct FMaterialAnalysisResult;
struct FMaterialAttributesInput;
struct FMaterialCachedExpressionData;
struct FMaterialInstanceBasePropertyOverrides;
struct FMaterialLayersFunctions;
struct FMaterialParameterInfo;
struct FMaterialResourceForCooking;
struct FMaterialShaderParameters;
struct FPackageFileVersion;
struct FPreshaderStats;
struct FPropertyChangedEvent;
struct FShaderCompilerEnvironment;
struct FSharedShaderCompilerEnvironment;
struct FStaticParameterSet;
struct FSubstrateOperator;

namespace UE::Cook { class FCookEventContext; }

namespace UE::Materials
{

/**
 * Non-runtime material shader build / DDC / editor-data host interface.
 * Registered by Engine (and later MaterialBuild/RenderCooker) when shader compilation is available.
 * When no build host is installed, IsMaterialMapDDCEnabled() returns false (never attempts compilation on PostLoad).
 */
class IMaterialBuildHost
{
public:
	virtual bool IsMaterialMapDDCEnabled() = 0;
	virtual bool IsShaderCompilationSkipped() = 0;
	virtual bool AreShaderErrorsFatal() = 0;
	virtual void FinishAllShaderCompilation() = 0;

	virtual uint64 GetExternalCodeReferencesHash(const FMaterialCachedExpressionData& CachedData) = 0;

#if WITH_EDITORONLY_DATA
	// UMaterialInterface / UMaterial / UMaterialInstance editor-only data helpers
	virtual int32 GetMaterialInterfaceTextureStreamingDataVersion(const UMaterialInterface& Material) = 0;
	virtual bool IsMaterialInterfaceTextureStreamingDataSorted(const UMaterialInterface& Material) = 0;
	virtual void SetMaterialInterfaceTextureStreamingDataSorted(UMaterialInterface& Material, bool bSorted) = 0;
	virtual void ResetMaterialInterfaceTextureStreamingDataBuildState(UMaterialInterface& Material, int32 Version) = 0;
	virtual bool GetMaterialInterfaceAssetImportDataJson(const UMaterialInterface& Material, FString& OutJson) = 0;
	virtual FGuid GetMaterialInterfaceLightingGuid(const UMaterialInterface& Material) = 0;
	virtual void SetMaterialInterfaceLightingGuid(UMaterialInterface& Material, const FGuid& Guid) = 0;

	virtual const UClass* GetMaterialEditorOnlyDataClass() = 0;
	virtual UMaterialEditorOnlyData* CastToMaterialEditorOnlyData(UObject* Object) = 0;
	virtual void DeclareMaterialConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass) = 0;

	virtual void Material_SerializeEditorOnly(UMaterial& Material, FArchive& Ar) = 0;
	virtual void Material_PostLoadEditorOnlyPre(UMaterial& Material) = 0;
	virtual void Material_PostLoadEditorOnlyExpressions(UMaterial& Material) = 0;
	virtual bool Material_UpdateLightmassTextureTracking(UMaterial& Material) = 0;
	virtual void Material_AppendReferencedTextureGuids(const UMaterial& Material, TArray<FGuid>& OutGuids) = 0;
	virtual bool Material_IterateDependentFunctions(const UMaterial& Material, TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate) = 0;
	virtual void Material_AddBuildDataReferencedObjects(UMaterial& Material, FReferenceCollector& Collector) = 0;
	virtual bool Material_IsFrontMaterialConnected(const UMaterial& Material, bool bCheckRefractionMismatch) = 0;

	virtual bool MaterialInstance_ConsumeLegacySavedCachedDataFlag(UMaterialInstance& Instance) = 0;
	virtual void MaterialInstance_SerializeLegacyOverrideFlag(UMaterialInstance& Instance, FArchive& Ar) = 0;
	virtual void MaterialInstance_ClearFinalStash(UMaterialInstance& Instance) = 0;

	// UMaterialFunction editor-only data; its expressions are Engine types.
	virtual const UClass* GetMaterialFunctionEditorOnlyDataClass() = 0;
	virtual UMaterialFunctionEditorOnlyData* CastToMaterialFunctionEditorOnlyData(UMaterialFunctionInterfaceEditorOnlyData* Object) = 0;
	virtual void MaterialFunction_PreSaveEditorOnly(UMaterialFunction& Function) = 0;
	virtual void MaterialFunction_PostLoadEditorOnly(UMaterialFunction& Function) = 0;
	virtual TConstArrayView<TObjectPtr<UMaterialExpression>> MaterialFunction_GetExpressions(const UMaterialFunction& Function) = 0;
	virtual bool MaterialFunction_IsDependent(UMaterialFunction& Function, UMaterialFunctionInterface* OtherFunction) = 0;
	virtual bool MaterialFunction_IterateDependentFunctions(const UMaterialFunction& Function, TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate) = 0;
	virtual void MaterialFunctionLayerBlend_PostLoadEditorOnly(UMaterialFunctionMaterialLayerBlend& Blend) = 0;
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
	virtual void FMaterialResource_GatherCustomOutputExpressions(const FMaterialResource& Resource, TArray<UMaterialExpressionCustomOutput*>& OutCustomOutputs) = 0;
	virtual void FMaterialResource_GatherExpressionsForCustomInterpolators(const FMaterialResource& Resource, TArray<UMaterialExpression*>& OutExpressions) = 0;

	virtual void MaterialInterface_AnalyzeMaterialCompilationInCallback(UMaterialInterface& Material, TFunctionRef<void(FMaterialCompiler*)> InCompilationCallback, FMaterialAnalysisResult& OutResult) = 0;
	virtual void MaterialInterface_AnalyzeMaterialCustomOutput(UMaterialInterface& Material, UMaterialExpressionCustomOutput* InCustomOutput, int32 InOutputIndex, FMaterialAnalysisResult& OutResult) = 0;
	virtual void MaterialInterface_AnalyzeMaterialPropertyEx(UMaterialInterface& Material, EMaterialProperty InProperty, FMaterialAnalysisResult& OutResult) = 0;

	/**
	 * Fixes up the connections of Expression's inputs to Break Material Attributes expressions in data saved before the
	 * attribute order changed.
	 */
	virtual void MaterialExpression_ReorderMaterialAttributeInputs(UMaterialExpression& Expression, const FPackageFileVersion& UEVer, int32 RenderObjVer, int32 UE5MainVer) = 0;

	// Cached expression data analysis
	virtual void AnalyzeMaterialCachedExpressionData(FMaterialCachedExpressionData& CachedData, UMaterial& Material, const FMaterialLayersFunctions* LayersOverrides) = 0;
	virtual void ValidateMaterialCachedExpressionData(FMaterialCachedExpressionData& CachedData, const UMaterialInterface& Material) = 0;

	// UMaterialFunction graph and compile hooks
	virtual void MaterialFunction_SerializeEditor(UMaterialFunction& Function, FArchive& Ar) = 0;
	virtual void MaterialFunction_PostEditChangeProperty(UMaterialFunction& Function, FPropertyChangedEvent& PropertyChangedEvent) = 0;
	virtual void MaterialFunction_UpdateDependentFunctionCandidates(UMaterialFunction& Function) = 0;
	virtual void MaterialFunction_RefreshCallNodesForCook(UMaterialFunction& Function) = 0;
	virtual UMaterialInterface* MaterialFunction_GetPreviewMaterial(UMaterialFunction& Function) = 0;
	virtual void MaterialFunction_UpdateInputOutputTypes(UMaterialFunction& Function) = 0;
	virtual void MaterialFunction_UpdateFromFunctionResource(UMaterialFunction& Function) = 0;
	virtual void MaterialFunction_GetInputsAndOutputs(const UMaterialFunction& Function, TArray<FFunctionExpressionInput>& OutInputs, TArray<FFunctionExpressionOutput>& OutOutputs) = 0;
	virtual bool MaterialFunction_ValidateFunctionUsage(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output) = 0;
	virtual int32 MaterialFunction_Compile(UMaterialFunction& Function, FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output) = 0;
	virtual void MaterialFunction_LinkIntoCaller(UMaterialFunction& Function, const TArray<FFunctionExpressionInput>& CallerInputs) = 0;
	virtual void MaterialFunction_UnlinkFromCaller(UMaterialFunction& Function) = 0;
	virtual bool MaterialFunction_HasFlippedCoordinates(const UMaterialFunction& Function) = 0;

	// Mesh material shader compilation
	virtual void BeginCompileMeshMaterialShader(
		const FMeshMaterialShaderType& ShaderType,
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
		const TCHAR* DebugExtension) = 0;

	virtual void BeginCompileMeshMaterialShaderPipeline(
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
		const TCHAR* DebugExtension) = 0;

	virtual FShader* FinishCompileMeshMaterialShader(
		const FMeshMaterialShaderType& ShaderType,
		const FMaterialUniformView& Uniforms,
		uint64 MaterialShaderMapHash,
		const FShaderCompileJob& CurrentJob,
		const FShaderPipelineType* ShaderPipelineType,
		const FString& InDebugDescription) = 0;

	// Material shader compilation (FMaterialShaderType)
	virtual void BeginCompileMaterialShader(
		const FMaterialShaderType& ShaderType,
		EShaderCompileJobPriority Priority,
		uint32 ShaderMapJobId,
		int32 PermutationId,
		const FMaterial* Material,
		const FMaterialCompilationOutput& CompilationOutput,
		FSharedShaderCompilerEnvironment* MaterialEnvironment,
		EShaderPlatform Platform,
		EShaderPermutationFlags PermutationFlags,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs,
		const FString& DebugGroupName,
		const TCHAR* DebugDescription,
		const TCHAR* DebugExtension) = 0;

	virtual void BeginCompileMaterialShaderPipeline(
		EShaderCompileJobPriority Priority,
		uint32 ShaderMapJobId,
		EShaderPlatform Platform,
		EShaderPermutationFlags PermutationFlags,
		const FMaterial* Material,
		const FMaterialCompilationOutput& CompilationOutput,
		FSharedShaderCompilerEnvironment* MaterialEnvironment,
		const FShaderPipelineType* ShaderPipeline,
		TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs,
		const FString& DebugGroupName,
		const TCHAR* DebugDescription,
		const TCHAR* DebugExtension) = 0;

	virtual FShader* FinishCompileMaterialShader(
		const FMaterialShaderType& ShaderType,
		const FMaterialUniformView& Uniforms,
		uint64 MaterialShaderMapHash,
		const FShaderCompileJob& CurrentJob,
		const FShaderPipelineType* ShaderPipelineType,
		const FString& InDebugDescription) = 0;

	// FMaterialShaderMapId & FMaterialShaderMap build/DDC hooks
	virtual void AppendShaderMapIdKeyString(const FMaterialShaderMapId& ShaderMapId, FUtf8StringBuilderBase& KeyString, bool bIncludeSourceAndMaterialState, bool bIncludeKeyStringShaderDependencies) = 0;
	virtual bool IsDeserializingMaterialShaderMapOnCompletion() = 0;
	virtual FRWLock* GetDeserializingMaterialShaderMapsLock() = 0;
	virtual void GetAllOutdatedShaderMapTypes(TArray<const FShaderType*>& OutdatedShaderTypes, TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, TArray<const FVertexFactoryType*>& OutdatedFactoryTypes) = 0;
	virtual void LoadShaderMapFromDDC(const FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, EShaderPlatform InPlatform, const ITargetPlatform* TargetPlatform, TRefCountPtr<FMaterialShaderMap>& InOutShaderMap, FString& OutDDCKeyDesc) = 0;
	virtual TSharedRef<FMaterialShaderMapAsyncLoadContext> BeginLoadShaderMapFromDDC(const FMaterial* Material, const FMaterialShaderMapId& ShaderMapId, EShaderPlatform InPlatform, const ITargetPlatform* TargetPlatform, TRefCountPtr<FMaterialShaderMap>& InShaderMap, FString& OutDDCKeyDesc) = 0;
	virtual void SaveShaderMapToDDC(FMaterialShaderMap& ShaderMap, const FConservativeShaderParameters& ShaderParameters) = 0;
	virtual FMaterialShaderMap* FindCompilingShaderMap(uint32 CompilingId) = 0;
	virtual uint32 AcquireShaderMapCompilingId(FMaterialShaderMap& ShaderMap, const TRefCountPtr<FSharedShaderCompilerEnvironment>& InMaterialEnvironment) = 0;
	virtual void ReleaseShaderMapCompilingId(FMaterialShaderMap& ShaderMap) = 0;
	virtual void AddShaderMapCompilingDependency(FMaterialShaderMap& ShaderMap, FMaterial* Material) = 0;
	virtual void RemoveShaderMapCompilingDependency(FMaterialShaderMap& ShaderMap, FMaterial* Material) = 0;
	virtual void CheckReleaseShaderMapCompilingId(FMaterialShaderMap& ShaderMap) = 0;
	virtual int32 SubmitShaderMapCompileJobs(const FMaterialShaderMap& ShaderMap, uint32 CompilingShaderMapId, const FMaterial* Material, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, EShaderCompileJobPriority InPriority) = 0;
	virtual void CompileShaderMap(FMaterialShaderMap& ShaderMap, FMaterial* Material, const FMaterialShaderMapId& InShaderMapId, const TRefCountPtr<FSharedShaderCompilerEnvironment>& MaterialEnvironment, const FMaterialCompilationOutput& InMaterialCompilationOutput, EShaderPlatform InPlatform, EMaterialShaderPrecompileMode PrecompileMode) = 0;
	virtual FShader* ProcessShaderMapCompilationResultsForSingleJob(FMaterialShaderMap& ShaderMap, FShaderCompileJob* SingleJob, const FShaderPipelineType* ShaderPipeline, uint64 MaterialShaderMapHash) = 0;
	virtual void AppendShaderMapCompileStateDebugInfo(const FMaterialShaderMap& ShaderMap, FStringBuilderBase& OutDebugInfo) = 0;
	virtual void ProcessShaderMapCompilationResults(FMaterialShaderMap& ShaderMap, const TArray<TRefCountPtr<FShaderCommonCompileJob>>& InCompilationResults, int32& InOutJobIndex, float& TimeBudget) = 0;

	// FMaterial & FMaterialResource build/DDC hooks
	virtual void FMaterial_AddShaderMapIDsWithUnfinishedCompilation(FMaterial& Material, TArray<int32>& ShaderMapIds) = 0;
	virtual bool FMaterial_IsCompilationFinished(const FMaterial& Material) = 0;
	virtual void FMaterial_CancelSupersededPendingCache(FMaterial& Material) = 0;
	virtual void FMaterial_CancelCompilation(FMaterial& Material) = 0;
	virtual void FMaterial_FinishCompilation(FMaterial& Material) = 0;
	virtual void FMaterial_FinishCompilationBatch(const TCHAR* MaterialName, const TArray<FMaterial*>& MaterialsToCompile) = 0;
	virtual void FMaterial_SetCompilingShaderMap(FMaterial& Material, FMaterialShaderMap* InMaterialShaderMap) = 0;
	virtual bool FMaterial_ReleaseGameThreadCompilingShaderMap(FMaterial& Material) = 0;
	virtual bool FMaterial_TryMakeCookedShaderMapCompilable(FMaterial& Material, FString& OutFailureReason) = 0;
	virtual void FMaterial_SetupMaterialEnvironment(const FMaterial& Material, TConstArrayView<FShaderParametersMetadata*> InUniformBufferStructs, const FMaterialUniformView& InUniforms, FShaderCompilerEnvironment& OutEnvironment) = 0;
	virtual FString FMaterial_GetUniqueAssetName(const FMaterial& Material, const FMaterialShaderMapId& ShaderMapId) = 0;
	virtual void FMaterial_BeginCacheShaders(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform, TUniqueFunction<void(bool bSuccess)>&& CompletionCallback) = 0;
	virtual bool FMaterial_ValidateCacheAttempt(const FMaterial& Material) = 0;
	virtual bool FMaterial_FinishCacheShaders(const FMaterial& Material) = 0;
	virtual void FMaterial_CacheGivenTypes(FMaterial& Material, const TArray<const FVertexFactoryType*>& VFTypes, const TArray<const FShaderPipelineType*>& PipelineTypes, const TArray<const FShaderType*>& ShaderTypes) = 0;
	virtual bool FMaterial_Translate(FMaterial& Material, const FMaterialShaderMapId& InShaderMapId, const FStaticParameterSet& InStaticParameters, const ITargetPlatform* InTargetPlatform, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment) = 0;
	virtual bool FMaterial_BeginCompileShaderMap(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId, const FStaticParameterSet& StaticParameterSet, EMaterialShaderPrecompileMode PrecompileMode, const ITargetPlatform* TargetPlatform) = 0;
	virtual void FMaterial_SubmitCompileJobs_GameThread(FMaterial& Material, EShaderCompileJobPriority Priority) = 0;
	virtual void FMaterial_SubmitCompileJobs_RenderThread(const FMaterial& Material, EShaderCompileJobPriority Priority) = 0;
	virtual uint64 FMaterial_GetReferencedTexturesHash(const FMaterial& Material) = 0;
	virtual uint64 FMaterial_GetExpressionIncludesHash(const FMaterial& Material) = 0;
	virtual bool FMaterial_GetMaterialExpressionSource(FMaterial& Material, FString& OutSource) = 0;
	virtual void FMaterial_GetPreshaderStats(const FMaterial& Material, FPreshaderStats& OutStats) = 0;
	virtual void FMaterial_UpdateEditorLoadedMaterialResources(EShaderPlatform InShaderPlatform) = 0;
	virtual void FMaterial_PrepareDestroy_GameThread(FMaterial& Material) = 0;
	virtual void FMaterial_AppendCompileStateDebugInfo(const FMaterial& Material, FStringBuilderBase& OutDebugInfo) = 0;
	virtual void FMaterial_SubmitOnDemandCompileJobs(const FMaterial& Material, TArray<TRefCountPtr<FShaderCommonCompileJob>>& CompileJobs, const FMaterialShaderMap& ShaderMap) = 0;

	virtual EMaterialTranslateValidationFlags FMaterialResource_GetMaterialTranslateValidationFlags(const FMaterialResource& Resource) = 0;
	virtual bool FMaterialResource_CheckInValidStateForCompilation(const FMaterialResource& Resource, FMaterialCompiler* Compiler) = 0;
	virtual int32 FMaterialResource_CompilePropertyAndSetMaterialProperty(const FMaterialResource& Resource, EMaterialProperty Property, FMaterialCompiler* Compiler, EShaderFrequency OverrideShaderFrequency, bool bUsePreviousFrameTime) = 0;
	virtual int32 FMaterialResource_CompileCustomAttribute(const FMaterialResource& Resource, const FGuid& AttributeID, FMaterialCompiler* Compiler) = 0;
	virtual void FMaterialResource_RemoveForcedDynamicStaticSwitches(const FMaterialResource& Resource, FStaticParameterSet& CompositedStaticParameters, EShaderPlatform Platform) = 0;

	// FMaterialAsyncCacheTracker hooks
	virtual void AsyncCache_FinishPendingFor(const UMaterialInterface& Interface) = 0;
	virtual bool AsyncCache_HasPendingShaderMaps(const UMaterialInterface& Interface) = 0;
	virtual bool AsyncCache_HasPendingDependency(const UMaterialInterface& Interface) = 0;
	virtual bool AsyncCache_IsPending(const FMaterial& Material) = 0;
	virtual bool AsyncCache_DeferShaderMapDerivedData(UMaterialInterface& Interface, bool* bOutKeepCurrent) = 0;
	virtual void AsyncCache_CancelForEdit(const UObject& Object) = 0;
	virtual bool AsyncCache_PrepareForResourceCache(UMaterialInterface& Interface, bool bCanRegenerateBaseId) = 0;
	virtual void AsyncCache_NotifyResourcesCached(const UMaterialInterface& Interface) = 0;
	virtual bool AsyncCache_EnterAllowPendingScope() = 0;
	virtual void AsyncCache_LeaveAllowPendingScope(bool bActive) = 0;
	virtual bool AsyncCache_EnterResourceCacheScope(const UMaterialInterface& Owner) = 0;
	virtual void AsyncCache_LeaveResourceCacheScope(const UMaterialInterface& Owner, bool bAddedOwner) = 0;

	// Cook dependencies, built on the shader map keys
	virtual void RecordMaterialDependenciesForCook(UE::Cook::FCookEventContext& CookContext, TConstArrayView<FMaterialResourceForCooking> Resources) = 0;
	virtual void HashMaterialStaticClassDependenciesForCook(FAppendToClassSchemaContext& Context) = 0;

	// UMaterialInterface / UMaterialFunctionInterface / UMaterial / UMaterialInstance editor hooks
	virtual int32 MaterialInterface_CompileProperty(UMaterialInterface& Material, FMaterialCompiler* Compiler, EMaterialProperty Property, uint32 ForceCastFlags) = 0;
	virtual void MaterialInterface_AnalyzeMaterialTranslationOutput(UMaterialInterface& Material, FMaterialResource* MaterialResource, EShaderPlatform ShaderPlatform, bool ValidationMode, FMaterialAnalysisResult& OutResult) = 0;
	virtual bool MaterialInterface_IsTextureReferencedByProperty(UMaterialInterface& Material, EMaterialProperty InProperty, const UTexture* InTexture) = 0;
	virtual void MaterialFunctionInterface_ForceRecompileForRendering(UMaterialFunctionInterface& Function, FMaterialUpdateContext& UpdateContext, UMaterial* InPreviewMaterial) = 0;

	virtual void Material_SerializeEditor(UMaterial& Material, FArchive& Ar) = 0;
	virtual void Material_PostLoadEditorPrePropagate(UMaterial& Material) = 0;
	virtual void Material_PostLoadEditorPostPropagate(UMaterial& Material) = 0;
	virtual void Material_PostLoadEditorPostCollections(UMaterial& Material) = 0;
	virtual void Material_UpdateCachedExpressionData(UMaterial& Material) = 0;
	virtual bool Material_CanEditChange(const UMaterial& Material, const FProperty* InProperty) = 0;
	virtual void Material_PostEditChangeProperty(UMaterial& Material, FPropertyChangedEvent& PropertyChangedEvent) = 0;
	virtual bool Material_GetGroupSortPriority(const UMaterial& Material, const FString& InGroupName, int32& OutSortPriority) = 0;
	virtual bool Material_GetTexturesInPropertyChain(UMaterial& Material, EMaterialProperty InProperty, TArray<UTexture*>& OutTextures, TArray<FName>* OutTextureParamNames, FStaticParameterSet* InStaticParameterSet, ERHIFeatureLevel::Type InFeatureLevel, EMaterialQualityLevel::Type InQuality) = 0;
	virtual int32 Material_CompilePropertyEx(UMaterial& Material, FMaterialCompiler* Compiler, const FGuid& AttributeID) = 0;
	virtual bool Material_ShouldForcePlanePreview(UMaterial& Material) = 0;
	virtual bool Material_SetMaterialUsageEditor(UMaterial& Material, int32 Usage) = 0;
	virtual uint64 Material_GetForceRecompileTextureIdsHash(const UMaterial& Material) = 0;
	virtual void Material_AllMaterialsCacheResourceShadersForRendering(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders) = 0;
	virtual void Material_PreSaveEditor(UMaterial& Material, FObjectPreSaveContext ObjectSaveContext) = 0;
	virtual void Material_RebuildShadingModelField(UMaterial& Material) = 0;

	virtual bool MaterialInstance_UpdateParameters(UMaterialInstance& Instance) = 0;
	virtual void MaterialInstance_SerializeEditor(UMaterialInstance& Instance, FArchive& Ar) = 0;
	virtual void MaterialInstance_SerializeLegacyStaticParameters(UMaterialInstance& Instance, FArchive& Ar) = 0;
	virtual bool MaterialInstance_HasStashedStaticPermutationOverrides(const UMaterialInstance& Instance) = 0;
	virtual bool MaterialInstance_EnforceFinal(UMaterialInstance& Instance) = 0;
	virtual bool MaterialInstance_CanEditChange(const UMaterialInstance& Instance, const FProperty* InProperty) = 0;
	virtual EDataValidationResult MaterialInstance_IsDataValid(const UMaterialInstance& Instance, FDataValidationContext& Context) = 0;
	virtual void MaterialInstance_ValidateStaticPermutationAllowed(UMaterialInstance& Instance) = 0;
	virtual void MaterialInstance_UpdateStaticPermutation(UMaterialInstance& Instance, const FStaticParameterSet& NewParameters, FMaterialInstanceBasePropertyOverrides& NewBasePropertyOverrides, bool bForceStaticPermutationUpdate, FMaterialUpdateContext* MaterialUpdateContext) = 0;
	virtual void MaterialInstance_PostEditChangeProperty(UMaterialInstance& Instance, FPropertyChangedEvent& PropertyChangedEvent) = 0;
	virtual void MaterialInstance_PreEditUndo(UMaterialInstance& Instance) = 0;
	virtual void MaterialInstance_PostEditUndo(UMaterialInstance& Instance) = 0;
	virtual void MaterialInstance_PostTransacted(UMaterialInstance& Instance, const FTransactionObjectEvent& TransactionEvent) = 0;
	virtual bool MaterialInstance_UpdateLightmassTextureTracking(UMaterialInstance& Instance) = 0;
	virtual void MaterialInstance_AppendReferencedTextureGuids(const UMaterialInstance& Instance, TArray<FGuid>& OutGuids) = 0;
	virtual void MaterialInstance_AllMaterialsCacheResourceShadersForRendering(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders) = 0;
	virtual bool MaterialInstance_SetParentInternalEditor(UMaterialInstance& Instance, UMaterialInterface* NewParent, bool RecacheShaders) = 0;
	virtual void MaterialInstance_PreSaveEditor(UMaterialInstance& Instance, FObjectPreSaveContext ObjectSaveContext) = 0;
	virtual void MaterialInstance_ForceRecompileForRendering(UMaterialInstance& Instance, EMaterialShaderPrecompileMode CompileMode) = 0;
	virtual void MaterialInstance_SetMaterialUsageEditor(UMaterialInstance& UsageTarget, int32 Usage) = 0;

	virtual void RegenerateMICParameterStateId(UMaterialInstanceConstant& MIC) = 0;
	virtual uint32 GetMICParameterStateIdCRC(const UMaterialInstanceConstant& MIC, uint32 CurrentCRC) = 0;

	// UMaterialExpression and expression input bodies that need the legacy material compiler, the material IR emitter, the
	// material editor graph, the expression settings or a concrete expression class. Without Engine nothing compiles or
	// builds, no graph node exists and every expression class is permitted.

	/** Reports Message as a compile error to Compiler and returns the error code chunk (INDEX_NONE). */
	virtual int32 MaterialCompiler_Error(FMaterialCompiler& Compiler, const TCHAR* Message) = 0;

	/** UMaterialExpression::SubstrateGenerateMaterialTopologyTree for the deprecated overload taking the compiler. */
	virtual FSubstrateOperator* MaterialExpression_SubstrateTopologyFromCompiler(UMaterialExpression& Expression, FMaterialCompiler& Compiler, UMaterialExpression* Parent, int32 OutputIndex) = 0;

	/** UMaterialExpression::Build when the expression class doesn't implement it: reports it as unsupported. */
	virtual void MaterialExpression_BuildUnsupported(UMaterialExpression& Expression, FMaterialEmitter& Emitter) = 0;

	/** FExpressionInput::Compile of an input that is connected to an expression. */
	virtual int32 ExpressionInput_Compile(FExpressionInput& Input, FMaterialCompiler& Compiler) = 0;

	/** FMaterialAttributesInput::CompileWithDefault: compiles attribute AttributeID of the connected attributes, or its default. */
	virtual int32 MaterialInput_CompileWithDefault(FMaterialAttributesInput& Input, FMaterialCompiler& Compiler, const FGuid& AttributeID) = 0;

	/** Whether the expression settings permit creating expressions of Class. */
	virtual bool IsExpressionClassPermitted(const UClass& Class) = 0;

	/**
	 * If Expression is a reroute, sets OutInput to the first input upstream of it that isn't connected to a reroute and
	 * returns true. Returns false for any other expression.
	 */
	virtual bool MaterialExpression_TraceReroute(const UMaterialExpression& Expression, FExpressionInput& OutInput) = 0;

	/**
	 * The edit-time part of UMaterialExpression::PostEditChangeProperty, after the owning material or function has been
	 * told to recompile: updates the graph node pins that show the changed property, validates a changed parameter name,
	 * shows a changed Desc as the comment bubble, and flags the node's preview for an update.
	 */
	virtual void MaterialExpression_PostEditChangeProperty(UMaterialExpression& Expression, FPropertyChangedEvent& PropertyChangedEvent) = 0;

	/** Sets OutTitle to the full title of Expression's graph node and returns true, or returns false if it has none. */
	virtual bool MaterialExpression_GetGraphNodeTitle(const UMaterialExpression& Expression, FString& OutTitle) = 0;
#endif // WITH_EDITOR

protected:
	~IMaterialBuildHost() = default;
};

UE_API void SetMaterialBuildHost(IMaterialBuildHost* Host);
UE_API IMaterialBuildHost& GetMaterialBuildHost();

} // namespace UE::Materials

#undef UE_API
