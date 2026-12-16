// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rendering/AmbientLightingVolumeState.h"
#include "Components/AmbientLightingVolumeComponent.h"
#include "CoreGlobals.h"
#include "Engine/TextureCube.h"
#include "Math/Rotator.h"

FAmbientLightingVolumeBuildSettings FAmbientLightingVolumeBuildSettings::FromComponent(const UAmbientLightingVolumeComponent& Component)
{
	FAmbientLightingVolumeBuildSettings Settings;
	Settings.bCopiesSourceCubemap = Component.CaptureSource == EAmbientLightingVolumeCaptureSource::SpecifiedCubemap;
	Settings.Brightness = Component.Brightness;
	Settings.CaptureOffset = FVector3f(Component.CaptureOffset);

	if (Component.CaptureSource != EAmbientLightingVolumeCaptureSource::None)
	{
		Settings.bSceneCaptureContributesSpecular = Component.bApplySpecular;
		Settings.bSceneCaptureContributesDiffuse = Component.bApplyDiffuse;
		Settings.SourceCubemapRotation = FMath::DegreesToRadians(FRotator3f::ClampAxis(Component.SourceCubemapAngle));

		const UTextureCube* SourceCubemap = Settings.bCopiesSourceCubemap ? Component.Cubemap.Get() : nullptr;
		if (SourceCubemap)
		{
			// If we are using a specified UTextureCube, this ALV may be eligible to share a cubemap array slot with other ALVs using the same cubemap
			FXxHash64Builder Hasher;
			Hasher.Update(&SourceCubemap, sizeof(SourceCubemap));
			Hasher.Update(&Settings.SourceCubemapRotation, sizeof(Settings.SourceCubemapRotation));
			// Diffuse overwrites the slot's low mips, so it must not be shared with specular-only volumes
			Hasher.Update(&Settings.bSceneCaptureContributesDiffuse, sizeof(Settings.bSceneCaptureContributesDiffuse));
			Settings.SharedCubemapHash = Hasher.Finalize();
		}
	}

	const FString PathName = Component.GetPathName();
	Settings.Guid = FXxHash64::HashBuffer(*PathName, PathName.NumBytesWithoutNull());
	return Settings;
}

bool FAmbientLightingVolumeViewFeedback::IsWithinCullDistanceOfAnyViewGT(float CullDistance) const
{
	if (FAmbientLightingVolumeRenderData::SanitizeCullDistance(CullDistance) <= 0.0f)
	{
		return true;
	}

	// The render thread trails the game thread by a frame or two, so allow a few frames before considering the volume culled, i.e. too far away from any views).
	constexpr uint64 MaxFrameLatency = 3;
	return (GFrameCounter - LastFrameWithinCullDistance.load(std::memory_order_relaxed)) <= MaxFrameLatency;
}

FLinearColor FAmbientLightingVolumeRenderData::SanitizeTint(const FLinearColor& In)
{
	auto SanitizeTintChannel = [](float Value)
	{
		return FMath::IsFinite(Value) ? FMath::Clamp(Value, 0.0f, UAmbientLightingVolumeComponent::MaxTint) : 1.0f;
	};

	return FLinearColor(SanitizeTintChannel(In.R), SanitizeTintChannel(In.G), SanitizeTintChannel(In.B), 1.0);
}

float FAmbientLightingVolumeRenderData::SanitizeSoftTransitionDistance(float In)
{
	return FMath::IsFinite(In) ? FMath::Max(MinSoftTransitionDistance, In) : MinSoftTransitionDistance;
}

float FAmbientLightingVolumeRenderData::SanitizeCullDistance(float In)
{
	return FMath::IsFinite(In) ? FMath::Max(0.0f, In) : 0.0f;
}

float FAmbientLightingVolumeRenderData::ComputeCullDistanceFade(float Distance, float CullDistance, float FadeRange)
{
	if (CullDistance <= 0.0f)
	{
		return 1.0f;
	}
	if (Distance >= CullDistance)
	{
		return 0.0f;
	}
	if (FadeRange <= 0.0f)
	{
		return 1.0f;
	}
	return FMath::Clamp((CullDistance - Distance) / FadeRange, 0.0f, 1.0f);
}

int32 FAmbientLightingVolumeRenderData::SanitizeVolumeSortPriority(int32 In)
{
	return FMath::Clamp(In, -MaxAbsVolumeSortPriority, MaxAbsVolumeSortPriority);
}

bool FAmbientLightingVolumeRenderData::IsValidVolumeShape(UAmbientLightingVolumeComponentShape In)
{
	return In == UAmbientLightingVolumeComponentShape::Box || In == UAmbientLightingVolumeComponentShape::Sphere;
}

bool FAmbientLightingVolumeRenderData::IsValidVolumeBlendMode(UAmbientLightingVolumeComponentBlendMode In)
{
	return In == UAmbientLightingVolumeComponentBlendMode::Multiply || In == UAmbientLightingVolumeComponentBlendMode::AlphaBlend;
}

FAmbientLightingVolumeRenderData FAmbientLightingVolumeRenderData::FromComponent(const UAmbientLightingVolumeComponent& Component)
{
	UAmbientLightingVolumeComponentShape ComponentShape = Component.VolumeShape;
	if (!ensureMsgf(IsValidVolumeShape(ComponentShape),
		TEXT("Ambient lighting volume '%s' has an out of range VolumeShape (%d); treating it as Box."),
		*Component.GetPathName(), int32(ComponentShape)))
	{
		ComponentShape = UAmbientLightingVolumeComponentShape::Box;
	}

	UAmbientLightingVolumeComponentBlendMode ComponentBlendMode = Component.BlendMode;
	if (!ensureMsgf(IsValidVolumeBlendMode(ComponentBlendMode),
		TEXT("Ambient lighting volume '%s' has an out of range VolumeBlendMode (%d); treating it as Multiply."),
		*Component.GetPathName(), int32(ComponentBlendMode)))
	{
		ComponentBlendMode = UAmbientLightingVolumeComponentBlendMode::Multiply;
	}

	FAmbientLightingVolumeRenderData Data;
	Data.DiffuseTint					= SanitizeTint(Component.DiffuseTint);
	Data.SpecularTint					= SanitizeTint(Component.SpecularTint);
	Data.SoftTransitionDistance			= SanitizeSoftTransitionDistance(Component.SoftTransitionDistance);
	Data.CullDistance					= SanitizeCullDistance(Component.CullDistance);
	Data.CullDistanceFadeRange			= SanitizeCullDistance(Component.CullDistanceFadeRange);
	Data.VolumeShape					= static_cast<EAmbientLightingVolumeShape>(ComponentShape);
	Data.VolumeSortPriority				= int8(SanitizeVolumeSortPriority(Component.VolumeSortPriority));
	Data.bTintEnabled					= Component.bUseSkyLightingTint;
	Data.BlendMode						= static_cast<EAmbientLightingVolumeBlendMode>(ComponentBlendMode);
	return Data;
}
