// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The particle expression classes the cooker of a game without Engine loads. Their legacy translation is in Engine, in
// overrides of FMaterialExpressionTranslation.

#include "Materials/MaterialExpressionParticleColor.h"
#include "Materials/MaterialExpressionParticleDirection.h"
#include "Materials/MaterialExpressionParticleMacroUV.h"
#include "Materials/MaterialExpressionParticleMotionBlurFade.h"
#include "Materials/MaterialExpressionParticlePositionWS.h"
#include "Materials/MaterialExpressionParticleRadius.h"
#include "Materials/MaterialExpressionParticleRandom.h"
#include "Materials/MaterialExpressionParticleRelativeTime.h"
#include "Materials/MaterialExpressionParticleSize.h"
#include "Materials/MaterialExpressionParticleSpeed.h"
#include "Materials/MaterialExpressionParticleSpriteRotation.h"

#if WITH_EDITOR
#include "Materials/Translation/MaterialEmitter.h"
#include "MIR/MIREmitter.h"
#include "RenderAssetsLogs.h"

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleColor
///////////////////////////////////////////////////////////////////////////////

UMaterialExpressionParticleColor::UMaterialExpressionParticleColor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Outputs.Reset();
	Outputs.Add(FExpressionOutput(TEXT("RGB"), 1, 1, 1, 1, 0));
	Outputs.Add(FExpressionOutput(TEXT("R"), 1, 1, 0, 0, 0));
	Outputs.Add(FExpressionOutput(TEXT("G"), 1, 0, 1, 0, 0));
	Outputs.Add(FExpressionOutput(TEXT("B"), 1, 0, 0, 1, 0));
	Outputs.Add(FExpressionOutput(TEXT("A"), 1, 0, 0, 0, 1));
	Outputs.Add(FExpressionOutput(TEXT("RGBA"), 1, 1, 1, 1, 1));

	bShowOutputNameOnPin = true;
}

void UMaterialExpressionParticleColor::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Color"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticlePositionWS
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticlePositionWS::Build(FMaterialEmitter& Em)
{
	const int32 ExternalCodeIndex = OriginType == EPositionOrigin::Absolute ? 0 : 1;

	Em.Output(0, EmitExternalCode(Em, ExternalCodeIndex));
}

void UMaterialExpressionParticlePositionWS::GetCaption(TArray<FString>& OutCaptions) const
{
	switch (OriginType)
	{
		case EPositionOrigin::Absolute:
		{
			OutCaptions.Add(TEXT("Particle Position (Absolute)"));
			break;
		}

		case EPositionOrigin::CameraRelative:
		{
			OutCaptions.Add(TEXT("Particle Position (Camera Relative)"));
			break;
		}

		default:
		{
			UE_LOGF(LogMaterial, Fatal, "Unknown position origin type");
			break;
		}
	}
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleRadius
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleRadius::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Radius"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleMacroUV
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleMacroUV::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle MacroUV"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleRelativeTime
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleRelativeTime::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Relative Time"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleMotionBlurFade
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleMotionBlurFade::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Motion Blur Fade"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleRandom
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleRandom::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Random Value"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleDirection
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleDirection::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Direction"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleSpeed
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleSpeed::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Speed"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleSize
///////////////////////////////////////////////////////////////////////////////

void UMaterialExpressionParticleSize::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Size"));
}

///////////////////////////////////////////////////////////////////////////////
// UMaterialExpressionParticleSpriteRotation
///////////////////////////////////////////////////////////////////////////////

UMaterialExpressionParticleSpriteRotation::UMaterialExpressionParticleSpriteRotation(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Outputs.Reset();
	Outputs.Emplace(TEXT("Rad"), 1, 1, 0, 0, 0);
	Outputs.Emplace(TEXT("Deg"), 1, 0, 1, 0, 0);

	bShowOutputNameOnPin = true;
}

void UMaterialExpressionParticleSpriteRotation::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Particle Sprite Rotation"));
}

#endif // WITH_EDITOR
