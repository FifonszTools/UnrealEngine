// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Components/LocalLightComponent.h"
#include "Engine/Scene.h"
#include "StateStream/LightStateStream.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LocalLightComponent)

ULocalLightComponent::ULocalLightComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Intensity = 5000;
	IntensityUnits = ELightUnits::Unitless;
	Radius_DEPRECATED = 1024.0f;
	AttenuationRadius = 1000;
	InverseExposureBlend = 0;
	ClipRangeX = FFloatInterval(-1.0f, 1.0f);
	ClipRangeY = FFloatInterval(-1.0f, 1.0f);
	ClipRangeZ = FFloatInterval(-1.0f, 1.0f);
	LightRenderingQuality = ELightRenderingQuality::High;
	ShadowMaxDrawDistance = 0.0f;
}

void ULocalLightComponent::SetAttenuationRadius(float NewRadius)
{
	// Only movable lights can change their radius at runtime
	if (AreDynamicDataChangesAllowed(false)
		&& NewRadius != AttenuationRadius)
	{
		AttenuationRadius = NewRadius;
		PushRadiusToRenderThread();
	}
}

static FFloatInterval SanitizeLightClipRange(const FFloatInterval& Range)
{
	FFloatInterval Out;
	const float SafeMax = FMath::IsFinite(Range.Max) ? Range.Max : 1.0f;
	const float SafeMin = FMath::IsFinite(Range.Min) ? Range.Min : -1.0f;
	Out.Max = FMath::Clamp(SafeMax, -1.0f, 1.0f);
	Out.Min = FMath::Clamp(SafeMin, -1.0f, Out.Max);
	return Out;
}

void ULocalLightComponent::SetClipRanges(FFloatInterval NewRangeX, FFloatInterval NewRangeY, FFloatInterval NewRangeZ)
{
	const FFloatInterval ClampedX = SanitizeLightClipRange(NewRangeX);
	const FFloatInterval ClampedY = SanitizeLightClipRange(NewRangeY);
	const FFloatInterval ClampedZ = SanitizeLightClipRange(NewRangeZ);

	const bool bChanged =
		ClampedX.Min != ClipRangeX.Min || ClampedX.Max != ClipRangeX.Max ||
		ClampedY.Min != ClipRangeY.Min || ClampedY.Max != ClipRangeY.Max ||
		ClampedZ.Min != ClipRangeZ.Min || ClampedZ.Max != ClipRangeZ.Max;

	if (AreDynamicDataChangesAllowed() && bChanged)
	{
		ClipRangeX = ClampedX;
		ClipRangeY = ClampedY;
		ClipRangeZ = ClampedZ;

		const UE::StateStream::Light::FLocalComponent LocalComponent
		{
			.ClipMin = FVector3f(ClampedX.Min, ClampedY.Min, ClampedZ.Min),
			.ClipMax = FVector3f(ClampedX.Max, ClampedY.Max, ClampedZ.Max)
		};
		// The light is in the scene with at most one of the two; a hidden one keeps its volume current for the overlap view mode.
		StateStreamHandle.SetComponentData(CopyTemp(LocalComponent));
#if WITH_EDITOR
		InvisibleLightStateStreamHandle.SetComponentData(CopyTemp(LocalComponent));
#endif
	}
}

void ULocalLightComponent::SetLightRenderingQuality(ELightRenderingQuality NewQuality)
{
	if (AreDynamicDataChangesAllowed() && LightRenderingQuality != NewQuality)
	{
		LightRenderingQuality = NewQuality;
		MarkRenderStateDirty();
	}
}

void ULocalLightComponent::SetShadowMaxDrawDistance(float NewValue)
{
	if (AreDynamicDataChangesAllowed() && ShadowMaxDrawDistance != NewValue)
	{
		ShadowMaxDrawDistance = NewValue;
		MarkRenderStateDirty();
	}
}

void ULocalLightComponent::SetIntensityUnits(ELightUnits NewIntensityUnits)
{
	if (AreDynamicDataChangesAllowed()
		&& IntensityUnits != NewIntensityUnits)
	{
		IntensityUnits = NewIntensityUnits;

		UpdateColorAndBrightness();
	}
}

bool ULocalLightComponent::AffectsBounds(const FBoxSphereBounds& InBounds) const
{
	if((InBounds.Origin - GetComponentTransform().GetLocation()).SizeSquared() > FMath::Square(AttenuationRadius + InBounds.SphereRadius))
	{
		return false;
	}

	if(!Super::AffectsBounds(InBounds))
	{
		return false;
	}

	return true;
}

void ULocalLightComponent::SendRenderTransform_Concurrent()
{
	// Update the scene info's cached radius-dependent data.
	PushRadiusToStateStream();

	Super::SendRenderTransform_Concurrent();
}

FVector4 ULocalLightComponent::GetLightPosition() const
{
	return FVector4(GetComponentTransform().GetLocation(),1);
}

FBox ULocalLightComponent::GetBoundingBox() const
{
	return FBox(GetComponentLocation() - FVector(AttenuationRadius,AttenuationRadius,AttenuationRadius),GetComponentLocation() + FVector(AttenuationRadius,AttenuationRadius,AttenuationRadius));
}

FSphere ULocalLightComponent::GetBoundingSphere() const
{
	return FSphere(GetComponentTransform().GetLocation(), AttenuationRadius);
}

void ULocalLightComponent::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	if (Ar.UEVer() < VER_UE4_INVERSE_SQUARED_LIGHTS_DEFAULT)
	{
		AttenuationRadius = Radius_DEPRECATED;
	}
}

#if WITH_EDITOR

bool ULocalLightComponent::CanEditChange(const FProperty* InProperty) const
{
	if (InProperty)
	{
		FString PropertyName = InProperty->GetName();

		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(ULightComponent, bCastShadowsFromCinematicObjectsOnly) && bUseRayTracedDistanceFieldShadows)
		{
			return false;
		}
	}

	return Super::CanEditChange(InProperty);
}

/**
 * Called after property has changed via e.g. property window or set command.
 *
 * @param	PropertyThatChanged	FProperty that has been changed, NULL if unknown
 */
void ULocalLightComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// Clamp intensity to 0 only for non-EV unit, as EV value are negative for small luminance value.
	if (IntensityUnits != ELightUnits::EV)
	{
		Intensity = FMath::Max(0.0f, Intensity);
	}
	LightmassSettings.IndirectLightingSaturation = FMath::Max(LightmassSettings.IndirectLightingSaturation, 0.0f);
	LightmassSettings.ShadowExponent = FMath::Clamp(LightmassSettings.ShadowExponent, .5f, 8.0f);
	ClipRangeX = SanitizeLightClipRange(ClipRangeX);
	ClipRangeY = SanitizeLightClipRange(ClipRangeY);
	ClipRangeZ = SanitizeLightClipRange(ClipRangeZ);

	Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif // WITH_EDITOR

void ULocalLightComponent::PushRadiusToRenderThread()
{
	if (CastShadows)
	{
		// Shadow casting lights need to recompute light interactions
		// to determine which primitives to draw in shadow depth passes.
		MarkRenderStateDirty();
	}
	else
	{
		// SendRenderTransform_Concurrent writes the same component from the light's async end-of-frame update.
		if (IsRenderStateUpdating())
		{
			GetWorld()->WaitForEndOfFrameUpdateTasks();
		}
		PushRadiusToStateStream();
	}
}

void ULocalLightComponent::PushRadiusToStateStream() const
{
	const UE::StateStream::Light::FRadiusComponent RadiusComponent{ .Radius = AttenuationRadius };
	// The light is in the scene with at most one of the two; a hidden one keeps its volume current for the overlap view mode.
	StateStreamHandle.SetComponentData(CopyTemp(RadiusComponent));
#if WITH_EDITOR
	InvisibleLightStateStreamHandle.SetComponentData(CopyTemp(RadiusComponent));
#endif
}

float ULocalLightComponent::GetUnitsConversionFactor(ELightUnits SrcUnits, ELightUnits TargetUnits, float CosHalfConeAngle)
{
	// Notes
	// -----
	// * UE light operates at constant 'luminous intensity' i.e., the intensity will remain constant when changing the light's 
	//   size (radius/width/height/...). When dealing with EV, we use an implicit 1m2 surface are for conversion, which allows 
	//   to keep EV constant under light's size change.
	// * UE unit is in centimeters (CM), while SI unit version are in meter (M), hence the conversion unit (100*100) in the 
	//   formula below
	// * When chaning unit, first GetUnitsConversionFactor() is called, then SetBrightness(). When switching to EV unit, 
	//   we for convert the intensity to luminance (assuming an implicity 1m2 surface) and then apply the luminance -> EV unit 
	//   in SetBrightness()
	// Reminder
	// --------
	// Light units (in terms of candela)
	//  Flux        = Lm = cd.sr
	//  Intensity   = Cd
	//  Luminance   = Cd/m2
	//  Illuminance = Cd.sr/m2 = Lux
	//
	// Light units (in terms of Lumen)
	//  Flux        = Lm = cd.sr
	//  Intensity   = Lm/sr
	//  Luminance   = Lm/sr/m2
	//  Illuminance = Lm/m2 = Lux
	
	CosHalfConeAngle = FMath::Clamp<float>(CosHalfConeAngle, -1, 1 - UE_KINDA_SMALL_NUMBER);

	if (SrcUnits == TargetUnits)
	{
		return 1.f;
	}
	else
	{
		float CnvFactor = 1.f;
		
		if (SrcUnits == ELightUnits::Nits)
		{
			// no scale factor (it depends on the light's area)
		}
		else if (SrcUnits == ELightUnits::Candelas)
		{
			CnvFactor = 100.f * 100.f;
		}
		else if (SrcUnits == ELightUnits::Lumens)
		{
			CnvFactor = 100.f * 100.f / 2.f / UE_PI / (1.f - CosHalfConeAngle);
		}
		else if (SrcUnits == ELightUnits::EV)
		{
			CnvFactor = 100.f * 100.f;
		}
		else
		{
			CnvFactor = 16.f;
		}

		if (TargetUnits == ELightUnits::Nits)
		{
			// no scale factor (it depends on the light's area)
		}
		else if (TargetUnits == ELightUnits::Candelas)
		{
			CnvFactor *= 1.f / 100.f / 100.f;
		}
		else if (TargetUnits == ELightUnits::Lumens)
		{
			CnvFactor *= 2.f  * UE_PI * (1.f - CosHalfConeAngle) / 100.f / 100.f;
		}
		else if (TargetUnits == ELightUnits::EV)
		{
			CnvFactor *= 1.f / 100.f / 100.f;
		}
		else
		{
			CnvFactor *= 1.f / 16.f;
		}

		return CnvFactor;
	}
}

void ULocalLightComponent::BuildSceneProxyDesc(const ULocalLightComponent& InLightComponent, FLocalLightSceneProxyDesc& OutProxyDesc)
{
	ULightComponent::BuildSceneProxyDesc(InLightComponent, OutProxyDesc);

	OutProxyDesc.MaxDrawDistance = InLightComponent.MaxDrawDistance;
	OutProxyDesc.MaxDistanceFadeRange = InLightComponent.MaxDistanceFadeRange;
	OutProxyDesc.InverseExposureBlend = InLightComponent.InverseExposureBlend;
	OutProxyDesc.AttenuationRadius = InLightComponent.AttenuationRadius;
	OutProxyDesc.ClipMin = FVector3f(InLightComponent.ClipRangeX.Min, InLightComponent.ClipRangeY.Min, InLightComponent.ClipRangeZ.Min);
	OutProxyDesc.ClipMax = FVector3f(InLightComponent.ClipRangeX.Max, InLightComponent.ClipRangeY.Max, InLightComponent.ClipRangeZ.Max);
	OutProxyDesc.LightRenderingQuality = InLightComponent.LightRenderingQuality;
	OutProxyDesc.ShadowMaxDrawDistance = InLightComponent.ShadowMaxDrawDistance;
}