// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/ToonProfile.h"

#include "HAL/IConsoleManager.h"
#include "ToonProfileHost.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ToonProfile)

///////////////////////////////////////////////////////////////////////////////////////////////////
// FToonProfileStruct

FToonProfileStruct::FToonProfileStruct()
{
	auto AddPointToColorCurve = [](FRuntimeCurveLinearColor& LinearColorCurve, float Time, float Value)
	{
		LinearColorCurve.ColorCurves[0].AddKey(Time, Value);
		LinearColorCurve.ColorCurves[1].AddKey(Time, Value);
		LinearColorCurve.ColorCurves[2].AddKey(Time, Value);
	};
	auto AddPointToFloatCurve = [](FRuntimeFloatCurve& FloatCurve, float Time, float Value)
		{
			FloatCurve.EditorCurveData.AddKey(Time, Value);
		};

	AddPointToColorCurve(DiffuseRamp, 0.00f, 0.00f);
	AddPointToColorCurve(DiffuseRamp, 0.25f, 0.00f);
	AddPointToColorCurve(DiffuseRamp, 0.26f, 0.25f);
	AddPointToColorCurve(DiffuseRamp, 0.50f, 0.25f);
	AddPointToColorCurve(DiffuseRamp, 0.51f, 0.50f);
	AddPointToColorCurve(DiffuseRamp, 0.75f, 0.50f);
	AddPointToColorCurve(DiffuseRamp, 0.76f, 0.75f);
	AddPointToColorCurve(DiffuseRamp, 0.99f, 0.75f);
	AddPointToColorCurve(DiffuseRamp, 1.00f, 1.00f);

	AddPointToColorCurve(SpecularRamp, 0.00f, 0.0f);
	AddPointToColorCurve(SpecularRamp, 0.50f, 0.0f);
	AddPointToColorCurve(SpecularRamp, 0.51f, 1.0f);
	AddPointToColorCurve(SpecularRamp, 1.00f, 1.0f);

	AddPointToColorCurve(EnvDiffuseRamp, 0.00f, 1.0f);
	AddPointToColorCurve(EnvDiffuseRamp, 1.00f, 1.0f);

	AddPointToColorCurve(EnvSpecularRamp, 0.00f, 1.0f);
	AddPointToColorCurve(EnvSpecularRamp, 1.00f, 1.0f);

	DiffuseRampOffsetTexture = nullptr;
	DiffuseRampOffsetStrength = 0.0f;	// By default, skip.
	DiffuseRampOffsetSize = 1.0f;

	SpecularRampOffsetTexture = nullptr;
	SpecularRampOffsetStrength = 0.0f;	// By default, skip.
	SpecularRampOffsetSize = 1.0f;

	ShadowExtinctionCoefficient = 10.0f;	// Default extinction coefficients that work well.

	ShadowHatchingPatternTexture = nullptr;
	ShadowHatchingPatternSize = 1.0f;
	ShadowHatchingPatternStrength = 1.0f;
	ShadowColor = FLinearColor::Black;

	DiffuseIndirectScale = 1.0f;
	SpecularIndirectScale = 1.0f;

	SpecularIndirectReflectionCubemapTexture = nullptr;
	SpecularIndirectReflectionCubemapTextureMode = EToonProfileSpecularIndirectReflectionCubemapTextureMode::World;
	SpecularIndirectReflection2DTexture = nullptr;
	SpecularIndirectReflectionTextureAdditive = 0.0f;
	SpecularIndirectReflectionTextureColor = FLinearColor::White;

	bDiffuseRampIncludeShadow = 0;

	AddPointToFloatCurve(ShadowHatchingPatternDistributionRamp, 0.00, 0.0);
	AddPointToFloatCurve(ShadowHatchingPatternDistributionRamp, 1.00, 1.0);
}

bool FToonProfileStruct::IsShadowColorSupported() const
{
	// Read-only cvar, so it can be cached.
	static const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Substrate.Experimental.ToonUnifiedDiffuse"));
	static const bool bUnifiedDiffuse = CVar && CVar->GetInt() > 0;
	return !bDiffuseRampIncludeShadow && !bUnifiedDiffuse;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// UToonProfile

UToonProfile::UToonProfile(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

void UToonProfile::BeginDestroy()
{
	UE::RenderAssets::GetToonProfileHost().OnProfileDestroyed(*this);

#if WITH_EDITOR
	RemoveCurveDelegateHandle();
#endif

	Super::BeginDestroy();
}

#if WITH_EDITOR

void UToonProfile::RemoveCurveDelegateHandle()
{
	auto RemoveDelegateHandle = [](FCurveBinding& CurveBinding, UCurveBase* Curve)
	{
		if (CurveBinding.OnUpdateCurveDelegateHandle.IsValid())
		{
			if (CurveBinding.Curve.IsValid())
			{
				CurveBinding.Curve->OnUpdateCurve.Remove(CurveBinding.OnUpdateCurveDelegateHandle);
			}
			CurveBinding.Curve = nullptr;
			CurveBinding.OnUpdateCurveDelegateHandle.Reset();
		}
	};

	RemoveDelegateHandle(DiffuseRampCurveBinding,			Settings.DiffuseRamp.ExternalCurve);
	RemoveDelegateHandle(SpecularRampCurveBinding,			Settings.SpecularRamp.ExternalCurve);
	RemoveDelegateHandle(ShadowHatchingRampCurveBinding,	Settings.ShadowHatchingPatternDistributionRamp.ExternalCurve);
	RemoveDelegateHandle(EnvDiffuseRampCurveBinding,		Settings.EnvDiffuseRamp.ExternalCurve);
	RemoveDelegateHandle(EnvSpecularRampCurveBinding,		Settings.EnvSpecularRamp.ExternalCurve);
}

void UToonProfile::UpdateCurveDelegateHandle()
{
	RemoveCurveDelegateHandle();

	auto AddDelegateHandle = [this](FCurveBinding& CurveBinding, UCurveBase* Curve)
	{
		if (Curve)
		{
			CurveBinding.Curve = Curve;
			CurveBinding.OnUpdateCurveDelegateHandle = Curve->OnUpdateCurve.AddWeakLambda(this,
				[this](UCurveBase* Curve, EPropertyChangeType::Type ChangeType)
				{
					UE::RenderAssets::GetToonProfileHost().OnProfileChanged(*this);
				}
			);
		}
	};

	AddDelegateHandle(DiffuseRampCurveBinding,			Settings.DiffuseRamp.ExternalCurve);
	AddDelegateHandle(SpecularRampCurveBinding,			Settings.SpecularRamp.ExternalCurve);
	AddDelegateHandle(ShadowHatchingRampCurveBinding,	Settings.ShadowHatchingPatternDistributionRamp.ExternalCurve);
	AddDelegateHandle(EnvDiffuseRampCurveBinding,		Settings.EnvDiffuseRamp.ExternalCurve);
	AddDelegateHandle(EnvSpecularRampCurveBinding,		Settings.EnvSpecularRamp.ExternalCurve);
}

void UToonProfile::PostEditChangeProperty(struct FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	UE::RenderAssets::GetToonProfileHost().OnProfileChanged(*this);

	// We also need to register events when an external curve is updated.
	if(PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_STRING_CHECKED(UToonProfile, Settings)
		&& PropertyChangedEvent.Property != nullptr
		&& PropertyChangedEvent.Property->GetFName() == GET_MEMBER_NAME_CHECKED(FRuntimeCurveLinearColor, ExternalCurve)) // This check works for FRuntimeCurveLinearColor and FRuntimeFloatCurve since both structure uses the same name.
	{
		UpdateCurveDelegateHandle();
	}
}

bool UToonProfile::CanEditChange(const FProperty* InProperty) const
{
	FString PropertyName = InProperty->GetName();

	if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, DiffuseRampOffsetStrength)
		|| PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, DiffuseRampOffsetSize))
	{
		return Settings.DiffuseRampOffsetTexture != nullptr;
	}
	
	if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularRampOffsetStrength)
		|| PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularRampOffsetSize))
	{
		return Settings.SpecularRampOffsetTexture != nullptr;
	}
	
	if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, ShadowHatchingPatternSize)
		|| PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, ShadowHatchingPatternStrength))
	{
		return Settings.ShadowHatchingPatternTexture != nullptr;
	}

	if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, ShadowColor))
	{
		return Settings.IsShadowColorSupported();
	}

	if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularIndirectReflectionCubemapTextureMode)
		|| PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularIndirectReflectionCubemapTexture)
		|| PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularIndirectReflection2DTexture)
		|| PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularIndirectReflectionTextureAdditive)
		|| PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularIndirectReflectionTextureColor))
	{
		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularIndirectReflection2DTexture))
		{
			// Cube texture is prioritised over 2D.
			return Settings.SpecularIndirectReflectionCubemapTexture == nullptr;
		}

		if (PropertyName == GET_MEMBER_NAME_STRING_CHECKED(FToonProfileStruct, SpecularIndirectReflectionCubemapTextureMode))
		{
			return Settings.SpecularIndirectReflectionCubemapTexture != nullptr;
		}

		static IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Substrate.Experimental.ToonGIReflection"));
		return CVar && CVar->GetInt() > 0;
	}

	return true;
}
#endif // WITH_EDITOR

void UToonProfile::PostLoad()
{
	Super::PostLoad();

#if WITH_EDITOR
	UpdateCurveDelegateHandle();
#endif
}

void UToonProfile::PostDuplicate(EDuplicateMode::Type DuplicateMode)
{
	Super::PostDuplicate(DuplicateMode);

	// When a Toon Profile asset is duplicated/copied pasted (e.g. from the asset browser), we want the guid to be regenerated.
	Guid = FGuid::NewGuid();

#if WITH_EDITOR
	UpdateCurveDelegateHandle();
#endif
}
