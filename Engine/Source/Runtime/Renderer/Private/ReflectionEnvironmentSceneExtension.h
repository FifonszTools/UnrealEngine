// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AmbientLightingVolumeCaptureId.h"
#include "Containers/SparseArray.h"
#include "Hash/xxhash.h"
#include "Math/DoubleFloat.h"
#include "Math/Sphere.h"
#include "ScenePrimitiveId.h"
#include "RenderResource.h"
#include "RHIResources.h"
#include "RendererInterface.h"
#include "SceneExtensions.h"
#include "SceneLightId.h"
#include "SceneManagement.h"
#include "SceneUniformBuffer.h"
#include "ScenePrivateBase.h"
#include "ShaderParameterMacros.h"
#include "StateStream/StateStreamTypes.h"
#include "Templates/UniquePtr.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

class ASceneCaptureCube;
class FAmbientLightingVolumeSceneProxy;
class FPlanarReflectionSceneProxy;
class FPrimitiveSceneInfo;
class FReflectionCaptureData;
class FReflectionCaptureProxy;
class FReflectionCaptureProxyBase;
class FReflectionCaptureShaderData;
class FScene;
class FSceneRenderer;
class FSceneTextureParameters;
class FSceneViewFamily;
class FViewInfo;
class FInstanceCullingManager;
class FRDGExternalAccessQueue;
class FSkyDiffuseLightingParameters;
class FSkyLightCaptureResult;
class FSkyLightColorScale;
class FSkyLightSceneProxy;
class FTexture;
class UAmbientLightingVolumeComponent;
class USkyLightComponent;
class UTextureCube;
class UPlanarReflectionComponent;
class UReflectionCaptureComponent;
struct FAmbientLightingVolumeRenderData;

namespace UE::StateStream::AmbientLightingVolume { struct FEntity; }

/** Each entity binds its index in FReflectionEnvironmentSceneExtension::StreamAmbientLightingVolumes. */
DECLARE_STATE_STREAM_SCENE_DATA_ID(UE::StateStream::AmbientLightingVolume::FEntity, int32);

namespace UE::Renderer::Private::SkyLightTests
{
	class FSkyLightTestWorld;
}

/** Rendering resource class that manages a cubemap array for reflections. */
class FReflectionEnvironmentCubemapArray : public FRenderResource
{
public:

	FReflectionEnvironmentCubemapArray(EShaderPlatform InShaderPlatform)
		: FRenderResource(InShaderPlatform)
		, MaxCubemaps(0)
		, NumReservedCubemaps(0)
		, CubemapSize(0)
	{}

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	virtual void ReleaseRHI() override;

	/**
	 * Updates the maximum number of cubemaps that this array is allocated for.
	 * This reallocates the resource but does not copy over the old contents.
	 * InMaxCubemaps is the total slice count (regular + reserved); InNumReserved is the count of slots reserved
	 * at the tail for runtime-reflection-capture refresh blends (see r.ReflectionCapture.Runtime.RefreshBlendSlots).
	 */
	void UpdateMaxCubemaps(uint32 InMaxCubemaps, uint32 InNumReserved, int32 CubemapSize);

	/**
	* Updates the maximum number of cubemaps that this array is allocated for.
	* This reallocates the resource and copies over the old contents, preserving indices.
	* IndexRemapping is keyed by regular slot index 0..OldMaxRegularCubemaps, while ReservedTailRemapping is keyed by reserved
	* slot index 0..OldNumReservedCubemaps, or -1 if an element is discarded due to shrink of the number reserved.
	*/
	void ResizeCubemapArrayGPU(uint32 InMaxCubemaps, uint32 InNumReserved, int32 CubemapSize, const TArray<int32>& IndexRemapping, const TArray<int32>& ReservedTailRemapping);

	int32 GetMaxCubemaps() const { return MaxCubemaps; }
	int32 GetMaxRegularCubemaps() const { return (int32)MaxCubemaps - (int32)NumReservedCubemaps; }
	int32 GetNumReservedCubemaps() const { return (int32)NumReservedCubemaps; }
	int32 GetCubemapSize() const { return CubemapSize; }
	bool IsValid() const { return IsValidRef(ReflectionEnvs); }
	const TRefCountPtr<IPooledRenderTarget>& GetRenderTarget() const { return ReflectionEnvs; }
	void Reset();

protected:
	uint32 MaxCubemaps;

	// Number of slots at the tail of the cubemap array reserved as RuntimeRefreshBlendSlots blend sources.
	// Regular capture allocations live in [0, MaxCubemaps - NumReservedCubemaps); the reserved tail occupies
	// [MaxCubemaps - NumReservedCubemaps, MaxCubemaps).
	uint32 NumReservedCubemaps;

	int32 CubemapSize;
	TRefCountPtr<IPooledRenderTarget> ReflectionEnvs;

	void ReleaseCubeArray();
};

/** Per-component reflection capture state that needs to persist through a re-register. */
class FCaptureComponentSceneState
{
public:
	/** Index of the cubemap in the array for this capture component. */
	int32 CubemapIndex;

	float AverageBrightness;

	/**
	 * False until the cubemap slot has valid rendered content for the current activation of this component.  While false, the capture
	 * is excluded from SortedCaptures so shaders don't sample a stale slot.  Reset when the budget system (re)activates a runtime capture,
	 * and set once the scene capture's final face has been copied into the cubemap array (or baked data has been uploaded).
	 */
	bool bRenderedForShading;

	/**
	 * Render-thread mirror of UAmbientLightingVolumeComponent's fade state.  The current blend value is evaluated each frame from these
	 * fields plus r.ReflectionCapture.Runtime.FadeInTime, and written into the uniform buffer's CaptureProperties.a.  Defaults (1,1,0)
	 * mean "steady at 1" -- no fade in or out.
	 */
	float FadeStartValue;
	float FadeTargetValue;
	double FadeStartTime;

	/** SpecifiedCubemap volumes only: the FReflectionEnvironmentSceneData::SharedCubemapSlots entry this state references. */
	FXxHash64 SharedCubemapHash;

	FCaptureComponentSceneState(int32 InCubemapIndex) :
		CubemapIndex(InCubemapIndex),
		AverageBrightness(0.0f),
		bRenderedForShading(false),
		FadeStartValue(1.0f),
		FadeTargetValue(1.0f),
		FadeStartTime(0.0)
	{}

	/** Compute the current fade value for the supplied time and fade duration.  Matches UAmbientLightingVolumeComponent::ComputeCurrentRuntimeCaptureFade. */
	float ComputeCurrentFade(double Now, float Duration) const;

	bool operator==(const FCaptureComponentSceneState& Other) const
	{
		return CubemapIndex == Other.CubemapIndex;
	}
};

// Subset of FReflectionCaptureSortData, to support separate sorting of the key by itself.
struct FReflectionCaptureSortKey
{
	FXxHash64 Guid;
	float Radius;

	bool operator<(const FReflectionCaptureSortKey& Other) const
	{
		if (Radius != Other.Radius)
		{
			return Radius < Other.Radius;
		}
		else
		{
			return Guid < Other.Guid;
		}
	}

	bool operator!=(const FReflectionCaptureSortKey& Other) const
	{
		return Guid != Other.Guid || Radius != Other.Radius;
	}
};

struct FReflectionCaptureSortData : FReflectionCaptureSortKey
{
	FDFVector3 Position;
	FMatrix44f InverseTransform;
	int32 CubemapIndex;
	FVector4f CaptureProperties;
	FVector4f CaptureScales;
	FVector4f CaptureOffsetAndAverageBrightness;
	FVector4f CaptureCullDistanceParams = FVector4f::Zero();
	FReflectionCaptureProxyBase* CaptureProxy;
	float FadeAlpha;

	// Packed smooth blend data written into PositionLow.w:
	// Integer part = source cubemap array index, fractional part = blend alpha (1=full source, 0=full new).
	// A value of 0 means no active blend.
	float SmoothBlendEncoded = 0.0f;
};


struct FReflectionCaptureCacheEntry
{
	int32 RefCount;
	FCaptureComponentSceneState SceneState;
};


struct FReflectionCaptureCache
{
public:

	const FCaptureComponentSceneState* Find(const FGuid& MapBuildDataId) const;
	FCaptureComponentSceneState* Find(const FGuid& MapBuildDataId);

	const FCaptureComponentSceneState* Find(const UReflectionCaptureComponent* Component) const;
	FCaptureComponentSceneState* Find(const UReflectionCaptureComponent* Component);
	const FCaptureComponentSceneState& FindChecked(const UReflectionCaptureComponent* Component) const;
	FCaptureComponentSceneState& FindChecked(const UReflectionCaptureComponent* Component);

	FCaptureComponentSceneState& Add(const UReflectionCaptureComponent* Component, const FCaptureComponentSceneState& Value);
	FCaptureComponentSceneState* AddReference(const UReflectionCaptureComponent* Component);
	bool Remove(const UReflectionCaptureComponent* Component);
	int32 Prune(const TSet<FGuid> KeysToKeep, TArray<int32>& ReleasedIndices);

	int32 GetKeys(TArray<FGuid>& OutKeys) const;
	int32 GetKeys(TSet<FGuid>& OutKeys) const;

	void Empty();

protected:

	bool RemapRegisteredComponentMapBuildDataId(const UReflectionCaptureComponent* Component);
	void RegisterComponentMapBuildDataId(const UReflectionCaptureComponent* Component);
	void UnregisterComponentMapBuildDataId(const UReflectionCaptureComponent* Component);

	// Different map build data id of a capture might share the same capture component while editing (e.g., when they move).
	// need to replace it with the new one.
	TMap<const UReflectionCaptureComponent*, FGuid> RegisteredComponentMapBuildDataIds;

	TMap<FGuid, FReflectionCaptureCacheEntry> CaptureData;
};

/** A directional light cascade in the timesliced runtime capture shadow atlas. */
struct FReflectionEnvironmentCachedShadow
{
	/** The projection the atlas depth was rendered with; reused on later timeslices so sampling matches the stored depth. */
	FWholeSceneProjectedShadowInitializer Initializer;
	uint32 X = 0;
	uint32 Y = 0;
	bool bAllocated = false;
};

struct FReflectionEnvironmentCachedShadowAtlas
{
	TRefCountPtr<IPooledRenderTarget> AtlasRenderTarget;
	FIntPoint AtlasSize = { 0, 0 };
	uint32 TimesliceAtlasFrame = 0;
	bool TimesliceAtlasFailed = false;							// Set to true if a valid shadow in the atlas couldn't be found
};

/** Scene state used to manage the reflection environment feature. */
class FReflectionEnvironmentSceneData
{
public:

	/**
	 * Set to true for one frame whenever RegisteredReflectionCaptures or the transforms of any registered reflection proxy has changed,
	 * Which allows one frame to update cached proxy associations.
	 */
	bool bRegisteredReflectionCapturesHasChanged;

	/** Set to true for one frame whenever Scene's Skylight changes. Which allows one frame to RequestStaticMeshUpdate for the Scene's Primitives.*/
	bool bSkylightHasChanged;

	/** True if AllocatedReflectionCaptureState has changed. Allows to update cached single capture id. */
	bool AllocatedReflectionCaptureStateHasChanged;

	/** The rendering thread's list of visible reflection captures in the scene, both baked and runtime. */
	TArray<FReflectionCaptureProxyBase*> RegisteredReflectionCaptures;
	TArray<FSphere> RegisteredReflectionCapturePositionAndRadius;

	/**
	 * Cubemap array resource which contains the captured scene for each reflection capture.
	 * This is indexed by the value of AllocatedReflectionCaptureState.CaptureIndex.
	 */
	FReflectionEnvironmentCubemapArray CubemapArray;

	/** Rendering thread map from reflection capture components (baked captures) to scene state. This allows storage of RT state that needs to persist through a component re-register. */
	FReflectionCaptureCache AllocatedReflectionCaptureState;

	/** Rendering thread map from ambient lighting volumes (runtime captures), by FAmbientLightingVolumeSceneProxy::Id, to scene state. We can use a simple map since we don't need to track baked data. */
	TMap<FAmbientLightingVolumeCaptureId, FCaptureComponentSceneState> AllocatedAmbientLightingVolumeState;

	/** A cubemap array slot shared by SpecifiedCubemap volumes with equal SharedCubemapHash. */
	struct FSharedCubemapSlot
	{
		int32 CubemapIndex = INDEX_NONE;

		/** Keys into AllocatedAmbientLightingVolumeState. */
		TArray<FAmbientLightingVolumeCaptureId> Members;

		/** True once the cubemap has been filled, including diffuse calculation if the capture is using diffuse. */
		bool bFilled = false;
	};

	/** Render thread map of shared SpecifiedCubemap slots.  Member states hold the slot's CubemapIndex. */
	TMap<FXxHash64, FSharedCubemapSlot> SharedCubemapSlots;

	/** Rendering bitfield to track cubemap slots used. Needs to kept in sync with AllocatedReflectionCaptureState and AllocatedAmbientLightingVolumeState. */
	TBitArray<> CubemapArraySlotsUsed;

	/** Sorted scene reflection captures for upload to the GPU. */
	TArray<FReflectionCaptureSortData> SortedCaptures;
	int32 NumBoxCaptures;
	int32 NumSphereCaptures;

	// Uniforms buffers with a sorted captures
	TUniformBufferRef<FReflectionCaptureShaderData> ReflectionCaptureUniformBuffer;
	FShaderResourceViewRHIRef MobileReflectionCaptureData;

	/**
	 * As a mobile renderer optimization, when reflection captures change, we need to selectively update only primitives that are affected by the
	 * change.  Previously, a full primitive scene info and subsequent mesh draw command invalidation would occur for every static mesh, on any
	 * type of reflection capture edit.  This can drop the frame rate to low single digits depending on the complexity of scene loaded, and make
	 * dragging or slider adjusting values impossible.
	 *
	 * The cases where static meshes need to be updated on reflection capture changes for mobile are threefold.  First, a uniform buffer is referenced
	 * by static mesh draw calls, which contains a pointer to the texture for reflection captures that have a user defined texture, and settings for
	 * intensity and blending.  The proxy and its uniform buffer are recreated whenever a reflection capture is modified, and references need to be
	 * updated to the new uniform buffer.  Second, a reflection capture index, into the sorted reflection capture array, is stored on each primitive.
	 * The sort order can change if the capture is resized to a point where its radius changes relative to another capture, as radius is part of the
	 * sort key.  Finally, a change to the size or transform of a capture can cause it to intersect or no longer intersect a given primitive.
	 *
	 * Any static mesh that references, or previously referenced, a changed reflection capture needs to be updated.  A flag on the primitive
	 * scene proxy tracks whether its cached reflection capture has been modified.  Note that any property edit besides a transform will remove and
	 * recreate the render proxy, so we can just handle property changes in "remove".  Transform changes only matter for cases where a capture is newly
	 * or no longer intersected, which is detected in the call to CacheReflectionCaptures, which is run on all primitives regardless of their flags.
	 *
	 * Handling sort order changes is done by caching the previous sort order keys during a change, so it can be compared with the current sort order.
	 * On a sort order change, all primitives referencing ANY capture need to be updated, since their indices may have changed, even if they are not
	 * the specifically edited reflection capture.
	 */
	TArray<FReflectionCaptureSortKey> PreChangeSortOrder;

	/**
	 * Game thread list of reflection components (baked captures) that have been allocated in the cubemap array.
	 * These are not necessarily all visible or being rendered, but their scene state is stored in the cubemap array.
	 */
	TSparseArray<UReflectionCaptureComponent*> AllocatedReflectionCapturesGameThread;

	/**
	 * Game thread set of ambient lighting volume components (runtime captures) that have been allocated in the cubemap array.
	 * Only includes runtime captures which are active in our budget (see r.ReflectionCapture.Runtime.Budget, Activate/DeactivateRuntimeReflectionCapture).
	 * Uses a set rather than an array so we can check if a capture is active with Contains(AmbientLightingVolumeComponent) in O(1).
	 */
	TSet<UAmbientLightingVolumeComponent*> AllocatedAmbientLightingVolumesGameThread;

	/** Number of cubemap array slots needed by AllocatedAmbientLightingVolumesGameThread, counting each SharedCubemapHash once. */
	int32 GetNumAmbientLightingVolumeSlotsGameThread() const;

	/**
	 * Queue of baked reflection capture components pending upload/recapture, drained each tick by
	 * FScene::UpdateReflectionCaptures. Guarded by a lock because enqueues can come from async worker
	 * threads during parallel component registration (CreateRenderState_Concurrent).
	 */
	TArray<UReflectionCaptureComponent*> BakedReflectionCapturesToUpdate;
	FCriticalSection BakedReflectionCapturesToUpdateLock;

	/** Game thread tracking of what size this scene has allocated for the cubemap array. */
	int32 MaxAllocatedReflectionCubemapsGameThread;

	/** Game thread tracking of what size cubemaps are in the cubemap array. */
	int32 ReflectionCaptureSizeGameThread;

	/**
	 * Game thread tracking of the r.AmbientLightingVolume.DiffuseMipCount last value. INDEX_NONE when not initialised. 
	 * When it changes, every volume contributing diffuse is captured again to respect the new mip layout.
	 */
	int32 AmbientLightingVolumeDiffuseMipCountGameThread;

	int32 DesiredReflectionCaptureSizeGameThread;

	/**
	 * Singleton actor used for runtime captures. A scene capture is used, as these are more optimized than the editor reflection capture logic.
	 * Weak because this struct isn't visible to GC, so a destroyed actor must read as null and be respawned.
	 */
	TWeakObjectPtr<ASceneCaptureCube> RuntimeCaptureActor;

	/** All runtime capture ambient lighting volumes registered as candidates for the budget system. Managed on game thread. */
	TArray<UAmbientLightingVolumeComponent*> RuntimeCaptureBudgetCandidates;

	/**
	 * Specified cubemap-sourced ambient lighting volumes whose cubemap array slot still needs to be filled from their source
	 * asset. Managed on the game thread.
	 */
	TArray<UAmbientLightingVolumeComponent*> PendingCubemapFills;

	/** Data for timesliced runtime reflection captures */
	UAmbientLightingVolumeComponent* RuntimeCaptureTimesliceComponent;		/** Current volume being timesliced (game thread) */
	int32 RuntimeCaptureTimesliceFaceCount_GT;								/** Number of faces rendered so far (game thread) */
	int32 RuntimeCaptureTimesliceFaceCount_RT;								/** Mirror of above (render thread) */
	TRefCountPtr<IPooledRenderTarget> RuntimeCaptureTarget;					/** Cached render target storing cube map faces (render thread) */
	FReflectionEnvironmentCachedShadowAtlas RuntimeCaptureShadows;			/** Cached shadow maps shared for all cube map faces (render thread) */

	/**
	 * State used by the fast-render path to detect teleports and level-load.  RuntimeFastRenderLastCameraLocation stores the previous
	 * frame's camera position so we can measure whether a camera jump counts as a teleport.  bRuntimeFastRenderPendingLevelLoad fires the
	 * initial load burst at startup, then stays false for the lifetime of the scene.
	 */
	FVector RuntimeFastRenderLastCameraLocation;
	bool bRuntimeFastRenderHasLastCameraLocation;
	bool bRuntimeFastRenderPendingLevelLoad;

	/**
	 * One entry per reserved smooth blend source slot in the cubemap array (the reserved tail just past MaxAllocatedReflectionCubemapsGameThread).
	 * Includes the slot index of the source cube map in the array, and the wall-clock time the blend started (negative until the timesliced
	 * capture completes, after which the fade clock starts).  An entry with an invalid OwnerId is free.
	 */
	struct FSmoothBlendEntry
	{
		FAmbientLightingVolumeCaptureId OwnerId;
		int32 SourceCubemapArrayIndex = INDEX_NONE;
		double BlendStartTime = -1.0;
	};
	TArray<FSmoothBlendEntry> RuntimeSmoothBlendSlots;

	FReflectionEnvironmentSceneData(EShaderPlatform InShaderPlatform) :
		bRegisteredReflectionCapturesHasChanged(true),
		bSkylightHasChanged(false),
		AllocatedReflectionCaptureStateHasChanged(false),
		CubemapArray(InShaderPlatform),
		MaxAllocatedReflectionCubemapsGameThread(0),
		ReflectionCaptureSizeGameThread(0),
		AmbientLightingVolumeDiffuseMipCountGameThread(INDEX_NONE),
		DesiredReflectionCaptureSizeGameThread(0),
		RuntimeCaptureTimesliceComponent(nullptr),
		RuntimeCaptureTimesliceFaceCount_GT(0),
		RuntimeCaptureTimesliceFaceCount_RT(0),
		RuntimeFastRenderLastCameraLocation(FVector::ZeroVector),
		bRuntimeFastRenderHasLastCameraLocation(false),
		bRuntimeFastRenderPendingLevelLoad(true)
	{}

	/** Set Data necessary to determine if GPU resources will need future updates */
	void SetGameThreadTrackingData(int32 MaxAllocatedCubemaps, int32 CaptureSize, int32 DesiredCaptureSize);

	/** Do the resources on the GPU match our desired state?  If not, reallocation will be necessary. */
	bool DoesAllocatedDataNeedUpdate(int32 DesiredMaxCubemaps, int32 DesiredCaptureSize) const;

	void ResizeCubemapArrayGPU(uint32 InMaxCubemaps, uint32 InNumReserved, int32 InCubemapSize);

	/** Resets the structure to empty, useful if you want to shrink the allocation. */
	void Reset(FScene* Scene);

	/** Mark reflection captures as changed, also initializing PreChangeSortOrder. */
	void SetRegisteredReflectionCapturesHasChanged();

	/**
	 * Look up the render-thread shading state for a registered capture proxy, baked or runtime.  RegisteredReflectionCaptures is
	 * shared by both producers, but their state stores are not interchangeable: the baked cache keys on the component's
	 * MapBuildDataId (so captures sharing build data share a slot), while volumes key on the component pointer.
	 * Returns null when the capture has no state yet.
	 */
	FCaptureComponentSceneState* FindShadingState(const FReflectionCaptureProxyBase* Proxy);
};

struct FRealTimeSlicedReflectionCapture
{
	FRealTimeSlicedReflectionCapture(){}

	/** We always enforce a complete one the first frame even with time slicing for correct start up lighting.*/
	enum class EFirstFrameState
	{
		INIT = 0,
		FIRST_FRAME = 1,
		BEYOND_FIRST_FRAME = 2,
	} FirstFrameState = EFirstFrameState::INIT;

	/** The current progress of the real time reflection capture when time sliced. */
	int32 State = -1;

	/** The current progress of each sub step of a state capture of the real time reflection capture when time sliced. */
	int32 StateSubStep = 0;

	/** Keeps track of which GPUs have been initialized with a full cube map */
	uint32 GpusWithFullCube = 0;

	/** Keeps track of which GPUs calculations have been done in the frame */
	uint32 GpusHandledThisFrame = 0;

	/** Cache of Frame Number, used to detect first viewfamily */
	uint64 FrameNumber = uint64(-1);
};

BEGIN_SHADER_PARAMETER_STRUCT(FSkyLightSceneParameters, RENDERER_API)
	SHADER_PARAMETER(float, ApplyPrecomputedBentNormalShadowingFlag)
	SHADER_PARAMETER(float, AffectReflectionFlag)
	SHADER_PARAMETER(float, AffectGlobalIlluminationFlag)
	SHADER_PARAMETER(float, VolumetricScatteringIntensity)
END_SHADER_PARAMETER_STRUCT()

DECLARE_SCENE_UB_STRUCT(FSkyLightSceneParameters, SkyLight, RENDERER_API)

struct FSkyLightSceneData
{
	/** Contains the sky env map irradiance as spherical harmonics. */
	TRefCountPtr<FRDGPooledBuffer> SkyIrradianceEnvironmentMap;

	TRefCountPtr<FRHIShaderResourceView> SkyIrradianceEnvironmentMapSRV;

	/** If sky light bRealTimeCaptureEnabled is true, used to render the sky env map (sky, sky dome mesh or clouds). */
	TRefCountPtr<IPooledRenderTarget> CapturedSkyRenderTarget;	// Needs to be a IPooledRenderTarget because it must be created before the View uniform buffer is created.

	/** These store the result of the sky env map GGX specular convolution. */
	TRefCountPtr<IPooledRenderTarget> ConvolvedSkyRenderTarget[2];

	/** The index of the ConvolvedSkyRenderTarget to use when rendering meshes. -1 when not initialised. */
	int32 ConvolvedSkyRenderTargetReadyIndex = -1;

	FRealTimeSlicedReflectionCapture RealTimeSlicedReflectionCapture;

	/**
	 * The path tracer uses its own representation of the skylight. These textures
	 * are updated lazily by the path tracer when missing. Any code that modifies
	 * the skylight appearance should simply reset these pointers.
	 *
	 * We also remember the last used color so we can detect changes that would require rebuilding the tables
	 */
	TRefCountPtr<IPooledRenderTarget> PathTracingSkylightTexture;
	TRefCountPtr<IPooledRenderTarget> PathTracingSkylightPdf;
	FLinearColor PathTracingSkylightColor = FLinearColor(0, 0, 0, 0);
};

/**
 * Scene extension that owns the reflection environment feature: the registered capture proxies and their cubemap
 * array, the per-component capture state that persists across re-registers, the sorted capture list uploaded to
 * the GPU, and the per-primitive cached capture associations used by mobile and forward shading.
 *
 * Note: the game-thread members of ReflectionSceneData (suffixed _GameThread, plus the runtime capture actor and
 * budget candidate list) are accessed from the game thread exactly as they were when this data lived on FScene.
 * The extension instance is allocated for the lifetime of the scene, so GetExtension() is as safe as the former
 * direct member access.
 */
class FReflectionEnvironmentSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FReflectionEnvironmentSceneExtension);

public:

	FReflectionEnvironmentSceneExtension(FScene& InScene);

	/** Render thread (the scene is deleted there); releases the cubemap array's RHI resource before FRenderResource destruction. */
	virtual ~FReflectionEnvironmentSceneExtension() override;

	//~ Begin ISceneExtension Interface.
	virtual void InitExtension(FScene& InScene) override;
	virtual ISceneExtensionUpdater* CreateUpdater() override;
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	//~ End ISceneExtension Interface.

	/** State needed for the reflection environment feature. */
	FReflectionEnvironmentSceneData ReflectionSceneData;

	/** The sky light state of the scene. */
	FSkyLightSceneData SkyLightSceneData;

	/** Sets the scene's sky light, null for none. Called by FSkyLightSceneExtension when the sky light state stream adds or removes one; an add restarts the real time capture. */
	void SetSkyLight(FSkyLightSceneProxy* LightProxy, bool bSkyLightAdded);

	/** The scene's sky light, if any. */
	FSkyLightSceneProxy* GetSkyLight() const { return SkyLight; }

	bool IsSkyLightRealTimeCaptureEnabled() const;

	/** True when the sky light has a processed cubemap or captures the sky in real time. */
	bool HasSkyLightWithCubemapSource() const;

	/** True when the sky light's diffuse lighting is not baked into static lighting. */
	bool HasDynamicSkyLight() const;

	/** Return true if the real time sky light captured data is ready to be sampled */
	bool CanSampleSkyLightRealTimeCaptureData() const;

	bool CanSampleSkyLightCubemap() const;

	/** The real-time captured cubemap when it can be sampled, else the processed cubemap, else null. */
	FRHITexture* GetSkyLightCubemapRHI() const;

	/** The occlusion distance of a sky light without static shadowing, else Default. */
	float GetSkyLightOcclusionMaxDistance(float Default) const;

	FSkyDiffuseLightingParameters GetSkyDiffuseLightingParameters(float DynamicBentNormalAO) const;

	void ReleasePathTracingSkylight();

	/** Refreshes the sky light state cached from the previous update. Returns true when the static mesh draw commands must be rebuilt. */
	bool UpdateCachedSkyLightState();

	bool ShouldRenderSkylightInBasePass(bool bIsTranslucent) const;

	static FSkyLightSceneParameters GetSceneParameters(const FScene* InScene);

	void UpdateSkyCaptureContents(const USkyLightComponent* CaptureComponent, bool bCaptureEmissiveOnly, UTextureCube* SourceCubemap, const TRefCountPtr<FSkyLightCaptureResult>& OutResult, const TRefCountPtr<FSkyLightColorScale>& OutColorScale, TArray<FFloat16Color>* OutRadianceMap);

	/** True on the shading paths that consume the per-primitive cached capture associations (mobile and desktop forward). */
	bool ShouldCacheReflectionCaptures() const;

	//~ Capture registration and lifetime (moved off FScene; the FSceneInterface entry points forward here).
	void AddReflectionCapture(UReflectionCaptureComponent* Component);
	void RemoveReflectionCapture(UReflectionCaptureComponent* Component);
	void UpdateBakedReflectionCaptureTransform(UReflectionCaptureComponent* Component);
	void CreateReflectionCaptureProxy(UReflectionCaptureComponent* Component);
	void DestroyReflectionCaptureProxy(UReflectionCaptureComponent* Component);
	void ReleaseReflectionCubemap(UReflectionCaptureComponent* CaptureComponent);
	void GetReflectionCaptureData(UReflectionCaptureComponent* Component, FReflectionCaptureData& OutCaptureData);
	void AllocateReflectionCaptures(const TArray<UReflectionCaptureComponent*>& NewCaptures, const TCHAR* CaptureReason, bool bVerifyOnlyCapturing, bool bCapturingForMobile, bool bInsideTick);
	void UpdateAllReflectionCaptures(const TCHAR* CaptureReason, int32 ReflectionCaptureSize, bool bVerifyOnlyCapturing, bool bCapturingForMobile, bool bInsideTick);
	void ResetReflectionCaptures(bool bOnlyIfOOM);
	void CaptureOrUploadReflectionCapture(UReflectionCaptureComponent* CaptureComponent, int32 ReflectionCaptureSize, bool bVerifyOnlyCapturing, bool bCapturingForMobile, bool bInsideTick);

	/**
	 * Promote/demote a runtime-enabled ambient lighting volume into or out of the runtime consume paths, driven by the runtime capture budget.
	 * Activating a capture which is already activated or vice/versa is safe and has no effect. Game thread, with render state.
	 */
	void ActivateRuntimeReflectionCaptureGT(UAmbientLightingVolumeComponent* Component);
	void DeactivateRuntimeReflectionCaptureGT(UAmbientLightingVolumeComponent* Component);

	/** Adds an ambient lighting volume with an entity to the runtime capture budget, or removes it before its entity is released. Game thread. */
	void RegisterAmbientLightingVolumeCaptureGT(UAmbientLightingVolumeComponent& Component);
	void UnregisterAmbientLightingVolumeCaptureGT(UAmbientLightingVolumeComponent& Component);

	/** Builds, updates and deletes the ambient lighting volume proxies from their state stream entities. Render thread, in FScene::Update. */
	void UpdateSceneAmbientLightingVolumes(FRHICommandListBase& RHICmdList);

	/** Render thread. The ambient lighting volumes that apply their skylight tint to the scene. */
	TConstArrayView<FAmbientLightingVolumeSceneProxy*> GetAmbientLightingVolumes() const { return AmbientLightingVolumes; }
	bool HasAnyAmbientLightingVolume() const { return AmbientLightingVolumes.Num() > 0; }
	int32 GetNumAmbientLightingVolumeProxies() const { return StreamAmbientLightingVolumes.Num(); }

	//~ Planar reflections. Game thread: the proxy lists change on the render thread.
	void AddPlanarReflection(UPlanarReflectionComponent* Component, FPlanarReflectionSceneProxy* SceneProxy);
	void RemovePlanarReflection(UPlanarReflectionComponent* Component, FPlanarReflectionSceneProxy* SceneProxy);
	TConstArrayView<UPlanarReflectionComponent*> GetPlanarReflections_GameThread() const { return PlanarReflections_GameThread; }

	/** Render thread. The planar reflections in registration order, which is also their composition order. */
	TConstArrayView<FPlanarReflectionSceneProxy*> GetPlanarReflections() const { return PlanarReflections; }

	/** The planar reflection the forward shading passes sample, or null. */
	const FPlanarReflectionSceneProxy* GetForwardPassGlobalPlanarReflection() const;

	/** Whether the deferred renderer composites planar reflections in View. Views past GMaxPlanarReflectionViews in ViewFamily fall back to other reflection methods. */
	bool HasDeferredPlanarReflections(const FSceneViewFamily& ViewFamily, const FViewInfo& View) const;

	/** Composites the planar reflections visible in View over ReflectionsOutput, creating it when null. */
	void RenderDeferredPlanarReflections(
		FRDGBuilder& GraphBuilder,
		const FSceneViewFamily& ViewFamily,
		const FSceneTextureParameters& SceneTextures,
		const FViewInfo& View,
		FRDGTextureRef& ReflectionsOutput) const;

	/** Republishes the transform-derived data that the capture registry and the reflection uniform buffer cache. */
	void RefreshReflectionCaptureBounds(FReflectionCaptureProxyBase* Proxy, const FMatrix& Transform, FRHICommandListBase& RHICmdList);

	/** Timesliced runtime capture shadow atlas entries, indexed by FProjectedShadowInfo::ProjectionIndex. */
	FReflectionEnvironmentCachedShadow& FindOrAddRuntimeCaptureCachedShadow(SceneData::FLightId SceneLightId, int32 ProjectionIndex);
	const FReflectionEnvironmentCachedShadow* GetRuntimeCaptureCachedShadow(SceneData::FLightId SceneLightId, int32 ProjectionIndex) const;

	bool HasRuntimeReflectionCaptures() const { return ReflectionSceneData.RuntimeCaptureBudgetCandidates.Num() > 0; }
	bool HasPendingCubemapFills() const { return ReflectionSceneData.PendingCubemapFills.Num() > 0; }
	void UpdateReflectionCaptures(bool bInsideTick, const TCHAR* CaptureReason, bool bVerifyOnlyCapturing, bool bCapturingForMobile);
	void EnqueueBakedReflectionCaptureUpdate(UReflectionCaptureComponent* Component);
	void RemoveBakedReflectionCaptureUpdate(UReflectionCaptureComponent* Component);
	bool HasReflectionCapturesToUpdate() const;

	/** Finds the reflection capture with the smallest influence radius that contains Position.  May return a baked capture or a runtime volume. */
	const FReflectionCaptureProxyBase* FindClosestReflectionCapture(FVector Position) const;

	/** Shifts the registered capture proxies and the planar reflections for a world origin change. */
	void ApplyWorldOffset(const FVector& InOffset);

	/** Rebuilds SortedCaptures and the capture uniform buffers, and refreshes cached per-primitive capture associations. */
	void UpdateSceneData();

	//~ Per-primitive cached capture associations, previously stored on FPrimitiveSceneInfo.
	//~ Written from parallel relevance tasks (one slot per primitive), so these are plain arrays rather than
	//~ SceneData arrays: element writes must not touch shared dirty masks.
	struct FPrimitiveReflectionState
	{
		/** Reflection capture proxy that was closest to this primitive, baked or runtime.  Used for the forward shading rendering path. */
		const FReflectionCaptureProxyBase* CachedReflectionCaptureProxy = nullptr;

		/** Planar reflection that was closest to this primitive, used for forward reflections. */
		const FPlanarReflectionSceneProxy* CachedPlanarReflectionProxy = nullptr;

		/**
		 * Whether the primitive is newly registered or moved and CachedReflectionCaptureProxy needs to be updated on the next render.
		 * A byte rather than a bit, since neighbouring primitives are updated concurrently from relevance tasks.
		 */
		uint8 bNeedsCachedReflectionCaptureUpdate = 1;
	};

	/** Grows the per-primitive state to cover the scene's persistent primitive ids.  Render thread, outside relevance. */
	void UpdatePrimitiveStateAllocation();

	const FReflectionCaptureProxyBase* GetCachedReflectionCaptureProxy(SceneData::FPrimitiveId ScenePrimitiveId) const
	{
		return PrimitiveStates.IsValidIndex(ScenePrimitiveId) ? PrimitiveStates[ScenePrimitiveId].CachedReflectionCaptureProxy : nullptr;
	}

	const FPlanarReflectionSceneProxy* GetCachedPlanarReflectionProxy(SceneData::FPrimitiveId ScenePrimitiveId) const
	{
		return PrimitiveStates.IsValidIndex(ScenePrimitiveId) ? PrimitiveStates[ScenePrimitiveId].CachedPlanarReflectionProxy : nullptr;
	}

	/** Sorted capture index of the primitive's cached capture proxy, or index 0 (the default black cubemap) when none is cached. */
	int32 GetSingleCaptureIndex(SceneData::FPrimitiveId ScenePrimitiveId) const;

	/** Returns whether the primitive needs to call CacheReflectionCaptures. */
	bool NeedsCachedReflectionCaptureUpdate(SceneData::FPrimitiveId ScenePrimitiveId) const;

	/** Caches the closest reflection capture and planar reflection for the primitive.  Returns true if either changed. */
	bool CacheReflectionCaptures(const FPrimitiveSceneInfo* PrimitiveSceneInfo) const;

	/** Flags the primitive for a cached capture refresh on the next render (e.g. after a transform change). */
	void RequestCachedReflectionCaptureUpdate(SceneData::FPrimitiveId ScenePrimitiveId);

	/** Clears the cached capture for the primitive if it referenced ChangedProxy (or unconditionally when null). */
	void RemoveCachedReflectionCapture(SceneData::FPrimitiveId ScenePrimitiveId, const FReflectionCaptureProxyBase* ChangedProxy = nullptr);
	void RemoveCachedPlanarReflection(SceneData::FPrimitiveId ScenePrimitiveId, const FPlanarReflectionSceneProxy* ChangedProxy = nullptr);

	/** Bulk variants used when a capture is removed from the scene, or when the platform stops caching captures. */
	void RemoveCachedReflectionCaptureFromAllPrimitives(const FReflectionCaptureProxyBase* ChangedProxy = nullptr);
	void RemoveCachedPlanarReflectionFromAllPrimitives(const FPlanarReflectionSceneProxy* ChangedProxy = nullptr);

	class FRenderer final : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FReflectionEnvironmentSceneExtension);

	public:
		FRenderer(FSceneRendererBase& InSceneRenderer, FReflectionEnvironmentSceneExtension& InExtension)
			: ISceneExtensionRenderer(InSceneRenderer)
			, Extension(InExtension)
		{
		}

		//~ Begin ISceneExtensionRenderer Interface.
		virtual void UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniforms) override;
		//~ End ISceneExtensionRenderer Interface.

		/** Must run before the views' uniform buffers are created. */
		void UpdateSkyIrradianceBuffer(FRDGBuilder& GraphBuilder);

		/** Populates per-view reflection capture uniform buffers and bounds, and updates ambient lighting volume culling timestamps. */
		void SetupSceneReflectionCaptureBuffer();

		/** Captures and convolves the real-time sky light cubemap from the first view. */
		void CaptureSkyEnvMap(FRDGBuilder& GraphBuilder, bool bShouldRenderSkyAtmosphere, bool bShouldRenderVolumetricCloud, FInstanceCullingManager& InstanceCullingManager, FRDGExternalAccessQueue& ExternalAccessQueue);

		void ValidateRealTimeCapture(FRDGBuilder& GraphBuilder, FRDGTextureRef SceneColorTexture);

	private:
		FReflectionEnvironmentSceneExtension& Extension;
	};

private:
	friend class FReflectionEnvironmentSceneExtensionUpdater;
	friend class UE::Renderer::Private::SkyLightTests::FSkyLightTestWorld;
	friend class FSkyLightNoRendererSceneUniformFillTest;

	void RefreshAllAmbientLightingVolumeWithDiffuseCapture();

	//~ Render thread ambient lighting volume operations.
	void RegisterRuntimeReflectionCapture(FAmbientLightingVolumeSceneProxy* VolumeProxy, FRHICommandListBase& RHICmdList);
	void UnregisterRuntimeReflectionCapture(FAmbientLightingVolumeSceneProxy* VolumeProxy);
	void ReleaseRuntimeCaptureState(FAmbientLightingVolumeCaptureId Id);
	void ApplyAmbientLightingVolumeTransform(FAmbientLightingVolumeSceneProxy* VolumeProxy, const FMatrix& Transform, FRHICommandListBase& RHICmdList);
	void ApplyAmbientLightingVolumeData(FAmbientLightingVolumeSceneProxy* VolumeProxy, const FAmbientLightingVolumeRenderData& NewData, FRHICommandListBase& RHICmdList);

	/** The planar reflection whose plane is closest to the bounds' origin among those whose bounds intersect them, or null. */
	const FPlanarReflectionSceneProxy* FindClosestPlanarReflection(const FBoxSphereBounds& Bounds) const;

	// Mutable so CacheReflectionCaptures can refresh the cache from the const scene access relevance tasks have.
	mutable TPrimitiveIdBasedArray<FPrimitiveReflectionState> PrimitiveStates;

	/** Map from light id to the cascades it has in the timesliced runtime capture shadow atlas. */
	TMap<SceneData::FLightId, TArray<FReflectionEnvironmentCachedShadow>> RuntimeCaptureCachedShadows;

	/** An ambient lighting volume entity's proxy, owned here; each entity binds its index in StreamAmbientLightingVolumes. */
	struct FAmbientLightingVolume
	{
		TUniquePtr<FAmbientLightingVolumeSceneProxy> Proxy;
		bool bTinted = false;
	};
	TSparseArray<FAmbientLightingVolume> StreamAmbientLightingVolumes;

	/** CaptureId to Index in StreamAmbientLightingVolumes */
	TMap<FAmbientLightingVolumeCaptureId, int32> CaptureIdToStreamIndex;
	TSet<FAmbientLightingVolumeCaptureId> PendingCaptureActivations;

	FAmbientLightingVolumeSceneProxy* FindAmbientLightingVolume(FAmbientLightingVolumeCaptureId Id) const;
	void SetAmbientLightingVolumeTint(FAmbientLightingVolume& Volume, bool bTint);

	TArray<FAmbientLightingVolumeSceneProxy*> AmbientLightingVolumes;
	TArray<FPlanarReflectionSceneProxy*> PlanarReflections;
	TArray<UPlanarReflectionComponent*> PlanarReflections_GameThread;

	/** The scene's sky light, if any. */
	FSkyLightSceneProxy* SkyLight = nullptr;

	/** Previous frame SkyLight state. */
	bool bCachedShouldRenderSkylightInBasePass = false;

	/** Previous frame was using skylight realtime capture or not */
	bool bCachedSkyLightRealTimeCapture = false;
};

class FReflectionEnvironmentSceneExtensionUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FReflectionEnvironmentSceneExtensionUpdater, FReflectionEnvironmentSceneExtension);

public:
	FReflectionEnvironmentSceneExtensionUpdater(FReflectionEnvironmentSceneExtension& InExtension) : Extension(&InExtension) {}

	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override;
	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override;

private:
	FReflectionEnvironmentSceneExtension* Extension = nullptr;
};
