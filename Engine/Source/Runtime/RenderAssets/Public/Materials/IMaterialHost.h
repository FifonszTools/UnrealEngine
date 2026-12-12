// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/TaskGraphFwd.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreTypes.h"
#include "Math/IntVector.h"
#include "Math/Vector4.h"
#include "Misc/Guid.h"
#include "PSOPrecacheFwd.h"
#include "RHIDefinitions.h"
#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"
#include "UObject/SoftObjectPtr.h"
#include "VirtualTexturingFwd.h"

#define UE_API RENDERASSETS_API

class FArchive;
class FMaterial;
class FMaterialRenderProxy;
class FMaterialShaderMap;
class FMaterialShaderMapId;
class FRHICommandListBase;
class FRHISamplerState;
class FRHIShaderResourceView;
class FRHITexture;
class FSceneView;
class FString;
class FVirtualTexture2DResource;
class IAllocatedVirtualTexture;
class UCurveLinearColor;
class UCurveLinearColorAtlas;
class UFont;
class UMaterial;
class UMaterialCacheField;
class UMaterialInstance;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UObject;
class URuntimeVirtualTexture;
class UTexture;
class UWorld;

enum class EMaterialInstanceClearParameterFlag;
enum class EMaterialParameterType : uint8;
enum class EMaterialSetParameterValueFlags : uint32;
enum class EMaterialShaderPrecompileMode;
namespace EMaterialQualityLevel { enum Type : uint8; }

struct FMaterialInstanceParameterSet;
struct FMaterialParameterInfo;
struct FMaterialParameterMetadata;
struct FMemoryImageMaterialParameterInfo;
struct FResourceSizeEx;
struct FScalarParameterValue;

namespace UE::MaterialInstance
{
	struct FRenderProxyDependencyContext;
}

namespace UE::Materials
{

struct FMaterialCacheTagBindingView
{
	FRHIShaderResourceView* TagBufferSRV = nullptr;
	FRHITexture* PageTableSRV = nullptr;
	TArray<FRHIShaderResourceView*, TInlineAllocator<VIRTUALTEXTURE_SPACE_MAXLAYERS>> PhysicalTextureSRVs;
};

/**
 * What the Material runtime needs from the layers above RenderAssets (Engine).
 * Registered by Engine at startup via SetMaterialHost().
 * A process without Engine uses a safe no-op default host.
 */
class IMaterialHost
{
public:
	// 1. Engine-owned Render Assets (RVT, SVT, VT2D, TextureCollection, MPC, MaterialCache)
	virtual FVector4 GetRuntimeVirtualTextureUniformParameter(const URuntimeVirtualTexture& Texture, int32 Index) = 0;
	virtual IAllocatedVirtualTexture* GetAllocatedVirtualTexture(const URuntimeVirtualTexture& Texture) = 0;
	virtual bool IsRuntimeVirtualTextureLayerSRGB(const URuntimeVirtualTexture& Texture, int32 LayerIndex) = 0;
	virtual FVirtualTextureProducerHandle GetRuntimeVirtualTextureProducerHandle(const URuntimeVirtualTexture& Texture) = 0;

	virtual void GetVirtualTexture2DLayout(const FVirtualTexture2DResource& Resource, FVirtualTextureProducerHandle& OutProducer, uint32& OutTileSize, uint32& OutBorderSize, bool& OutSRGB, FRHISamplerState*& OutSampler) = 0;

	virtual URuntimeVirtualTexture* CastToRuntimeVirtualTexture(UObject* Object) = 0;
	virtual UFont* CastToFont(UObject* Object) = 0;
#if WITH_EDITORONLY_DATA
	virtual TSoftObjectPtr<UCurveLinearColor> ToCurveLinearColorSoftPtr(const TSoftObjectPtr<UObject>& SoftPtr) = 0;
	virtual TSoftObjectPtr<UCurveLinearColorAtlas> ToCurveLinearColorAtlasSoftPtr(const TSoftObjectPtr<UObject>& SoftPtr) = 0;
	virtual TSoftObjectPtr<UObject> FromCurveLinearColorSoftPtr(const TSoftObjectPtr<UCurveLinearColor>& SoftPtr) = 0;
	virtual TSoftObjectPtr<UObject> FromCurveLinearColorAtlasSoftPtr(const TSoftObjectPtr<UCurveLinearColorAtlas>& SoftPtr) = 0;
#endif

	virtual UTexture* GetFontPageTexture(const UFont& Font, int32 Page) = 0;
	virtual UObject* AsUObject(URuntimeVirtualTexture* Texture) = 0;

	virtual FUintVector4 GetMaterialCacheTagUniformData(const FGuid& TagGuid) = 0;
	virtual FMaterialCacheTagBindingView GetMaterialCacheTagBindingData(const FGuid& TagGuid) = 0;
	virtual void GetMaterialCacheFieldUniformData(const UMaterialCacheField* Field, FUintVector4 (&OutPackedEntry)[8]) = 0;
	virtual void AddMaterialCacheTagInvalidationCallback(const FGuid& TagGuid, void (*Callback)(void*), void* Baton) = 0;
	virtual void AddMaterialCacheFieldInvalidationCallback(void (*Callback)(void*), void* Baton) = 0;
	virtual void RemoveMaterialCacheInvalidationCallbacks(void* Baton) = 0;
	/** Reserves a primitive tag offset for a material cache field, MATERIAL_CACHE_FIELD_INVALID_TAG without a renderer. May be called from any thread. */
	virtual uint32 AllocateMaterialCachePrimitiveTagOffset() = 0;
	/** Releases an offset AllocateMaterialCachePrimitiveTagOffset returned. May be called from any thread. */
	virtual void FreeMaterialCachePrimitiveTagOffset(uint32 TagOffset) = 0;

	// 2. Engine Runtime State & Scene/Component Integration
	virtual bool IsEngineInitialized() = 0;
	virtual EMaterialQualityLevel::Type GetCachedMaterialQualityLevel() = 0;
	virtual ERHIFeatureLevel::Type GetWorldFeatureLevel(const UObject& Object) = 0;
	virtual EShaderPlatform GetWorldShaderPlatform(const UObject& Object) = 0;
	virtual bool IsSelectionShown(const FSceneView& View) = 0;
	virtual void RecreateAllRenderStates() = 0;
	virtual bool IsSimpleStreamableAssetManagerEnabled() = 0;
	virtual void FastForceTextureFullyResident(UTexture& Texture) = 0;
	virtual void GetWorldGroupSamplerStates(FRHISamplerState*& OutWrap, FRHISamplerState*& OutClamp) = 0;
	virtual bool ShouldCreateShadersOnLoad() = 0;
	virtual bool ShouldUseMaterialTextureStreamingData() = 0;
	virtual bool HasRenderTracePhysicalMaterialOutputs(const UMaterial& Material) = 0;
	virtual void CopyEngineParameters(UMaterialInstanceDynamic& Dst, const UMaterialInstance& Src) = 0;
	virtual void CopyEngineParameterOverrides(UMaterialInstanceDynamic& Dst, const UMaterialInstance& Src) = 0;

	// 2a. Coarse Engine-Typed MaterialInstance Properties & Parameter Arrays (FMaterialInstanceEngineProperties)
	virtual void PopulateEngineParametersForProxy(const UMaterialInstance& Instance, FMaterialInstanceParameterSet& OutParameterSet) = 0;
	virtual bool HasAnyEngineParameterOverride(const UMaterialInstance& Instance) = 0;
	virtual bool AreEngineParameterOverridesValueRedundant(const UMaterialInstance& Instance, bool& bInOutHasAnyOverride) = 0;
	virtual void ClearEngineParameterValues(UMaterialInstance& Instance, EMaterialInstanceClearParameterFlag Flags) = 0;
	virtual bool AreEngineParameterOverridesEquivalent(const UMaterialInstance& A, const UMaterialInstance& B) = 0;
	virtual bool AreEngineNonParameterOverridesRedundant(const UMaterialInstance& Instance, const UMaterialInterface& Parent) = 0;
	virtual bool AreEngineRenderRelevantNonParameterOverridesRedundant(const UMaterialInstance& Instance, const UMaterialInterface& Parent) = 0;
	virtual bool GetEngineParameterOverrideValue(const UMaterialInstance& Instance, EMaterialParameterType Type, const FMemoryImageMaterialParameterInfo& ParameterInfo, FMaterialParameterMetadata& OutResult) = 0;
	virtual void ApplyEngineParameterOverrides(
		const UMaterialInstance& Instance,
		EMaterialParameterType Type,
		TArrayView<const int32> LayerIndexRemap,
		bool bSetOverride,
		TSet<FMaterialParameterInfo, DefaultKeyFuncs<FMaterialParameterInfo>, TInlineSetAllocator<32>>& OverridenParameters,
		TMap<FMaterialParameterInfo, FMaterialParameterMetadata>& OutParameters) = 0;
	virtual void ReserveEngineParameterValues(UMaterialInstance& Instance, EMaterialParameterType Type, int32 Capacity) = 0;
	virtual void AddEngineParameterValue(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags Flags) = 0;
	virtual void SetEngineParameterValue(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags Flags) = 0;
	virtual void PostLoadEngineParameterValues(UMaterialInstance& Instance) = 0;
	virtual void FixupLegacyMaterialSubsurfaceProfile(UMaterial& Material) = 0;
	virtual void FixupLegacyMaterialInstanceSerialize(UMaterialInstance& Instance, FArchive& Ar) = 0;
	virtual void PropagateInstanceToonProfiles(UMaterialInstance& Instance) = 0;
	virtual void AddEngineParameterResourceSize(const UMaterialInstance& Instance, FResourceSizeEx& CumulativeResourceSize) = 0;
	virtual void CopyEngineUniformParameters(UMaterialInstance& Dst, const UMaterialInstance& Source) = 0;
	virtual void CheckEngineUniformParametersEmpty(const UMaterialInstance& Instance) = 0;

	// 2b. Optional Renderer Integration (safe no-op when Renderer is absent)
	virtual IAllocatedVirtualTexture* AllocateVirtualTexture(FRHICommandListBase& RHICmdList, const FAllocatedVTDescription& Desc) = 0;
	virtual void DestroyVirtualTexture(IAllocatedVirtualTexture* AllocatedVT) = 0;
	virtual void AddVirtualTextureProducerDestroyedCallback(const FVirtualTextureProducerHandle& Handle, FVTProducerDestroyedFunction* Function, void* Baton) = 0;
	virtual uint32 RemoveAllVirtualTextureProducerDestroyedCallbacks(const void* Baton) = 0;
	virtual void InvalidatePathTracedOutputForMaterialParameter() = 0;
	virtual void NotifyMaterialFallbackProxiesMaterialized(TConstArrayView<const UMaterialInterface*> Instances, bool bInvalidateDependents) = 0;

	// 2c. Fallback Render Proxy Dependents (rare fallback path only)
	virtual void RegisterFallbackProxyDependent(const UE::MaterialInstance::FRenderProxyDependencyContext& Context, const UMaterialInstance& Instance) = 0;
	virtual void FlushComponentFallbackProxyDependents(UMaterialInstance& Instance) = 0;
	virtual void PurgeFallbackProxyDependents(const UMaterialInstance& Instance) = 0;
	// Marks a dependent queued with QueueFallbackProxyDependentDirty, at the frame-start drain.
	virtual void MarkFallbackProxyDependentDirty(UObject& Dependent) = 0;

	// 2d. Render Tracing (coarse shader-map apply batch)
	virtual uint64 GetActiveMaterialUpdateTraceID() = 0;
	virtual void TraceMaterialUpdateShaderMapsApplied(uint64 MaterialUpdateID, int32 NumMaterials, TConstArrayView<bool> UpdatedFeatureLevels) = 0;
	virtual void TraceMaterialUpdateMaterial(uint64 MaterialUpdateID, const FMaterial& Material) = 0;

	// 3. Engine-Owned Material Render Proxy Profiles
	virtual void SyncMaterialRenderProxyProfiles(UMaterialInterface& Material, FMaterialRenderProxy& Proxy) = 0;

	// 4. PSO Precaching, ODSC & Shader Stats
	virtual bool IsPSOShaderPreloadingEnabled() = 0;
	virtual void PrecachePostLoadPSOs(UMaterialInterface& Material) = 0;
	virtual void PrecacheFallbackMaterialPSOs(UMaterialInterface* Material) = 0;
	virtual FMaterialPSOPrecacheRequestID PrecacheMaterialPSOs(ERHIFeatureLevel::Type FeatureLevel, FMaterial* Material, const FPSOPrecacheVertexFactoryData& VertexFactoryData, const FPSOPrecacheParams& PrecachePSOParams, EPSOPrecachePriority Priority, FGraphEventArray& GraphEvents) = 0;
	virtual void ReleasePSOPrecacheData(TConstArrayView<FMaterialPSOPrecacheRequestID> RequestIDs) = 0;
#if WITH_ODSC
	virtual bool IsODSCActive() = 0;
	virtual FMaterialShaderMap* FindODSCMaterialShaderMap(const FString& MaterialName, const FMaterialShaderMapId& ShaderMapId) = 0;
	virtual void RegisterODSCMaterialShaderMaps(const FString& MaterialName, TConstArrayView<FMaterialShaderMap*> ShaderMaps) = 0;
	virtual void UnregisterODSCMaterialName(const FMaterial* Material) = 0;
	virtual void RegisterODSCMaterialInstance(const UMaterialInstance* Instance) = 0;
	virtual void UnregisterODSCMaterialInstance(const UMaterialInstance* Instance) = 0;
#endif
	virtual void RegisterCookedShaderStats(uint32 NumShaders, float CompileTime, EShaderPlatform Platform, const FString& MaterialPath, const FString& DebugDescription) = 0;

#if WITH_EDITOR
	// 6. Editor Runtime Notifications & Misc
	virtual void NotifyMaterialChanged(UMaterialInterface* Material) = 0;
	virtual void NotifyReferencedTextureChanged(UMaterialInterface* Material) = 0;
	virtual void NotifyMaterialDestroyed(UMaterialInterface* Material) = 0;
	virtual void OnMaterialInvalidated(FMaterialRenderProxy* Proxy) = 0;
	virtual void QueueLateShaderMaterialRecompile(const FMaterial* Material) = 0;
	virtual void FinishTextureCompilation(TArrayView<UTexture*> Textures) = 0;
	virtual void SubmitRemainingJobsForWorld(UWorld* World, EMaterialShaderPrecompileMode CompileMode) = 0;
	virtual bool IsRunningUserConstructionScript(const UObject& Outer) = 0;
	virtual void UpdateAtlasPositionScalars(TArray<FScalarParameterValue>& ScalarParams) = 0;
	virtual void RecompileMaterialWithDependents(UMaterialInterface& Material) = 0;
	virtual void SwapEngineLayerParameterIndices(UMaterialInstance& Instance, int32 OriginalIndex, int32 NewIndex) = 0;
	virtual void RemoveEngineLayerParameterIndex(UMaterialInstance& Instance, int32 Index) = 0;
	virtual void RemapEngineLayerParameterIndices(UMaterialInstance& Instance, TArrayView<const int32> InRemapLayerIndices) = 0;
	virtual void FixupLegacyFontParameterNames(UMaterialInstance& Instance) = 0;
	virtual bool IsPlayingSessionInEditor() = 0;
	virtual bool TryGetCurveAtlasIndex(UObject* AtlasObject, UObject* CurveObject, int32& OutIndex) = 0;
#endif

protected:
	~IMaterialHost() = default;
};

/** Sets the Material host of the process. Must outlive material usage. */
UE_API void SetMaterialHost(IMaterialHost* Host);
UE_API IMaterialHost& GetMaterialHost();

} // namespace UE::Materials

#undef UE_API
