// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	SkyAtmosphereRendering.h
=============================================================================*/

#pragma once

#include "RenderGraph.h"
#include "RenderResource.h"
#include "Rendering/SkyAtmosphereCommonData.h"
#include "RenderGraphResources.h"
#include "SceneView.h"
#include "SceneExtensions.h"
#include "SceneLightId.h"
#include "Containers/SparseArray.h"
#include "StateStream/StateStreamTypes.h"
#include "VirtualShadowMaps/VirtualShadowMapArray.h"

DECLARE_LOG_CATEGORY_EXTERN(LogSkyAtmosphereRendering, Log, All)

class FScene;
class FSceneRenderer;
class FViewInfo;
class FViewFamilyInfo;
class FLightSceneInfo;
class FVisibleLightInfo;
class USkyAtmosphereComponent;
class FSkyAtmosphereSceneProxy;
class FProjectedShadowInfo;
class FSceneTextureShaderParameters;

class FSkyAtmosphereInternalCommonParameters;
class FVolumeShadowingShaderParametersGlobal0;
class FVolumeShadowingShaderParametersGlobal1;

struct FScreenPassTexture;
struct FEngineShowFlags;
struct FMinimalSceneTextures;
struct FDynamicShadowsTaskData;

DECLARE_UNIFORM_BUFFER_STRUCT(FSceneUniformParameters, RENDERER_API)

namespace UE::StateStream { class FRenderStateStreamConsumer; }
namespace UE::StateStream::SkyAtmosphere { struct FEntity; }

/** Each entity binds its index in FSkyAtmosphereSceneExtension::SkyAtmospheres. */
DECLARE_STATE_STREAM_SCENE_DATA_ID(UE::StateStream::SkyAtmosphere::FEntity, int32);


// Use as a global shader parameter struct and also the CPU structure representing the atmosphere it self.
// Rebuilt from the atmosphere in use whenever a scene update changes it.
BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FAtmosphereUniformShaderParameters, )
	SHADER_PARAMETER(float, MultiScatteringFactor)
	SHADER_PARAMETER(float, BottomRadiusKm)
	SHADER_PARAMETER(float, TopRadiusKm)
	SHADER_PARAMETER(float, RayleighDensityExpScale)
	SHADER_PARAMETER(FLinearColor, RayleighScattering)
	SHADER_PARAMETER(FLinearColor, MieScattering)
	SHADER_PARAMETER(float, MieDensityExpScale)
	SHADER_PARAMETER(FLinearColor, MieExtinction)
	SHADER_PARAMETER(float, MiePhaseG)
	SHADER_PARAMETER(FLinearColor, MieAbsorption)
	SHADER_PARAMETER(float, AbsorptionDensity0LayerWidth)
	SHADER_PARAMETER(float, AbsorptionDensity0ConstantTerm)
	SHADER_PARAMETER(float, AbsorptionDensity0LinearTerm)
	SHADER_PARAMETER(float, AbsorptionDensity1ConstantTerm)
	SHADER_PARAMETER(float, AbsorptionDensity1LinearTerm)
	SHADER_PARAMETER(FLinearColor, AbsorptionExtinction)
	SHADER_PARAMETER(FLinearColor, GroundAlbedo)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

// These parameters are shared on the view global uniform buffer and are dynamically changed with cvars.
struct FSkyAtmosphereViewSharedUniformShaderParameters
{
	FVector4f CameraAerialPerspectiveVolumeSizeAndInvSize;
	float AerialPerspectiveStartDepthKm;
	float CameraAerialPerspectiveVolumeDepthResolution;
	float CameraAerialPerspectiveVolumeDepthResolutionInv;
	float CameraAerialPerspectiveVolumeDepthSliceLengthKm;
	float CameraAerialPerspectiveVolumeDepthSliceLengthKmInv;
	float ApplyCameraAerialPerspectiveVolume;
};

// Structure with data necessary to specify a sky render.
struct FSkyAtmosphereRenderContext
{
	///////////////////////////////////
	// Per scene parameters

	bool bUseDepthBoundTestIfPossible;
	bool bForceRayMarching;
	bool bDepthReadDisabled;// Do not apply scene depth texture. As such, only far Z will be considered
	bool bDisableBlending;	// Do not do any blending. The sky will clear the target when rendering a sky reflection capture for instance.
	bool bFastSky;
	bool bFastAerialPerspective;
	bool bFastAerialPerspectiveDepthTest;
	bool bSecondAtmosphereLightEnabled;
	bool bShouldSampleOpaqueShadow;

	FRDGTextureRef TransmittanceLut;
	FRDGTextureRef MultiScatteredLuminanceLut;
	FRDGTextureRef SkyAtmosphereViewLutTexture;
	FRDGTextureRef SkyAtmosphereCameraAerialPerspectiveVolume;
	FRDGTextureRef SkyAtmosphereCameraAerialPerspectiveVolumeMieOnly;
	FRDGTextureRef SkyAtmosphereCameraAerialPerspectiveVolumeRayOnly;

	///////////////////////////////////
	// Per view parameters

	FViewMatrices* ViewMatrices;			// The actual view matrices we use to render the sky
	TUniformBufferRef<FViewUniformShaderParameters> ViewUniformBuffer;
	TRDGUniformBufferRef<FSceneUniformParameters> SceneUniformBuffer;
	bool bSceneHasSkyMaterial;

	FRenderTargetBindingSlots RenderTargets;

	FIntRect Viewport;

	bool bIsReflectionCapture;
	bool bRenderSkyPixel;
	float AerialPerspectiveStartDepthInCm;
	float NearClippingDistance;
	ERHIFeatureLevel::Type FeatureLevel;
	EShaderPlatform ShaderPlatform;

	TRDGUniformBufferRef<FVolumeShadowingShaderParametersGlobal0> LightShadowShaderParams0UniformBuffer{};
	TRDGUniformBufferRef<FVolumeShadowingShaderParametersGlobal1> LightShadowShaderParams1UniformBuffer{};

	int VirtualShadowMapId0 = INDEX_NONE;
	int VirtualShadowMapId1 = INDEX_NONE;

	bool bShouldSampleCloudShadow;
	FRDGTextureRef VolumetricCloudShadowMap[2];

	bool bShouldSampleCloudSkyAO;
	FRDGTextureRef VolumetricCloudSkyAO;

	bool bAPOnCloudMode;
	FRDGTextureRef VolumetricCloudDepthTexture;
	FRDGTextureRef InputCloudLuminanceTransmittanceTexture;

	uint8 MSAASampleCount;
	FRDGTextureRef MSAADepthTexture;

	FSkyAtmosphereRenderContext();

private:
};



class FSkyAtmosphereRenderSceneInfo
{
public:

	/** Initialization constructor. */
	explicit FSkyAtmosphereRenderSceneInfo(FSkyAtmosphereSceneProxy& SkyAtmosphereSceneProxy);
	~FSkyAtmosphereRenderSceneInfo();
	void InitializeAtmosphere(FSkyAtmosphereSceneProxy& SkyAtmosphereSceneProxy);

	const TUniformBufferRef<FAtmosphereUniformShaderParameters>& GetAtmosphereUniformBuffer() { return AtmosphereUniformBuffer; }
	TRefCountPtr<IPooledRenderTarget>& GetTransmittanceLutTexture() { return TransmittanceLutTexture; }
	TRefCountPtr<IPooledRenderTarget>& GetMultiScatteredLuminanceLutTexture() { return MultiScatteredLuminanceLutTexture; }

	void CreateDistantSkyLightLutBufferAndSRV(FRDGBuilder& GraphBuilder);
	TRefCountPtr<FRDGPooledBuffer>& GetDistantSkyLightLutBuffer();
	FRHIShaderResourceView* GetDistantSkyLightLutBufferSRV();

	FRDGTextureRef GetTransmittanceLutTexture(FRDGBuilder& GraphBuilder) const { return GraphBuilder.RegisterExternalTexture(TransmittanceLutTexture); }

	const FAtmosphereUniformShaderParameters* GetAtmosphereShaderParameters() const { return &AtmosphereUniformShaderParameters; }
	const FSkyAtmosphereSceneProxy& GetSkyAtmosphereSceneProxy() const { return *SkyAtmosphereSceneProxy; }

	TUniformBufferRef<FSkyAtmosphereInternalCommonParameters>& GetInternalCommonParametersUniformBuffer() { return InternalCommonParametersUniformBuffer; }

	/**
	 * Scale the SkyView and aerial perspective LUTs are pre-exposed with, instead of the view pre-exposure, so that they do not depend on eye adaptation.
	 * Only keeps the LUT values in a good half float range: it loosely follows the view pre-exposure and is undone when sampling the LUTs.
	 */
	float LUTPreExposure = 1.0f;
	/** LUTPreExposure for the next scene renderer, 0 when unchanged. It must stay constant for a whole scene renderer, e.g. reflection capture views sample LUTs generated earlier. */
	float PendingLUTPreExposure = 0.0f;

	/** Called before a scene renderer sets up any view uniform buffer. */
	void ApplyPendingLUTPreExposure()
	{
		if (PendingLUTPreExposure > 0.0f)
		{
			LUTPreExposure = PendingLUTPreExposure;
			PendingLUTPreExposure = 0.0f;
		}
	}

	/** Hash of the inputs of the real time sky light capture LUTs stored on the scene, 0 when they must be regenerated. */
	uint32 RealTimeReflectionCaptureLUTsKey = 0;
	/** Hash of the inputs of the distant sky light LUT, 0 when it must be regenerated. */
	uint32 DistantSkyLightLutKey = 0;

private:

	FSkyAtmosphereSceneProxy* SkyAtmosphereSceneProxy = nullptr;

	FAtmosphereUniformShaderParameters AtmosphereUniformShaderParameters;

	TUniformBufferRef<FAtmosphereUniformShaderParameters> AtmosphereUniformBuffer;

	TUniformBufferRef<FSkyAtmosphereInternalCommonParameters> InternalCommonParametersUniformBuffer;

	TRefCountPtr<IPooledRenderTarget> TransmittanceLutTexture;
	TRefCountPtr<IPooledRenderTarget> MultiScatteredLuminanceLutTexture;
	TRefCountPtr<FRDGPooledBuffer> DistantSkyLightLutBuffer;
	FRHIShaderResourceView* DistantSkyLightLutBufferSRV = nullptr;
};

/** What the atmosphere computes for one of its lights at render begin. White when the light never was an atmosphere light. */
struct FAtmosphereSunState
{
	/** The atmosphere transmittance from the ground toward the light. */
	FLinearColor TransmittanceTowardSun = FLinearColor::White;
	/** The luminance of the sun disk in space (from the sun illuminance and solid angle). */
	FLinearColor SunDiscOuterSpaceLuminance = FLinearColor::White;
};

/** The sky atmosphere state of a scene: the atmosphere components, their render info, the atmosphere lights and the real time capture LUTs. */
class FSkyAtmosphereSceneExtension final : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FSkyAtmosphereSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	virtual ~FSkyAtmosphereSceneExtension() override;

	//~ Begin ISceneExtension interface
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	virtual void InitExtension(FScene& InScene) override;
	//~ End ISceneExtension interface

	/** Applies the sky atmosphere state stream's adds, removals, parameter and transform updates. Called by FScene::Update before the atmosphere lights are prepared. */
	void UpdateSceneSkyAtmospheres();

	bool HasSkyAtmosphere() const
	{
		return (SkyAtmosphere != nullptr && SkyAtmospheres.Num() > 0);
	}

	FSkyAtmosphereRenderSceneInfo* GetSkyAtmosphereSceneInfo() { return HasSkyAtmosphere() ? SkyAtmosphere.Get() : nullptr; }
	const FSkyAtmosphereRenderSceneInfo* GetSkyAtmosphereSceneInfo() const { return HasSkyAtmosphere() ? SkyAtmosphere.Get() : nullptr; }

	inline uint32 GetCachedTransmittanceAndMultiScatteringLUTsVersion() const
	{
		return CachedTransmittanceAndMultiScatteringLUTsVersion;
	}
	inline void SetCachedTransmittanceAndMultiScatteringLUTsVersion(uint32 NewTransmittanceAndMultiScatteringLUTsVersion)
	{
		CachedTransmittanceAndMultiScatteringLUTsVersion = NewTransmittanceAndMultiScatteringLUTsVersion;
	}

	/** The light source for atmospheric effects with the given index (< NUM_ATMOSPHERE_LIGHTS), or null. */
	FLightSceneInfo* GetAtmosphereLight(int32 Index) const { return AtmosphereLights[Index]; }

	bool IsSecondAtmosphereLightEnabled() const
	{
		// If the second light is not null then we enable the second light.
		// We do not do any light1 to light0 remapping if light0 is null.
		return AtmosphereLights[1] != nullptr;
	}

	bool IsSecondAtmosphereLightEnabledForCloud() const;

	/** The light's atmosphere sun state, set at render begin while it is an atmosphere light and kept until it is removed, as its proxy kept it. Defaults when null. */
	static const FAtmosphereSunState& GetAtmosphereSunState(const FLightSceneInfo* LightSceneInfo);

	/** Sets an atmosphere light's sun state. Render thread, at render begin. */
	void SetAtmosphereSunState(const FLightSceneInfo& LightSceneInfo, const FAtmosphereSunState& SunState);

	// Reset all the light to default state "not being affected by atmosphere". Should only be called from render side.
	void ResetAtmosphereLightsProperties();

	bool HasAtmosphereLightRequiringLightingBuild() const;

	void ProcessAtmosphereLightRemoval_RenderThread(FLightSceneInfo* LightSceneInfo);
	void ProcessAtmosphereLightAddition_RenderThread(FLightSceneInfo* LightSceneInfo);

	/** Shifts the sky atmosphere proxies for a world origin change. */
	void ApplyWorldOffset(const FVector& InOffset);

	/** The SkyView LUT used when rendering sky material sampling this lut into the realtime capture sky env map. It must be generated at the skylight position*/
	TRefCountPtr<IPooledRenderTarget> RealTimeReflectionCaptureSkyAtmosphereViewLutTexture;

	/** The Camera 360 AP is used when rendering sky material sampling this lut or volumetric clouds into the realtime capture sky env map. It must be generated at the skylight position*/
	TRefCountPtr<IPooledRenderTarget> RealTimeReflectionCaptureCamera360APLutTexture;

private:
	/** The light sources for atmospheric effects, if any. */
	FLightSceneInfo* AtmosphereLights[NUM_ATMOSPHERE_LIGHTS] = {};

	/** By light id: the sun states of the lights that were atmosphere lights at a render begin. Written only before the FScene::Update light tasks. */
	TMap<SceneData::FLightId, FAtmosphereSunState, TInlineSetAllocator<NUM_ATMOSPHERE_LIGHTS>> AtmosphereSunStates;

	/** The sky/atmosphere components of the scene. */
	TSharedPtr<FSkyAtmosphereRenderSceneInfo> SkyAtmosphere;

	/** A value representing the state of the SkyAtmosphere to know if we need to update some psecific LUTs */
	uint32 CachedTransmittanceAndMultiScatteringLUTsVersion = 0;

	struct FSkyAtmosphere
	{
		FSkyAtmosphereSceneProxy* Proxy;
		/** SkyAtmosphere::FEntity::Serial. */
		uint64 Serial;
	};

	bool RemoveSceneSkyAtmospheres(UE::StateStream::FRenderStateStreamConsumer& Consumer);
	bool AddSceneSkyAtmospheres(UE::StateStream::FRenderStateStreamConsumer& Consumer);
	FSkyAtmosphereSceneProxy* FindMostRecentlyRegistered() const;

	/** Indexed by the scene data id bound to the entity. The scene renders the most recently registered one. */
	TSparseArray<FSkyAtmosphere> SkyAtmospheres;
};

/** Renders the sky atmosphere of the scene for the scene renderer it is attached to. */
class FSkyAtmosphereSceneRenderer final : public ISceneExtensionRenderer
{
	DECLARE_SCENE_EXTENSION_RENDERER(FSkyAtmosphereSceneRenderer, FSkyAtmosphereSceneExtension);

public:
	explicit FSkyAtmosphereSceneRenderer(FSceneRendererBase& InSceneRenderer);

	/** Initialise sky atmosphere resources.*/
	void InitSkyAtmosphereForViews(FRHICommandListImmediate& RHICmdList, FRDGBuilder& GraphBuilder);

	/** Render the sky atmosphere look up tables needed for this frame. CommitLookUpTables publishes them later so that this can overlap the pre-pass / nanite rasterization on async compute. */
	void RenderSkyAtmosphereLookUpTables(FRDGBuilder& GraphBuilder, const FVisibleLightInfoArray& VisibleLightInfos, const FVirtualShadowMapArray& VirtualShadowMapArray, FDynamicShadowsTaskData* FilterDynamicShadowTaskData = nullptr);

	/** Sky env map capture uses the view UB, which contains the LUTs computed by RenderSkyAtmosphereLookUpTables. We need to transition them to readable now. */
	void CommitLookUpTables(FRDGBuilder& GraphBuilder, FRDGExternalAccessQueue& ExternalAccessQueue);

	/** Render the sky atmosphere over the scene.*/
	void RenderSkyAtmosphere(FRDGBuilder& GraphBuilder, const FMinimalSceneTextures& SceneTextures, const FVisibleLightInfoArray& VisibleLightInfos, const FVirtualShadowMapArray& VirtualShadowMapArray);

private:
	struct FPendingRDGResources
	{
		struct FViewRDGResources
		{
			FRDGTextureRef SkyAtmosphereViewLutTexture = nullptr;
			FRDGTextureRef SkyAtmosphereCameraAerialPerspectiveVolume = nullptr;
			FRDGTextureRef SkyAtmosphereCameraAerialPerspectiveVolumeMieOnly = nullptr;
			FRDGTextureRef SkyAtmosphereCameraAerialPerspectiveVolumeRayOnly = nullptr;
		};

		TArray<FViewRDGResources, TInlineAllocator<4>> ViewResources;

		FRDGBufferRef DistantSkyLightLutBuffer = nullptr;
		FRDGTextureRef RealTimeReflectionCaptureSkyAtmosphereViewLutTexture = nullptr;
		FRDGTextureRef RealTimeReflectionCaptureCamera360APLutTexture = nullptr;

		FRDGTextureRef TransmittanceLut = nullptr;
	};

	/** Written by RenderSkyAtmosphereLookUpTables, published by CommitLookUpTables. */
	FPendingRDGResources PendingRDGResources;
};

enum class ESkyAtmospherePassLocation : uint32
{
	// Renders just before the BasePass.
	BeforeBasePass,

	// Renders just before the PrePass but can overlap on async compute with it too.
	BeforePrePass,
};

// Returns the location in the frame where SkyAtmosphere is rendered.
extern ESkyAtmospherePassLocation GetSkyAtmospherePassLocation();


bool ShouldRenderSkyAtmosphere(const FScene* Scene, const FEngineShowFlags& EngineShowFlags);

void SkyAtmosphereOnRenderBegin(FScene& Scene, const FEngineShowFlags& EngineShowFlags);

void InitSkyAtmosphereForScene(FRHICommandListImmediate& RHICmdList, FRDGBuilder& GraphBuilder, FScene* Scene);
void InitSkyAtmosphereForView(FRHICommandListImmediate& RHICmdList, const FScene* Scene, FViewInfo& View);

extern void SetupSkyAtmosphereViewSharedUniformShaderParameters(const class FViewInfo& View, const IPooledRenderTarget* CameraAerialPerspectiveVolume, const FSkyAtmosphereSceneProxy& SkyAtmosphereProxy, FSkyAtmosphereViewSharedUniformShaderParameters& OutParameters);

// Prepare the sun light data as a function of the atmosphere state.
void PrepareAtmosphereSunState(FSkyAtmosphereSceneExtension& SkyAtmosphereExtension, uint32 AtmosphereLightIndex, FLightSceneInfo& AtmosphereLight);

bool IsLightAtmospherePerPixelTransmittanceEnabled(const FScene* Scene, const FViewInfo& View, const FLightSceneInfo* const LightSceneInfo);

float GetValidAerialPerspectiveStartDepthInCm(const FViewInfo& View, const FSkyAtmosphereSceneProxy& SkyAtmosphereProxy);

struct SkyAtmosphereLightShadowData
{
	const FLightSceneInfo* LightVolumetricShadowSceneinfo0 = nullptr;
	const FLightSceneInfo* LightVolumetricShadowSceneinfo1 = nullptr;
	const FProjectedShadowInfo* ProjectedShadowInfo0 = nullptr;
	const FProjectedShadowInfo* ProjectedShadowInfo1 = nullptr;
	int VirtualShadowMapId0 = INDEX_NONE;
	int VirtualShadowMapId1 = INDEX_NONE;
};
bool ShouldSkySampleAtmosphereLightsOpaqueShadow(const FScene& Scene, const FVisibleLightInfoArray& VisibleLightInfos, SkyAtmosphereLightShadowData& LightShadowData, struct FDynamicShadowsTaskData* FilterDynamicShadowTaskData = nullptr);
void GetSkyAtmosphereLightsUniformBuffers(
	FRDGBuilder& GraphBuilder,
	TRDGUniformBufferRef<FVolumeShadowingShaderParametersGlobal0>& OutLightShadowShaderParams0UniformBuffer,
	TRDGUniformBufferRef<FVolumeShadowingShaderParametersGlobal1>& OutLightShadowShaderParams1UniformBuffer,
	const SkyAtmosphereLightShadowData& LightShadowData,
	const FViewInfo& ViewInfo,
	const bool bShouldSampleOpaqueShadow,
	const EUniformBufferUsage UniformBufferUsage);

namespace UE::SkyAtmosphere
{

/** Common function to render a sky using shared LUT resources from any view point (if not using the SkyView and AerialPerspective textures). */
void RenderSkyAtmosphereInternal(
	FRDGBuilder& GraphBuilder,
	const FSceneTextureShaderParameters& SceneTextures,
	FSkyAtmosphereRenderContext& SkyRenderContext,
	FScene* Scene,
	const FVirtualShadowMapArray& VirtualShadowMapArray);

/** We should render on screen notification only if any of the scene contains a mesh using a sky material.*/
bool ShouldRenderSkyAtmosphereEditorNotifications(TArrayView<FViewInfo> Views);

/** Render notification to artist when a sky material is used but it might comtains the camera (and then the sky/background would look black).*/
void RenderSkyAtmosphereEditorNotifications(FRDGBuilder& GraphBuilder, TArrayView<FViewInfo> InViews, FRDGTextureRef SceneColorTexture);

} // namespace UE::SkyAtmosphere

