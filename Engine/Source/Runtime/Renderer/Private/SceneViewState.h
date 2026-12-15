// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "SceneManagement.h"
#include "RenderResource.h"
#include "LightComponentId.h"
#include "Containers/ContainersFwd.h"
#include "Containers/Map.h"
#include "Containers/Array.h"
#include "RHIFwd.h"
#include "ScenePrivateBase.h"
#include "RenderGraphFwd.h"
#include "RenderGraphDefinitions.h"
#include "SceneRendering.h"
#include "Substrate/Substrate.h"
#include "Lumen/LumenViewState.h"
#include "MegaLights/MegaLightsViewState.h"
#include "LumenPT/LumenPTViewState.h"
#include "StochasticLighting/StochasticLightingViewState.h"
#include "TranslucentLightingViewState.h"
#include "VolumetricRenderTargetViewStateData.h"
#include "HairStrands/HairStrandsData.h"
#include "Substrate/Glint/GlintShadingLUTs.h"
#include "SceneViewOcclusionHistory.h"
#include "SceneViewStateData.h"
#include "SplitScreenDebug.h"

class FProjectedShadowInfo;
class FScene;
class UCurveFloat;
class UMaterialInstanceDynamic;
class UMaterialInterface;
template<typename T>
struct TObjectPtr;

namespace DiaphragmDOF
{
	class FDOFViewState;
}

struct FPathTracingState;
class FLandscapeRayTracingStateList;
struct FPersistentGlobalDistanceFieldData;
class FSceneViewFamily;
class FViewInfo;
class FPrecomputedVisibilityCell;
class FPrecomputedVisibilityHandler;
class FReferenceCollector;
struct FSceneViewStateSystemMemoryMirror;

namespace UE::Color::ACES
{
	struct FTransformContexts;
}

struct FCombineLUTSettingsCache;

/**
 * The scene manager's private implementation of persistent view state.
 * This class is associated with a particular camera across multiple frames by the game thread.
 * The game thread calls FRendererModule::AllocateViewState to create an instance of this private implementation.
 */
class FSceneViewState : public FRenderResource
{
public:

	class FProjectedShadowKey
	{
	public:

		inline bool operator == (const FProjectedShadowKey &Other) const
		{
			return ((PrimitiveId == Other.PrimitiveId) && 
					(LightComponentId == Other.LightComponentId) && 
					(ShadowSplitIndex == Other.ShadowSplitIndex) && 
					(bTranslucentShadow == Other.bTranslucentShadow));
		}

		FProjectedShadowKey(const FProjectedShadowInfo& ProjectedShadowInfo);

		FProjectedShadowKey(FPrimitiveComponentId InPrimitiveId, const FLightComponentId& InLightComponentId, int32 InSplitIndex, bool bInTranslucentShadow)
			: PrimitiveId(InPrimitiveId)
			, LightComponentId(InLightComponentId)
			, ShadowSplitIndex(InSplitIndex)
			, bTranslucentShadow(bInTranslucentShadow)
		{
		}

		friend inline uint32 GetTypeHash(const FSceneViewState::FProjectedShadowKey& Key)
		{
			return HashCombineFast(GetTypeHash(Key.LightComponentId), GetTypeHash(Key.PrimitiveId));
		}

	private:
		FPrimitiveComponentId PrimitiveId;
		FLightComponentId LightComponentId;
		int32 ShadowSplitIndex;
		bool bTranslucentShadow;
	};

	const uint32 ViewKey;

	/**
	 * Cube map captures share an origin, allowing them to share things like global distance fields and Lumen scene data.  Otherwise,
	 * this will just be the same as ViewKey.
	 */
	uint32 ShareOriginViewKey;

	/**
	 * The scene pointer may be NULL -- it's filled in by certain API calls that require a FSceneViewState and FScene to know about each other,
	 * Whenever a ViewState and Scene get linked, this pointer is set, and a pointer to the ViewState is added to an array in the Scene.
	 * The linking is necessary in cases where incremental FScene updates need to be reflected in cached data stored in FSceneViewState.
	 */
	FScene* Scene;

	typedef TMap<FSceneViewState::FProjectedShadowKey, FRHIPooledRenderQuery> ShadowKeyOcclusionQueryMap;
	TArray<ShadowKeyOcclusionQueryMap, TInlineAllocator<FOcclusionQueryHelpers::MaxBufferedOcclusionFrames> > ShadowOcclusionQueryMaps;

	/** The view's occlusion query pool. */
	FRenderQueryPoolRHIRef OcclusionQueryPool;
	FFrameBasedOcclusionQueryPool PrimitiveOcclusionQueryPool;

	FOcclusionFeedback OcclusionFeedback;

	FPersistentSkyAtmosphereData PersistentSkyAtmosphereData;

	/** Storage to which compressed visibility chunks are uncompressed at runtime. */
	TArray<uint8> DecompressedVisibilityChunk;

	/** Cached visibility data from the last call to ResolvePrecomputedVisibilityData. */
	const TArray<uint8>* CachedVisibilityChunk;
	int32 CachedVisibilityHandlerId;
	int32 CachedVisibilityBucketIndex;
	int32 CachedVisibilityChunkIndex;

	uint32		PendingPrevFrameNumber;
	uint32		PrevFrameNumber;
	double		LastRenderTime;
	float		MotionBlurTimeScale;
	float		MotionBlurTargetDeltaTime;
	FMatrix44f	PrevViewMatrixForOcclusionQuery;
	FVector		PrevViewOriginForOcclusionQuery;

	// A counter incremented once each time this view is rendered.
	uint32 OcclusionFrameCounter;

	/** For this view, the set of primitives that are currently fading, either in or out. */
	FPrimitiveFadingStateMap PrimitiveFadingStates;

	TMap<int32, FIndividualOcclusionHistory> PlanarReflectionOcclusionHistories;

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	/** Are we currently in the state of freezing rendering? (1 frame where we gather what was rendered) */
	uint32 bIsFreezing : 1;

	/** Is rendering currently frozen? */
	uint32 bIsFrozen : 1;

	/** True if the CachedViewMatrices is holding frozen view matrices, otherwise false */
	uint32 bIsFrozenViewMatricesCached : 1;

	/** The set of primitives that were rendered the frame that we froze rendering */
	TSet<FPrimitiveComponentId> FrozenPrimitives;

	/** The cache view matrices at the time of freezing or the cached debug fly cam's view matrices. */
	FViewMatrices CachedViewMatrices;
#endif

	/** HLOD persistent fading and visibility state */
	FHLODVisibilityState HLODVisibilityState;
	TMap<FPrimitiveComponentId, FHLODSceneNodeVisibilityState> HLODSceneNodeVisibilityStates;

	/** The current frame PreExposure */
	float PreExposure;

	/** Whether to get the last exposure from GPU */
	bool bUpdateLastExposure;

	/** Set when the eye adaptation buffer is first created. Render thread owned, like the buffer itself. */
	bool bValidEyeAdaptationBuffer = false;

private:
	
	// to implement eye adaptation / auto exposure changes over time
	class FEyeAdaptationManager
	{
	public:
		FEyeAdaptationManager();

		void SafeRelease();

		/** Get the last frame exposure value (used to compute pre-exposure) */
		float GetLastExposure() const { return LastExposure; }

		/** Get the last frame average local exposure approximation value (used to compute pre-exposure) */
		float GetLastAverageLocalExposure() const { return LastAverageLocalExposure; }

		/** Get the last frame average scene luminance (used for exposure compensation curve) */
		float GetLastAverageSceneLuminance() const { return LastAverageSceneLuminance; }

		const TRefCountPtr<FRDGPooledBuffer>& GetCurrentBuffer() const
		{
			return GetBuffer(CurrentBufferIndex);
		}

		const TRefCountPtr<FRDGPooledBuffer>& GetCurrentBuffer(FRDGBuilder& GraphBuilder)
		{
			return GetOrCreateBuffer(GraphBuilder, CurrentBufferIndex);
		}

		void SwapBuffers();
		void UpdateLastExposureFromBuffer();
		void EnqueueExposureBufferReadback(FRDGBuilder& GraphBuilder);

		uint64 GetGPUSizeBytes(bool bLogSizes) const;

	private:
		const TRefCountPtr<FRDGPooledBuffer>& GetBuffer(uint32 BufferIndex) const;
		const TRefCountPtr<FRDGPooledBuffer>& GetOrCreateBuffer(FRDGBuilder& GraphBuilder, uint32 BufferIndex);

		FRHIGPUBufferReadback* GetLatestReadbackBuffer();

		// TODO: Do we need to double buffer?
		// - for readback we copy data to readback buffers
		// - do we ever need to access prev frame exposure AFTER current frame exposure has been calculated?
		// - should at least make it more explicit/safe by having GetCurrentBuffer() and GetPreviousBuffer()
		//		and assert if current is accessed too early in frame.
		static const int32 NUM_BUFFERS = 2;

		static const int32 EXPOSURE_BUFFER_SIZE_IN_VECTOR4 = 2;

		int32 CurrentBufferIndex = 0;

		float LastExposure = 0;
		float LastAverageLocalExposure = 1.0f;
		float LastAverageSceneLuminance = 0; // 0 means invalid. Used for Exposure Compensation Curve.

		TRefCountPtr<FRDGPooledBuffer> ExposureBufferData[NUM_BUFFERS];
		TArray<FRHIGPUBufferReadback*> ExposureReadbackBuffers;

		static const uint32 MAX_READBACK_BUFFERS = 4;
		uint32 ReadbackBuffersWriteIndex = 0;
		uint32 ReadbackBuffersNumPending = 0;

	} EyeAdaptationManager;

	FTextureRHIRef ExposureCompensationCurveLUT;

	FSubstrateViewDebugData SubstrateViewDebugData;

	// The LUT used by tonemapping. In stereo this is only computed and stored by the Left Eye.
	TRefCountPtr<IPooledRenderTarget> CombinedLUTRenderTarget;

	// The inner LUT used by the LUT used by tonemapping.
	TRefCountPtr<IPooledRenderTarget> InnerLUTRenderTarget;

	// ACES 2.0 transform table cache for this view, allocated on the first request; GPU state released in ReleaseRHI.
	TPimplPtr<UE::Color::ACES::FTransformContexts> ACESTransformContexts;

	// Cached combine-LUT bake settings for this view, allocated on the first request; the LUTs rebake when they change.
	// Destroyed in ReleaseRHI with the rest of the LUT state, so an RHI release always rebakes and no RHI handle
	// cached here survives the release.
	TPimplPtr<FCombineLUTSettingsCache> CombineLUTSettingsCache;

	// LUT is only valid after it has been computed, not on allocation of the RT
	bool bValidTonemappingLUT = false;


	// counts up by one each frame, warped in 0..3 range, ResetViewState() puts it back to 0
	int32 DistanceFieldTemporalSampleIndex;

	// whether this view is a stereo counterpart to a primary view
	bool bIsStereoView;

	// The whether or not round-robin occlusion querying is enabled for this view
	bool bRoundRobinOcclusionEnabled;

public:
	
	// if TemporalAA is on this cycles through 0..TemporalAASampleCount-1, ResetViewState() puts it back to 0
	int32 TemporalAASampleIndex;

	// Counts up by one each frame, ResetViewState() puts it back to 0. Should be used as the seed for Halton
	// and other per-render changes. Use OutputFrameIndex as the seed if the effect should be per output frame.
	// Under normal rendering FrameIndex == OutputFrameIndex and there is no distinction between per-render and
	// per-frame, but when accumulating multiple samples then FrameIndex will be unique for each accumulation sample
	// rendered, but OutputFrameIndex will only increment per multi-sample accumulated output frame.
	// 
	// Can be overwritten by OverrideFrameIndexValue.
	uint32 FrameIndex;

	// Counts up by one each frame, ResetViewState() puts it back to zero. See FrameIndex for more details. This should
	// equal FrameIndex in normal scenarios, but can differ when accumulating multiple samples to produce one output frame.
	//
	// Can be overwritten by OverrideOutputFrameIndexValue
	uint32 OutputFrameIndex;
	
	/** Informations of to persist for the next frame's FViewInfo::PrevViewInfo.
	 *
	 * Under normal use case (temporal histories are not frozen), this gets cleared after setting FViewInfo::PrevViewInfo
	 * after being copied to FViewInfo::PrevViewInfo. New temporal histories get directly written to it.
	 *
	 * When temporal histories are frozen (pause command, or r.Test.FreezeTemporalHistories), this keeps it's values, and the currently
	 * rendering FViewInfo should not update it. Refer to FViewInfo::bStatePrevViewInfoIsReadOnly.
	 */
	FPreviousViewInfo PrevFrameViewInfo;

	// Whether the view used the global distance field last frame.
	bool bUsedGlobalDistanceFieldLastFrame = false;

	// Temporal AA result for light shafts of last frame
	FTemporalAAHistory LightShaftOcclusionHistory;
	// Temporal AA result for light shafts of last frame
	TMap<FLightComponentId, TUniquePtr<FTemporalAAHistory> > LightShaftBloomHistoryRTs;

	FIntRect DistanceFieldAOHistoryViewRect;
	TRefCountPtr<IPooledRenderTarget> DistanceFieldAOHistoryRT;
	TRefCountPtr<IPooledRenderTarget> DistanceFieldIrradianceHistoryRT;

	// Distance field shadows temporal checkerboard (r.DFShadowTemporalCheckerboard): last frame's ray traced shadows, with the light, frame, view and scissor rects they were traced for.
	TRefCountPtr<IPooledRenderTarget> DFShadowCheckerboardHistoryRT;
	FIntRect DFShadowCheckerboardHistoryViewRect;
	FIntRect DFShadowCheckerboardHistoryScissorRect;
	FLightSceneId DFShadowCheckerboardHistoryLightId;
	uint32 DFShadowCheckerboardHistoryFrameNumber = 0;
	uint32 DFShadowCheckerboardHistoryFrameIndexMod8 = 0;

	// Burley Subsurface scattering variance texture from the last frame.
	TRefCountPtr<IPooledRenderTarget> SubsurfaceScatteringQualityHistoryRT;

	FLumenViewState Lumen;
	FMegaLightsViewState MegaLights;
	FLumenPTViewState LumenPT;

	// Shared by Lumen and Mega Lights
	FStochasticLightingViewState StochasticLighting;

	FTranslucencyLightingViewState TranslucencyLighting;

	VisualizeLightShape::FViewState VisualizeLightShape;

	// Pre-computed filter in spectral (i.e. FFT) domain along with data to determine if we need to up date it
	struct {
		/// @cond DOXYGEN_WARNINGS
		void SafeRelease()
		{
			PhysicalRHI = nullptr;
			Spectral.SafeRelease();
			ConstantsBuffer.SafeRelease();
		}
		/// @endcond

		// The 2d fourier transform of the physical space texture.
		TRefCountPtr<IPooledRenderTarget> Spectral;
		TRefCountPtr<FRDGPooledBuffer> ConstantsBuffer;

		// The physical space source texture
		FRHITexture* PhysicalRHI = nullptr;

		// The Scale * 100 = percentage of the image space that the physical kernel represents.
		// e.g. Scale = 1 indicates that the physical kernel image occupies the same size 
		// as the image to be processed with the FFT convolution.
		float Scale = 0.f;

		// The size of the viewport for which the spectral kernel was calculated. 
		FIntPoint ImageSize;

		// Mip level of the physical space source texture used when caching the spectral space texture.
		uint32 PhysicalMipLevel;
	} BloomFFTKernel;

	// Film grain
	struct
	{
		/// @cond DOXYGEN_WARNINGS
		void SafeRelease()
		{
			TextureRHI = nullptr;
			ConstantsBuffer.SafeRelease();
		}
		/// @endcond
		// Cache View.FilmGrainTexture in TextureRHI and compare it every frame in case a new one is set (and rebuild constant buffers if this is the case)
		FRHITexture* TextureRHI = nullptr;
		TRefCountPtr<FRDGPooledBuffer> ConstantsBuffer;
	} FilmGrainCache;

	TPimplPtr<DiaphragmDOF::FDOFViewState> DepthOfFieldState;

	// Cached material texture samplers
	float MaterialTextureCachedMipBias;
	float LandscapeCachedMipBias;
	FSamplerStateRHIRef MaterialTextureBilinearWrapedSamplerCache;
	FSamplerStateRHIRef MaterialTextureBilinearClampedSamplerCache;
	FSamplerStateRHIRef LandscapeWeightmapSamplerCache;

#if RHI_RAYTRACING
	// Invalidates cached results related to the path tracer so accumulated rendering can start over
	void PathTracingInvalidate(bool InvalidateAnimationStates = true);
	uint32 GetPathTracingSampleIndex() const;
	uint32 GetPathTracingSampleCount() const;

	// Keeps track of the internal path tracer state
	TPimplPtr<FPathTracingState> PathTracingState;
	uint32 PathTracingInvalidationCounter = 0;

	// List of landscape ray tracing state associated with this view, so it can be cleaned up if the view gets deleted.
	TPimplPtr<FLandscapeRayTracingStateList> LandscapeRayTracingStates;

	// Accessed from FLandscapeSceneViewExtension::PreRenderView_RenderThread, so this is render state.
	void SetLandscapeRayTracingStates(TPimplPtr<FLandscapeRayTracingStateList>&& InLandscapeRayTracingStates) { LandscapeRayTracingStates = MoveTemp(InLandscapeRayTracingStates); }
	FLandscapeRayTracingStateList* GetLandscapeRayTracingStates() const { return LandscapeRayTracingStates.Get(); }
#endif // RHI_RAYTRACING

	float LightScatteringHistoryPreExposure;
	FVector2f PrevLightScatteringViewGridUVToViewRectVolumeUV;
	FVector2f VolumetricFogPrevViewGridRectUVToResourceUV;
	FVector2f VolumetricFogPrevUVMax;
	FVector2f VolumetricFogPrevUVMaxForTemporalBlend;
	FIntVector VolumetricFogPrevResourceGridSize;
	TRefCountPtr<IPooledRenderTarget> LightScatteringHistory;
	TRefCountPtr<IPooledRenderTarget> PrevLightScatteringConservativeDepthTexture;

	/** Potentially shared to save memory in cases where multiple view states share a common origin, such as cube map capture faces. */
	TRefCountPtr<FPersistentGlobalDistanceFieldData> GlobalDistanceFieldData;

	FTemporalLODState TemporalLODState;

#if UE_ALLOW_SPLITSCREEN_DEBUG
	// Created on the game thread for the split screen debug view, so this is the game half.
	FSceneViewStateInterface* SplitScreenDebugViewState = nullptr;
#endif

	FVolumetricRenderTargetViewStateData VolumetricCloudRenderTarget;
	FTemporalRenderTargetState VolumetricCloudShadowRenderTarget[NUM_ATMOSPHERE_LIGHTS];
	FMatrix VolumetricCloudShadowmapPreviousTranslatedWorldToLightClipMatrix[NUM_ATMOSPHERE_LIGHTS];
	FVector VolumetricCloudShadowmapPreviousAtmosphericLightPos[NUM_ATMOSPHERE_LIGHTS];
	FVector VolumetricCloudShadowmapPreviousAnchorPoint[NUM_ATMOSPHERE_LIGHTS];
	FVector VolumetricCloudShadowmapPreviousAtmosphericLightDir[NUM_ATMOSPHERE_LIGHTS];

	FRDGTextureRef GetVolumetricCloudTexture(FRDGBuilder& GraphBuilder)
	{
		return VolumetricCloudRenderTarget.GetDstVolumetricReconstructRT(GraphBuilder);
	}

	FVector2f GetVolumetricCloudTextureUVScale() const
	{
		return VolumetricCloudRenderTarget.GetDstVolumetricReconstructUVScale();
	}

	FVector2f GetVolumetricCloudTextureUVMax() const
	{
		return VolumetricCloudRenderTarget.GetDstVolumetricReconstructUVMax();
	}

	FHairStrandsViewStateData HairStrandsViewStateData;

	TMap<FName, FShaderPrintStateData> ShaderPrintStateData;

	bool bLumenSceneDataAdded;
	float LumenSurfaceCacheResolution;

	// Returns the index of the frame with a desired power of two modulus.
	inline uint32 GetFrameIndex(uint32 Pow2Modulus) const
	{
		check(FMath::IsPowerOfTwo(Pow2Modulus));
		return FrameIndex & (Pow2Modulus - 1);
	}

	// Returns 32bits frame index.
	inline uint32 GetFrameIndex() const
	{
		return FrameIndex;
	}

	// Returns the index of the output frame with a desired power of two modulus.
	inline uint32 GetOutputFrameIndex(uint32 Pow2Modulus) const
	{
		check(FMath::IsPowerOfTwo(Pow2Modulus));
		return OutputFrameIndex & (Pow2Modulus - 1);
	}

	// Returns 32bits output frame index. Matches GetFrameIndex unless using multi-sample accumulation.
	inline uint32 GetOutputFrameIndex() const
	{
		return OutputFrameIndex;
	}

	// to make rendering more deterministic
	void ResetViewState();

	void SetupDistanceFieldTemporalOffset(const FSceneViewFamily& Family)
	{
		if (!Family.bWorldIsPaused)
		{
			DistanceFieldTemporalSampleIndex++;
		}

		if(DistanceFieldTemporalSampleIndex >= 4)
		{
			DistanceFieldTemporalSampleIndex = 0;
		}
	}

	uint32 GetDistanceFieldTemporalSampleIndex() const
	{
		return DistanceFieldTemporalSampleIndex;
	}

	void ResetVolumetricFogState();

	/** Default constructor. */
	FSceneViewState(uint32 InViewKey, EShaderPlatform InShaderPlatform, FSceneViewState* ShareOriginTarget);

private:
	// May only be called via Destroy (ensuring it happens on the RT)
	virtual ~FSceneViewState();

public:
	double GetLastRenderTime() const
	{
		return LastRenderTime;
	}

	// called every frame after the view state was updated
	void UpdateLastRenderTime(const FSceneViewFamily& Family)
	{
		LastRenderTime = Family.Time.GetRealTimeSeconds();
	}

	// InScene is passed in, as the Scene pointer in the class itself may be null, if it was allocated without a scene.
	void TrimHistoryRenderTargets(const FScene* InScene);

	/** 
	 * Called every frame after UpdateLastRenderTime, sets up the information for the lagged temporal LOD transition
	 */


	/** 
	 * Returns an array of visibility data for the given view, or NULL if none exists. 
	 * The data bits are indexed by VisibilityId of each primitive in the scene.
	 * This method decompresses data if necessary and caches it based on the bucket and chunk index in the view state.
	 * InScene is passed in, as the Scene pointer in the class itself may be null, if it was allocated without a scene.
	 */
	const uint8* ResolvePrecomputedVisibilityData(FViewInfo& View, const FScene* InScene);

	/**
	 * Calls Visitor(const FBox& CellBounds, bool bInViewBucket) for each precomputed visibility cell of Handler, or only those in the hash bucket
	 * of ViewOrigin. Defined in SceneOcclusion.h, which includes the handler's definition.
	 */
	template<typename VisitorType>
	static void VisitPrecomputedVisibilityCells(const FPrecomputedVisibilityHandler& Handler, const FVector& ViewOrigin, bool bViewBucketOnly, VisitorType&& Visitor);

private:
	/** The hash bucket holding the precomputed visibility cell around a position, if any. */
	static int32 GetPrecomputedVisibilityBucketIndex(const FPrecomputedVisibilityHandler& Handler, const FVector& Position);

	static FBox GetPrecomputedVisibilityCellBounds(const FPrecomputedVisibilityHandler& Handler, const FPrecomputedVisibilityCell& Cell);

public:

	/**
	 * Cleans out old entries from the primitive occlusion history, and resets unused pending occlusion queries.
	 * @param MinHistoryTime - The occlusion history for any primitives which have been visible and unoccluded since
	 *							this time will be kept.  The occlusion history for any primitives which haven't been
	 *							visible and unoccluded since this time will be discarded.
	 * @param MinQueryTime - The pending occlusion queries older than this will be discarded.
	 */
	void TrimOcclusionHistory(float CurrentTime, float MinHistoryTime, float MinQueryTime, int32 FrameNumber);

	inline void UpdateRoundRobin(const bool bUseRoundRobin)
	{
		bRoundRobinOcclusionEnabled = bUseRoundRobin;
	}

	inline bool IsRoundRobinEnabled() const
	{
		return bRoundRobinOcclusionEnabled;
	}

	/**
	 * Checks whether a shadow is occluded this frame.
	 * @param Primitive - The shadow subject.
	 * @param Light - The shadow source.
	 */
	bool IsShadowOccluded(FSceneViewState::FProjectedShadowKey ShadowKey, int32 NumBufferedFrames) const;

	/** Tells if the eye adaptation buffer exists without attempting to allocate it. */
	bool HasValidEyeAdaptationBuffer() const
	{
		return bValidEyeAdaptationBuffer;
	}

	FRDGPooledBuffer* GetCurrentEyeAdaptationBuffer() const
	{
		FRDGPooledBuffer* Buffer = EyeAdaptationManager.GetCurrentBuffer().GetReference();
		check(bValidEyeAdaptationBuffer && Buffer);
		return Buffer;
	}

	FRDGPooledBuffer* GetCurrentEyeAdaptationBuffer(FRDGBuilder& GraphBuilder)
	{
		bValidEyeAdaptationBuffer = true;
		return EyeAdaptationManager.GetCurrentBuffer(GraphBuilder).GetReference();
	}

	void SwapEyeAdaptationBuffers()
	{
		EyeAdaptationManager.SwapBuffers();
	}

	void UpdateEyeAdaptationLastExposureFromBuffer()
	{
		if (bUpdateLastExposure && bValidEyeAdaptationBuffer)
		{
			EyeAdaptationManager.UpdateLastExposureFromBuffer();
		}
	}

	void EnqueueEyeAdaptationExposureBufferReadback(FRDGBuilder& GraphBuilder)
	{
		if (bUpdateLastExposure && bValidEyeAdaptationBuffer)
		{
			EyeAdaptationManager.EnqueueExposureBufferReadback(GraphBuilder);
		}
	}

	float GetLastEyeAdaptationExposure() const
	{
		return EyeAdaptationManager.GetLastExposure();
	}

	float GetLastAverageLocalExposure() const
	{
		return EyeAdaptationManager.GetLastAverageLocalExposure();
	}

	float GetLastAverageSceneLuminance() const
	{
		return EyeAdaptationManager.GetLastAverageSceneLuminance();
	}

	FRHITexture* GetExposureCompensationCurveLUT() const
	{
		return ExposureCompensationCurveLUT;
	}

	/** Builds the LUT from values the game half sampled. Pass an empty view to drop it. */
	void SetExposureCompensationCurveLUT(FRHICommandListBase& RHICmdList, TConstArrayView<FFloat16> Samples);

	bool HasValidTonemappingLUT() const
	{
		return bValidTonemappingLUT;
	}

	void SetValidTonemappingLUT(bool bValid = true)
	{
		bValidTonemappingLUT = bValid;
	}

	static FPooledRenderTargetDesc CreateLUTRenderTarget(const int32 LUTSize, const bool bNeedFloatOutput, const TCHAR* const DebugName);

	// Returns a reference to the render target used for the LUT. Allocated on the first request.
	IPooledRenderTarget* GetTonemappingLUT(FRHICommandList& RHICmdList, const int32 LUTSize, const bool bNeedFloatOutput);

	// Returns a reference to the render target used for the inner LUT. Allocated on the first request.
	IPooledRenderTarget* GetInnerTonemappingLUT(FRHICommandList& RHICmdList, const int32 LUTSize, const bool bNeedFloatOutput);

	// Returns this view's ACES 2.0 transform table cache. Allocated on the first request.
	UE::Color::ACES::FTransformContexts* GetACESTransformContexts();

	// Returns this view's combine-LUT settings cache. Allocated on the first request; destroyed in ReleaseRHI.
	FCombineLUTSettingsCache* GetCombineLUTSettingsCache();

	IPooledRenderTarget* GetTonemappingLUT() const
	{
		return CombinedLUTRenderTarget.GetReference();
	}

	// Releases the inner LUT. If the cached settings still describe a configuration that needs it, they are
	// invalidated in place, forcing a full rebake on the next pass. In-place because this is callable from inside
	// the bake, which holds references into the cache - unlike ReleaseRHI, which never runs mid-bake and may
	// destroy it. The bake's own not-needed path stays cache-neutral (it clears on every bake, so invalidating
	// there would rebake forever).
	void ClearInnerTonemappingLUT();

	FSubstrateViewDebugData& GetSubstrateViewDebugData()
	{
		return SubstrateViewDebugData;
	}

	// FRenderResource interface.
	virtual void ReleaseRHI() override;

	// FSceneViewStateInterface
	void Destroy();

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	const FViewMatrices* GetFrozenViewMatrices() const
	{
		if (bIsFrozen && bIsFrozenViewMatricesCached)
		{
			return &CachedViewMatrices;
		}
		return nullptr;
	}
#endif

	const FTemporalLODState& GetTemporalLODState() const
	{
		return TemporalLODState;
	}

	float GetTemporalLODTransition() const;

	uint32 GetViewKey() const
	{
		return ViewKey;
	}

	uint32 GetShareOriginViewKey() const
	{
		return ShareOriginViewKey;
	}

	SIZE_T GetSizeBytes() const;
	uint64 GetGPUSizeBytes(bool bLogSizes = false) const;

	void AddLumenSceneData(FSceneInterface* InScene, float SurfaceCacheResolution);
	void RemoveLumenSceneData(FSceneInterface* InScene);

	bool HasLumenSceneData() const;

	struct FOcclusion
	{
		/** Information about visibility/occlusion states in past frames for individual primitives. */
		TSet<FPrimitiveOcclusionHistory, FPrimitiveOcclusionHistoryKeyFuncs> PrimitiveOcclusionHistorySet;

		/**
		 * Cached element ids into PrimitiveOcclusionHistorySet, indexed by persistent primitive index
		 * (SubQuery == 0 histories only), to avoid a hashed find per primitive per frame.
		 */
		TPrimitiveIdBasedArray<int32> HistoryElementIdCache;

		/** The last occlusion query of last frame to test in the following frame to block the GPU. */
		TArray<FRHIRenderQuery*, TInlineAllocator<FOcclusionQueryHelpers::MaxBufferedOcclusionFrames> > LastOcclusionQueryArray;

		/** The number of queries requested last frame. */
		uint32 NumRequestedQueries = 0;
	
	} Occlusion;

	// Copies this view state's textures to and from the mirror. The game half drives these and owns the flush.
	void SystemMemoryBackup_RenderThread(FRHICommandListImmediate& RHICmdList, FSceneViewStateSystemMemoryMirror& SystemMemoryMirror);
	void SystemMemoryRestore_RenderThread(FRHICommandListImmediate& RHICmdList, FSceneViewStateSystemMemoryMirror& SystemMemoryMirror);
};

/** Returns the render half of a view state, or null. The game half type is private to SceneViewGameState.cpp. */
RENDERER_API FSceneViewState* GetSceneViewState(FSceneViewStateInterface* InState);
RENDERER_API const FSceneViewState* GetSceneViewState(const FSceneViewStateInterface* InState);

inline FSceneViewState* GetSceneViewState(const FSceneView& View)
{
	return GetSceneViewState(View.State);
}

/** Allocates a view state and its render half, assigning a new view key shared by both. */
FSceneViewStateInterface* AllocateSceneViewState(EShaderPlatform ShaderPlatform, FSceneViewStateInterface* ShareOriginTarget = nullptr);
