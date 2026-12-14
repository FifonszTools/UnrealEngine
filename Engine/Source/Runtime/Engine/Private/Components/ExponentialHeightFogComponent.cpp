// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	HeightFogComponent.cpp: Height fog implementation.
=============================================================================*/

#include "Components/ExponentialHeightFogComponent.h"
#include "GameFramework/Info.h"
#include "UObject/ConstructorHelpers.h"
#include "Engine/World.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/ExponentialHeightFog.h"
#include "Net/UnrealNetwork.h"
#include "Components/BillboardComponent.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "StateStream/StateStreamSceneProxyUtils.h"
#include "TextureResource.h"
#if WITH_EDITOR
#include "TextureCompiler.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(ExponentialHeightFogComponent)

#define UEXPONENTIALHEIGHTFOG_VARIABLES_WITH_SETFUNCTION \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , FogDensity) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , FogHeightFalloff) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(FLinearColor, , SkyAtmosphereAmbientContributionColorScale) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , InscatteringColorCubemapAngle) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(FLinearColor, , InscatteringTextureTint) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , NonDirectionalInscatteringColorDistance) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , DirectionalInscatteringExponent) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , DirectionalInscatteringStartDistance) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , FogMaxOpacity) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , StartDistance) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , EndDistance) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , FogCutoffDistance) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , VolumetricFogScatteringDistribution) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(FColor, , VolumetricFogAlbedo) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(FLinearColor, , VolumetricFogEmissive) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , VolumetricFogExtinctionScale) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , VolumetricFogDistance) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , VolumetricFogStartDistance) \
	UEXPONENTIALHEIGHTFOG_VARIABLE(float, , VolumetricFogNearFadeInDistance) \


UExponentialHeightFogComponent::UExponentialHeightFogComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	FogInscatteringColor_DEPRECATED = FLinearColor(0.447f, 0.638f, 1.0f);
	FogInscatteringLuminance = FLinearColor::Black;

	SkyAtmosphereAmbientContributionColorScale = FLinearColor::White;

	DirectionalInscatteringExponent = 4.0f;
	DirectionalInscatteringStartDistance = 10000.0f;
	DirectionalInscatteringColor_DEPRECATED = FLinearColor(0.25f, 0.25f, 0.125f);
	DirectionalInscatteringLuminance = FLinearColor::Black;

	InscatteringTextureTint = FLinearColor::White;
	FullyDirectionalInscatteringColorDistance = 100000.0f;
	NonDirectionalInscatteringColorDistance = 1000.0f;

	SkyLightCaptureAffectsHeightFogRoughness = 0.15f;
	SkyLightCaptureAffectsHeightFogStrength = 0.0f;

	FogDensity = 0.02f;
	FogHeightFalloff = 0.2f;
	// No influence from the second fog as default
	SecondFogData.FogDensity = 0.0f;

	FogMaxOpacity = 1.0f;
	StartDistance = 0.0f;
	EndDistance = 0.0f;

	// disabled by default
	FogCutoffDistance = 0;

	bHoldout = false;
	bRenderInMainPass = true;
	bVisibleInReflectionCaptures = true;
	bVisibleInRealTimeSkyCaptures = true;
	bVisibleInReflections = true;

	VolumetricFogScatteringDistribution = .2f;
	VolumetricFogAlbedo = FColor::White;
	VolumetricFogExtinctionScale = 1.0f;
	VolumetricFogDistance = 6000.0f;
	VolumetricFogStaticLightingScatteringIntensity = 1;

	bEnableFSSS = false;
	FSSSSceneColorScatteringAmountScale = 1.0f;
	FSSSSceneColorScatteringAmountPower = 1.0f;
	FSSSSpreadScale = 0.1f;
	FSSSBlurControl = 0.5f;
}

void UExponentialHeightFogComponent::SendRenderParameters()
{
	if (!StateStreamHandle.IsHandleValid())
	{
		return;
	}
	// For safety, clamp the values for SecondFogData here.
	SecondFogData.ClampToValidRanges();

	UE::StateStream::ExponentialHeightFog::FParametersComponent Parameters;
	Parameters.FogDensity = FogDensity;
	Parameters.FogHeightFalloff = FogHeightFalloff;
	Parameters.SecondFogDensity = SecondFogData.FogDensity;
	Parameters.SecondFogHeightFalloff = SecondFogData.FogHeightFalloff;
	Parameters.SecondFogHeightOffset = SecondFogData.FogHeightOffset;
	Parameters.FogInscatteringLuminance = FogInscatteringLuminance;
	Parameters.SkyAtmosphereAmbientContributionColorScale = SkyAtmosphereAmbientContributionColorScale;
	Parameters.SkyLightCaptureAffectsHeightFogRoughness = SkyLightCaptureAffectsHeightFogRoughness;
	Parameters.SkyLightCaptureAffectsHeightFogStrength = SkyLightCaptureAffectsHeightFogStrength;
	Parameters.InscatteringColorCubemapAngle = InscatteringColorCubemapAngle;
	Parameters.InscatteringTextureTint = InscatteringTextureTint;
	Parameters.FullyDirectionalInscatteringColorDistance = FullyDirectionalInscatteringColorDistance;
	Parameters.NonDirectionalInscatteringColorDistance = NonDirectionalInscatteringColorDistance;
	Parameters.DirectionalInscatteringExponent = DirectionalInscatteringExponent;
	Parameters.DirectionalInscatteringStartDistance = DirectionalInscatteringStartDistance;
	Parameters.DirectionalInscatteringLuminance = DirectionalInscatteringLuminance;
	Parameters.FogMaxOpacity = FogMaxOpacity;
	Parameters.StartDistance = StartDistance;
	Parameters.EndDistance = EndDistance;
	Parameters.FogCutoffDistance = FogCutoffDistance;
	Parameters.VolumetricFogScatteringDistribution = VolumetricFogScatteringDistribution;
	Parameters.VolumetricFogAlbedo = FLinearColor(VolumetricFogAlbedo);
	Parameters.VolumetricFogEmissive = VolumetricFogEmissive;
	Parameters.VolumetricFogExtinctionScale = VolumetricFogExtinctionScale;
	Parameters.VolumetricFogDistance = VolumetricFogDistance;
	Parameters.VolumetricFogStartDistance = VolumetricFogStartDistance;
	Parameters.VolumetricFogNearFadeInDistance = VolumetricFogNearFadeInDistance;
	Parameters.VolumetricFogStaticLightingScatteringIntensity = VolumetricFogStaticLightingScatteringIntensity;
	Parameters.FSSSSceneColorScatteringAmountScale = FSSSSceneColorScatteringAmountScale;
	Parameters.FSSSSceneColorScatteringAmountPower = FSSSSceneColorScatteringAmountPower;
	Parameters.FSSSSpreadScale = FSSSSpreadScale;
	Parameters.FSSSBlurControl = FSSSBlurControl;
	Parameters.bEnableVolumetricFog = bEnableVolumetricFog;
	Parameters.bOverrideLightColorsWithFogInscatteringColors = bOverrideLightColorsWithFogInscatteringColors;
	Parameters.bHoldout = bHoldout != 0;
	Parameters.bRenderInMainPass = bRenderInMainPass != 0;
	Parameters.bVisibleInReflectionCaptures = bVisibleInReflectionCaptures != 0;
	Parameters.bVisibleInRealTimeSkyCaptures = bVisibleInRealTimeSkyCaptures != 0;
	Parameters.bVisibleInReflections = bVisibleInReflections != 0;
	Parameters.bEnableFSSS = bEnableFSSS;
	StateStreamHandle.SetComponentData(MoveTemp(Parameters));
}

void UExponentialHeightFogComponent::SendRenderTransformCommand()
{
	if (StateStreamHandle.IsHandleValid())
	{
		StateStreamHandle.SetComponentData(UE::StateStream::ExponentialHeightFog::FTransformComponent{ GetComponentLocation().Z });
	}
}

void UExponentialHeightFogComponent::SendRenderCubemap()
{
	if (!StateStreamHandle.IsHandleValid())
	{
		return;
	}
	// Replacing the previous cubemap ends its pin here: the renderer switches at the next scene update.
	SceneProxyInscatteringColorCubemap = InscatteringColorCubemap;
	UE::StateStream::ExponentialHeightFog::FCubemapComponent Cubemap;

	// Need a scope: The copy command lands ahead of the tick holding the send, also off the game thread.
	UE::StateStream::FStreamWriteScope WriteScope(StateStreamHandle.GetStateStream());
	if (SceneProxyInscatteringColorCubemap)
	{
		Cubemap.Texture = new UE::StateStream::ExponentialHeightFog::FCubemapTexture();
		Cubemap.NumMips = SceneProxyInscatteringColorCubemap->GetNumMips();
		ENQUEUE_RENDER_COMMAND(CopyHeightFogCubemapReference)(
			[Texture = Cubemap.Texture, Reference = &SceneProxyInscatteringColorCubemap->TextureReference](FRHICommandListImmediate&)
			{
				Texture->TextureReference = Reference->TextureReferenceRHI;
			});
	}
	SentInscatteringColorCubemapNumMips = Cubemap.NumMips;
#if WITH_EDITOR
	// Any rebuild changes the mip count, also one starting after this send without a notification: resend after each compile of the cubemap.
	check(IsInGameThread());
	if (!SceneProxyInscatteringColorCubemap)
	{
		UnwatchCubemapCompile();
	}
	else if (!TexturePostCompileHandle.IsValid())
	{
		TexturePostCompileHandle = FTextureCompilingManager::Get().OnTexturePostCompileEvent().AddUObject(this, &UExponentialHeightFogComponent::OnTexturesPostCompile);
	}
#endif
	StateStreamHandle.SetComponentData(MoveTemp(Cubemap));
}

void UExponentialHeightFogComponent::CreateRenderState_Concurrent(FRegisterComponentContext* Context)
{
	Super::CreateRenderState_Concurrent(Context);

	// The density and opacity thresholds apply render side, to the interpolated values: an entity below them is kept, not rendered.
	if (ShouldComponentAddToScene() && ShouldRender() && IsRegistered() && (GetOuter() == NULL || !GetOuter()->HasAnyFlags(RF_ClassDefaultObject)))
	{
		if (UE::StateStream::FStateStreamProducer* GameProducer = UE::StateStream::GetGameProducer(GetWorld()))
		{
			GameProducer->CreateEntityData(StateStreamHandle, 
				UE::StateStream::ExponentialHeightFog::FEntity{ .Serial = UE::StateStream::MakeEntitySerial() },
				UE::StateStream::GetClassTypeId(GetClass()), 
				UE::StateStream::GetEntityMobility(Mobility));
		}
		SendRenderParameters();
		SendRenderTransformCommand();
		SendRenderCubemap();
	}
}

void UExponentialHeightFogComponent::SendRenderTransform_Concurrent()
{
	Super::SendRenderTransform_Concurrent();
	SendRenderTransformCommand();
}

void UExponentialHeightFogComponent::SendRenderDynamicData_Concurrent()
{
	Super::SendRenderDynamicData_Concurrent();
	SendRenderParameters();
	if (InscatteringColorCubemap != SceneProxyInscatteringColorCubemap || (InscatteringColorCubemap && InscatteringColorCubemap->GetNumMips() != SentInscatteringColorCubemapNumMips))
	{
		SendRenderCubemap();
	}
}

void UExponentialHeightFogComponent::DestroyRenderState_Concurrent()
{
	Super::DestroyRenderState_Concurrent();

	if (StateStreamHandle.IsHandleValid())
	{
		StateStreamHandle.ReleaseEntityData();
	}

	SceneProxyInscatteringColorCubemap = nullptr;
}

void UExponentialHeightFogComponent::OnUnregister()
{
#if WITH_EDITOR
	UnwatchCubemapCompile();
#endif
	Super::OnUnregister();
}

#if WITH_EDITOR

bool UExponentialHeightFogComponent::CanEditChange(const FProperty* InProperty) const
{
	if (InProperty)
	{
		FString PropertyName = InProperty->GetName();

		static const auto CVarFog = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.SupportExpFogMatchesVolumetricFog"));
		if (CVarFog && CVarFog->GetValueOnAnyThread() > 0)
		{
			if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, DirectionalInscatteringExponent) ||
				PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, DirectionalInscatteringStartDistance) ||
				PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, FogInscatteringLuminance) ||
				PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, DirectionalInscatteringLuminance))
			{
				// In this case, all the data will come from the volumetric fog.
				return false;
			}
		}

		const bool bSupportsSkyLightCaptureAffectsHeightFogInScattering = SupportsSkyLightCaptureAffectsHeightFogInScattering(GMaxRHIShaderPlatform);
		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, SkyLightCaptureAffectsHeightFogStrength))
		{
			return bSupportsSkyLightCaptureAffectsHeightFogInScattering;
		}
		const bool UsesSkyLightCaptureAffectsHeightFogInScattering = bSupportsSkyLightCaptureAffectsHeightFogInScattering && SkyLightCaptureAffectsHeightFogStrength > 0.0f;
		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, SkyLightCaptureAffectsHeightFogRoughness))
		{
			return UsesSkyLightCaptureAffectsHeightFogInScattering;
		}

		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, InscatteringColorCubemap))
		{
			return !UsesSkyLightCaptureAffectsHeightFogInScattering;
		}

		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, DirectionalInscatteringExponent) ||
			PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, DirectionalInscatteringStartDistance) ||
			PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, DirectionalInscatteringLuminance) ||
			PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, FogInscatteringLuminance))
		{
			return !InscatteringColorCubemap;
		}

		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, FullyDirectionalInscatteringColorDistance) ||
			PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, NonDirectionalInscatteringColorDistance) ||
			PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, InscatteringTextureTint) ||
			PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, InscatteringColorCubemapAngle))
		{
			return InscatteringColorCubemap != NULL && !UsesSkyLightCaptureAffectsHeightFogInScattering;
		}

		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UExponentialHeightFogComponent, FogInscatteringLuminance))
		{
			static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.SupportSkyAtmosphereAffectsHeightFog"));
			return CVar && CVar->GetValueOnAnyThread() > 0;
		}
	}

	return Super::CanEditChange(InProperty);
}

void UExponentialHeightFogComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	SecondFogData.ClampToValidRanges();
	FogDensity = FMath::Clamp(FogDensity, 0.0f, 10.0f);
	FogHeightFalloff = FMath::Clamp(FogHeightFalloff, 0.0f, 2.0f);
	FogMaxOpacity = FMath::Clamp(FogMaxOpacity, 0.0f, 1.0f);
	StartDistance = FMath::Clamp(StartDistance, 0.0f, (float)WORLD_MAX);
	EndDistance = FMath::Clamp(EndDistance, 0.0f, (float)(10 * WORLD_MAX));
	FogCutoffDistance = FMath::Clamp(FogCutoffDistance, 0.0f, (float)(10 * WORLD_MAX));
	FullyDirectionalInscatteringColorDistance = FMath::Clamp(FullyDirectionalInscatteringColorDistance, 0.0f, (float)WORLD_MAX);
	NonDirectionalInscatteringColorDistance = FMath::Clamp(NonDirectionalInscatteringColorDistance, 0.0f, FullyDirectionalInscatteringColorDistance);
	InscatteringColorCubemapAngle = FMath::Clamp(InscatteringColorCubemapAngle, 0.0f, 360.0f);

	Super::PostEditChangeProperty(PropertyChangedEvent);
}

void UExponentialHeightFogComponent::UnwatchCubemapCompile()
{
	if (TexturePostCompileHandle.IsValid())
	{
		FTextureCompilingManager::Get().OnTexturePostCompileEvent().Remove(TexturePostCompileHandle);
		TexturePostCompileHandle.Reset();
	}
}

void UExponentialHeightFogComponent::OnTexturesPostCompile(const TArrayView<UTexture* const>& Textures)
{
	// The renderer binds the cubemap through its texture reference, which follows the rebuild: only the mip count is resent.
	if (!SceneProxyInscatteringColorCubemap)
	{
		// The render state was destroyed without unregistering.
		UnwatchCubemapCompile();
	}
	else if (Textures.Contains(SceneProxyInscatteringColorCubemap.Get()))
	{
		MarkRenderDynamicDataDirty();
	}
}
#endif // WITH_EDITOR

#define UEXPONENTIALHEIGHTFOG_VARIABLE(Type, Prefix, Name) \
	void UExponentialHeightFogComponent::Set##Name(Type NewValue) \
	{ \
		if (Name != NewValue) \
		{ \
			Name = NewValue; \
			MarkRenderDynamicDataDirty(); \
		} \
	}

UEXPONENTIALHEIGHTFOG_VARIABLES_WITH_SETFUNCTION
#undef UEXPONENTIALHEIGHTFOG_VARIABLE


void UExponentialHeightFogComponent::SetSecondFogDensity(float Value)
{
	if(SecondFogData.FogDensity != Value)
	{
		SecondFogData.FogDensity = Value;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetFogInscatteringColor(FLinearColor Value)
{
	if(FogInscatteringLuminance != Value)
	{
		FogInscatteringLuminance = Value;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetInscatteringColorCubemap(UTextureCube* Value)
{
	if(InscatteringColorCubemap != Value)
	{
		InscatteringColorCubemap = Value;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetFullyDirectionalInscatteringColorDistance(float Value)
{
	if(FullyDirectionalInscatteringColorDistance != Value)
	{
		FullyDirectionalInscatteringColorDistance = Value;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetDirectionalInscatteringColor(FLinearColor Value)
{
	if(DirectionalInscatteringLuminance != Value)
	{
		DirectionalInscatteringLuminance = Value;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetSecondFogHeightOffset(float Value)
{
	if(SecondFogData.FogHeightOffset != Value)
	{
		SecondFogData.FogHeightOffset = Value;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetSecondFogHeightFalloff(float Value)
{
	if(SecondFogData.FogHeightFalloff != Value)
	{
		SecondFogData.FogHeightFalloff = Value;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetVolumetricFog(bool bNewValue)
{
	if(bEnableVolumetricFog != bNewValue)
	{
		bEnableVolumetricFog = bNewValue;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetSecondFogData(FExponentialHeightFogData NewValue)
{
	if(SecondFogData.FogDensity != NewValue.FogDensity ||
	   SecondFogData.FogHeightOffset != NewValue.FogHeightOffset ||
	   SecondFogData.FogHeightFalloff != NewValue.FogHeightFalloff)
	{
		SecondFogData = NewValue;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetHoldout(bool bNewHoldout)
{
	if (bHoldout != bNewHoldout)
	{
		bHoldout = bNewHoldout;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetRenderInMainPass(bool bValue)
{
	if (bRenderInMainPass != bValue)
	{
		bRenderInMainPass = bValue;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::SetVisibleInReflections(bool bValue)
{
	if (bVisibleInReflections != bValue)
	{
		bVisibleInReflections = bValue;
		MarkRenderDynamicDataDirty();
	}
}

void UExponentialHeightFogComponent::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	Ar.UsingCustomVersion(FUE5MainStreamObjectVersion::GUID);

	if (Ar.IsLoading() && (Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::SkyAtmosphereAffectsHeightFogWithBetterDefault))
	{
		FogInscatteringLuminance = FogInscatteringColor_DEPRECATED;
		DirectionalInscatteringLuminance = DirectionalInscatteringColor_DEPRECATED;
	}
}

//////////////////////////////////////////////////////////////////////////
// AExponentialHeightFog

AExponentialHeightFog::AExponentialHeightFog(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Component = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("HeightFogComponent0"));
	RootComponent = Component;

	SetHidden(false);

#if WITH_EDITORONLY_DATA
	if (!IsRunningCommandlet() && (GetSpriteComponent() != NULL))
	{
		// Structure to hold one-time initialization
		struct FConstructorStatics
		{
			ConstructorHelpers::FObjectFinderOptional<UTexture2D> FogTextureObject;
			FName ID_Fog;
			FText NAME_Fog;
			FConstructorStatics()
				: FogTextureObject(TEXT("/Engine/EditorResources/S_ExpoHeightFog"))
				, ID_Fog(TEXT("Fog"))
				, NAME_Fog(NSLOCTEXT("SpriteCategory", "Fog", "Fog"))
			{
			}
		};
		static FConstructorStatics ConstructorStatics;

		GetSpriteComponent()->Sprite = ConstructorStatics.FogTextureObject.Get();
		GetSpriteComponent()->SetRelativeScale3D_Direct(FVector(0.5f, 0.5f, 0.5f));
		GetSpriteComponent()->SpriteInfo.Category = ConstructorStatics.ID_Fog;
		GetSpriteComponent()->SpriteInfo.DisplayName = ConstructorStatics.NAME_Fog;
		GetSpriteComponent()->SetupAttachment(Component);
	}
#endif // WITH_EDITORONLY_DATA
}

void AExponentialHeightFog::PostInitializeComponents()
{
	Super::PostInitializeComponents();

	bEnabled = Component->GetVisibleFlag();
}

void AExponentialHeightFog::GetLifetimeReplicatedProps( TArray< FLifetimeProperty > & OutLifetimeProps ) const
{
	Super::GetLifetimeReplicatedProps( OutLifetimeProps );
	
	DOREPLIFETIME( AExponentialHeightFog, bEnabled );
}

void AExponentialHeightFog::OnRep_bEnabled()
{
	Component->SetVisibility(bEnabled);
}

