// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	SkyLightComponent.cpp: SkyLightComponent implementation.
=============================================================================*/

#include "Components/SkyLightComponent.h"
#include "Engine/Level.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GameFramework/Info.h"
#include "SceneManagement.h"
#include "Misc/QueuedThreadPool.h"
#include "Async/Async.h"
#include "UObject/ConstructorHelpers.h"
#include "RenderUtils.h"
#include "UObject/UObjectIterator.h"
#include "Engine/SkyLight.h"
#include "Logging/MessageLog.h"
#include "Misc/UObjectToken.h"
#include "Net/UnrealNetwork.h"
#include "Misc/MapErrors.h"
#include "Misc/ScopeLock.h"
#include "SceneInterface.h"
#include "ShaderCompiler.h"
#include "SkyLightRegistration.h"
#include "StateStream/StateStreamSceneProxyUtils.h"
#include "Components/BillboardComponent.h"
#include "UObject/ReleaseObjectVersion.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "Engine/TextureCube.h"
#include "ComponentRecreateRenderStateContext.h"

#if RHI_RAYTRACING
#endif

#if WITH_EDITOR
#include "Rendering/StaticLightingSystemInterface.h"
#include "TextureCompiler.h"
#include "StaticMeshCompiler.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(SkyLightComponent)

#define LOCTEXT_NAMESPACE "SkyLightComponent"

void OnUpdateSkylights(UWorld* InWorld)
{
	for (TObjectIterator<USkyLightComponent> It; It; ++It)
	{
		USkyLightComponent* SkylightComponent = *It;
		if (InWorld->ContainsActor(SkylightComponent->GetOwner()) && IsValid(SkylightComponent))
		{			
			SkylightComponent->SetCaptureIsDirty();			
		}
	}
	USkyLightComponent::UpdateSkyCaptureContents(InWorld);
}

static bool SkipStaticSkyLightCapture(USkyLightComponent& SkyLight)
{
	// We do the following because capture is a heavy operation that can time out on some platforms at launch. But it is not needed for a static sky light.
	// According to mobility, we remove sky light from capture update queue if Mobility==Static==StaticLighting. The render side proxy will never be created.
	// We do not even need to check if lighting as been built because the skylight does not generate reflection in the static mobility case.
	// and Lightmass will capture the scene in any case independently using CaptureEmissiveRadianceEnvironmentCubeMap.
	// This is also fine in editor because a static sky light will not contribute to any lighting when drag and drop in a level and captured. 
	// In this case only a "lighting build" will result in usable lighting on any objects.
	// One exception however is when ray tracing is enabled as light mobility is not relevant to ray tracing effects, many still requiring information from the sky light even if it is static.
	// Lumen also operates on static skylights and may be enabled when either Ray Tracing or Mesh Distance Fields are supported for the project
	// Without an initialized RHI ray tracing is never allowed, and IsRayTracingEnabled() may not be asked.
	return SkyLight.HasStaticLighting() && !(GIsRHIInitialized && IsRayTracingEnabled()) && !DoesProjectSupportDistanceFields();
}

FAutoConsoleCommandWithWorld CaptureConsoleCommand(
	TEXT("r.SkylightRecapture"),
	TEXT("Updates all stationary and movable skylights, useful for debugging the capture pipeline"),
	FConsoleCommandWithWorldDelegate::CreateStatic(OnUpdateSkylights)
	);

int32 GUpdateSkylightsEveryFrame = 0;
FAutoConsoleVariableRef CVarUpdateSkylightsEveryFrame(
	TEXT("r.SkylightUpdateEveryFrame"),
	GUpdateSkylightsEveryFrame,
	TEXT("Whether to update all skylights every frame.  Useful for debugging."),
	ECVF_Default
	);

// The project setting for the sky light component to affect the height fog in scattering (disable runtime and shader code)
static TAutoConsoleVariable<int32> CVarSupportsSkyLightCaptureAffectsHeightFogInScattering(
	TEXT("r.SupportsSkyLightCaptureAffectsHeightFogInScattering"),
	0,
	TEXT("Enables the inscattering of the sky light capture into the distant height fog."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe);

void OnChangeSkylightRealTimeReflectionCapture(IConsoleVariable* Var)
{
	if (!GIsRHIInitialized)
	{
		return;
	}
	
	// r.SkyLight.RealTimeReflectionCapture is set based on the "Effect" quality level (to be supported, or not, on some different platofrms).
	// When that quality level changes, real-time sky capture can become disabled. In this case, sky light recapture should be scheduled to match the current quality level.
	for (TObjectIterator<USkyLightComponent> It; It; ++It)
	{
		USkyLightComponent* SkylightComponent = *It;
		if (IsValid(SkylightComponent))
		{
			SkylightComponent->SetCaptureIsDirty();
		}
	}

	// We need to recreate the render state of everything after the skylight.
	// This is required for correct update due to recreation order when setting global illumination back from low/medium to high or more.
	FGlobalComponentRecreateRenderStateContext Context;
}

int32 GSkylightRealTimeReflectionCapture = 1;
FAutoConsoleVariableRef CVarSkylightRealTimeReflectionCapture(
	TEXT("r.SkyLight.RealTimeReflectionCapture"),
	GSkylightRealTimeReflectionCapture,
	TEXT("Make sure the sky light real time capture is not run on platform where it is considered out of budget. Cannot be changed at runtime."),
	FConsoleVariableDelegate::CreateStatic(&OnChangeSkylightRealTimeReflectionCapture),
	ECVF_Scalability
	);

int32 GSkylightCubemapMaxResolution = -1;
FAutoConsoleVariableRef CVarSkylightCubemapMaxResolution(
	TEXT("r.SkyLight.CubemapMaxResolution"),
	GSkylightCubemapMaxResolution,
	TEXT("Force max resolution of skylight cubemap (default to -1: takes default property value of USkyLightComponent::CubeMapResolution)")
);

// Cook-only cap, so assets can bake above the runtime value. <=0 uses the runtime cap.
int32 GSkylightCubemapMaxResolutionCook = -1;
FAutoConsoleVariableRef CVarSkylightCubemapMaxResolutionCook(
	TEXT("r.SkyLight.CubemapMaxResolutionCook"),
	GSkylightCubemapMaxResolutionCook,
	TEXT("Max skylight cubemap resolution used during cook only. <=0 falls back to r.SkyLight.CubemapMaxResolution.")
);

constexpr EPixelFormat SKYLIGHT_CUBEMAP_FORMAT = PF_FloatRGBA;

void FSkyTextureCubeResource::InitRHI(FRHICommandListBase& RHICmdList)
{
	if (GetFeatureLevel() >= ERHIFeatureLevel::SM5 || GSupportsRenderTargetFormat_PF_FloatRGBA)
	{
		checkf(FMath::IsPowerOfTwo(Size), TEXT("Size of SkyTextureCube must be a power of two; size is %d"), Size);

		const FRHITextureCreateDesc Desc =
			FRHITextureCreateDesc::CreateCube(TEXT("SkyTextureCube"), Size, Format)
			.SetFlags(TexCreate_ShaderResource)
			.SetNumMips(NumMips);

		TextureCubeRHI = RHICmdList.CreateTexture(Desc);
		TextureRHI = TextureCubeRHI;

		// Create the sampler state RHI resource.
		FSamplerStateInitializerRHI SamplerStateInitializer
		(
			SF_Trilinear,
			AM_Clamp,
			AM_Clamp,
			AM_Clamp
		);
		SamplerStateRHI = GetOrCreateSamplerState(SamplerStateInitializer);
	}
}

void FSkyTextureCubeResource::ReleaseAndCleanup(const FRefCount* RefCount)
{
	FSkyTextureCubeResource* Resource = const_cast<FSkyTextureCubeResource*>(static_cast<const FSkyTextureCubeResource*>(RefCount));
	if (IsInGameThread())
	{
		BeginReleaseResource(Resource);
	}
	else if (IsInRenderingThread())
	{
		// BeginReleaseResource reads game thread state.
		Resource->ReleaseResource();
	}
	else if (GIsThreadedRendering)
	{
		// A state stream tick holding the last reference can retire on a worker.
		ENQUEUE_RENDER_COMMAND(ReleaseSkyTextureCubeResource)([Resource](FRHICommandListImmediate&)
		{
			Resource->ReleaseResource();
			BeginCleanup(Resource);
		});
		return;
	}
	else
	{
		// Without a render thread the command would run inline on this worker.
		AsyncTask(ENamedThreads::GameThread, [Resource]()
		{
			BeginReleaseResource(Resource);
			BeginCleanup(Resource);
		});
		return;
	}
	// Have to defer actual deletion until above rendering command has been processed, we will use the deferred cleanup interface for that
	BeginCleanup(Resource);
}

FSkyLightCaptureResult::FSkyLightCaptureResult() = default;

FSkyLightCaptureResult::FSkyLightCaptureResult(int32 CubemapResolution)
	: ProcessedTexture(new FSkyTextureCubeResource())
{
	ProcessedTexture->SetupParameters(CubemapResolution, FMath::CeilLogTwo(CubemapResolution) + 1, SKYLIGHT_CUBEMAP_FORMAT);
	BeginInitResource(ProcessedTexture);
}

FSkyLightCaptureResult::FSkyLightCaptureResult(FSkyTextureCubeResource* InProcessedTexture)
	: ProcessedTexture(InProcessedTexture)
{
}

FSkyLightCaptureResult::~FSkyLightCaptureResult() = default;

void UWorld::InvalidateAllSkyCaptures()
{
	for (TObjectIterator<USkyLightComponent> It; It; ++It)
	{
		USkyLightComponent* CaptureComponent = *It;

		if (ContainsActor(CaptureComponent->GetOwner()) && IsValid(CaptureComponent))
		{
			// Purge cached derived data and force an update
			CaptureComponent->SetCaptureIsDirty();
		}
	}
}

void UWorld::UpdateAllSkyCaptures()
{
	InvalidateAllSkyCaptures();
	USkyLightComponent::UpdateSkyCaptureContents(this);
}

static UE::StateStream::SkyLight::FColorComponent MakeColorComponent(const USkyLightComponent& Light)
{
	return UE::StateStream::SkyLight::FColorComponent{
		.LightColor = FLinearColor(Light.LightColor) * Light.Intensity,
		.IndirectLightingIntensity = Light.IndirectLightingIntensity,
		.VolumetricScatteringIntensity = Light.VolumetricScatteringIntensity,
		.LowerHemisphereColor = Light.LowerHemisphereColor };
}

static UE::StateStream::SkyLight::FOcclusionComponent MakeOcclusionComponent(const USkyLightComponent& Light)
{
	return UE::StateStream::SkyLight::FOcclusionComponent{
		.Contrast = Light.Contrast,
		.OcclusionExponent = Light.OcclusionExponent,
		.MinOcclusion = Light.MinOcclusion,
		.OcclusionTint = FLinearColor(Light.OcclusionTint) };
}

USkyLightComponent::USkyLightComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
#if WITH_EDITORONLY_DATA
	if (!IsRunningCommandlet())
	{
		static ConstructorHelpers::FObjectFinder<UTexture2D> StaticTexture(TEXT("/Engine/EditorResources/LightIcons/SkyLight"));
		StaticEditorTexture = StaticTexture.Object;
		StaticEditorTextureScale = 1.0f;
		DynamicEditorTexture = StaticTexture.Object;
		DynamicEditorTextureScale = 1.0f;
	}
#endif

	Brightness_DEPRECATED = 1;
	Intensity = 1;
	IndirectLightingIntensity = 1.0f;
	SkyDistanceThreshold = 150000;
	Mobility = EComponentMobility::Stationary;
	bLowerHemisphereIsBlack = true;
	bSavedConstructionScriptValuesValid = true;
	bHasEverCaptured = false;
	OcclusionMaxDistance = 1000;
	MinOcclusion = 0;
	OcclusionExponent = 1;
	OcclusionTint = FColor::Black;
	CubemapResolution = 128;
	LowerHemisphereColor = FLinearColor::Black;
	bCastVolumetricShadow = true;
	CastRaytracedShadow = ECastRayTracedShadow::UseProjectSetting;
	bCastRaytracedShadow_DEPRECATED = false;
	bAffectReflection = true;
	bAffectGlobalIllumination = true;
	SamplesPerPixel = 4;
	bRealTimeCapture = false;
	bCloudAmbientOcclusion = 0;
	CloudAmbientOcclusionExtent = 150.0f;
	CloudAmbientOcclusionStrength = 1.0f;
	CloudAmbientOcclusionMapResolutionScale = 1.0f;
	CloudAmbientOcclusionApertureScale = 0.05f;

#if WITH_EDITOR
	CaptureStatus = ESkyLightCaptureStatus::SLCS_Uninitialized;
	SecondsSinceLastCapture = 0.0f;
#endif
}

void USkyLightComponent::SetCaptureIsDirty()
{ 
	if (GetVisibleFlag() && bAffectsWorld && !SkipStaticSkyLightCapture(*this))
	{
		UE::TScopeLock Lock(SkyCapturesToUpdateLock);

#if WITH_EDITOR
		this->CaptureStatus = ESkyLightCaptureStatus::SLCS_Uninitialized;
#endif

		SkyCapturesToUpdate.AddUnique(this);

		// Mark saved values as invalid, in case a sky recapture is requested in a construction script between a save / restore of sky capture state
		bSavedConstructionScriptValuesValid = false;
	}
}

void USkyLightComponent::SanitizeCubemapSize()
{
	const int32 MinCubemapResolution = 8;
	// Cook clamps the stored resolution value against its own cap, not the runtime one.
	const int32 EffectiveMaxCubemapCVar = (IsRunningCookCommandlet() && GSkylightCubemapMaxResolutionCook > 0) ? GSkylightCubemapMaxResolutionCook : GSkylightCubemapMaxResolution;
	const int32 MaxCubemapResolution = EffectiveMaxCubemapCVar > 0 ? FMath::Clamp(uint32(EffectiveMaxCubemapCVar), uint32(MinCubemapResolution), GetMaxCubeTextureDimension()) : GetMaxCubeTextureDimension();

	CubemapResolution = FMath::Clamp(int32(FMath::RoundUpToPowerOfTwo(CubemapResolution)), MinCubemapResolution, MaxCubemapResolution);

#if WITH_EDITOR
	if (FApp::CanEverRender() && !FApp::IsUnattended())
	{
		SIZE_T TexMemRequired = CalcTextureSize(CubemapResolution, CubemapResolution, SKYLIGHT_CUBEMAP_FORMAT, FMath::CeilLogTwo(CubemapResolution) + 1) * CubeFace_MAX;

		FTextureMemoryStats TextureMemStats;
		RHIGetTextureMemoryStats(TextureMemStats);
		
		int64 DeviceWorkingMemory = TextureMemStats.GetTotalDeviceWorkingMemory();

		if (DeviceWorkingMemory > 0 && TexMemRequired > SIZE_T(DeviceWorkingMemory / 4))
		{
			FNumberFormattingOptions FmtOpts = FNumberFormattingOptions()
				.SetUseGrouping(false)
				.SetMaximumFractionalDigits(2)
				.SetMinimumFractionalDigits(0)
				.SetRoundingMode(HalfFromZero);

			EAppReturnType::Type Response = FPlatformMisc::MessageBoxExt(
				EAppMsgType::YesNo,
				*FText::Format(
					LOCTEXT("MemAllocWarning_Message_SkylightCubemap", "A resolution of {0} will require {1} of video memory. Are you sure?"),
					FText::AsNumber(CubemapResolution, &FmtOpts),
					FText::AsMemory(TexMemRequired, &FmtOpts)
				).ToString(),
				*LOCTEXT("MemAllocWarning_Title_SkylightCubemap", "Memory Allocation Warning").ToString()
			);

			if (Response == EAppReturnType::No)
			{
				CubemapResolution = PreEditCubemapResolution;
			}
		}

		PreEditCubemapResolution = CubemapResolution;
	}
#endif // WITH_EDITOR
}

void USkyLightComponent::SetBlendDestinationCaptureIsDirty()
{ 
	if (GetVisibleFlag() && bAffectsWorld && BlendDestinationCubemap)
	{
		SkyCapturesToUpdateBlendDestinations.AddUnique(this); 

		// Mark saved values as invalid, in case a sky recapture is requested in a construction script between a save / restore of sky capture state
		bSavedConstructionScriptValuesValid = false;
	}
}

TArray<USkyLightComponent*> USkyLightComponent::SkyCapturesToUpdate;
TArray<USkyLightComponent*> USkyLightComponent::SkyCapturesToUpdateBlendDestinations;
FTransactionallySafeCriticalSection USkyLightComponent::SkyCapturesToUpdateLock;

namespace UE::SkyLight::Private
{
	struct FRegisteredSkyLight
	{
		uint64 Serial;
		bool bRequiresLightingBuild;
	};

	using FRegisteredSkyLights = TArray<FRegisteredSkyLight, TInlineAllocator<2>>;

	/** Per world, the registered sky lights with a proxy. Worlds leave the map with their last one. */
	static FTransactionallySafeCriticalSection GRegisteredSkyLightsLock;
	static TMap<const UWorld*, FRegisteredSkyLights> GRegisteredSkyLights;

	static void AddRegisteredSkyLight(const UWorld* World, uint64 Serial, bool bRequiresLightingBuild)
	{
		UE::TScopeLock Lock(GRegisteredSkyLightsLock);
		GRegisteredSkyLights.FindOrAdd(World).Add({ Serial, bRequiresLightingBuild });
	}

	static void RemoveRegisteredSkyLight(const UWorld* World, uint64 Serial)
	{
		UE::TScopeLock Lock(GRegisteredSkyLightsLock);
		FRegisteredSkyLights& SkyLights = GRegisteredSkyLights.FindChecked(World);
		const int32 Index = SkyLights.IndexOfByPredicate([Serial](const FRegisteredSkyLight& SkyLight) { return SkyLight.Serial == Serial; });
		check(Index != INDEX_NONE);
		SkyLights.RemoveAtSwap(Index);
		if (SkyLights.IsEmpty())
		{
			GRegisteredSkyLights.Remove(World);
		}
	}
}

bool USkyLightComponent::HasSkyLightRequiringLightingBuild(const UWorld* World)
{
	UE::TScopeLock Lock(UE::SkyLight::Private::GRegisteredSkyLightsLock);
	const UE::SkyLight::Private::FRegisteredSkyLight* MostRecent = nullptr;
	if (const UE::SkyLight::Private::FRegisteredSkyLights* SkyLights = UE::SkyLight::Private::GRegisteredSkyLights.Find(World))
	{
		// The renderer's sky light is the one with the highest serial.
		for (const UE::SkyLight::Private::FRegisteredSkyLight& SkyLight : *SkyLights)
		{
			if (!MostRecent || SkyLight.Serial > MostRecent->Serial)
			{
				MostRecent = &SkyLight;
			}
		}
	}
	return MostRecent && MostRecent->bRequiresLightingBuild;
}

int32 UE::SkyLight::Private::GetNumRegisteredSkyLights(const UWorld* World)
{
	UE::TScopeLock Lock(GRegisteredSkyLightsLock);
	const FRegisteredSkyLights* SkyLights = GRegisteredSkyLights.Find(World);
	return SkyLights ? SkyLights->Num() : 0;
}

void USkyLightComponent::CreateRenderState_Concurrent(FRegisterComponentContext* Context)
{
	Super::CreateRenderState_Concurrent(Context);

	const bool bIsValid = SourceType != SLS_SpecifiedCubemap || Cubemap != NULL || IsRealTimeCaptureEnabled();

	UWorld* World = GetWorld();
	UE::StateStream::FStateStreamProducer* GameProducer = nullptr;
	if (HasRenderData() && bAffectsWorld && bIsValid && ShouldComponentAddToScene() && ShouldRender() && (GameProducer = UE::StateStream::GetGameProducer(World)) != nullptr)
	{
		// The renderer adds the light only once all its components are valid: a tick closing before the last write ensures.
		UE::StateStream::FEntityCreationScope CreationScope(GameProducer);
		const uint64 Serial = UE::StateStream::MakeEntitySerial();
		GameProducer->CreateEntityData(SkyLightStateStreamHandle, 
			UE::StateStream::SkyLight::FEntity{ .Serial = Serial },
			UE::StateStream::GetClassTypeId(GetClass()), 
			UE::StateStream::GetEntityMobility(Mobility));

		if (SkyLightStateStreamHandle.IsHandleValid())
		{
			SkyLightStateStreamHandle.SetComponentData(UE::StateStream::SkyLight::FSettingsComponent{
				.CaptureResult = CaptureResult,
				.BlendDestinationCaptureResult = BlendDestinationCaptureResult,
				.ColorScale = ColorScale,
				.SkyDistanceThreshold = SkyDistanceThreshold,
				.OcclusionMaxDistance = OcclusionMaxDistance,
				.CloudAmbientOcclusionExtent = CloudAmbientOcclusionExtent,
				.CloudAmbientOcclusionStrength = CloudAmbientOcclusionStrength,
				.CloudAmbientOcclusionMapResolutionScale = CloudAmbientOcclusionMapResolutionScale,
				.CloudAmbientOcclusionApertureScale = CloudAmbientOcclusionApertureScale,
				.SamplesPerPixel = SamplesPerPixel,
				.CaptureCubeMapResolution = static_cast<uint32>(CubemapResolution),
				.CastRayTracedShadow = static_cast<uint8>(CastRaytracedShadow.GetValue()),
				.OcclusionCombineMode = static_cast<uint8>(OcclusionCombineMode.GetValue()),
				.bCastShadows = CastShadows != 0,
				.bWantsStaticShadowing = Mobility == EComponentMobility::Stationary,
				.bHasStaticLighting = HasStaticLighting(),
				.bCastVolumetricShadow = bCastVolumetricShadow != 0,
				.bAffectReflection = bAffectReflection != 0,
				.bAffectGlobalIllumination = bAffectGlobalIllumination != 0,
				.bTransmission = bTransmission != 0,
				.bCloudAmbientOcclusion = bCloudAmbientOcclusion != 0,
				.bRealTimeCaptureEnabled = IsRealTimeCaptureEnabled(),
				.bLowerHemisphereIsSolidColor = bLowerHemisphereIsBlack,
				.bMovable = IsMovable() });

			// Clamped at creation only, as the proxy always was: the setters write their values unclamped.
			UE::StateStream::SkyLight::FColorComponent Color = MakeColorComponent(*this);
			Color.VolumetricScatteringIntensity = FMath::Max(Color.VolumetricScatteringIntensity, 0.0f);
			SkyLightStateStreamHandle.SetComponentData(MoveTemp(Color));
			
			UE::StateStream::SkyLight::FOcclusionComponent Occlusion = MakeOcclusionComponent(*this);
			Occlusion.OcclusionExponent = FMath::Clamp(Occlusion.OcclusionExponent, .1f, 10.0f);
			Occlusion.MinOcclusion = FMath::Clamp(Occlusion.MinOcclusion, 0.0f, 1.0f);
			SkyLightStateStreamHandle.SetComponentData(MoveTemp(Occlusion));
			SkyLightStateStreamHandle.SetComponentData(UE::StateStream::SkyLight::FTransformComponent{ .CapturePosition = GetComponentTransform().GetLocation() });
			SkyLightStateStreamHandle.SetComponentData(UE::StateStream::SkyLight::FBlendComponent{ .BlendFraction = FMath::Clamp(BlendFraction, 0.0f, 1.0f) });
#if WITH_EDITOR
			SkyLightStateStreamHandle.SetComponentData(UE::StateStream::SkyLight::FEditorStatusComponent(PendingEditorStatus));
#endif

			RegisteredSerial = Serial;
			// Recorded as it registers, as the lights are counted: the renderer adds it at a later scene update.
			AutoRTFM::OnCommit([World, Scene = World->Scene, Serial, bRequiresLightingBuild = !IsMovable()]()
			{
				Scene->AdjustVisibleLights(1);
				UE::SkyLight::Private::AddRegisteredSkyLight(World, Serial, bRequiresLightingBuild);
			});
		}
	}

#if WITH_EDITOR
	PendingEditorStatus = UE::StateStream::SkyLight::FEditorStatusComponent();
#endif
}

void USkyLightComponent::PostInitProperties()
{
	// Skip default object or object belonging to a default object (eg default ASkyLight's component)
	if (!HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		// Enqueue an update by default, so that newly placed components will get an update
		// PostLoad will undo this for components loaded from disk
		UE::TScopeLock Lock(SkyCapturesToUpdateLock);
		SkyCapturesToUpdate.AddUnique(this);
	}

	Super::PostInitProperties();
}

void USkyLightComponent::PostLoad()
{
	Super::PostLoad();

	SanitizeCubemapSize();

	if (!UE::GetIsCookerLoadingPackage())
	{
		// All components are queued for update on creation by default. But we do not want this top happen in some cases.
		if (!GetVisibleFlag() || HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) || SkipStaticSkyLightCapture(*this))
		{
			UE::TScopeLock Lock(SkyCapturesToUpdateLock);
			SkyCapturesToUpdate.Remove(this);
		}
	}
}

/** 
 * Fast path for updating light properties that doesn't require a re-register,
 * Which would otherwise cause the scene's static draw lists to be recreated.
 */
void USkyLightComponent::UpdateLimitedRenderingStateFast()
{
	if (SkyLightStateStreamHandle.IsHandleValid())
	{
		SkyLightStateStreamHandle.SetComponentData(MakeColorComponent(*this));
	}
}

void USkyLightComponent::UpdateOcclusionRenderingStateFast()
{
	if (SkyLightStateStreamHandle.IsHandleValid() && IsOcclusionSupported())
	{
		SkyLightStateStreamHandle.SetComponentData(MakeOcclusionComponent(*this));
	}
}

void USkyLightComponent::DestroyRenderState_Concurrent()
{
	Super::DestroyRenderState_Concurrent();

	if (SkyLightStateStreamHandle.IsHandleValid())
	{
		// The world and scene are the ones CreateRenderState_Concurrent counted it in.
		AutoRTFM::OnCommit([World = GetWorld(), Scene = GetWorld()->Scene, Serial = RegisteredSerial]()
		{
			Scene->AdjustVisibleLights(-1);
			UE::SkyLight::Private::RemoveRegisteredSkyLight(World, Serial);
		});

		SkyLightStateStreamHandle.ReleaseEntityData();
	}

#if WITH_EDITOR
	// A recreate hands the capture pass's status to the proxy it builds; an unregister drops it with the proxy.
	if (!IsRenderStateRecreating())
	{
		PendingEditorStatus = UE::StateStream::SkyLight::FEditorStatusComponent();
	}
#endif
}

void USkyLightComponent::SendRenderTransform_Concurrent()
{
	if (SkyLightStateStreamHandle.IsHandleValid())
	{
		SkyLightStateStreamHandle.SetComponentData(UE::StateStream::SkyLight::FTransformComponent{ .CapturePosition = GetComponentTransform().GetLocation() });
	}

	Super::SendRenderTransform_Concurrent();
}

#if WITH_EDITOR
void USkyLightComponent::PreEditChange(FProperty* PropertyAboutToChange)
{
	Super::PreEditChange(PropertyAboutToChange);
	PreEditCubemapResolution = CubemapResolution;
}

void USkyLightComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	if (PropertyChangedEvent.Property && PropertyChangedEvent.Property->GetFName() == GET_MEMBER_NAME_CHECKED(USkyLightComponent, CubemapResolution))
	{
		// Simply rounds the cube map size to nearest power of two. Occasionally checks for out of video mem.
		SanitizeCubemapSize();
	}
	Super::PostEditChangeProperty(PropertyChangedEvent);
	SetCaptureIsDirty();
}

bool USkyLightComponent::CanEditChange(const FProperty* InProperty) const
{
	if (InProperty)
	{
		FString PropertyName = InProperty->GetName();

		if (FCString::Strcmp(*PropertyName, TEXT("Cubemap")) == 0
			|| FCString::Strcmp(*PropertyName, TEXT("SourceCubemapAngle")) == 0)
		{
			return SourceType == SLS_SpecifiedCubemap;
		}

		if (FCString::Strcmp(*PropertyName, TEXT("LowerHemisphereColor")) == 0)
		{
			return bLowerHemisphereIsBlack;
		}

		if (FCString::Strcmp(*PropertyName, TEXT("bRealTimeCapture")) == 0)
		{
			return Mobility == EComponentMobility::Movable || Mobility == EComponentMobility::Stationary;
		}
		if (FCString::Strcmp(*PropertyName, TEXT("SourceType")) == 0)
		{
			return !IsRealTimeCaptureEnabled();
		}

		if (FCString::Strcmp(*PropertyName, TEXT("CloudAmbientOcclusionExtent")) == 0 
			|| FCString::Strcmp(*PropertyName, TEXT("CloudAmbientOcclusionMapResolutionScale")) == 0
			|| FCString::Strcmp(*PropertyName, TEXT("CloudAmbientOcclusionStrength")) == 0
			|| FCString::Strcmp(*PropertyName, TEXT("CloudAmbientOcclusionApertureScale")) == 0)
		{
			return bCloudAmbientOcclusion;
		}

		if (FCString::Strcmp(*PropertyName, TEXT("Contrast")) == 0
			|| FCString::Strcmp(*PropertyName, TEXT("OcclusionMaxDistance")) == 0
			|| FCString::Strcmp(*PropertyName, TEXT("MinOcclusion")) == 0
			|| FCString::Strcmp(*PropertyName, TEXT("OcclusionTint")) == 0)
		{
			static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.GenerateMeshDistanceFields"));
			return Mobility == EComponentMobility::Movable && CastShadows && CVar->GetValueOnGameThread() != 0;
		}

		if (FCString::Strcmp(*PropertyName, TEXT("CastRaytracedShadow")) == 0)
		{
			return GIsRHIInitialized && IsRayTracingEnabled();
		}
	}

	return Super::CanEditChange(InProperty);
}

void USkyLightComponent::CheckForErrors()
{
	AActor* Owner = GetOwner();

	if (Owner && GetVisibleFlag() && bAffectsWorld)
	{
		UWorld* ThisWorld = Owner->GetWorld();
		bool bMultipleFound = false;

		if (ThisWorld)
		{
			for (TObjectIterator<USkyLightComponent> ComponentIt; ComponentIt; ++ComponentIt)
			{
				USkyLightComponent* Component = *ComponentIt;

				if (Component != this 
					&& IsValid(Component)
					&& Component->GetVisibleFlag()
					&& Component->bAffectsWorld
					&& Component->GetOwner() 
					&& ThisWorld->ContainsActor(Component->GetOwner())
					&& IsValid(Component->GetOwner()))
				{
					bMultipleFound = true;
					break;
				}
			}
		}

		if (bMultipleFound)
		{
			FMessageLog("MapCheck").Error()
				->AddToken(FUObjectToken::Create(Owner))
				->AddToken(FTextToken::Create(LOCTEXT( "MapCheck_Message_MultipleSkyLights", "Multiple sky lights are active, only one can be enabled per world." )))
				->AddToken(FMapErrorToken::Create(FMapErrors::MultipleSkyLights));
		}
	}
}

#endif // WITH_EDITOR

void USkyLightComponent::BeginDestroy()
{
	// Deregister the component from the update queue
	{
		UE::TScopeLock Lock(SkyCapturesToUpdateLock); 
		SkyCapturesToUpdate.Remove(this);
	}
	
	SkyCapturesToUpdateBlendDestinations.Remove(this);

	// Release reference
	CaptureResult = nullptr;

	// Begin a fence to track the progress of the above BeginReleaseResource being completed on the RT
	ReleaseResourcesFence.BeginFence();

	Super::BeginDestroy();
}

bool USkyLightComponent::IsReadyForFinishDestroy()
{
	// Wait until the fence is complete before allowing destruction
	return Super::IsReadyForFinishDestroy() && ReleaseResourcesFence.IsFenceComplete();
}

TStructOnScope<FActorComponentInstanceData> USkyLightComponent::GetComponentInstanceData() const
{
	TStructOnScope<FActorComponentInstanceData> InstanceData = MakeStructOnScope<FActorComponentInstanceData, FPrecomputedSkyLightInstanceData>(this);
	FPrecomputedSkyLightInstanceData* SkyLightInstanceData = InstanceData.Cast<FPrecomputedSkyLightInstanceData>();
	SkyLightInstanceData->OriginalLightGuid = OriginalLightGuid;
	SkyLightInstanceData->LightGuid = LightGuid;
	if (CaptureResult)
	{
		SkyLightInstanceData->ProcessedSkyTexture = CaptureResult->ProcessedTexture;

		// Block until the rendering thread has completed its writes from a previous capture
		IrradianceMapFence.Wait();
		SkyLightInstanceData->IrradianceEnvironmentMap = CaptureResult->IrradianceEnvironmentMap;
		SkyLightInstanceData->AverageBrightness = CaptureResult->AverageBrightness;
	}
	// RHI_RAYTRACING #SkyLightIS @todo:
	return InstanceData;
}

void USkyLightComponent::ApplyComponentInstanceData(FPrecomputedSkyLightInstanceData* LightMapData)
{
	check(LightMapData);

	OriginalLightGuid = (HasStaticShadowing() ? LightMapData->OriginalLightGuid : FGuid());
	LightGuid = (HasStaticShadowing() ? LightMapData->LightGuid : FGuid());
	CaptureResult = LightMapData->ProcessedSkyTexture ? new FSkyLightCaptureResult(LightMapData->ProcessedSkyTexture) : nullptr;
	if (CaptureResult)
	{
		CaptureResult->IrradianceEnvironmentMap = LightMapData->IrradianceEnvironmentMap;
		CaptureResult->AverageBrightness = LightMapData->AverageBrightness;
	}

	if (CaptureResult && bSavedConstructionScriptValuesValid)
	{
		// We have valid capture state, remove the queued update
		UE::TScopeLock Lock(SkyCapturesToUpdateLock);
		SkyCapturesToUpdate.Remove(this);
	}

	MarkRenderStateDirty();
}

void USkyLightComponent::UpdateSkyCaptureContentsArray(UWorld* WorldToUpdate, TArray<USkyLightComponent*>& ComponentArray, bool bOperateOnBlendSource)
{
	const bool bIsCompilingShaders = GShaderCompilingManager != nullptr && GShaderCompilingManager->IsCompiling();
	bool bSceneIsAsyncCompiling = false;
#if WITH_EDITOR
	bSceneIsAsyncCompiling = FTextureCompilingManager::Get().GetNumRemainingTextures() > 0 || FStaticMeshCompilingManager::Get().GetNumRemainingMeshes() > 0;
#endif

	// Iterate backwards so we can remove elements without changing the index
	for (int32 CaptureIndex = ComponentArray.Num() - 1; CaptureIndex >= 0; CaptureIndex--)
	{
		USkyLightComponent* CaptureComponent = ComponentArray[CaptureIndex];
		AActor* Owner = CaptureComponent->GetOwner();

		if (CaptureComponent->GetWorld() != WorldToUpdate)
		{
			continue;
		}

		// For specific cubemaps, we must wait until the texture is compiled before capturing the skylight
		bool bIsCubemapCompiling = false;
#if WITH_EDITOR
		bIsCubemapCompiling =
			CaptureComponent->SourceType == SLS_SpecifiedCubemap &&
			CaptureComponent->Cubemap &&
			CaptureComponent->Cubemap->IsDefaultTexture();

		if (bIsCubemapCompiling)
		{
			// We should process this texture as soon as possible so we can have a proper skylight.
			FTextureCompilingManager::Get().RequestPriorityChange(CaptureComponent->Cubemap, EQueuedWorkPriority::Highest);
		}

		const float SecondsBetweenIncompleteCaptures = 5.0f;
		const bool bCubemapSkyLightWaitingForCubemapAsset	= CaptureComponent->SourceType == SLS_SpecifiedCubemap	&& bIsCubemapCompiling;
		const bool bCaptureSkyLightWaitingCompiledShader	= CaptureComponent->SourceType == SLS_CapturedScene		&& bIsCompilingShaders;
		const bool bCaptureSkyLightWaitingForMeshOrTexAssets= CaptureComponent->SourceType == SLS_CapturedScene		&& bSceneIsAsyncCompiling;
#endif

		if ((!Owner || !Owner->GetLevel() || Owner->GetLevel()->bIsVisible)
			// Only process sky capture requests once async texture and shader compiling completes, otherwise we will capture the scene with temporary shaders/textures
			&& (
#if WITH_EDITOR
				CaptureComponent->CaptureStatus == ESkyLightCaptureStatus::SLCS_Uninitialized
				|| 
				(CaptureComponent->CaptureStatus == ESkyLightCaptureStatus::SLCS_CapturedButIncomplete && CaptureComponent->SecondsSinceLastCapture > SecondsBetweenIncompleteCaptures)
				||
#endif
				((!bSceneIsAsyncCompiling) && (!bIsCompilingShaders)) 
				|| 
				((CaptureComponent->SourceType == SLS_SpecifiedCubemap) && (!bIsCubemapCompiling)))
			)
		{
			// Only capture valid sky light components
			if (CaptureComponent->SourceType != SLS_SpecifiedCubemap || CaptureComponent->Cubemap)
			{
#if WITH_EDITOR
				FStaticLightingSystemInterface::OnLightComponentUnregistered.Broadcast(CaptureComponent);
#endif

				TRefCountPtr<FSkyLightCaptureResult>& Result = bOperateOnBlendSource ? CaptureComponent->CaptureResult : CaptureComponent->BlendDestinationCaptureResult;
				ensure(!Result || Result->ProcessedTexture->GetSizeX() == Result->ProcessedTexture->GetSizeY());

				// Allocate the needed texture on first capture
				if (!Result || Result->ProcessedTexture->GetSizeX() != CaptureComponent->CubemapResolution)
				{
					// Readers on the game thread keep the previous capture's values until this capture lands.
					const TRefCountPtr<FSkyLightCaptureResult> PreviousResult = MoveTemp(Result);
					Result = new FSkyLightCaptureResult(CaptureComponent->CubemapResolution);
					if (PreviousResult)
					{
						// A capture into the previous result can still be writing it on the render thread.
						CaptureComponent->IrradianceMapFence.Wait();
						Result->IrradianceEnvironmentMap = PreviousResult->IrradianceEnvironmentMap;
						Result->AverageBrightness = PreviousResult->AverageBrightness;
					}
					CaptureComponent->MarkRenderStateDirty();
				}
				if (!CaptureComponent->ColorScale)
				{
					CaptureComponent->ColorScale = new FSkyLightColorScale();
				}

				UTextureCube* SourceCubemap = bOperateOnBlendSource ? CaptureComponent->Cubemap : CaptureComponent->BlendDestinationCubemap;
				WorldToUpdate->Scene->UpdateSkyCaptureContents(CaptureComponent, CaptureComponent->bCaptureEmissiveOnly, SourceCubemap, Result,
					CaptureComponent->ColorScale, nullptr);

				CaptureComponent->IrradianceMapFence.BeginFence();
				CaptureComponent->bHasEverCaptured = true;
				CaptureComponent->MarkRenderStateDirty();

#if WITH_EDITOR
				FStaticLightingSystemInterface::OnLightComponentRegistered.Broadcast(CaptureComponent);
#endif
			}

#if WITH_EDITOR
			const bool bCaptureIsComplete = !bCubemapSkyLightWaitingForCubemapAsset && !bCaptureSkyLightWaitingCompiledShader && !bCaptureSkyLightWaitingForMeshOrTexAssets;
			switch (CaptureComponent->CaptureStatus)
			{
			case ESkyLightCaptureStatus::SLCS_Uninitialized:
			{
				CaptureComponent->SecondsSinceLastCapture = 0.0f;

				if (bCaptureIsComplete)
				{
					// Do not recapture if the first forced capture was with a complete world (to avoid capturing twice each time a level is loaded or a skylight created))
					CaptureComponent->CaptureStatus = ESkyLightCaptureStatus::SLCS_CapturedAndComplete;
					ComponentArray.RemoveAt(CaptureIndex);
				}
				else
				{
					CaptureComponent->CaptureStatus = ESkyLightCaptureStatus::SLCS_CapturedButIncomplete;
				}
				break;
			}
			case ESkyLightCaptureStatus::SLCS_CapturedButIncomplete:
			{
				if (bCaptureIsComplete)
				{
					// Only remove queued update requests if we processed it for the a world with all meshes, textures and shaders.
					ComponentArray.RemoveAt(CaptureIndex);
					CaptureComponent->CaptureStatus = ESkyLightCaptureStatus::SLCS_CapturedAndComplete;
				}
				else if (CaptureComponent->SecondsSinceLastCapture > SecondsBetweenIncompleteCaptures)
				{
					// We have just executed another incomplete capture, so reset the timer for the next one.
					CaptureComponent->SecondsSinceLastCapture = 0.0f;
				}
				break;
			}
			case ESkyLightCaptureStatus::SLCS_CapturedAndComplete:
			{
				// It is valid to recapture a complete skylight.
				ComponentArray.RemoveAt(CaptureIndex);
				CaptureComponent->SecondsSinceLastCapture = 0.0f;
				break;
			}
			default:
			{
				check(false);
				break;
			}
			}
#else
			ComponentArray.RemoveAt(CaptureIndex);
#endif
		}

#if WITH_EDITOR
		CaptureComponent->SecondsSinceLastCapture += CaptureComponent->CaptureStatus == ESkyLightCaptureStatus::SLCS_CapturedButIncomplete ? WorldToUpdate->DeltaTimeSeconds : 0.0f;

		UE::StateStream::SkyLight::FEditorStatusComponent EditorStatus;
		EditorStatus.SecondsToNextIncompleteCapture = FMath::Max(0.0f, SecondsBetweenIncompleteCaptures - CaptureComponent->SecondsSinceLastCapture);
		EditorStatus.bCubemapSkyLightWaitingForCubeMapTexture = bCubemapSkyLightWaitingForCubemapAsset;
		EditorStatus.bCaptureSkyLightWaitingForShaders = bCaptureSkyLightWaitingCompiledShader;
		EditorStatus.bCaptureSkyLightWaitingForMeshesOrTextures = bCaptureSkyLightWaitingForMeshOrTexAssets;
		if (CaptureComponent->SkyLightStateStreamHandle.IsHandleValid() && !CaptureComponent->IsRenderStateDirty())
		{
			CaptureComponent->SkyLightStateStreamHandle.SetComponentData(MoveTemp(EditorStatus));
		}
		else
		{
			// The capture queued a recreate, or the light has no proxy yet: the next proxy starts from this status.
			CaptureComponent->PendingEditorStatus = EditorStatus;
		}
#endif
	}
}

bool USkyLightComponent::HasSkyCapturesToUpdate()
{
	if (GUpdateSkylightsEveryFrame || !SkyCapturesToUpdateBlendDestinations.IsEmpty())
	{
		return true;
	}
	UE::TScopeLock Lock(SkyCapturesToUpdateLock);
	return !SkyCapturesToUpdate.IsEmpty();
}

void USkyLightComponent::UpdateSkyCaptureContents(UWorld* WorldToUpdate)
{
	if (WorldToUpdate && WorldToUpdate->Scene)
	{
		QUICK_SCOPE_CYCLE_COUNTER(STAT_SkylightCaptures);

		if (GUpdateSkylightsEveryFrame)
		{
			for (TObjectIterator<USkyLightComponent> It; It; ++It)
			{
				USkyLightComponent* SkylightComponent = *It;
				if (WorldToUpdate->ContainsActor(SkylightComponent->GetOwner()) && IsValid(SkylightComponent))
				{			
					SkylightComponent->SetCaptureIsDirty();			
				}
			}
		}

		{
			UE::TScopeLock Lock(SkyCapturesToUpdateLock);
			if (SkyCapturesToUpdate.Num() > 0)
			{
				// Remove the sky captures if real time capture is enabled. 
				SkyCapturesToUpdate.RemoveAll([WorldToUpdate](const USkyLightComponent* CaptureComponent) { return CaptureComponent->GetWorld() == WorldToUpdate && CaptureComponent->IsRealTimeCaptureEnabled(); });
			}

			// Reset the luminance scale in case the texture has been switched, once per light ahead of both passes' captures, as the game thread reset did.
			auto ResetColorScale = [WorldToUpdate](const USkyLightComponent* CaptureComponent)
			{
				if (CaptureComponent->GetWorld() == WorldToUpdate && CaptureComponent->ColorScale)
				{
					ENQUEUE_RENDER_COMMAND(FResetSkyLightColorScale)(
						[ColorScale = CaptureComponent->ColorScale](FRHICommandListBase&) { ColorScale->Value = FLinearColor::White; });
				}
			};
			for (const USkyLightComponent* CaptureComponent : SkyCapturesToUpdate)
			{
				ResetColorScale(CaptureComponent);
			}
			for (const USkyLightComponent* CaptureComponent : SkyCapturesToUpdateBlendDestinations)
			{
				if (!SkyCapturesToUpdate.Contains(CaptureComponent))
				{
					ResetColorScale(CaptureComponent);
				}
			}

			if (SkyCapturesToUpdate.Num() > 0)
			{
				UpdateSkyCaptureContentsArray(WorldToUpdate, SkyCapturesToUpdate, true);
			}
		}
		
		if (SkyCapturesToUpdateBlendDestinations.Num() > 0)
		{
			UpdateSkyCaptureContentsArray(WorldToUpdate, SkyCapturesToUpdateBlendDestinations, false);
		}
	}
}

void USkyLightComponent::CaptureEmissiveRadianceEnvironmentCubeMap(FSHVectorRGB3& OutIrradianceMap, TArray<FFloat16Color>& OutRadianceMap) const
{
	OutIrradianceMap = FSHVectorRGB3();
	if (GetScene() && (SourceType != SLS_SpecifiedCubemap || Cubemap))
	{
		const TRefCountPtr<FSkyLightCaptureResult> EmissiveResult = new FSkyLightCaptureResult();
		// Capture emissive scene lighting only for the lighting build
		// This is necessary to avoid a feedback loop with the last lighting build results
		GetScene()->UpdateSkyCaptureContents(this, true, Cubemap, EmissiveResult, nullptr, &OutRadianceMap);
		// Wait until writes to EmissiveResult have completed
		FlushRenderingCommands();
		OutIrradianceMap = EmissiveResult->IrradianceEnvironmentMap;
	}
}

/** Set brightness of the light */
void USkyLightComponent::SetIntensity(float NewIntensity)
{
	// Can't set brightness on a static light
	if (AreDynamicDataChangesAllowed()
		&& Intensity != NewIntensity)
	{
		Intensity = NewIntensity;
		UpdateLimitedRenderingStateFast();
	}
}

void USkyLightComponent::SetIndirectLightingIntensity(float NewIntensity)
{
	// Can't set brightness on a static light
	if (AreDynamicDataChangesAllowed()
		&& IndirectLightingIntensity != NewIntensity)
	{
		IndirectLightingIntensity = NewIntensity;
		UpdateLimitedRenderingStateFast();
	}
}

void USkyLightComponent::SetVolumetricScatteringIntensity(float NewIntensity)
{
	// Can't set brightness on a static light
	if (AreDynamicDataChangesAllowed()
		&& VolumetricScatteringIntensity != NewIntensity)
	{
		VolumetricScatteringIntensity = NewIntensity;
		UpdateLimitedRenderingStateFast();
	}
}

/** Set color of the light */
void USkyLightComponent::SetLightColor(FLinearColor NewLightColor)
{
	FColor NewColor(NewLightColor.ToFColor(true));

	// Can't set color on a static light
	if (AreDynamicDataChangesAllowed()
		&& LightColor != NewColor)
	{
		LightColor = NewColor;
		UpdateLimitedRenderingStateFast();
	}
}

void USkyLightComponent::SetCubemap(UTextureCube* NewCubemap)
{
	// Can't set on a static light
	if (AreDynamicDataChangesAllowed()
		&& Cubemap != NewCubemap)
	{
		Cubemap = NewCubemap;
		MarkRenderStateDirty();
		// Note: this will cause the cubemap to be reprocessed including readback from the GPU
		SetCaptureIsDirty();
	}
}

void USkyLightComponent::SetSourceCubemapAngle(float NewValue)
{
	// Can't set on a static light
	if (AreDynamicDataChangesAllowed()
		&& SourceCubemapAngle != NewValue)
	{
		SourceCubemapAngle = NewValue;
		MarkRenderStateDirty();
		// Note: this will cause the cubemap to be reprocessed including readback from the GPU
		SetCaptureIsDirty();
	}
}

void USkyLightComponent::SetCubemapBlend(UTextureCube* SourceCubemap, UTextureCube* DestinationCubemap, float InBlendFraction)
{
	if (AreDynamicDataChangesAllowed()
		&& (Cubemap != SourceCubemap || BlendDestinationCubemap != DestinationCubemap || BlendFraction != InBlendFraction)
		&& SourceType == SLS_SpecifiedCubemap)
	{
		const bool bCubemapChanged = Cubemap != SourceCubemap || BlendDestinationCubemap != DestinationCubemap;
		if (Cubemap != SourceCubemap)
		{
			Cubemap = SourceCubemap;
			SetCaptureIsDirty();
		}

		if (BlendDestinationCubemap != DestinationCubemap)
		{
			BlendDestinationCubemap = DestinationCubemap;
			SetBlendDestinationCaptureIsDirty();
		}

		if (BlendFraction != InBlendFraction)
		{
			BlendFraction = InBlendFraction;

			if (SkyLightStateStreamHandle.IsHandleValid())
			{
				// Clamped as the proxy renders it, so the blend between two ticks stays within the rendered range.
				SkyLightStateStreamHandle.SetComponentData(UE::StateStream::SkyLight::FBlendComponent{ .BlendFraction = FMath::Clamp(InBlendFraction, 0.0f, 1.0f) });
			}
		}

		// When Cubemap change, issue a "snap" event to avoid BlendFraction to be applied on the wrong cubemaps
		if (bCubemapChanged && SkyLightStateStreamHandle.IsHandleValid())
		{
			SkyLightStateStreamHandle.TriggerTagData<UE::StateStream::SkyLight::FSnapBlendTag>();
		}
	}
}

void USkyLightComponent::SetLowerHemisphereColor(const FLinearColor& InLowerHemisphereColor)
{
	// Can't set on a static light
	if (AreDynamicDataChangesAllowed()
		&& LowerHemisphereColor != InLowerHemisphereColor)
	{
		LowerHemisphereColor = InLowerHemisphereColor;
		UpdateLimitedRenderingStateFast();
	}
}

void USkyLightComponent::SetOcclusionTint(const FColor& InTint)
{
	// Can't set on a static light
	if (AreDynamicDataChangesAllowed()
		&& OcclusionTint != InTint)
	{
		OcclusionTint = InTint;
		UpdateOcclusionRenderingStateFast();
	}
}

void USkyLightComponent::SetOcclusionContrast(float InOcclusionContrast)
{
	if (AreDynamicDataChangesAllowed()
		&& Contrast != InOcclusionContrast)
	{
		Contrast = InOcclusionContrast;
		UpdateOcclusionRenderingStateFast();
	}
}

void USkyLightComponent::SetOcclusionExponent(float InOcclusionExponent)
{
	if (AreDynamicDataChangesAllowed()
		&& OcclusionExponent != InOcclusionExponent)
	{
		OcclusionExponent = InOcclusionExponent;
		UpdateOcclusionRenderingStateFast();
	}
}

void USkyLightComponent::SetMinOcclusion(float InMinOcclusion)
{
	// Can't set on a static light
	if (AreDynamicDataChangesAllowed()
		&& MinOcclusion != InMinOcclusion)
	{
		MinOcclusion = InMinOcclusion;
		UpdateOcclusionRenderingStateFast();
	}
}

void USkyLightComponent::SetRealTimeCapture(bool bInRealTimeCapture)
{
	if (AreDynamicDataChangesAllowed()
		&& bInRealTimeCapture != bRealTimeCapture)
	{
		SetRealTimeCaptureEnabled(bInRealTimeCapture);
	}
}

bool USkyLightComponent::IsOcclusionSupported() const
{
	FSceneInterface* LocalScene = GetScene();
	if (LocalScene && LocalScene->GetFeatureLevel() <= ERHIFeatureLevel::ES3_1)
	{
		// Sky occlusion is not supported on mobile
		return false;
	}
	return true;
}

bool USkyLightComponent::IsRealTimeCaptureEnabled() const
{
	return bRealTimeCapture && (Mobility == EComponentMobility::Movable || Mobility == EComponentMobility::Stationary) && GSkylightRealTimeReflectionCapture > 0;
}

void USkyLightComponent::SetRealTimeCaptureEnabled(bool bNewRealTimeCaptureEnabled)
{
	bRealTimeCapture = bNewRealTimeCaptureEnabled;
	MarkRenderStateDirty();
	SetCaptureIsDirty();
}

void USkyLightComponent::OnVisibilityChanged()
{
	Super::OnVisibilityChanged();

	if (GetVisibleFlag() && !bHasEverCaptured)
	{
		// Capture if we are being enabled for the first time
		SetCaptureIsDirty();
		SetBlendDestinationCaptureIsDirty();
	}
}

void USkyLightComponent::RecaptureSky()
{
	SetCaptureIsDirty();
}

void USkyLightComponent::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(FReleaseObjectVersion::GUID);
	Ar.UsingCustomVersion(FUE5MainStreamObjectVersion::GUID);

	Super::Serialize(Ar);

	// if version is between VER_UE4_SKYLIGHT_MOBILE_IRRADIANCE_MAP and FReleaseObjectVersion::SkyLightRemoveMobileIrradianceMap then handle aborted attempt to serialize irradiance data on mobile.
	if (Ar.UEVer() >= VER_UE4_SKYLIGHT_MOBILE_IRRADIANCE_MAP && !(Ar.CustomVer(FReleaseObjectVersion::GUID) >= FReleaseObjectVersion::SkyLightRemoveMobileIrradianceMap))
	{
		FSHVectorRGB3 DummyIrradianceEnvironmentMap;
		Ar << DummyIrradianceEnvironmentMap;
	}

	if (Ar.IsLoading() && (Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::RayTracedShadowsType))
	{
		CastRaytracedShadow = bCastRaytracedShadow_DEPRECATED == 0 ? ECastRayTracedShadow::Disabled : ECastRayTracedShadow::Enabled;
	}
}



ASkyLight::ASkyLight(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	LightComponent = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLightComponent0"));
	RootComponent = LightComponent;
	SetHidden(false);
#if WITH_EDITORONLY_DATA
	// Null out the sprite. The Skylight components sprite is the one we use.
	if (GetSpriteComponent())
	{
		GetSpriteComponent()->Sprite = nullptr;
	}
#endif // WITH_EDITORONLY_DATA
}

void ASkyLight::GetLifetimeReplicatedProps( TArray< FLifetimeProperty > & OutLifetimeProps ) const
{
	Super::GetLifetimeReplicatedProps( OutLifetimeProps );

	DOREPLIFETIME( ASkyLight, bEnabled );
}

void ASkyLight::OnRep_bEnabled()
{
	LightComponent->SetVisibility(bEnabled);
}


#undef LOCTEXT_NAMESPACE
