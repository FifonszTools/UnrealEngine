// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AmbientLightingVolumeRendering.h"
#include "Visualization/AmbientLightingVolumeVisualization.h"
#include "Visualization/RenderTargetViewModeCompositor.h"
#include "ScenePrivate.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "RendererUtils.h"
#include "ScreenPass.h"
#include "PixelShaderUtils.h"
#include "AmbientLightingVolumeSceneProxy.h"
#include "Components/AmbientLightingVolumeComponent.h"
#include "StateStream/AmbientLightingVolumeStateStream.h"
#include "StateStream/RenderStateStreamConsumer.h"
#include "StateStream/StateStreamRenderInterface.h"
#include "RenderUtils.h"
#include "GlobalRenderResources.h"



// The runtime ON/OFF toggle
static TAutoConsoleVariable<bool> CVarAmbientLightingVolume(
	TEXT("r.AmbientLightingVolume"), 1,
	TEXT("Project settings enabling the rendering of Ambient Lighting Volumes."),
	ECVF_RenderThreadSafe);

// The project setting (disable runtime and shader code)
static TAutoConsoleVariable<bool> CVarSupportAmbientLightingVolumes(
	TEXT("r.SupportAmbientLightingVolumes"),
	1,
	TEXT("Enables ambient lighting volume rendering and shader code."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarAmbientLightingVolumeMaxInstanceCount(
	TEXT("r.AmbientLightingVolume.MaxInstanceCount"), 32,
	TEXT("Maximum number of ambient lighting volumes to account for per view. Lower priority/back-most volumes are discarded first. Hard capped to ALV_MAX_INSTANCE_COUNT (64), the size of the instance uniform block."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarAmbientLightingVolumeWorldCullingUseAsync(
	TEXT("r.AmbientLightingVolume.WorldCullingUseAsync"), 1,
	TEXT("Enables running the ambient lighting volume world culling process on the async compute pipe."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarAmbientLightingVolumeWorldCullingSize(
	TEXT("r.AmbientLightingVolume.WorldCullingSize"), 64,
	TEXT("Resolution along the horizontal X and Y axes of the 3D world culling texture driving the granularity we cull the ambient lighting volumes (clamped to [8, 128]).\n")
	TEXT("See r.AmbientLightingVolume.WorldCullingVerticalSubdivision for the vertical Z axis."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarAmbientLightingVolumeWorldCullingVerticalSubdivision(
	TEXT("r.AmbientLightingVolume.WorldCullingVerticalSubdivision"), 4,
	TEXT("Number of voxel slices along the vertical top-down Z axis of the 3D world culling texture (clamped to [1, 32]).\n")
	TEXT("Reduced when (VerticalSubdivision * (WorldCullingMaxVoxelInstanceCount + 1)) exceeds the platform maximum volume texture dimension."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount(
	TEXT("r.AmbientLightingVolume.WorldCullingMaxVoxelInstanceCount"), 8,
	TEXT("Maximum number of ambient lighting volumes to store per world culling voxel after culling. The remaining ones are dropped based on distance and priority. Hard capped to ALV_MAX_INSTANCE_COUNT (64).\n")
	TEXT("With 1 or 2, world culling and shaders select the compact layout at runtime, the same layouts r.AmbientLightingVolume.FixedVolumesPerVoxel compiles in, and the mobile deferred baked tints pass is skipped.\n")
	TEXT("Larger values build a per voxel list. Ignored when r.AmbientLightingVolume.FixedVolumesPerVoxel is set."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarAmbientLightingVolumeEnableForLumen(
	TEXT("r.AmbientLightingVolume.EnableForLumen"), 0,
	TEXT("When enabled, Ambient Lighting Volumes also modulate the global illumination contribution evaluated by Lumen (HW and SW ray tracing). Default disabled."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarAmbientLightingVolumeFixedVolumesPerVoxel(
	TEXT("r.AmbientLightingVolume.FixedVolumesPerVoxel"), 0,
	TEXT("Reduces ALV cost on low end platforms. The world culling pass keeps a fixed number of volumes per voxel, which shaders read with one fetch instead of looping over a list.\n")
	TEXT(" 0: off, r.AmbientLightingVolume.WorldCullingMaxVoxelInstanceCount selects the compact or list layout at runtime (default)\n")
	TEXT(" 1: keep the highest priority volume. Overlapping volumes don't blend, so partial overlaps can show voxel sized seams.\n")
	TEXT(" 2: keep the two highest priority volumes. Seams only show where three or more volumes overlap.\n")
	TEXT("Both 1 and 2 override r.AmbientLightingVolume.WorldCullingMaxVoxelInstanceCount, compile out the other layouts and disable the mobile deferred baked tints pass.\n")
	TEXT("Set it per platform in Engine.ini. Shaders are recompiled when it changes."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe);

static_assert(sizeof(FAmbientLightingVolumeGPUInstanceData) == ALV_UINT4_PER_INSTANCE * sizeof(FUintVector4), "FAmbientLightingVolumeGPUInstanceData must be ALV_UINT4_PER_INSTANCE uint4 wide, see AmbientLightingVolumeDefinitions.h.");

uint32 GetAmbientLightingVolumeMaxInstanceCount()
{
	// Instances are stored in a fixed size uniform block so we cannot submit more than ALV_MAX_INSTANCE_COUNT.
	// This also keeps the culled indices below 255 since they might be stored as u8 values.
	static_assert(ALV_MAX_INSTANCE_COUNT <= 255, "Culled instance indices might be stored as u8 values.");
	return FMath::Clamp((uint32)CVarAmbientLightingVolumeMaxInstanceCount.GetValueOnRenderThread(), 1u, (uint32)ALV_MAX_INSTANCE_COUNT);
}

static bool GetAmbientLightingVolumeWorldCullingUseAsync()
{
	return GSupportsEfficientAsyncCompute && CVarAmbientLightingVolumeWorldCullingUseAsync.GetValueOnRenderThread() > 0;
}

static uint32 GetAmbientLightingVolumeWorldCullingSize()
{
	return FMath::Clamp((uint32)CVarAmbientLightingVolumeWorldCullingSize.GetValueOnRenderThread(), 8u, 128u);
}

static uint32 GetAmbientLightingVolumeWorldCullingVerticalSubdivision()
{
	return FMath::Clamp((uint32)CVarAmbientLightingVolumeWorldCullingVerticalSubdivision.GetValueOnRenderThread(), 1u, 32u);
}

uint32 GetAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount(FStaticShaderPlatform Platform)
{
	if (const uint32 FixedVolumesPerVoxel = GetAmbientLightingVolumeFixedVolumesPerVoxel(Platform))
	{
		return FixedVolumesPerVoxel;
	}

	// This is the per voxel list length, not the submitted instance count (which is bounded by ALV_MAX_INSTANCE_COUNT).
	// We do not allow more than 255 instances since culled indices might be stored as u8 values.
	static_assert(ALV_MAX_INSTANCE_COUNT <= 255, "Culled instance indices might be stored as u8 values.");
	return FMath::Clamp((uint32)CVarAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount.GetValueOnRenderThread(), 1u, (uint32)ALV_MAX_INSTANCE_COUNT);
}

bool AmbientLightingVolumeUsesCompactLayout(FStaticShaderPlatform Platform)
{
	return GetAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount(Platform) <= ALV_COMPACT_LAYOUT_MAX_VOLUMES_PER_VOXEL;
}

bool AmbientLightingVolumeUsesMobileBakedTints(FStaticShaderPlatform Platform, bool bMobileMultiView)
{
	return IsMobilePlatform(Platform) && IsMobileDeferredShadingEnabled(Platform) && !bMobileMultiView && !AmbientLightingVolumeUsesCompactLayout(Platform);
}


bool ProjectSupportsAmbientLightingVolumes(FStaticShaderPlatform Platform)
{
	static FShaderPlatformCachedIniValue<bool> SupportAmbientLightingVolumesIniValue(TEXT("r.SupportAmbientLightingVolumes"));
	return SupportAmbientLightingVolumesIniValue.Get(Platform);
}

// Must match how PROJECT_SUPPORTS_AMBIENTLIGHTINGVOLUME_ON_LUMEN is set in ShaderCompiler.cpp
// and how the "ALVLMN" shader map key is appended in Shader.cpp.
bool PlatformSupportsAmbientLightingVolumesOnLumen(FStaticShaderPlatform Platform)
{
	static FShaderPlatformCachedIniValue<int32> EnableForLumenIniValue(TEXT("r.AmbientLightingVolume.EnableForLumen"));
	return ProjectSupportsAmbientLightingVolumes(Platform) && EnableForLumenIniValue.Get(Platform) > 0;
}

bool PlatformSupportsDiffuseFromCapture(FStaticShaderPlatform Platform)
{
	static FShaderPlatformCachedIniValue<bool> DiffuseFromCaptureIniValue(TEXT("r.ReflectionCapture.DiffuseFromCapture"));
	return ProjectSupportsAmbientLightingVolumes(Platform) && DiffuseFromCaptureIniValue.Get(Platform);
}

// Must match how PROJECT_AMBIENTLIGHTINGVOLUME_FIXED_VOLUMES_PER_VOXEL is set in GlobalBeginCompileShader.cpp
// and how the "ALVFVPV" shader map key is appended in Shader.cpp.
uint32 GetAmbientLightingVolumeFixedVolumesPerVoxel(FStaticShaderPlatform Platform)
{
	static FShaderPlatformCachedIniValue<int32> FixedVolumesPerVoxelIniValue(TEXT("r.AmbientLightingVolume.FixedVolumesPerVoxel"));
	return ProjectSupportsAmbientLightingVolumes(Platform) ? (uint32)FMath::Clamp(FixedVolumesPerVoxelIniValue.Get(Platform), 0, ALV_COMPACT_LAYOUT_MAX_VOLUMES_PER_VOXEL) : 0;
}

bool ShouldRenderAmbientLightingVolume(const FScene* Scene, const FSceneViewFamily& SceneViewFamily)
{
	// Check bIsReflectionCapture rather than bIsSceneCapture to specifically exclude ALVs from their own scene captures
	if (Scene && Scene->GetExtension<FReflectionEnvironmentSceneExtension>().HasAnyAmbientLightingVolume()
		&& !SceneViewFamily.UseDebugViewPS()
		&& SceneViewFamily.Views.Num()
		&& !SceneViewFamily.Views[0]->bIsReflectionCapture)
	{
		return ProjectSupportsAmbientLightingVolumes(Scene->GetShaderPlatform()) && CVarAmbientLightingVolume.GetValueOnRenderThread();
	}
	return false;
}

static bool ShouldAddALVsWorldCullingPass(FViewInfo& View)
{
	return View.AmbientLightingVolumeViewData.GPUInstanceCount > 0;
}

DECLARE_GPU_STAT(AmbientLightingVolumes);

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FAmbientLightingVolumeUniformParameters, "ALV");

static_assert(ALV_INSTANCE_DATA_UINT4_COUNT == 390, "Must match the AmbientLightingVolumeInstances uniform block size.");

// Always sized for the full uniform block, which a real UBO binding must cover. Instances past InstanceCount are left uninitialized.
// InstanceData starts with the null instance, followed by InstanceCount instances.
static FRDGBufferSRVRef CreateAmbientLightingVolumeInstanceUniformBlock(FRDGBuilder& GraphBuilder, const FAmbientLightingVolumeGPUInstanceData* InstanceData, uint32 InstanceCount)
{
	check(InstanceCount > 0 && InstanceCount <= ALV_MAX_INSTANCE_COUNT);
	FRDGBufferDesc Desc = FRDGBufferDesc::CreateStructuredDesc(sizeof(FUintVector4), ALV_INSTANCE_DATA_UINT4_COUNT);
	Desc.Usage |= EBufferUsageFlags::UniformBuffer;
	FRDGBufferRef Buffer = GraphBuilder.CreateBuffer(Desc, TEXT("AmbientLightingVolume.GPUInstanceData"));
	GraphBuilder.QueueBufferUpload(Buffer, InstanceData, sizeof(FAmbientLightingVolumeGPUInstanceData) * (ALV_NULL_INSTANCE_COUNT + InstanceCount), ERDGInitialDataFlags::NoCopy);
	return GraphBuilder.CreateSRV(Buffer);
}

static void SetDummyAmbientLightingVolumeUniformParameters(FRDGBuilder& GraphBuilder, FAmbientLightingVolumeUniformParameters& UniformParameters, FRDGTextureSRVRef WorldCullingDataTextureSRV)
{
	UniformParameters.AmbientLightingVolumeInstanceCount = 0;
	// The dummy block is zeroed, so it also provides the null instance that empty world culling slots point to.
	UniformParameters.AmbientLightingVolumeInstances = GUniformBlockDummyBuffer->GetSRV(GraphBuilder);

	UniformParameters.AmbientLightingVolumeWorldCullingDataTextureResolution = FUintVector3(1, 1, 1);
	UniformParameters.AmbientLightingVolumeWorldCullingDataTextureResolutionInv = FVector3f(1.0f, 1.0f, 1.0f);
	UniformParameters.AmbientLightingVolumeTranslatedWorldCullingAABBMin = FVector3f::Zero();
	UniformParameters.AmbientLightingVolumeTranslatedWorldCullingAABBMax = FVector3f::One();
	// Above ALV_COMPACT_LAYOUT_MAX_VOLUMES_PER_VOXEL so that shaders select the list layout, which skips positions outside the dummy AABB.
	UniformParameters.AmbientLightingVolumeWorldCullingMaxVoxelInstanceCount = ALV_MAX_INSTANCE_COUNT;
	UniformParameters.AmbientLightingVolumeWorldCullingDataTexture = WorldCullingDataTextureSRV;
}

void SetDummyAmbientLightingVolumeUniformParameters(FRDGBuilder& GraphBuilder, FAmbientLightingVolumeUniformParameters& UniformParameters)
{
	FRDGTextureSRVRef WorldCullingDataTextureSRV = GraphBuilder.CreateSRV(GSystemTextures.GetVolumetricBlackUintDummy(GraphBuilder));
	SetDummyAmbientLightingVolumeUniformParameters(GraphBuilder, UniformParameters, WorldCullingDataTextureSRV);
}

void SetDummyAmbientLightingVolumeForView(FRDGBuilder& GraphBuilder, FViewInfo& View)
{
	View.AmbientLightingVolumeViewData.GPUInstanceCount = 0;

	static FVector4f DummyCullingData(EForceInit::ForceInitToZero);
	View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBuffer = CreateVertexBuffer(GraphBuilder, TEXT("DUMMYAmbientLightingVolumeGPUInstanceCullingDataBuffer"),
		FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), 1), &DummyCullingData, sizeof(FVector4f) * 1, ERDGInitialDataFlags::NoCopy);
	View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBufferSRV = GraphBuilder.CreateSRV(View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBuffer, PF_A32B32G32R32F);

	View.AmbientLightingVolumeViewData.WorldCullingDataTexture = GSystemTextures.GetVolumetricBlackUintDummy(GraphBuilder);
	View.AmbientLightingVolumeViewData.WorldCullingDataTextureSRV = GraphBuilder.CreateSRV(View.AmbientLightingVolumeViewData.WorldCullingDataTexture);
	View.AmbientLightingVolumeViewData.WorldCullingDataTextureUAV = nullptr;

	FAmbientLightingVolumeUniformParameters* UniformParameters = GraphBuilder.AllocParameters<FAmbientLightingVolumeUniformParameters>();
	SetDummyAmbientLightingVolumeUniformParameters(GraphBuilder, *UniformParameters, View.AmbientLightingVolumeViewData.WorldCullingDataTextureSRV);

	View.AmbientLightingVolumeViewData.UniformParameters = UniformParameters;
	View.AmbientLightingVolumeViewData.UniformBuffer = GraphBuilder.CreateUniformBuffer(UniformParameters);
	View.AmbientLightingVolumeViewData.CullingUniformBuffer = nullptr;	// No culling pass runs without instances.
}

void SetDummyAmbientLightingVolumeForViews(FRDGBuilder& GraphBuilder, TArray<FViewInfo>& Views)
{
	for (FViewInfo& View : Views)
	{
		SetDummyAmbientLightingVolumeForView(GraphBuilder, View);
	}
}

void SetDummyAmbientLightingVolumeForViews(FRDGBuilder& GraphBuilder, TArray<FViewInfo*>& Views)
{
	for (FViewInfo* View : Views)
	{
		SetDummyAmbientLightingVolumeForView(GraphBuilder, *View);
	}
}


/*=============================================================================
	FScene functions
=============================================================================*/

/** Whether the volume's runtime reflection capture should be registered in the scene. */
static bool ShouldRegisterAmbientLightingVolumeSceneCapture(const FAmbientLightingVolumeBuildSettings& Settings, bool bHasSourceCubemap, EShaderPlatform ShaderPlatform)
{
	static auto* CVarRuntimeCapture = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.AmbientLightingVolume.AllowSceneCapture"));

	// Skip registration if we are in specified cubemap mode but have not specified a cubemap.
	if (Settings.bCopiesSourceCubemap && !bHasSourceCubemap)
	{
		return false;
	}

	const bool bContributesDiffuse = Settings.bSceneCaptureContributesDiffuse && PlatformSupportsDiffuseFromCapture(ShaderPlatform);

	return (bContributesDiffuse || Settings.bSceneCaptureContributesSpecular)
		&& CVarRuntimeCapture && CVarRuntimeCapture->GetValueOnAnyThread() != 0;
}

/** Whether a volume's skylight tint should be registered in the scene's ambient lighting volumes and applied to the scene. */
static bool ShouldRegisterAmbientLightingVolumeTint(const FAmbientLightingVolumeSceneProxy* VolumeProxy)
{
	static auto* CVarSkylightTint = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.AmbientLightingVolume.AllowSkylightTint"));

	return VolumeProxy->bTintEnabled && CVarSkylightTint && CVarSkylightTint->GetValueOnAnyThread() != 0;
}

void FReflectionEnvironmentSceneExtension::RegisterAmbientLightingVolumeCaptureGT(UAmbientLightingVolumeComponent& Component)
{
	const EShaderPlatform ShaderPlatform = Scene.GetShaderPlatform();
	if (!ProjectSupportsAmbientLightingVolumes(ShaderPlatform))
	{
		return; // Skip adding anything to skip later culling, rendering, etc.
	}

	// Every runtime captured volume is a budget candidate and starts active in the consume paths; the budget loop in
	// AllocateReflectionCaptures deactivates the over-budget subset and reactivates when back in budget.
	const UAmbientLightingVolumeComponent::FCaptureRecord& Record = Component.CaptureRecord;
	if (ShouldRegisterAmbientLightingVolumeSceneCapture(Record.Settings, !Record.SourceCubemap.IsExplicitlyNull(), ShaderPlatform))
	{
		if (!Record.Settings.bCopiesSourceCubemap)
		{
			ReflectionSceneData.RuntimeCaptureBudgetCandidates.AddUnique(&Component);
		}

		ActivateRuntimeReflectionCaptureGT(&Component);
	}
}

void FReflectionEnvironmentSceneExtension::UnregisterAmbientLightingVolumeCaptureGT(UAmbientLightingVolumeComponent& Component)
{
	if (!ProjectSupportsAmbientLightingVolumes(Scene.GetShaderPlatform()))
	{
		return;
	}

	// An inactive volume (no capture, over budget or reset) already released its capture state: no render command to queue.
	if (ReflectionSceneData.AllocatedAmbientLightingVolumesGameThread.Contains(&Component))
	{
		DeactivateRuntimeReflectionCaptureGT(&Component);
	}
	else
	{
		// A refresh requested while inactive must not carry over to the next render state.
		Component.RuntimeCaptureResetState();
	}
	ReflectionSceneData.RuntimeCaptureBudgetCandidates.Remove(&Component);
}

void FReflectionEnvironmentSceneExtension::ActivateRuntimeReflectionCaptureGT(UAmbientLightingVolumeComponent* Component)
{
	check(Component && Component->IsInRenderScene());

	ReflectionSceneData.AllocatedAmbientLightingVolumesGameThread.Add(Component);

	// A cubemap-sourced volume is added to PendingCubemapFills rather than RuntimeCaptureBudgetCandidates.
	if (Component->CaptureRecord.Settings.bCopiesSourceCubemap && SupportsTextureCubeArray(Scene.GetFeatureLevel()))
	{
		ReflectionSceneData.PendingCubemapFills.AddUnique(Component);
	}

	// The extension is allocated for the lifetime of the scene, so capturing it is as safe as capturing the scene was.
	ENQUEUE_RENDER_COMMAND(FActivateRuntimeReflectionCaptureCommand)(
		[this, Id = Component->CaptureRecord.Id](FRHICommandListBase& RHICmdList)
	{
		// Reactivating an active volume is a no-op (register-time add then a budget re-activate).
		FAmbientLightingVolumeSceneProxy* VolumeProxy = FindAmbientLightingVolume(Id);
		if (PendingCaptureActivations.Contains(Id) || (VolumeProxy && VolumeProxy->PackedIndex != INDEX_NONE))
		{
			return;
		}

		// Suppress shading until the timesliced capture has produced a full cubemap. A reactivated volume
		// re-allocates a slot and re-renders, so any prior bRenderedForShading state must not leak through the fade-in.
		if (FCaptureComponentSceneState* State = ReflectionSceneData.AllocatedAmbientLightingVolumeState.Find(Id))
		{
			State->bRenderedForShading = false;
			ReflectionSceneData.AllocatedReflectionCaptureStateHasChanged = true;
		}

		// The stream builds the proxy at the next scene update, which registers it.
		if (VolumeProxy)
		{
			RegisterRuntimeReflectionCapture(VolumeProxy, RHICmdList);
		}
		else
		{
			PendingCaptureActivations.Add(Id);
		}
	});
}

void FReflectionEnvironmentSceneExtension::DeactivateRuntimeReflectionCaptureGT(UAmbientLightingVolumeComponent* Component)
{
	check(Component && Component->IsInRenderScene());

	ReflectionSceneData.AllocatedAmbientLightingVolumesGameThread.Remove(Component);

	// Drop any queued cubemap fill; the slot this volume owned is released below, so filling it would be pointless and
	// would leave a dangling entry keeping the capture path awake.
	ReflectionSceneData.PendingCubemapFills.Remove(Component);

	// Drop the in-flight timeslice if it belonged to this volume, so the render dispatch doesn't keep capturing faces
	// for a volume that is no longer active.
	if (ReflectionSceneData.RuntimeCaptureTimesliceComponent == Component)
	{
		ReflectionSceneData.RuntimeCaptureTimesliceComponent = nullptr;
	}

	// Reset runtime capture related values to defaults, so it starts at a fresh state if it is reactivated
	Component->RuntimeCaptureResetState();

	// The proxy may not be built yet: the activation then waits in PendingCaptureActivations.
	ENQUEUE_RENDER_COMMAND(FDeactivateRuntimeReflectionCaptureCommand)(
		[this, Id = Component->CaptureRecord.Id](FRHICommandListBase&)
	{
		PendingCaptureActivations.Remove(Id);
		ReleaseRuntimeCaptureState(Id);

		FAmbientLightingVolumeSceneProxy* VolumeProxy = FindAmbientLightingVolume(Id);
		if (VolumeProxy && VolumeProxy->PackedIndex != INDEX_NONE)
		{
			UnregisterRuntimeReflectionCapture(VolumeProxy);
		}
	});
}

using FAmbientLightingVolumeEntity = UE::StateStream::AmbientLightingVolume::FEntity;
using FAmbientLightingVolumeContext = UE::StateStream::TRenderConsumerContext<FAmbientLightingVolumeEntity>;

void FReflectionEnvironmentSceneExtension::UpdateSceneAmbientLightingVolumes(FRHICommandListBase& RHICmdList)
{
	using namespace UE::StateStream::AmbientLightingVolume;

	// Without project support InitExtension subscribes no stream, so there is nothing to consume.
	UE::StateStream::FRenderStateStreamConsumer* Consumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!Consumer || !ProjectSupportsAmbientLightingVolumes(Scene.GetShaderPlatform()))
	{
		return;
	}

	Consumer->ForeachDeletedEntities([this, Consumer](const FAmbientLightingVolumeEntity&, const FAmbientLightingVolumeContext& Context)
	{
		const int32 Id = Context.SceneDataId;
		// Never added (created and deleted within one window).
		if (Id == INDEX_NONE)
		{
			return;
		}
		FAmbientLightingVolume& Volume = StreamAmbientLightingVolumes[Id];
		SetAmbientLightingVolumeTint(Volume, false);
		if (Volume.Proxy->PackedIndex != INDEX_NONE)
		{
			UnregisterRuntimeReflectionCapture(Volume.Proxy.Get());
		}
		CaptureIdToStreamIndex.Remove(Volume.Proxy->Id);
		StreamAmbientLightingVolumes.RemoveAt(Id);
		// Its id is freed: a stale binding would hide a recreated entity from the created walk.
		Consumer->RemoveRenderData<FAmbientLightingVolumeEntity>(Context.EntityIndex);
	});

	// Created walks only report unbound entities, so each volume is built once. One already deleted is skipped rather than filtered out:
	// a !Deleted filter copies the whole valid set on every update.
	Consumer->ForeachFilteredComponents(
		UE::StateStream::Filter::Created && UE::StateStream::Filter::Valid<FBuildComponent> && UE::StateStream::Filter::Valid<FTransformComponent> && UE::StateStream::Filter::Valid<FDataComponent>,
		[this, Consumer](const UE::StateStream::TComponentIterator<FAmbientLightingVolumeEntity>& ComponentIterator, const FAmbientLightingVolumeContext& Context)
	{
		if (Context.bIsDeleted)
		{
			return;
		}
		const FBuildComponent& Build = ComponentIterator.GetComponentData<FBuildComponent>();
		const FMatrix Transform = ComponentIterator.GetComponentData<FTransformComponent>().Transform.ToMatrixWithScale();
		const FAmbientLightingVolumeCaptureId CaptureId{ ComponentIterator.GetEntityData().Serial };

		FAmbientLightingVolume Volume;
		Volume.Proxy = MakeUnique<FAmbientLightingVolumeSceneProxy>(Build.Settings, ComponentIterator.GetComponentData<FDataComponent>().Data, Transform, CaptureId, Build.ViewFeedback);
		const int32 Id = StreamAmbientLightingVolumes.Add(MoveTemp(Volume));
		CaptureIdToStreamIndex.Add(CaptureId, Id);
		Consumer->AddRenderData<FAmbientLightingVolumeEntity>(Context.EntityIndex, Id);

		// Tint registration is budget-independent: a volume tints whenever the tint feature is on, whether or not its capture is in budget.
		FAmbientLightingVolume& Added = StreamAmbientLightingVolumes[Id];
		SetAmbientLightingVolumeTint(Added, ShouldRegisterAmbientLightingVolumeTint(Added.Proxy.Get()));
	});

	// Activations whose proxy the created walk just built; the others wait for theirs.
	for (TSet<FAmbientLightingVolumeCaptureId>::TIterator It = PendingCaptureActivations.CreateIterator(); It; ++It)
	{
		if (FAmbientLightingVolumeSceneProxy* VolumeProxy = FindAmbientLightingVolume(*It))
		{
			RegisterRuntimeReflectionCapture(VolumeProxy, RHICmdList);
			It.RemoveCurrent();
		}
	}

	// Dirty walks only report bound entities. Those created this window were built from their latest writes, so the walks skip them.
	// Transform first: a shape change in the same window rederives the radius from it.
	Consumer->ForeachDirtyComponents([this, &RHICmdList](const FTransformComponent& ComponentData, const FAmbientLightingVolumeContext& Context)
	{
		if (!Context.bIsCreated)
		{
			ApplyAmbientLightingVolumeTransform(StreamAmbientLightingVolumes[Context.SceneDataId].Proxy.Get(), ComponentData.Transform.ToMatrixWithScale(), RHICmdList);
		}
	});
	Consumer->ForeachDirtyComponents([this, &RHICmdList](const FDataComponent& ComponentData, const FAmbientLightingVolumeContext& Context)
	{
		if (Context.bIsCreated)
		{
			return;
		}
		FAmbientLightingVolume& Volume = StreamAmbientLightingVolumes[Context.SceneDataId];
		ApplyAmbientLightingVolumeData(Volume.Proxy.Get(), ComponentData.Data, RHICmdList);
		SetAmbientLightingVolumeTint(Volume, ShouldRegisterAmbientLightingVolumeTint(Volume.Proxy.Get()));
	});
}

FAmbientLightingVolumeSceneProxy* FReflectionEnvironmentSceneExtension::FindAmbientLightingVolume(FAmbientLightingVolumeCaptureId Id) const
{
	const int32* Index = CaptureIdToStreamIndex.Find(Id);
	return Index ? StreamAmbientLightingVolumes[*Index].Proxy.Get() : nullptr;
}

void FReflectionEnvironmentSceneExtension::SetAmbientLightingVolumeTint(FAmbientLightingVolume& Volume, bool bTint)
{
	if (Volume.bTinted != bTint)
	{
		Volume.bTinted = bTint;
		if (bTint)
		{
			checkSlow(!AmbientLightingVolumes.Contains(Volume.Proxy.Get()));
			AmbientLightingVolumes.Push(Volume.Proxy.Get());
		}
		else
		{
			AmbientLightingVolumes.RemoveSingle(Volume.Proxy.Get());
		}
	}
}

void FReflectionEnvironmentSceneExtension::RegisterRuntimeReflectionCapture(FAmbientLightingVolumeSceneProxy* VolumeProxy, FRHICommandListBase& RHICmdList)
{
	check(VolumeProxy->PackedIndex == INDEX_NONE);

	ReflectionSceneData.SetRegisteredReflectionCapturesHasChanged();
	const int32 PackedIndex = ReflectionSceneData.RegisteredReflectionCaptures.Add(VolumeProxy);

	VolumeProxy->PackedIndex = PackedIndex;
	ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.Add(FSphere(VolumeProxy->Position.GetVector3d(), VolumeProxy->InfluenceRadius));

	if (Scene.GetFeatureLevel() <= ERHIFeatureLevel::ES3_1)
	{
		VolumeProxy->UpdateMobileUniformBuffer(RHICmdList);
	}

	checkSlow(ReflectionSceneData.RegisteredReflectionCaptures.Num() == ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.Num());
}

void FReflectionEnvironmentSceneExtension::UnregisterRuntimeReflectionCapture(FAmbientLightingVolumeSceneProxy* VolumeProxy)
{
	if (ShouldCacheReflectionCaptures())
	{
		RemoveCachedReflectionCaptureFromAllPrimitives(VolumeProxy);
	}

	// Remove the capture from registered reflection captures and condense the array.
	if (!ReflectionSceneData.RegisteredReflectionCaptures.IsValidIndex(VolumeProxy->PackedIndex))
	{
		return;
	}

	ReflectionSceneData.SetRegisteredReflectionCapturesHasChanged();

	const int32 CaptureIndex = VolumeProxy->PackedIndex;
	ReflectionSceneData.RegisteredReflectionCaptures.RemoveAtSwap(CaptureIndex);
	ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.RemoveAtSwap(CaptureIndex);
	VolumeProxy->PackedIndex = INDEX_NONE;

	if (ReflectionSceneData.RegisteredReflectionCaptures.IsValidIndex(CaptureIndex))
	{
		FReflectionCaptureProxyBase* OtherCapture = ReflectionSceneData.RegisteredReflectionCaptures[CaptureIndex];
		OtherCapture->PackedIndex = CaptureIndex;
	}

	checkSlow(ReflectionSceneData.RegisteredReflectionCaptures.Num() == ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.Num());
}

void FReflectionEnvironmentSceneExtension::ReleaseRuntimeCaptureState(FAmbientLightingVolumeCaptureId Id)
{
	// Free any in-flight refresh blend owned by this volume so its reserved slot becomes available again.
	for (FReflectionEnvironmentSceneData::FSmoothBlendEntry& Entry : ReflectionSceneData.RuntimeSmoothBlendSlots)
	{
		if (Entry.OwnerId == Id)
		{
			Entry = {};
		}
	}

	// Release the cubemap slot and shading state this volume owns, mirroring the baked ReleaseReflectionCubemap.
	if (const FCaptureComponentSceneState* State = ReflectionSceneData.AllocatedAmbientLightingVolumeState.Find(Id))
	{
		bool bReleaseSlot = true;

		// A shared slot is only released with its last member.
		if (FReflectionEnvironmentSceneData::FSharedCubemapSlot* SharedSlot = !State->SharedCubemapHash.IsZero() ? ReflectionSceneData.SharedCubemapSlots.Find(State->SharedCubemapHash) : nullptr)
		{
			SharedSlot->Members.RemoveSingleSwap(Id);

			bReleaseSlot = SharedSlot->Members.IsEmpty();
			if (bReleaseSlot)
			{
				ReflectionSceneData.SharedCubemapSlots.Remove(State->SharedCubemapHash);
			}
		}

		if (bReleaseSlot && ReflectionSceneData.CubemapArraySlotsUsed.IsValidIndex(State->CubemapIndex))
		{
			ReflectionSceneData.CubemapArraySlotsUsed[State->CubemapIndex] = false;
		}

		ReflectionSceneData.AllocatedAmbientLightingVolumeState.Remove(Id);
		ReflectionSceneData.AllocatedReflectionCaptureStateHasChanged = true;
	}
}

void FReflectionEnvironmentSceneExtension::ApplyAmbientLightingVolumeTransform(FAmbientLightingVolumeSceneProxy* VolumeProxy, const FMatrix& Transform, FRHICommandListBase& RHICmdList)
{
	// FAmbientLightingVolumeSceneProxy::SetTransform derives InfluenceRadius from scale internally, so unlike the
	// baked path there is no radius to assign here.
	VolumeProxy->SetTransform(Transform);

	// No registry slot means nothing to republish, see ApplyAmbientLightingVolumeData
	if (VolumeProxy->PackedIndex != INDEX_NONE)
	{
		RefreshReflectionCaptureBounds(VolumeProxy, Transform, RHICmdList);
	}
}

void FReflectionEnvironmentSceneExtension::ApplyAmbientLightingVolumeData(FAmbientLightingVolumeSceneProxy* VolumeProxy, const FAmbientLightingVolumeRenderData& NewData, FRHICommandListBase& RHICmdList)
{
	const bool bShapeChanged = VolumeProxy->VolumeShape != NewData.VolumeShape;
	const bool bTransitionDistanceChanged = VolumeProxy->SoftTransitionDistance != NewData.SoftTransitionDistance;
	const bool bCullDistanceChanged = VolumeProxy->CullDistance != NewData.CullDistance || VolumeProxy->CullDistanceFadeRange != NewData.CullDistanceFadeRange;

	VolumeProxy->ApplyRenderData(NewData);

	// The cull distance is send into reflection capture uniform buffer along with the bounds.
	const bool bNeedsReflectionRegistryRefresh = bShapeChanged || bTransitionDistanceChanged || bCullDistanceChanged;

	// A tint-only volume, one disabled by r.AmbientLightingVolume.AllowSceneCapture, or one the budget loop
	// deactivated has no registry slot, so there is nothing to republish there and the refresh would only cost a
	// needless uniform buffer rebuild.
	const bool bNeedsBoundsRepublish = bNeedsReflectionRegistryRefresh && VolumeProxy->PackedIndex != INDEX_NONE;

	if (bShapeChanged || bNeedsBoundsRepublish)
	{
		const FMatrix CurrentTransform = VolumeProxy->VolumeTransform.ToMatrixWithScale();

		// InfluenceRadius changes depending on the selected shape, so we need to rederive it in SetTransform before publishing if the shape changed
		// And even if we don't need to republish, we still want to update InfluenceRadius so it's properly cached
		if (bShapeChanged)
		{
			VolumeProxy->SetTransform(CurrentTransform);
		}

		if (bNeedsBoundsRepublish)
		{
			RefreshReflectionCaptureBounds(VolumeProxy, CurrentTransform, RHICmdList);
		}
	}
}


/*=============================================================================
	Ambient lighting volume world culling
=============================================================================*/

class FAmbientLightingVolumeWorldCullingCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FAmbientLightingVolumeWorldCullingCS);
	SHADER_USE_PARAMETER_STRUCT(FAmbientLightingVolumeWorldCullingCS, FGlobalShader);

public:
	const static uint32 GroupSize = 4;	// 4x4x4 threads, one per voxel of the 3D culling grid.

	// Writes the compact layout with 1 or 2 volumes per voxel. 0 writes the per voxel list layout.
	class FCompactLayoutVolumesPerVoxel : SHADER_PERMUTATION_RANGE_INT("ALV_WORLD_CULLING_COMPACT_LAYOUT_VOLUMES_PER_VOXEL", 0, ALV_COMPACT_LAYOUT_MAX_VOLUMES_PER_VOXEL + 1);
	using FPermutationDomain = TShaderPermutationDomain<FCompactLayoutVolumesPerVoxel>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FAmbientLightingVolumeUniformParameters, ALV)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, AmbientLightingVolumeCullingDataBuffer)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<uint>, AmbientLightingVolumeWorldCullingDataTextureUAV)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		// r.AmbientLightingVolume.FixedVolumesPerVoxel=1 and 2 each use a single layout. Otherwise, the layout is selected at runtime.
		const FPermutationDomain PermutationVector(Parameters.PermutationId);
		const uint32 FixedVolumesPerVoxel = GetAmbientLightingVolumeFixedVolumesPerVoxel(Parameters.Platform);
		return FixedVolumesPerVoxel == 0 || PermutationVector.Get<FCompactLayoutVolumesPerVoxel>() == int32(FixedVolumesPerVoxel);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE"), GroupSize);
	}
};
IMPLEMENT_GLOBAL_SHADER(FAmbientLightingVolumeWorldCullingCS, "/Engine/Private/AmbientLightingVolumes/AmbientLightingVolumeCulling.usf", "AmbientLightingVolumeWorldCullingCS", SF_Compute);

static void AmbientLightingVolumeViewWorldCullingPass(FViewInfo& View, FRDGBuilder& GraphBuilder)
{
	check(View.AmbientLightingVolumeViewData.GPUInstanceCount > 0);

	FAmbientLightingVolumeWorldCullingCS::FParameters* PassParameters	= GraphBuilder.AllocParameters<FAmbientLightingVolumeWorldCullingCS	::FParameters>();
	PassParameters->View												= View.ViewUniformBuffer;

	// This pass writes the culling data textures, so bind the culling variant of the uniform buffer: it references dummy culling data textures instead.
	PassParameters->ALV													= View.AmbientLightingVolumeViewData.CullingUniformBuffer;

	PassParameters->AmbientLightingVolumeCullingDataBuffer				= View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBufferSRV;
	PassParameters->AmbientLightingVolumeWorldCullingDataTextureUAV		= View.AmbientLightingVolumeViewData.WorldCullingDataTextureUAV;

	// One thread per voxel of the culling grid (the texture Z dimension also contains the per voxel instance lists, so do not dispatch over it).
	const FUintVector3& WorldCullingResolution = View.AmbientLightingVolumeViewData.UniformParameters->AmbientLightingVolumeWorldCullingDataTextureResolution;
	const FIntVector NumGroups = FIntVector::DivideAndRoundUp(FIntVector(WorldCullingResolution.X, WorldCullingResolution.Y, WorldCullingResolution.Z), FAmbientLightingVolumeWorldCullingCS::GroupSize);

	ERDGPassFlags PassFlag = GetAmbientLightingVolumeWorldCullingUseAsync() ? ERDGPassFlags::AsyncCompute : ERDGPassFlags::Compute;
	FAmbientLightingVolumeWorldCullingCS::FPermutationDomain PermutationVector;
	const uint32 MaxVoxelInstanceCount = GetAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount(View.GetShaderPlatform());
	PermutationVector.Set<FAmbientLightingVolumeWorldCullingCS::FCompactLayoutVolumesPerVoxel>(AmbientLightingVolumeUsesCompactLayout(View.GetShaderPlatform()) ? int32(MaxVoxelInstanceCount) : 0);
	TShaderMapRef<FAmbientLightingVolumeWorldCullingCS> ComputeShader(View.ShaderMap, PermutationVector);
	FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("AmbientLightingVolume.WorldCulling"), PassFlag, ComputeShader, PassParameters, NumGroups);
}

/*=============================================================================
	GPU instance buffer creation + culling dispatch
=============================================================================*/

static void CreateViewAmbientLightingVolumeBufferSRV(const FScene* Scene, FViewInfo& View, FRDGBuilder& GraphBuilder, TBitArray<>* OutDebugSubmittedMask)
{
	TConstArrayView<FAmbientLightingVolumeSceneProxy*> AmbientLightingVolumes = Scene->GetExtension<FReflectionEnvironmentSceneExtension>().GetAmbientLightingVolumes();
	const uint32 InstanceCount = (uint32)AmbientLightingVolumes.Num();
	if (InstanceCount == 0)
	{
		SetDummyAmbientLightingVolumeForView(GraphBuilder, View);
		return;
	}

	// Temporary unsorted GPU instance data and per-instance translated world-space center positions, used while we build the sort keys.
	FAmbientLightingVolumeGPUInstanceData* UnsortedInstanceData = (FAmbientLightingVolumeGPUInstanceData*)GraphBuilder.Alloc(sizeof(FAmbientLightingVolumeGPUInstanceData) * InstanceCount, 16);
	FVector3f* UnsortedCenterTranslatedWorldPos = (FVector3f*)GraphBuilder.Alloc(sizeof(FVector3f) * InstanceCount, 16);
	FBox3d*    UnsortedWorldAABB = (FBox3d*)GraphBuilder.Alloc(sizeof(FBox3d) * InstanceCount, 16);
	TArray<FAmbientLightingVolumeSortKey> SortKeys;
	SortKeys.SetNumUninitialized(InstanceCount);

#if UE_WITH_RENDER_VISUALIZATION
	TArray<int32> UnsortedSceneIndices;
	if (OutDebugSubmittedMask)
	{
		OutDebugSubmittedMask->Init(false, int32(InstanceCount));
		UnsortedSceneIndices.SetNumUninitialized(int32(InstanceCount));
	}
#endif // UE_WITH_RENDER_VISUALIZATION

	const FConvexVolume& ViewFrustum = View.GetCullingFrustum();
	const bool bLumenIsUsed = PlatformSupportsAmbientLightingVolumesOnLumen(View.GetShaderPlatform()) && (ShouldRenderLumenDiffuseGI(Scene, View) || ShouldRenderLumenReflections(View));

	uint32 FinalCount = 0;
	for (int32 VolumeIndex = 0; VolumeIndex < AmbientLightingVolumes.Num(); ++VolumeIndex)
	{
		FAmbientLightingVolumeSceneProxy* Proxy = AmbientLightingVolumes[VolumeIndex];

		const bool bIsIdentity = (Proxy->BlendMode == uint8(EAmbientLightingVolumeBlendMode::Multiply))
			&& Proxy->DiffuseTint.R == 1.0f && Proxy->DiffuseTint.G == 1.0f && Proxy->DiffuseTint.B == 1.0f
			&& Proxy->SpecularTint.R == 1.0f && Proxy->SpecularTint.G == 1.0f && Proxy->SpecularTint.B == 1.0f;
	
		if (!Proxy->bTintEnabled || bIsIdentity)
		{
			continue;
		}

		// Volumes beyond their cull distance are skipped entirely so that they do not extend the world voxel culling AABB.
		const float DistanceFade = FAmbientLightingVolumeRenderData::ComputeCullDistanceFade(
			float(FVector::Dist(View.ViewMatrices.GetViewOrigin(), Proxy->VolumeTransform.GetTranslation())),
			Proxy->CullDistance, Proxy->CullDistanceFadeRange);
		if (DistanceFade <= 0.0f)
		{
			continue;
		}

		const FVector3f VolumeTranslatedWorldPosition(View.ViewMatrices.GetPreViewTranslation() + Proxy->VolumeTransform.GetTranslation());
		const bool bIsSphere = uint32(Proxy->VolumeShape) == uint32(UAmbientLightingVolumeComponentShape::Sphere);

		// We compute a tight min/max box extent of the volume for world space voxel culling and view frustum culling.
		FVector BoxCenter = Proxy->VolumeTransform.GetTranslation();
		FMatrix VolumeTransformMatrix = Proxy->VolumeTransform.ToMatrixWithScale();
		FBox3d WorldAABB;
		if (bIsSphere)
		{
			// The ellipsoid's exact half extent along a world axis is the length of the vector made of that world axis' component from each scaled local axis.
			const FVector ScaledAxisX = VolumeTransformMatrix.GetScaledAxis(EAxis::X);
			const FVector ScaledAxisY = VolumeTransformMatrix.GetScaledAxis(EAxis::Y);
			const FVector ScaledAxisZ = VolumeTransformMatrix.GetScaledAxis(EAxis::Z);
			const FVector SphereExtent(
				FVector(ScaledAxisX.X, ScaledAxisY.X, ScaledAxisZ.X).Size(),
				FVector(ScaledAxisX.Y, ScaledAxisY.Y, ScaledAxisZ.Y).Size(),
				FVector(ScaledAxisX.Z, ScaledAxisY.Z, ScaledAxisZ.Z).Size());
			WorldAABB = FBox3d::BuildAABB(BoxCenter, SphereExtent);
		}
		else
		{
			const FVector BoxVertex000 = VolumeTransformMatrix.TransformVector(FVector(-1.0, -1.0, -1.0));
			const FVector BoxVertex001 = VolumeTransformMatrix.TransformVector(FVector(-1.0, -1.0,  1.0));
			const FVector BoxVertex011 = VolumeTransformMatrix.TransformVector(FVector(-1.0,  1.0,  1.0));
			const FVector BoxVertex010 = VolumeTransformMatrix.TransformVector(FVector(-1.0,  1.0, -1.0));

			FVector Points[8] = { -BoxVertex000, BoxVertex000, -BoxVertex001, BoxVertex001, -BoxVertex011, BoxVertex011, -BoxVertex010, BoxVertex010 };
			WorldAABB = FBox3d(Points, 8);
			WorldAABB = WorldAABB.MoveTo(BoxCenter);
		}

		// When lumen is not used, we can ignore volumes that are out of the view frustum.
		if (!bLumenIsUsed)
		{
			if (!ViewFrustum.IntersectBox(WorldAABB.GetCenter(), WorldAABB.GetExtent()))
			{
				continue;
			}
		}

		FAmbientLightingVolumeGPUInstanceData* It = &UnsortedInstanceData[FinalCount];

		// Keeps the inverse scales finite for degenerate volumes.
		const FVector3f Scales = FVector3f(Proxy->VolumeTransform.GetScale3D().GetAbs()).ComponentMax(FVector3f(0.0001f));
		const FVector3f InvScales = FVector3f(1.0f) / Scales;
		const float SoftTransitionDistance = Proxy->SoftTransitionDistance;

		auto MakeUnitVolumeRow = [&VolumeTranslatedWorldPosition](const FVector3f& UnitAxis, float InvScale)
		{
			const FVector3f ScaledAxis = UnitAxis * InvScale;
			return FVector4f(ScaledAxis, -FVector3f::DotProduct(ScaledAxis, VolumeTranslatedWorldPosition));
		};
		It->TranslatedWorldToUnitVolume[0] = MakeUnitVolumeRow(FVector3f(Proxy->VolumeTransform.GetUnitAxis(EAxis::X)), InvScales.X);
		It->TranslatedWorldToUnitVolume[1] = MakeUnitVolumeRow(FVector3f(Proxy->VolumeTransform.GetUnitAxis(EAxis::Y)), InvScales.Y);
		It->TranslatedWorldToUnitVolume[2] = MakeUnitVolumeRow(FVector3f(Proxy->VolumeTransform.GetUnitAxis(EAxis::Z)), InvScales.Z);

		It->FalloffScale	= bIsSphere ? InvScales * SoftTransitionDistance : Scales / SoftTransitionDistance;

		// No need to represent negative tints
		It->DiffuseTint		= FVector3f(FMath::Max(Proxy->DiffuseTint.R, 0.0f), FMath::Max(Proxy->DiffuseTint.G, 0.0f), FMath::Max(Proxy->DiffuseTint.B, 0.0f));
		It->SpecularTint	= FVector3f(FMath::Max(Proxy->SpecularTint.R, 0.0f), FMath::Max(Proxy->SpecularTint.G, 0.0f), FMath::Max(Proxy->SpecularTint.B, 0.0f));

		ensure(uint32(Proxy->VolumeShape) == 0 || uint32(Proxy->VolumeShape) == 1); // Only two shapes supported for now, see the Flags bits.
		ensure(uint32(Proxy->BlendMode) == 0 || uint32(Proxy->BlendMode) == 1);		// Only two blend modes supported for now, see the Flags bits.
		It->Flags			= (uint32(Proxy->VolumeShape) & 0x1) | ((Proxy->BlendMode == uint8(EAmbientLightingVolumeBlendMode::AlphaBlend) ? 1u : 0u) << 1);
		It->DistanceFade	= DistanceFade;
		It->Padding1		= 0;

		// Cache the translated world space center so we can compute the per-view distance for sorting below.
		UnsortedCenterTranslatedWorldPos[FinalCount] = VolumeTranslatedWorldPosition;
		UnsortedWorldAABB[FinalCount]				 = WorldAABB;

#if UE_WITH_RENDER_VISUALIZATION
		if (OutDebugSubmittedMask)
		{
			UnsortedSceneIndices[int32(FinalCount)] = VolumeIndex;
		}
#endif // UE_WITH_RENDER_VISUALIZATION

		FAmbientLightingVolumeSortKey* SortKey	= &SortKeys[FinalCount];
		SortKey->AmbientLightVolume.Index			= FinalCount;
		SortKey->AmbientLightVolume.Distance		= 0;	// Filled up right before sorting according to a view
		SortKey->AmbientLightVolume.Priority		= FAmbientLightingVolumeRenderData::MaxAbsVolumeSortPriority - Proxy->VolumeSortPriority; // Inverted so that the ascending sort puts the highest priority first

		FinalCount++;
	}

	if (FinalCount == 0)
	{
		SetDummyAmbientLightingVolumeForView(GraphBuilder, View);
		return;
	}

	// Shrink the array to only what is needed in order for the sort to correctly work on only what is needed.
	SortKeys.SetNum(FinalCount, EAllowShrinking::No);

	// 1. Sort all the volumes by priority then distance, highest priority and nearest first.
	const FVector3f ViewTranslatedWorldPosition = FVector3f(View.ViewMatrices.GetTranslatedViewMatrix().GetOrigin());
	for (uint32 i = 0; i < FinalCount; ++i)
	{
		const uint64 Index = SortKeys[i].AmbientLightVolume.Index;
		const float DistanceToView = (UnsortedCenterTranslatedWorldPos[Index] - ViewTranslatedWorldPosition).Size();
		SortKeys[i].AmbientLightVolume.Distance = BitCast<uint32>(DistanceToView);
	}
	SortKeys.Sort();

	// We limit the instance count to the per view budget. Lower priority/back-most volumes are discarded first.
	const uint32 UnculledCount = FinalCount;
	FinalCount = FMath::Min(FinalCount, GetAmbientLightingVolumeMaxInstanceCount());

	FBox3d TranslatedWorldAABB(EForceInit::ForceInit);

	// 2. Build the final GPU data in sorted order: packed instances go to the instance uniform block, AABBs to the culling buffer.
	FAmbientLightingVolumeGPUInstanceData* InstanceData = (FAmbientLightingVolumeGPUInstanceData*)GraphBuilder.Alloc(sizeof(FAmbientLightingVolumeGPUInstanceData) * (ALV_NULL_INSTANCE_COUNT + FinalCount), 16);
	FMemory::Memzero(InstanceData[0]);
	FVector4f* TranslatedWorldCullingData = (FVector4f*)GraphBuilder.Alloc(sizeof(FVector4f) * FinalCount * ALV_CULLING_FLOAT4_PER_INSTANCE, 16);
	for (uint32 i = 0; i < FinalCount; ++i)
	{
		const FAmbientLightingVolumeSortKey SortedKey = SortKeys[i];
		const int32 CompactedIndex = int32(SortedKey.AmbientLightVolume.Index);
		InstanceData[ALV_NULL_INSTANCE_COUNT + i] = UnsortedInstanceData[CompactedIndex];

		// Only extend the world voxel culling AABB if that volume needs to be accounted for.
		const FBox3d WorldAABB = UnsortedWorldAABB[CompactedIndex];
		FBox3d VolumeTranslatedWorldAABB = WorldAABB.MoveTo(WorldAABB.GetCenter() + View.ViewMatrices.GetPreViewTranslation());
		TranslatedWorldAABB += VolumeTranslatedWorldAABB;

		// Culling data is the volume's translated world space AABB.
		TranslatedWorldCullingData[i * ALV_CULLING_FLOAT4_PER_INSTANCE + 0] = FVector4f(FVector3f(VolumeTranslatedWorldAABB.Min), 0.0f);
		TranslatedWorldCullingData[i * ALV_CULLING_FLOAT4_PER_INSTANCE + 1] = FVector4f(FVector3f(VolumeTranslatedWorldAABB.Max), 0.0f);

#if UE_WITH_RENDER_VISUALIZATION
		if (OutDebugSubmittedMask)
		{
			const int32 SceneIndex = UnsortedSceneIndices[CompactedIndex];
			(*OutDebugSubmittedMask)[SceneIndex] = true;
		}
#endif // UE_WITH_RENDER_VISUALIZATION
	}

	// The world culling grid tightly fits the volumes bounds on each axis.
	// Make sure the box has a non null extent on each axis so that the world position to voxel mapping is well defined.
	TranslatedWorldAABB.Max.X = FMath::Max(TranslatedWorldAABB.Max.X, TranslatedWorldAABB.Min.X + SMALL_NUMBER);
	TranslatedWorldAABB.Max.Y = FMath::Max(TranslatedWorldAABB.Max.Y, TranslatedWorldAABB.Min.Y + SMALL_NUMBER);
	TranslatedWorldAABB.Max.Z = FMath::Max(TranslatedWorldAABB.Max.Z, TranslatedWorldAABB.Min.Z + SMALL_NUMBER);

	View.AmbientLightingVolumeViewData.GPUInstanceCount = FinalCount;
	View.AmbientLightingVolumeViewData.BudgetCulledInstanceCount = UnculledCount - FinalCount;
	View.AmbientLightingVolumeViewData.TranslatedWorldAABB = TranslatedWorldAABB;

	View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBuffer = CreateVertexBuffer(
		GraphBuilder, TEXT("AmbientLightingVolume.GPUInstanceCullingDataBuffer"),
		FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), FinalCount * ALV_CULLING_FLOAT4_PER_INSTANCE),
		TranslatedWorldCullingData, FinalCount * ALV_CULLING_FLOAT4_PER_INSTANCE * sizeof(FVector4f), ERDGInitialDataFlags::NoCopy);
	View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBufferSRV = GraphBuilder.CreateSRV(View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBuffer, PF_A32B32G32R32F);

	const uint32 AmbientLightingVolumeWorldCullingMaxVoxelInstanceCount = GetAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount(View.GetShaderPlatform());

	// With two volumes per voxel, the compact layout stores both instance indices in a single 16 bit texel, using ALV_COMPACT_LAYOUT_INSTANCE_INDEX_BITS bits per index.
	static_assert(ALV_MAX_INSTANCE_COUNT < (1 << ALV_COMPACT_LAYOUT_INSTANCE_INDEX_BITS) && ALV_COMPACT_LAYOUT_MAX_VOLUMES_PER_VOXEL * ALV_COMPACT_LAYOUT_INSTANCE_INDEX_BITS <= 16, "Compact layout instance indices must fit in R16.");
	EPixelFormat CullingDataFormat = AmbientLightingVolumeWorldCullingMaxVoxelInstanceCount == 2 ? PF_R16_UINT : PF_R8_UINT;
	if (!UE::PixelFormat::HasCapabilities(CullingDataFormat, EPixelFormatCapabilities::UAV))
	{
		// Some mobile platforms do not support UAV onto R8 or R16. A 32bit single channel format is required to keep both compact layout instance indices.
		CullingDataFormat = PF_R32_UINT;
		check(UE::PixelFormat::HasCapabilities(CullingDataFormat, EPixelFormatCapabilities::UAV));
	}

	// Create the 3D texture that will contain the world culled result: a block of depth slices with the per voxel instance count, followed by one block of depth slices per culled instance index.
	uint32 AmbientLightingVolumeWorldCullingSliceCount = AmbientLightingVolumeWorldCullingMaxVoxelInstanceCount + 1; // +1 because the first block of depth slices is the culled instance count
	if (AmbientLightingVolumeUsesCompactLayout(View.GetShaderPlatform()))
	{
		// The compact layout stores the voxel's instance indices in the first block of depth slices instead of the count, so no other block is needed.
		AmbientLightingVolumeWorldCullingSliceCount = 1;
	}

	// The texture Z dimension is (VerticalSubdivision * SliceCount): reduce the vertical subdivision only if that would exceed what the platform supports for volume textures.
	const uint32 MaxWorldCullingVerticalSubdivision = FMath::Max(1u, uint32(GMaxVolumeTextureDimensions) / AmbientLightingVolumeWorldCullingSliceCount);
	const uint32 AmbientLightingVolumeWorldCullingSize = GetAmbientLightingVolumeWorldCullingSize();
	const uint32 AmbientLightingVolumeWorldCullingVerticalSubdivision = FMath::Min(GetAmbientLightingVolumeWorldCullingVerticalSubdivision(), MaxWorldCullingVerticalSubdivision);
	const FIntVector WorldCullingDataTextureResolution = FIntVector(AmbientLightingVolumeWorldCullingSize, AmbientLightingVolumeWorldCullingSize, AmbientLightingVolumeWorldCullingVerticalSubdivision);
	const FIntVector WorldCullingDataTextureSize = FIntVector(WorldCullingDataTextureResolution.X, WorldCullingDataTextureResolution.Y, WorldCullingDataTextureResolution.Z * AmbientLightingVolumeWorldCullingSliceCount);
	FRDGTextureDesc WorldCullingDataTexture3DDesc(FRDGTextureDesc::Create3D(WorldCullingDataTextureSize, CullingDataFormat, FClearValueBinding(EClearBinding::ENoneBound),
		TexCreate_ShaderResource | TexCreate_UAV | TexCreate_ReduceMemoryWithTilingMode));

	if (ShouldAddALVsWorldCullingPass(View))
	{
		View.AmbientLightingVolumeViewData.WorldCullingDataTexture = GraphBuilder.CreateTexture(WorldCullingDataTexture3DDesc, TEXT("AmbientLightingVolume.WorldCullingDataTexture"));
		View.AmbientLightingVolumeViewData.WorldCullingDataTextureSRV = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(View.AmbientLightingVolumeViewData.WorldCullingDataTexture));
		View.AmbientLightingVolumeViewData.WorldCullingDataTextureUAV = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(View.AmbientLightingVolumeViewData.WorldCullingDataTexture));
	}
	else
	{
		View.AmbientLightingVolumeViewData.WorldCullingDataTexture = GSystemTextures.GetVolumetricBlackUintDummy(GraphBuilder);
		View.AmbientLightingVolumeViewData.WorldCullingDataTextureSRV = GraphBuilder.CreateSRV(View.AmbientLightingVolumeViewData.WorldCullingDataTexture);
		View.AmbientLightingVolumeViewData.WorldCullingDataTextureUAV = nullptr;
	}

	FAmbientLightingVolumeUniformParameters* UniformParameters = GraphBuilder.AllocParameters<FAmbientLightingVolumeUniformParameters>();
	UniformParameters->AmbientLightingVolumeInstanceCount = View.AmbientLightingVolumeViewData.GPUInstanceCount;
	UniformParameters->AmbientLightingVolumeInstances = FinalCount > 0 ? CreateAmbientLightingVolumeInstanceUniformBlock(GraphBuilder, InstanceData, FinalCount) : GUniformBlockDummyBuffer->GetSRV(GraphBuilder);
	UniformParameters->AmbientLightingVolumeWorldCullingDataTextureResolution = FUintVector3(WorldCullingDataTextureResolution.X, WorldCullingDataTextureResolution.Y, WorldCullingDataTextureResolution.Z);
	UniformParameters->AmbientLightingVolumeWorldCullingDataTextureResolutionInv = FVector3f(1.0f / float(WorldCullingDataTextureResolution.X), 1.0f / float(WorldCullingDataTextureResolution.Y), 1.0f / float(WorldCullingDataTextureResolution.Z));
	UniformParameters->AmbientLightingVolumeTranslatedWorldCullingAABBMin = FVector3f(TranslatedWorldAABB.Min);
	UniformParameters->AmbientLightingVolumeTranslatedWorldCullingAABBMax = FVector3f(TranslatedWorldAABB.Max);
	UniformParameters->AmbientLightingVolumeWorldCullingMaxVoxelInstanceCount = AmbientLightingVolumeWorldCullingMaxVoxelInstanceCount;

	UniformParameters->AmbientLightingVolumeWorldCullingDataTexture = View.AmbientLightingVolumeViewData.WorldCullingDataTextureSRV;

	View.AmbientLightingVolumeViewData.UniformParameters = UniformParameters;
	View.AmbientLightingVolumeViewData.UniformBuffer = GraphBuilder.CreateUniformBuffer(UniformParameters);

	// The culling pass writes the culling data texture, so it cannot bind a uniform buffer referencing it as SRV (and null entries are not allowed in uniform buffers).
	// Create a culling variant referencing a dummy texture instead, everything else being identical.
	FAmbientLightingVolumeUniformParameters* CullingUniformParameters = GraphBuilder.AllocParameters<FAmbientLightingVolumeUniformParameters>();
	*CullingUniformParameters = *UniformParameters;
	CullingUniformParameters->AmbientLightingVolumeWorldCullingDataTexture = GraphBuilder.CreateSRV(GSystemTextures.GetVolumetricBlackUintDummy(GraphBuilder));
	View.AmbientLightingVolumeViewData.CullingUniformBuffer = GraphBuilder.CreateUniformBuffer(CullingUniformParameters);
}

void InitAmbientLightingVolumesForViews(
	const FScene* Scene,
	TArray<FViewInfo>& Views,
	const FSceneViewFamily& SceneViewFamily,
	FRDGBuilder& GraphBuilder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(InitAmbientLightingVolumesForViews);

	const uint32 InstanceCount = Scene ? (uint32)Scene->GetExtension<FReflectionEnvironmentSceneExtension>().GetAmbientLightingVolumes().Num() : 0;
	const bool bShouldRender = ShouldRenderAmbientLightingVolume(Scene, SceneViewFamily);
	if (InstanceCount > 0 && bShouldRender)
	{
		RDG_EVENT_SCOPE_STAT(GraphBuilder, AmbientLightingVolumes, "AmbientLightingVolumes");

		for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
		{
			FViewInfo& View = Views[ViewIndex];
			CreateViewAmbientLightingVolumeBufferSRV(Scene, View, GraphBuilder, UE::Renderer::AmbientLightingVolume::GetSubmittedMaskForVisualization(GraphBuilder, ViewIndex));

			if (ShouldAddALVsWorldCullingPass(View))
			{
				AmbientLightingVolumeViewWorldCullingPass(View, GraphBuilder);
			}
		}
	}
	else
	{
		SetDummyAmbientLightingVolumeForViews(GraphBuilder, Views);
	}
}


/*=============================================================================
	Ambient lighting volume mobile deferred tints baking
=============================================================================*/

// Writes every pixel of the view rect, see AmbientLightingVolumeMobileBake.usf.
class FAmbientLightingVolumeMobileBakeTintsPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FAmbientLightingVolumeMobileBakeTintsPS);
	SHADER_USE_PARAMETER_STRUCT(FAmbientLightingVolumeMobileBakeTintsPS, FGlobalShader);

public:
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FAmbientLightingVolumeUniformParameters, ALV)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepthTexture)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsMobilePlatform(Parameters.Platform)
			&& IsMobileDeferredShadingEnabled(Parameters.Platform)
			&& ProjectSupportsAmbientLightingVolumes(Parameters.Platform)
			&& GetAmbientLightingVolumeFixedVolumesPerVoxel(Parameters.Platform) == 0;	// The lighting passes sample the compact layout directly, so nothing is baked.
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetRenderTargetOutputFormat(0, PF_R32G32_UINT);
	}
};
IMPLEMENT_GLOBAL_SHADER(FAmbientLightingVolumeMobileBakeTintsPS, "/Engine/Private/AmbientLightingVolumes/AmbientLightingVolumeMobileBake.usf", "AmbientLightingVolumeMobileBakeTintsPS", SF_Pixel);

void RenderMobileAmbientLightingVolumeBakedTints(
	FRDGBuilder& GraphBuilder,
	TArrayView<FViewInfo> Views,
	FRDGTextureRef SceneDepthTexture,
	bool bIsMobileMultiView,
	TArray<FRDGTextureRef>& OutBakedTintsTextures)
{
	OutBakedTintsTextures.Reset();

	if (bIsMobileMultiView || SceneDepthTexture == nullptr)
	{
		return;
	}

	// Only add the pass when at least one view has visible volumes (InitAmbientLightingVolumesForViews already accounts for the project and runtime toggles).
	bool bAnyViewBakesVolumes = false;
	for (const FViewInfo& View : Views)
	{
		bAnyViewBakesVolumes |= View.AmbientLightingVolumeViewData.GPUInstanceCount > 0 && AmbientLightingVolumeUsesMobileBakedTints(View.GetShaderPlatform(), bIsMobileMultiView);
	}
	if (!bAnyViewBakesVolumes)
	{
		return;
	}

	RDG_EVENT_SCOPE_STAT(GraphBuilder, AmbientLightingVolumes, "AmbientLightingVolumes.MobileBakeTints");

	// Views without volumes still write their view rect: with the dummy culling data they output the default tints, which is what the lighting expects.
	for (FViewInfo& View : Views)
	{
		RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);

		// Diffuse tint in R and specular tint in G, both packed as FP11-11-10 (see PackALVSample).
		// One texture per view sized to its view rect, so split screen views together cost about as much as a single full screen view.
		FRDGTextureRef BakedTintsTexture = GraphBuilder.CreateTexture(
			FRDGTextureDesc::Create2D(View.ViewRect.Size(), PF_R32G32_UINT, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable),
			TEXT("AmbientLightingVolume.MobileBakedTints"));
		OutBakedTintsTextures.Add(BakedTintsTexture);

		FAmbientLightingVolumeMobileBakeTintsPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FAmbientLightingVolumeMobileBakeTintsPS::FParameters>();
		PassParameters->View				= View.ViewUniformBuffer;
		PassParameters->ALV					= View.AmbientLightingVolumeViewData.UniformBuffer;
		PassParameters->SceneDepthTexture	= SceneDepthTexture;
		PassParameters->RenderTargets[0]	= FRenderTargetBinding(BakedTintsTexture, ERenderTargetLoadAction::ENoAction);
		// TODO: this could also leverage depth bounds test to skip far pixel before the pixel shader is even executed.

		// The shader offsets texels by the view rect min to find their scene pixel.
		const FIntRect BakedTintsRect(FIntPoint::ZeroValue, View.ViewRect.Size());

		TShaderMapRef<FAmbientLightingVolumeMobileBakeTintsPS> PixelShader(View.ShaderMap);
		FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("AmbientLightingVolume.MobileBakeTints"), PixelShader, PassParameters, BakedTintsRect);
	}
}

FMobileAmbientLightingVolumeBakedTintsParameters GetMobileAmbientLightingVolumeBakedTintsParameters(FRDGBuilder& GraphBuilder, FRDGTextureRef BakedTintsTexture)
{
	FMobileAmbientLightingVolumeBakedTintsParameters Parameters;
	if (HasBeenProduced(BakedTintsTexture))
	{
		Parameters.AmbientLightingVolumeBakedTintsTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc(BakedTintsTexture));
		Parameters.AmbientLightingVolumeBakedTintsEnabled = 1;
	}
	else
	{
		Parameters.AmbientLightingVolumeBakedTintsTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetDefaultTexture2D(GraphBuilder, PF_R32G32_UINT, 0u)));
		Parameters.AmbientLightingVolumeBakedTintsEnabled = 0;
	}
	return Parameters;
}

