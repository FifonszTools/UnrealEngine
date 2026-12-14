// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ContainersFwd.h"
#include "HAL/Platform.h"
#include "Math/MathFwd.h"
#include "Misc/EnumClassFlags.h"
#include "RenderGraphFwd.h"
#include "Engine/EngineTypes.h"
#include "PrimitiveComponentId.h"
#include "RenderSceneInterface.h"
#include "SceneViewOwner.h"
#include "ShowFlags.h"
#include "PathTracingOutputInvalidateReason.h"
#include "ScenePrimitiveId.h"
#include "Templates/RefCounting.h"

#define UE_API ENGINE_API

class AWorldSettings;
class IAnimBankTransformProvider;
class IAnimSequenceTransformProvider;
class ISkinningSceneExtension;
class IAnimRuntimeTransformProvider;
class ILegacySceneProxyFactory;
class FArchive;
class FFloat16Color;
class FInstanceCullingManager;
class FLightSceneProxy;
class FMaterial;
class FMaterialShaderMap;
class FName;
class FOutputDevice;
class FPrimitiveSceneInfo;
class FRDGBuilder;
class FRDGExternalAccessQueue;
class FRectLightSceneProxy;
class FRenderResource;
class FRenderTarget;
class FRHICommandListImmediate;
class FRHIUniformBuffer;
class FScene;
class FSceneRenderer;
class FSceneViewStateInterface;
class FSkyAtmosphereRenderSceneInfo;
class FSkyLightCaptureResult;
class FSkyLightColorScale;
class FSparseVolumeTextureViewerSceneProxy;
class FTexture;
class FVertexFactory;
class FViewInfo;
class FVolumetricCloudRenderSceneInfo;
class UDecalComponent;
struct FDeferredDecalUpdateParams;
struct FGameTime;
class UInstancedStaticMeshComponent;
class ULightComponent;
class UPlanarReflectionComponent;
class UPrimitiveComponent;
class UReflectionCaptureComponent;
class URuntimeVirtualTextureComponent;
class USkyLightComponent;
class UStaticMeshComponent;
class UTextureCube;
enum class EPrimitiveDirtyState : uint8;
enum class EVTInvalidatePriority : uint8;
enum class EShadingPath;
enum EShaderPlatform : uint16;
namespace ERHIFeatureLevel { enum Type : int; }
struct FHairStrandsInstance;
struct FLightRenderParameters;
template<int32 MaxSHOrder> class TSHVectorRGB;
using FSHVectorRGB3 = TSHVectorRGB<3>;
struct FCustomPrimitiveData;
class FSceneViewFamily;
class FGPUSceneWriteDelegate;

struct FExponentialHeightFogDynamicState;
struct FPrimitiveSceneDesc;
struct FPrimitiveProxyRelease;
struct FInstancedStaticMeshSceneDesc;
struct FPrimitiveUniformShaderParametersBuilder;
class FScenePrimitiveDataEngine;

enum EBasePassDrawListType
{
	EBasePass_Default=0,
	EBasePass_Masked,
	EBasePass_MAX
};

enum class EUpdateAllPrimitiveSceneInfosAsyncOps
{
	None = 0,
	
	// Cached mesh draw commands are cached asynchronously.
	CacheMeshDrawCommands = 1 << 0,
	
	// Light primitive interactions are created asynchronously.
	CreateLightPrimitiveInteractions = 1 << 1,

	// Material uniform expressions are cached asynchronously.
	CacheMaterialUniformExpressions = 1 << 2,

	All = CacheMeshDrawCommands | CreateLightPrimitiveInteractions | CacheMaterialUniformExpressions
};
ENUM_CLASS_FLAGS(EUpdateAllPrimitiveSceneInfosAsyncOps);

enum class UE_DEPRECATED(6.0, "No longer used.") EPrimitiveDirtyRayTracingState
{
	None = 0,
	MeshCommandsAndInstances = 1 << 0,
	DrawInGame = 1 << 1,
	LightingChannelMask = 1 << 2,

	Default = MeshCommandsAndInstances,
	All = MeshCommandsAndInstances | DrawInGame | LightingChannelMask
};
PRAGMA_DISABLE_DEPRECATION_WARNINGS
ENUM_CLASS_FLAGS(EPrimitiveDirtyRayTracingState);
PRAGMA_ENABLE_DEPRECATION_WARNINGS

/**
 * An interface to the private scene manager implementation of a scene.  Use GetRendererModule().AllocateScene to create.
 * The scene
 */
class FSceneInterface : public FRenderSceneInterface
{
public:
	UE_DEPRECATED(6.0, "A feature level no longer uniquely identifies a shader platform; use the FSceneInterface(EShaderPlatform) constructor.")
	UE_API FSceneInterface(ERHIFeatureLevel::Type InFeatureLevel);

	/** Constructs the scene with an explicit shader platform; feature level is derived from it. */
	UE_API FSceneInterface(EShaderPlatform InShaderPlatform);

	// FSceneInterface interface

	/** 
	 * Adds a new primitive component to the scene
	 * 
	 * @param Primitive - primitive component to add
	 */
	virtual void AddPrimitive(UPrimitiveComponent* Primitive) = 0;
	/** Called when a primitive is being unregistered and will not be immediately re-registered. */
	virtual void ReleasePrimitive(UPrimitiveComponent* Primitive) = 0;

	/** Batched versions of Add / ReleasePrimitive, for improved CPU performance. Primitives are removed with
	 *  BatchRemovePrimitives(TConstArrayView<FPrimitiveProxyRelease>). */
	virtual void BatchAddPrimitives(TArrayView<UPrimitiveComponent*> InPrimitives) = 0;
	virtual void BatchReleasePrimitives(TArrayView<UPrimitiveComponent*> InPrimitives) = 0;

	/**
	* Updates all primitive scene info additions, remobals and translation changes
	*/
	virtual void UpdateAllPrimitiveSceneInfos(FRDGBuilder& GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps AsyncOps = EUpdateAllPrimitiveSceneInfosAsyncOps::None) = 0;

	/**
	 * Runs the update in its own graph builder and SceneData sync scope; a renderer override can widen what the scope does.
	 * Time is the game time of the tick the update belongs to; without one, time-driven work estimates it from the previous update.
	 */
	UE_API virtual void UpdateAllPrimitiveSceneInfos(FRHICommandListImmediate& RHICmdList, const FGameTime* Time = nullptr);

	// A primitive's updates (transform, instances, custom data, culling distances, attachment, distance field) are written to the
	// primitive state stream: see UE::StateStream::Primitive in StateStream/StateStreamPrimitiveUtils.h.

	/** Finds the  primitive with the associated index into the primitive array. */
	UE_DEPRECATED(6.0, "Packed index no longer exists, use the other GetPrimitiveSceneInfo variants instead instead.")
	virtual FPrimitiveSceneInfo* GetPrimitiveSceneInfo(int32 PrimitiveIndex) const = 0;

	/** Finds the  primitive with the associated component id. */
	virtual FPrimitiveSceneInfo* GetPrimitiveSceneInfo(FPrimitiveComponentId PrimitiveId) const = 0;
	virtual FPrimitiveSceneInfo* GetPrimitiveSceneInfo(const SceneData::FPrimitiveId& ScenePrimitiveId) const = 0;

	/** Get the primitive previous local to world (used for motion blur). Returns true if the matrix was set. */
	virtual bool GetPreviousLocalToWorld(const FPrimitiveSceneInfo* PrimitiveSceneInfo, FMatrix& OutPreviousLocalToWorld) const { return false; }

	/**
	 * Transitional factory for the built-in scene proxies, for owners that still hold a proxy pointer.
	 * Null when the scene never renders, in which case the owner creates no proxy.
	 */
	virtual ILegacySceneProxyFactory* GetLegacySceneProxyFactory()
	{
		return nullptr;
	}

	virtual bool HasAtmosphereLightRequiringLightingBuild() const = 0;

	/** 
	 * Adds a new decal component to the scene
	 * 
	 * @param Component - component to add
	 */
	UE_DEPRECATED(6.0, "Decals are scene primitives now, UDecalComponent adds its primitive itself (UDecalComponent::AddDecalPrimitive).")
	UE_API virtual void AddDecal(UDecalComponent* Component);
	/** 
	 * Removes a decal component from the scene
	 * 
	 * @param Component - component to remove
	 */
	UE_DEPRECATED(6.0, "Decals are scene primitives now, UDecalComponent removes its primitive itself (UDecalComponent::RemoveDecalPrimitive).")
	UE_API virtual void RemoveDecal(UDecalComponent* Component);
	/** 
	 * Updates the transform of a decal which has already been added to the scene. 
	 *
	 * @param Decal - Decal component to update
	 */
	UE_DEPRECATED(6.0, "Decals are scene primitives now, use UDecalComponent::UpdateDecalPrimitiveTransform.")
	UE_API virtual void UpdateDecalTransform(UDecalComponent* Component);
	UE_DEPRECATED(6.0, "Decals are scene primitives now, use UDecalComponent::SetFadeOut or UpdateDecalPrimitiveValues.")
	UE_API virtual void UpdateDecalFadeOutTime(UDecalComponent* Component);
	UE_DEPRECATED(6.0, "Decals are scene primitives now, use UDecalComponent::SetFadeIn or UpdateDecalPrimitiveValues.")
	UE_API virtual void UpdateDecalFadeInTime(UDecalComponent* Component);
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	/** Draws nothing. Only deletes the proxies of FDeferredDecalUpdateParams::EOperationType::RemoveFromSceneAndDelete operations. */
	UE_DEPRECATED(6.0, "Decals are scene primitives now and this call draws nothing, add an FDecalSceneProxy with AddPrimitive(FPrimitiveSceneDesc*) instead.")
	UE_API virtual void BatchUpdateDecals(TArray<FDeferredDecalUpdateParams>&& UpdateParams);
PRAGMA_ENABLE_DEPRECATION_WARNINGS

	/** Adds a reflection capture to the scene. */
	virtual void AddReflectionCapture(class UReflectionCaptureComponent* Component) {}

	/** Removes a reflection capture from the scene. */
	virtual void RemoveReflectionCapture(class UReflectionCaptureComponent* Component) {}

	/** Reads back reflection capture data from the GPU.  Very slow operation that blocks the GPU and rendering thread many times. */
	virtual void GetReflectionCaptureData(UReflectionCaptureComponent* Component, class FReflectionCaptureData& OutCaptureData) {}

	/** Updates a baked reflection capture's transform, and then re-captures the scene. */
	virtual void UpdateBakedReflectionCaptureTransform(class UReflectionCaptureComponent* Component) {}

	/** 
	 * Allocates reflection captures in the scene's reflection cubemap array and updates them by recapturing the scene.
	 * Existing captures will only be updated.  Must be called from the game thread.
	 */
	virtual void AllocateReflectionCaptures(const TArray<UReflectionCaptureComponent*>& NewBakedCaptures, const TCHAR* CaptureReason, bool bVerifyOnlyCapturing, bool bCapturingForMobile, bool bInsideTick) {}
	virtual void ReleaseReflectionCubemap(UReflectionCaptureComponent* CaptureComponent) {}

	/**
	  * Resets reflection capture data to allow it to be rebuilt from scratch.  Allows shrinking of the number of items in
	  * the capture array, which otherwise only grows.  This can allow the user to solve cases where an out of memory (OOM)
	  * condition prevented captures from being generated.  The user can remove some items or reduce the capture resolution
	  * to fix the issue, and run "Build Reflection Captures" (which calls this function), instead of needing to restart
	  * the editor.  The flag "bOnlyIfOOM" only does the reset if an OOM had occurred.
	  */
	virtual void ResetReflectionCaptures(bool bOnlyIfOOM) {}

	/** True if the scene has any runtime reflection captures registered. Game thread. */
	virtual bool HasRuntimeReflectionCaptures() const { return false; }

	/** Updates the contents of runtime reflection captures and baked reflection captures with queued updates. Game thread. */
	virtual void UpdateReflectionCaptures(bool bInsideTick, const TCHAR* CaptureReason, bool bVerifyOnlyCapturing, bool bCapturingForMobile) {}

	/** True if the scene has pending baked reflection capture updates or runtime captures needing per-tick updates. Game thread. */
	virtual bool HasReflectionCapturesToUpdate() const { return false; }

	/** Enqueue a baked reflection capture for upload/recapture. Game thread. */
	virtual void EnqueueBakedReflectionCaptureUpdate(class UReflectionCaptureComponent* Component) {}

	/** Remove a baked reflection capture from the pending upload/recapture queues (on unregister/destroy). Game thread. */
	virtual void RemoveBakedReflectionCaptureUpdate(class UReflectionCaptureComponent* Component) {}

	/** 
	 * Updates the contents of the given sky capture by rendering the scene. 
	 * This must be called on the game thread. Results are written on the render thread; OutColorScale receives SpecifiedCubemapColorScale, null disables it.
	 */
	virtual void UpdateSkyCaptureContents(const USkyLightComponent* CaptureComponent, bool bCaptureEmissiveOnly, UTextureCube* SourceCubemap, const TRefCountPtr<FSkyLightCaptureResult>& OutResult, const TRefCountPtr<FSkyLightColorScale>& OutColorScale, TArray<FFloat16Color>* OutRadianceMap) {}

	virtual void AddPlanarReflection(class UPlanarReflectionComponent* Component) {}
	virtual void RemovePlanarReflection(class UPlanarReflectionComponent* Component) {}
	virtual void UpdatePlanarReflectionTransform(UPlanarReflectionComponent* Component) {}

	/** 
	* Updates the contents of the given scene capture by rendering the scene. 
	* This must be called on the game thread.
	*/
	virtual void UpdateSceneCaptureContents(class USceneCaptureComponent2D* CaptureComponent, class ISceneRenderBuilder& SceneRenderBuilder) {}
	virtual void UpdateSceneCaptureContents(class USceneCaptureComponentCube* CaptureComponent, class ISceneRenderBuilder& SceneRenderBuilder) {}
	virtual void UpdatePlanarReflectionContents(class UPlanarReflectionComponent* CaptureComponent, const class FViewFamilyRenderInputs& MainRenderInputs, class ISceneRenderBuilder& SceneRenderBuilder) {}

	virtual void AddPrecomputedLightVolume(const class FPrecomputedLightVolume* Volume) {}
	virtual void RemovePrecomputedLightVolume(const class FPrecomputedLightVolume* Volume) {}

	virtual bool HasPrecomputedVolumetricLightmap_RenderThread() const { return false; }
	virtual void AddPrecomputedVolumetricLightmap(const class FPrecomputedVolumetricLightmap* Volume, bool bIsPersistentLevel) {}
	virtual void RemovePrecomputedVolumetricLightmap(const class FPrecomputedVolumetricLightmap* Volume) {}

	/** Add a runtime virtual texture object to the scene. */
	virtual void AddRuntimeVirtualTexture(URuntimeVirtualTextureComponent* Component) {}
	/** Removes a runtime virtual texture object from the scene. */
	virtual void RemoveRuntimeVirtualTexture(URuntimeVirtualTextureComponent* Component) {}
	/* Get the bitmasks describing which virtual texture objects will hide the associated primitives. */
	virtual void GetRuntimeVirtualTextureHidePrimitiveMask(uint8& bHideMaskEditor, uint8& bHideMaskGame) const {}
	
	/** 
	 * Invalidates pages in a runtime virtual texture object. 
	 * @param Component RVT component containing the runtime virtual texture to invalidate
	 * @param WorldBounds World-space bounds of the area of the runtime virtual texture to invalidate
	 * @param InvalidatePriority Ensures the corresponding pages get processed in priority. This allows increased responsiveness when 
	 *  there are more pages being updated than can be handled in a given frame (when throttling) 
	 */
	virtual void InvalidateRuntimeVirtualTexture(URuntimeVirtualTextureComponent* Component, FBoxSphereBounds const& WorldBounds, EVTInvalidatePriority InvalidatePriority) {}

	/** Request preload of an area of a runtime virtual texture at a given mip level. */
	virtual void RequestPreloadRuntimeVirtualTexture(class URuntimeVirtualTextureComponent* Component, FBoxSphereBounds const& WorldBounds, int32 Level) {}

	/** Mark scene as needing to restart path tracer accumulation. */
	virtual void InvalidatePathTracedOutput(PathTracing::EInvalidateReason InvalidateReason = PathTracing::EInvalidateReason::Uncategorized) {}

	/**  Invalidates Lumen surface cache and forces it to be refreshed. Useful to make material updates more responsive. */
	virtual void InvalidateLumenSurfaceCache_GameThread(UPrimitiveComponent* Component) {}

	/** 
	 * Retrieves primitive uniform shader parameters that are internal to the renderer. 
	 * NOTE: prefer BuildPrimitiveUniformShaderParameters_RenderThread since it is more efficient and general.
	 */
	virtual void GetPrimitiveUniformShaderParameters_RenderThread(const FPrimitiveSceneInfo* PrimitiveSceneInfo, bool& bHasPrecomputedVolumetricLightmap, FMatrix& PreviousLocalToWorld, int32& SingleCaptureIndex, bool& OutputVelocity) const = 0;

	/**
	 * Sets up primitive uniform shader parameters that are internal to the renderer.
	 */
	virtual void BuildPrimitiveUniformShaderParameters_RenderThread(const FPrimitiveSceneInfo* PrimitiveSceneInfo, FPrimitiveUniformShaderParametersBuilder& Builder) const = 0;
	 
	/** Sets the precomputed visibility handler for the scene, or NULL to clear the current one. */
	virtual void SetPrecomputedVisibility(const class FPrecomputedVisibilityHandler* PrecomputedVisibilityHandler) {}

	/** Sets the precomputed volume distance field for the scene, or NULL to clear the current one. */
	virtual void SetPrecomputedVolumeDistanceField(const class FPrecomputedVolumeDistanceField* PrecomputedVolumeDistanceField) {}

	/** Update render states that possibly cached inside renderer, like mesh draw commands. More lightweight than re-registering the scene proxy. */
	virtual void UpdateCachedRenderStates(class FPrimitiveSceneProxy* SceneProxy) {}

	/** Records that Primitive baked a fallback render proxy for the proxy-less material instance, or queues its rebuild directly if the instance materialized meanwhile; consumed by IRendererModule::NotifyMaterialFallbackProxiesMaterialized. Callable from the parallel static-mesh bake. */
	virtual void AddMaterialFallbackProxyDependency(const class UMaterialInstance* MaterialInstance, FPrimitiveSceneInfo* Primitive) {}
	
	/** Updates the selected state values that might be cached inside the renderer */
	virtual void UpdatePrimitiveSelectedState_RenderThread(const FPrimitiveSceneInfo* PrimitiveSceneInfo, bool bIsSelected) {}

	/** Updates the velocity state values that might be cached inside the renderer */
	virtual void UpdatePrimitiveVelocityState_RenderThread(FPrimitiveSceneInfo* PrimitiveSceneInfo, bool bIsBeingMoved) {}

	/** 
	 * Adds a new exponential height fog component to the scene
	 * 
	 * @param FogComponent - fog component to add
	 */	
	virtual void AddExponentialHeightFog(uint64 Id, const FExponentialHeightFogDynamicState& State) = 0;
	/** 
	 * Removes a exponential height fog component from the scene
	 * 
	 * @param FogComponent - fog component to remove
	 */	
	virtual void RemoveExponentialHeightFog(uint64 Id) = 0;
	/**
	 * @return True if there are any exponential height fog potentially enabled in the scene
	 */
	virtual bool HasAnyExponentialHeightFog() const = 0;

	/** Adds an ambient lighting volume with a render state to the runtime capture budget, or removes it. Game thread. */
	virtual void RegisterAmbientLightingVolumeCapture(class UAmbientLightingVolumeComponent& Component) = 0;
	virtual void UnregisterAmbientLightingVolumeCapture(class UAmbientLightingVolumeComponent& Component) = 0;

	/**
	 * Returns the scene's unique info if it exists
	 */
	virtual FSkyAtmosphereRenderSceneInfo* GetSkyAtmosphereSceneInfo() = 0;
	virtual const FSkyAtmosphereRenderSceneInfo* GetSkyAtmosphereSceneInfo() const = 0;

	virtual IAnimBankTransformProvider* GetAnimBankTransformProvider() = 0;
	virtual IAnimRuntimeTransformProvider* GetAnimRuntimeTransformProvider() = 0;
	virtual IAnimSequenceTransformProvider* GetAnimSequenceTransformProvider() = 0;
	virtual ISkinningSceneExtension* GetSkinningSceneExtension() = 0;

	/**
	 * Adds a hair strands proxy to the scene
	 *
	 * @param Proxy - the hair strands proxy
	 */
	virtual void AddHairStrands(FHairStrandsInstance* Proxy) = 0;

	/**
	 * Removes a hair strands proxy to the scene
	 *
	 * @param Proxy - the hair strands proxy
	 */
	virtual void RemoveHairStrands(FHairStrandsInstance* Proxy) = 0;

	/**
	 * Return the IES profile index corresponding to the local light proxy
	 *
	 * @param Proxy - the local light proxy
	 * @param Out - the light parameters which will be filled with the IES profile  index information
	 */
	virtual void GetLightIESAtlasSlot(const FLightSceneProxy* Proxy, FLightRenderParameters* Out) = 0;

	/**
	 * Return the rect. light atlas slot information corresponding to the rect light proxy
	 *
	 * @param Proxy - the rect light proxy
	 * @param Out - the light parameters which will be filled with the rect light atlas information
	 */
	virtual void GetRectLightAtlasSlot(const FRectLightSceneProxy* Proxy, FLightRenderParameters* Out) = 0;

	/**
	 * Set the physics field scene proxy to the scene
	 *
	 * @param PhysicsFieldSceneProxy - the physics field scene proxy
	 */
	virtual void SetPhysicsField(class FPhysicsFieldSceneProxy* PhysicsFieldSceneProxy) = 0;

	/**
	 * Reset the physics field scene proxy
	 */
	virtual void ResetPhysicsField() = 0;

	/**
	 * Returns the scene's unique info if it exists
	 */
	virtual FVolumetricCloudRenderSceneInfo* GetVolumetricCloudSceneInfo() = 0;
	virtual const FVolumetricCloudRenderSceneInfo* GetVolumetricCloudSceneInfo() const = 0;

	/**
	 * Adds a wind source component to the scene.
	 * @param WindComponent - The component to add.
	 */
	virtual void AddWindSource(class UWindDirectionalSourceComponent* WindComponent) = 0;
	/**
	 * Removes a wind source component from the scene.
	 * @param WindComponent - The component to remove.
	 */
	virtual void RemoveWindSource(class UWindDirectionalSourceComponent* WindComponent) = 0;
	/**
	 * Update a wind source component from the scene.
	 * @param WindComponent - The component to update.
	 */
	virtual void UpdateWindSource(class UWindDirectionalSourceComponent* WindComponent) = 0;
	/** Accesses wind parameters safely for game thread applications.  OutDirection is wind direction * strength. */
	virtual void GetWindParameters_GameThread(const FVector& Position, FVector& OutDirection, float& OutSpeed, float& OutMinGustAmt, float& OutMaxGustAmt) const = 0;

	/** 
	 * Adds a SpeedTree wind computation object to the scene.
	 * @param StaticMesh - The SpeedTree static mesh whose wind to add.
	 */
	virtual void AddSpeedTreeWind(class FVertexFactory* VertexFactory, const class UStaticMesh* StaticMesh) = 0;

	/** 
	 * Removes a SpeedTree wind computation object to the scene.
	 * @param StaticMesh - The SpeedTree static mesh whose wind to remove.
	 */
	virtual void RemoveSpeedTreeWind_RenderThread(class FVertexFactory* VertexFactory, const class UStaticMesh* StaticMesh) = 0;

	/** Ticks the SpeedTree wind object and updates the uniform buffer. */
	virtual void UpdateSpeedTreeWind(double CurrentTime) = 0;

	// FPrimtiveDesc version for primitive/light scene interactions
	virtual void AddPrimitive(FPrimitiveSceneDesc* Primitive) = 0;
	virtual void ReleasePrimitive(FPrimitiveSceneDesc* Primitive) = 0;

	virtual void BatchAddPrimitives(TArrayView<FPrimitiveSceneDesc*> InPrimitives) = 0;
	virtual void BatchReleasePrimitives(TArrayView<FPrimitiveSceneDesc*> InPrimitives) = 0;

	/** Removes primitives moved out of their owners (UE::StateStream::Primitive::MakeProxyRelease), in one batch: destroys each proxy's
	 *  resources and decrements its attachment counter, then deletes the proxy once the renderer removed the primitive. Use
	 *  UE::StateStream::Primitive::ReleaseSceneProxy, which opens the write scope off the game thread and releases the entities
	 *  after this. */
	virtual void BatchRemovePrimitives(TConstArrayView<FPrimitiveProxyRelease> InPrimitives) = 0;
	
	virtual void UpdatePrimitivesIsDrawn_RenderThread(TArrayView<FPrimitiveSceneProxy*> PrimitiveSceneProxies, bool bIsDrawn) = 0;

	/**
	 * Release this scene and remove it from the rendering thread
	 */
	virtual void Release() = 0;
	/**
	 * Retrieves the lights interacting with the passed in primitive and adds them to the out array.
	 *
	 * @param	Primitive				Primitive to retrieve interacting lights for
	 * @param	RelevantLights	[out]	Array of lights interacting with primitive
	 */
	virtual void GetRelevantLights( UPrimitiveComponent* Primitive, TArray<const ULightComponent*>* RelevantLights ) const = 0;

	/**
	 * Retrieves the number of lights interacting with the passed in primitive.
	 *
	 * @param	Primitive				Primitive to retrieve interacting lights for
	 */
	virtual int32 GetRelevantLightCount(UPrimitiveComponent* Primitive) const = 0;

	/**
	 * Get the optional UWorld that is associated with this scene
	 * 
	 * @return UWorld instance used by this scene
	 */
	virtual class UWorld* GetWorld() const = 0;

	/** The time of the world's current tick, or the time since application start when the scene has no world. Game thread only. */
	UE_API FGameTime GetTickTime() const;
	
	/**
	 * Return the scene to be used for rendering. Note that this can return null if rendering has
	 * been disabled!
	 */
	virtual FScene* GetRenderScene() = 0;
	virtual const FScene* GetRenderScene() const = 0;

	virtual void OnWorldCleanup()
	{
	}
	virtual void UpdateSceneSettings(AWorldSettings* WorldSettings) {}

	/**
	* Gets the GPU Skin Cache system associated with the scene.
	*/
	virtual class FGPUSkinCache* GetGPUSkinCache()
	{
		return nullptr;
	}

	virtual class FSkeletalMeshUpdater* GetSkeletalMeshUpdater()
	{
		return nullptr;
	}

	/**
	 * Gets the compute work scheduler objects associated with the scene.
	 */
	virtual void GetComputeTaskWorkers(TArray<class IComputeTaskWorker*>& OutWorkers) const {}

	/**
	 * Sets the FX system associated with the scene.
	 */
	virtual void SetFXSystem( class FFXSystemInterface* InFXSystem ) = 0;

	/**
	 * Get the FX system associated with the scene.
	 */
	virtual class FFXSystemInterface* GetFXSystem() = 0;

	virtual void DumpUnbuiltLightInteractions( FOutputDevice& Ar ) const { }

	/** Updates the scene's list of parameter collection id's and their uniform buffers. */
	virtual void UpdateParameterCollections(const TArray<class FMaterialParameterCollectionInstanceResource*>& InParameterCollections) {}

	/**
	 * Exports the scene.
	 *
	 * @param	Ar		The Archive used for exporting.
	 **/
	virtual void Export( FArchive& Ar ) const
	{}

	/**
	 * Shifts scene data by provided delta
	 * Called on world origin changes
	 * 
	 * @param	InOffset	Delta to shift scene by
	 */
	virtual void ApplyWorldOffset(const FVector& InOffset) {}

	/**
	 * Notification that level was added to a world
	 * 
	 * @param	InLevelName		Level name
	 */
	virtual void OnLevelAddedToWorld(const FName& InLevelName, UWorld* InWorld, bool bIsLightingScenario) {}
	virtual void OnLevelRemovedFromWorld(const FName& InLevelName, UWorld* InWorld, bool bIsLightingScenario) {}

	/**
	 * @return True if there are any lights in the scene
	 */
	virtual bool HasAnyLights() const = 0;

	/** Counts the visible lights for HasAnyLights on the game thread, as they register (positive) and unregister (negative):
	 *  the renderer only adds and removes them at a later scene update. */
	virtual void AdjustVisibleLights(int32 LightDelta) {}

	virtual bool IsEditorScene() const { return false; }

	virtual void UpdateEarlyZPassMode() {}

	static UE_API EShadingPath GetShadingPath(ERHIFeatureLevel::Type InFeatureLevel);

	EShadingPath GetShadingPath() const
	{
		return GetShadingPath(GetFeatureLevel());
	}

#if WITH_EDITOR
	UE_DEPRECATED(6.0, "The dedicated Pixel Inspector pass was removed; sampling is done by a scene view extension (see PixelInspectorSubsystem). This call does nothing.")
	virtual bool InitializePixelInspector(FRenderTarget* BufferFinalColor, FRenderTarget* BufferSceneColor, FRenderTarget* BufferDepth, FRenderTarget* BufferHDR, FRenderTarget* BufferA, FRenderTarget* BufferBCDEF, int32 BufferIndex)
	{
		return false;
	}

	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	UE_DEPRECATED(6.0, "The dedicated Pixel Inspector pass was removed; sampling is done by a scene view extension (see PixelInspectorSubsystem). This call does nothing.")
	virtual bool AddPixelInspectorRequest(class FPixelInspectorRequest *PixelInspectorRequest)
	{
		return false;
	}
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif //WITH_EDITOR

	virtual void StartFrame() {}
	virtual void EndFrame(FRHICommandListImmediate& RHICmdList, const FGameTime& Time) {}
	virtual uint32 GetFrameNumber() const { return 0; }
	virtual void IncrementFrameNumber() {}

	virtual void UpdateCachedRayTracingState(class FPrimitiveSceneProxy* SceneProxy) {}

	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	UE_DEPRECATED(6.0, "EPrimitiveDirtyRayTracingState is no longer used.")
	virtual void UpdateCachedRayTracingState(class FPrimitiveSceneProxy* SceneProxy, EPrimitiveDirtyRayTracingState PrimitiveDirtyState)
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
	{
		UpdateCachedRayTracingState(SceneProxy);
	}

	/** Notifies the renderer that the primitive's lighting channel mask changed, so cached state embedding it is refreshed. */
	virtual void UpdateCachedLightingChannelMask(FPrimitiveSceneInfo& PrimitiveSceneInfo) {}

	virtual bool RequestGPUSceneUpdate(FPrimitiveSceneInfo& PrimitiveSceneInfo, EPrimitiveDirtyState PrimitiveDirtyState) { return false; }
	virtual bool RequestUniformBufferUpdate(FPrimitiveSceneInfo& PrimitiveSceneInfo) { return false; }
	/** Bakes the primitive's static meshes again (DrawStaticElements) in the next scene update, for state the baked mesh batches captured, such as section materials. Call from render commands. */
	virtual void RequestStaticMeshRebuild(FPrimitiveSceneInfo& PrimitiveSceneInfo) {}

	virtual void ReloadNaniteFixedFunctionBins() {}

	/** Contains settings used to construct scene view for custom render pass during the renderer construction. */
	struct FCustomRenderPassRendererInput
	{
		FCustomRenderPassRendererInput()
			: EngineShowFlags(ESFIM_Game)
		{
			EngineShowFlags.DisableFeaturesForUnlit();
		}

		/** Data used to construct scene view for the custom render pass. */
		FVector ViewLocation;
		FMatrix ViewRotationMatrix;
		FMatrix ProjectionMatrix;
		TSet<FPrimitiveComponentId> HiddenPrimitives;
		TOptional<TSet<FPrimitiveComponentId>> ShowOnlyPrimitives;
		FEngineShowFlags EngineShowFlags;
		FSceneViewOwner ViewActor;
		class FSceneViewStateInterface* ViewStateInterface = nullptr;
		int32 PostVolumeUserFlags = 0;						// UserFlags from Post Process Volume, used if bOverridesPostVolumeUserFlags set, allows per-view material overrides
		bool bIsSceneCapture = false;
		bool bUseMainViewFamilyShowFlags = false;			// Custom render pass should use flags from main view family, rather than ones in this structure
		bool bOverridesPostVolumeUserFlags = false;			// Use PostVolumeUserFlags, instead of flags from main view family

		class FCustomRenderPassBase* CustomRenderPass = nullptr;
	};

	/** Enqueues a new custom render pass to execute the next time this scene is rendered by ANY scene renderer. It will be immediately removed from the scene afterwards. */
	virtual bool AddCustomRenderPass(const FSceneViewFamily* ViewFamily, const FCustomRenderPassRendererInput& CustomRenderPassInput) { return false; }

	/**
	 * Read-only access to the "Engine" Scene primitive data to allow backwards compatible reading of primitive data in modules other than Renderer.
	 */
	const FScenePrimitiveDataEngine& GetPrimitiveData() const { check(ScenePrimitiveDataEngineImpl); return *ScenePrimitiveDataEngineImpl; }

protected:
	/**
	 * Note: the InScenePrimitiveDataEngineImpl must have a lifetime that is >= that of the scene interface (intended use is a derived member in e.g., FScene).
	 */
	UE_API void InitializeScenePrimitiveDataEngineImpl(const FScenePrimitiveDataEngine* InScenePrimitiveDataEngineImpl);

	virtual ~FSceneInterface() = default;

	friend class FSceneViewStateReference;

private:
	// Abstract implementation, internal to the renderer 
	const FScenePrimitiveDataEngine* ScenePrimitiveDataEngineImpl = nullptr;
};

/** Allocates the no-op scene used wherever there is nothing to render: dedicated servers, commandlets and null-RHI processes. */
UE_API FSceneInterface* CreateNullScene(UWorld* World, bool bCreateFXSystem);

#undef UE_API
