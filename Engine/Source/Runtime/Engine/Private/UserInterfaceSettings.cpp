// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/UserInterfaceSettings.h"

#include "Fonts/SlateFontAliases.h"
#include "Logging/MessageLog.h"
#include "Fonts/FontCache.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformApplicationMisc.h"

#include "Engine/DPICustomScalingRule.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(UserInterfaceSettings)

#define LOCTEXT_NAMESPACE "Engine"

DEFINE_LOG_CATEGORY_STATIC(LogUIScaling, Log, All);

namespace UE::UserInterfaceSettings::Private
{
	/**
	 * Slate units per inch of screen, so that a scale of 1 means the display behaves like a 96 dpi monitor. This is the
	 * definition of the unit rather than a tuning value: it matches the reference font rasterization uses
	 * (FontConstants::RenderDPI), which is what keeps a font point equal to a real 1/72 inch under this scale. Dividing
	 * it would be indistinguishable from scaling every FormFactorScaleCurve key, so the curve is the single place to
	 * change how large a device class renders.
	 */
	static constexpr float PhysicalReferenceDPI = static_cast<float>(FontConstants::RenderDPI);

	// Authoring and bring-up knobs, compiled out of Shipping so a shipped client scales purely from project settings.
	// Gated on build configuration rather than ECVF_Cheat because device bring-up runs on Test builds, where
	// DISABLE_CHEAT_CVARS would otherwise take them away.
#if !UE_BUILD_SHIPPING
	// Stand in for a physical screen where there is none to read, so the scale can be exercised in PIE and on desktop.
	static float GPhysicalDensityOverridePPI = -1.0f;
	static FAutoConsoleVariableRef CVarPhysicalDensityOverridePPI(
		TEXT("UI.PhysicalDensity.OverridePPI"),
		GPhysicalDensityOverridePPI,
		TEXT("> 0 forces the backbuffer pixels-per-inch used by the physical density UI scale."));

	static float GPhysicalDensityOverrideDiagonalInches = -1.0f;
	static FAutoConsoleVariableRef CVarPhysicalDensityOverrideDiagonalInches(
		TEXT("UI.PhysicalDensity.OverrideDiagonalInches"),
		GPhysicalDensityOverrideDiagonalInches,
		TEXT("> 0 forces the physical screen diagonal (inches) used to evaluate FormFactorScaleCurve."));

	// A multiplier rather than a reference-DPI override because the useful on-device answer is "this class wants to be
	// N times bigger", which transfers straight into a FormFactorScaleCurve key.
	static float GPhysicalDensityScaleMultiplier = 1.0f;
	static FAutoConsoleVariableRef CVarPhysicalDensityScaleMultiplier(
		TEXT("UI.PhysicalDensity.ScaleMultiplier"),
		GPhysicalDensityScaleMultiplier,
		TEXT("Debug multiplier on the physical density scale, applied before the design-size clamp. 1 = project settings."));

	static int32 GPhysicalDensityClampToDesignSize = -1;
	static FAutoConsoleVariableRef CVarPhysicalDensityClampToDesignSize(
		TEXT("UI.PhysicalDensity.ClampToDesignSize"),
		GPhysicalDensityClampToDesignSize,
		TEXT("Overrides bClampPhysicalDensityToDesignSize. -1 = follow project settings (default), 0 = never clamp, 1 = always clamp."));

	// Desktop OSes report no physical panel size, but their effective DPI (Windows: 96 x display scaling %) already folds
	// panel density and viewing distance together, so it can stand in for the phone path's ppi x form-factor product.
	// Off by default because it is unverified on desktop; it can only ever reach widgets that opted into the density policy.
	static int32 GPhysicalDensityUseDesktopDPI = 0;
	static FAutoConsoleVariableRef CVarPhysicalDensityUseDesktopDPI(
		TEXT("UI.PhysicalDensity.UseDesktopDPI"),
		GPhysicalDensityUseDesktopDPI,
		TEXT("Where the platform cannot report a physical screen size, 1 derives the physical density scale from the game window's OS DPI scale factor instead of inheriting the viewport scale."));

	// OEM-reported densities are occasionally garbage; outside this band the viewport scale is inherited rather than trusting them.
	static float GPhysicalDensityMinPlausiblePPI = 100.0f;
	static FAutoConsoleVariableRef CVarPhysicalDensityMinPlausiblePPI(
		TEXT("UI.PhysicalDensity.MinPlausiblePPI"),
		GPhysicalDensityMinPlausiblePPI,
		TEXT("Backbuffer pixels-per-inch below this are treated as a bad platform report and the density scale is skipped."));

	static float GPhysicalDensityMaxPlausiblePPI = 800.0f;
	static FAutoConsoleVariableRef CVarPhysicalDensityMaxPlausiblePPI(
		TEXT("UI.PhysicalDensity.MaxPlausiblePPI"),
		GPhysicalDensityMaxPlausiblePPI,
		TEXT("Backbuffer pixels-per-inch above this are treated as a bad platform report and the density scale is skipped."));
#else
	// Neutral values so every branch reading them folds away: Shipping carries neither the cvars nor their code paths.
	static constexpr float GPhysicalDensityOverridePPI = -1.0f;
	static constexpr float GPhysicalDensityOverrideDiagonalInches = -1.0f;
	static constexpr float GPhysicalDensityScaleMultiplier = 1.0f;
	static constexpr int32 GPhysicalDensityClampToDesignSize = -1;
	static constexpr float GPhysicalDensityMinPlausiblePPI = 100.0f;
	static constexpr float GPhysicalDensityMaxPlausiblePPI = 800.0f;
#endif

	/**
	 * True the first time a distinct result is produced, so device telemetry gets one Display line per change of inputs
	 * rather than per-frame spam. Shared by both density paths so switching between them always logs. Game thread only.
	 */
	static bool IsNewDensityResult(FIntPoint Size, float FirstInput, float SecondInput, float Scale)
	{
		struct FLoggedState
		{
			FIntPoint Size = FIntPoint::NoneValue;
			float FirstInput = 0.0f;
			float SecondInput = 0.0f;
			float Scale = 0.0f;
		};
		static FLoggedState LastLogged;

		if (LastLogged.Size == Size
			&& FMath::IsNearlyEqual(LastLogged.FirstInput, FirstInput)
			&& FMath::IsNearlyEqual(LastLogged.SecondInput, SecondInput)
			&& FMath::IsNearlyEqual(LastLogged.Scale, Scale))
		{
			return false;
		}

		LastLogged = { Size, FirstInput, SecondInput, Scale };
		return true;
	}
}

UUserInterfaceSettings::UUserInterfaceSettings(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, RenderFocusRule(ERenderFocusRule::NavigationOnly)
	, ApplicationScale(1)
	, bLoadWidgetsOnDedicatedServer(true)
	, bAuthorizeAutomaticWidgetVariableCreation(true)
#if WITH_EDITORONLY_DATA
	, CustomFontDPI(FontConstants::RenderDPI)
	, FontDPIPreset(ConvertToEFontDPI(CustomFontDPI))
	, bUseCustomFontDPI(false)
#endif
	, bEnableDistanceFieldFontRasterization(false)
{
	SectionName = TEXT("UI");
}

void UUserInterfaceSettings::PostInitProperties()
{
	Super::PostInitProperties();

	if ( !DefaultCursor_DEPRECATED.IsNull() )
	{
		SoftwareCursors.Add(EMouseCursor::Default, DefaultCursor_DEPRECATED);
		DefaultCursor_DEPRECATED.Reset();
	}

	if ( !TextEditBeamCursor_DEPRECATED.IsNull() )
	{
		SoftwareCursors.Add(EMouseCursor::TextEditBeam, TextEditBeamCursor_DEPRECATED);
		TextEditBeamCursor_DEPRECATED.Reset();
	}

	if ( !CrosshairsCursor_DEPRECATED.IsNull() )
	{
		SoftwareCursors.Add(EMouseCursor::Crosshairs, CrosshairsCursor_DEPRECATED);
		CrosshairsCursor_DEPRECATED.Reset();
	}

	if ( !HandCursor_DEPRECATED.IsNull() )
	{
		SoftwareCursors.Add(EMouseCursor::Hand, HandCursor_DEPRECATED);
		HandCursor_DEPRECATED.Reset();
	}

	if ( !GrabHandCursor_DEPRECATED.IsNull() )
	{
		SoftwareCursors.Add(EMouseCursor::GrabHand, GrabHandCursor_DEPRECATED);
		GrabHandCursor_DEPRECATED.Reset();
	}

	if ( !GrabHandClosedCursor_DEPRECATED.IsNull() )
	{
		SoftwareCursors.Add(EMouseCursor::GrabHandClosed, GrabHandClosedCursor_DEPRECATED);
		GrabHandClosedCursor_DEPRECATED.Reset();
	}

	if ( !SlashedCircleCursor_DEPRECATED.IsNull() )
	{
		SoftwareCursors.Add(EMouseCursor::SlashedCircle, SlashedCircleCursor_DEPRECATED);
		SlashedCircleCursor_DEPRECATED.Reset();
	}

	// Allow the assets to be replaced in the editor, but make sure they're part of the root set in cooked games
#if WITH_EDITOR
	if ( IsTemplate() == false )
	{
		ForceLoadResources();
	}
#else
	ForceLoadResources();
#endif
}

float UUserInterfaceSettings::GetDPIScaleBasedOnSize(FIntPoint Size) const
{
	float Scale = 1.0f;

	if (LastViewportSize.IsSet() && Size == LastViewportSize.GetValue())
	{
		Scale = CalculatedScale;
	}
	else
	{
		bool bOutError;
		Scale = CalculateScale(Size, bOutError);
		if (!bOutError)
		{
			CalculatedScale = Scale;
#if !WITH_EDITOR
			// Only cache the value outside the editor.
			LastViewportSize = Size;
#endif
		}
	}

	return FMath::Max(Scale * ApplicationScale, 0.01f);
}

float UUserInterfaceSettings::CalculateScale(FIntPoint Size, bool& bError) const
{
	bError = false;

	if (UIScaleRule == EUIScalingRule::Custom)
	{
		if (CustomScalingRuleClassInstance == nullptr)
		{
			CustomScalingRuleClassInstance = CustomScalingRuleClass.TryLoadClass<UDPICustomScalingRule>();

			if (CustomScalingRuleClassInstance == nullptr)
			{
				FMessageLog("MapCheck").Error()
					->AddToken(FTextToken::Create(FText::Format(LOCTEXT("CustomScalingRule_NotFound", "Project Settings - User Interface Custom Scaling Rule '{0}' could not be found."), FText::FromString(CustomScalingRuleClass.ToString()))));
				bError = true;
				return 1;
			}
		}

		if (CustomScalingRule == nullptr)
		{
			CustomScalingRule = CustomScalingRuleClassInstance->GetDefaultObject<UDPICustomScalingRule>();
		}

		return CustomScalingRule->GetDPIScaleBasedOnSize(Size);
	}
	else
	{
		int32 EvalPoint = 0;
		switch (UIScaleRule)
		{
		case EUIScalingRule::ShortestSide:
			EvalPoint = FMath::Min(Size.X, Size.Y);
			break;
		case EUIScalingRule::LongestSide:
			EvalPoint = FMath::Max(Size.X, Size.Y);
			break;
		case EUIScalingRule::Horizontal:
			EvalPoint = Size.X;
			break;
		case EUIScalingRule::Vertical:
			EvalPoint = Size.Y;
			break;
		case EUIScalingRule::ScaleToFit:
			return DesignScreenSize.X > 0 && DesignScreenSize.Y > 0 ? FMath::Min((float)(Size.X) / DesignScreenSize.X, (float)(Size.Y) / DesignScreenSize.Y) : 1.f;
		}

		const FRichCurve* DPICurve = UIScaleCurve.GetRichCurveConst();
		return DPICurve->Eval((float)EvalPoint, 1.0f);
	}
}

bool UUserInterfaceSettings::GetPhysicalDensityScale(FIntPoint Size, float& OutScale) const
{
	using namespace UE::UserInterfaceSettings::Private;

	if (Size.X <= 0 || Size.Y <= 0)
	{
		return false;
	}

	float DiagonalInches = GPhysicalDensityOverrideDiagonalInches;
	float BackbufferPPI = GPhysicalDensityOverridePPI;
	if (BackbufferPPI <= 0.0f)
	{
		// Glass dimensions rather than GetPhysicalScreenDensity(): that value is cached with one moment's backbuffer
		// scale baked in, whereas current viewport over fixed glass stays correct when a content scale factor or
		// dynamic resolution resizes the backbuffer at runtime.
		FVector2f GlassInches = FVector2f::ZeroVector;
		const EScreenPhysicalAccuracy Accuracy = FPlatformApplicationMisc::GetPhysicalScreenDimensions(GlassInches);
		if (Accuracy == EScreenPhysicalAccuracy::Unknown || GlassInches.X <= 0.0f || GlassInches.Y <= 0.0f)
		{
			return TryGetDesktopDPIScale(Size, OutScale);
		}

		// Platforms report glass in the panel's native orientation; the viewport may be rotated relative to it.
		const bool bViewportIsLandscape = Size.X >= Size.Y;
		const bool bGlassIsLandscape = GlassInches.X >= GlassInches.Y;
		if (bViewportIsLandscape != bGlassIsLandscape)
		{
			Swap(GlassInches.X, GlassInches.Y);
		}

		BackbufferPPI = 0.5f * ((float)Size.X / GlassInches.X + (float)Size.Y / GlassInches.Y);

		if (DiagonalInches <= 0.0f)
		{
			DiagonalInches = GlassInches.Size();
		}
	}

	if (BackbufferPPI < GPhysicalDensityMinPlausiblePPI || BackbufferPPI > GPhysicalDensityMaxPlausiblePPI)
	{
		UE_LOGF(LogUIScaling, Warning, "PhysicalDensity: implausible %.1f ppi for viewport %dx%d, inheriting the viewport scale.", BackbufferPPI, Size.X, Size.Y);
		return false;
	}

	const FRichCurve* FormFactorCurve = FormFactorScaleCurve.GetRichCurveConst();
	const bool bHasFormFactorCurve = FormFactorCurve != nullptr && FormFactorCurve->GetNumKeys() > 0 && DiagonalInches > 0.0f;
	const float FormFactorScale = bHasFormFactorCurve ? FormFactorCurve->Eval(DiagonalInches, 1.0f) : 1.0f;

	const float Scale = ApplyDesignSizeClamp(Size, (BackbufferPPI / PhysicalReferenceDPI) * FormFactorScale * GPhysicalDensityScaleMultiplier);

	if (IsNewDensityResult(Size, BackbufferPPI, DiagonalInches, Scale))
	{
		UE_LOGF(LogUIScaling, Display, "PhysicalDensity: viewport %dx%d @ %.1f ppi, %.1f\" diagonal, form factor %.3f, multiplier %.3f -> scale %.3f",
			Size.X, Size.Y, BackbufferPPI, DiagonalInches, FormFactorScale, GPhysicalDensityScaleMultiplier, Scale);
	}

	OutScale = Scale;
	return true;
}

bool UUserInterfaceSettings::TryGetDesktopDPIScale(FIntPoint Size, float& OutScale) const
{
#if UE_BUILD_SHIPPING
	// Unverified bring-up path behind a debug cvar, so Shipping always inherits where no physical size is reported.
	return false;
#else
	using namespace UE::UserInterfaceSettings::Private;

	if (GPhysicalDensityUseDesktopDPI == 0)
	{
		return false;
	}

	// A DPI-unaware process is told every monitor is 96 dpi, so the query would report a uniform scale unrelated to the
	// panel. Inherit the viewport scale rather than act on a value the OS is faking.
	if (!FPlatformApplicationMisc::IsHighDPIAwarenessEnabled())
	{
		return false;
	}

	// .Get() keeps both ternary arms raw pointers (a bare TObjectPtr arm materializes a throwaway temporary — PVS V623).
	const UGameViewportClient* ViewportClient = GEngine ? GEngine->GameViewport.Get() : nullptr;
	if (ViewportClient == nullptr)
	{
		return false;
	}

	const TSharedPtr<SWindow> Window = ViewportClient->GetWindow();
	if (!Window.IsValid())
	{
		return false;
	}

	// Read the factor Slate actually applied to the game window rather than re-querying the monitor, so that the
	// division in SGameLayerManager::GetGameViewportDPIScale cancels against the same number.
	const float DPIScaleFactor = Window->GetDPIScaleFactor();
	if (DPIScaleFactor <= 0.0f)
	{
		return false;
	}

	// A backbuffer smaller than the area it is stretched across spreads each rendered pixel over several device pixels,
	// lowering effective density by the same ratio. Measured against the viewport widget's on-screen footprint rather
	// than the window, so title bars and letterboxing do not read as a resolution difference.
	float BackbufferToScreen = 1.0f;
	if (const TSharedPtr<SViewport> ViewportWidget = ViewportClient->GetGameViewportWidget())
	{
		const FVector2f OnScreenPixels = FVector2f(ViewportWidget->GetTickSpaceGeometry().GetAbsoluteSize());
		if (OnScreenPixels.X > 0.0f && OnScreenPixels.Y > 0.0f)
		{
			BackbufferToScreen = FMath::Min((float)Size.X / OnScreenPixels.X, (float)Size.Y / OnScreenPixels.Y);
		}
	}

	// FormFactorScaleCurve is deliberately not applied: the OS scale factor is already viewing-distance corrected.
	const float EffectiveDPI = PhysicalReferenceDPI * DPIScaleFactor * BackbufferToScreen;
	const float Scale = ApplyDesignSizeClamp(Size, (EffectiveDPI / PhysicalReferenceDPI) * GPhysicalDensityScaleMultiplier);

	if (IsNewDensityResult(Size, DPIScaleFactor, BackbufferToScreen, Scale))
	{
		UE_LOGF(LogUIScaling, Display, "PhysicalDensity (desktop DPI): viewport %dx%d, OS scale %.3f, backbuffer/screen %.3f -> effective %.1f dpi, multiplier %.3f -> scale %.3f",
			Size.X, Size.Y, DPIScaleFactor, BackbufferToScreen, EffectiveDPI, GPhysicalDensityScaleMultiplier, Scale);
	}

	OutScale = Scale;
	return true;
#endif // UE_BUILD_SHIPPING
}

float UUserInterfaceSettings::ApplyDesignSizeClamp(FIntPoint Size, float Scale) const
{
	using namespace UE::UserInterfaceSettings::Private;

	const bool bClampToDesignSize = (GPhysicalDensityClampToDesignSize < 0) ? bClampPhysicalDensityToDesignSize : (GPhysicalDensityClampToDesignSize != 0);
	if (bClampToDesignSize && DesignScreenSize.X > 0 && DesignScreenSize.Y > 0)
	{
		return FMath::Min(Scale, GetDesignScreenFitScale(Size));
	}

	return Scale;
}

float UUserInterfaceSettings::GetDesignScreenFitScale(FIntPoint Size) const
{
	if (Size.X <= 0 || Size.Y <= 0 || DesignScreenSize.X <= 0 || DesignScreenSize.Y <= 0)
	{
		return 1.0f;
	}

	// DesignScreenSize is authored in one orientation; comparing like sides lets the same layout serve the other.
	const float ShortSide = (float)FMath::Min(Size.X, Size.Y);
	const float LongSide = (float)FMath::Max(Size.X, Size.Y);
	const float DesignShortSide = (float)FMath::Min(DesignScreenSize.X, DesignScreenSize.Y);
	const float DesignLongSide = (float)FMath::Max(DesignScreenSize.X, DesignScreenSize.Y);

	return FMath::Min(ShortSide / DesignShortSide, LongSide / DesignLongSide);
}

uint32 UUserInterfaceSettings::GetFontDisplayDPI() const
{
	if (bUseCustomFontDPI)
	{
		return CustomFontDPI;
	}
	return ConvertToFontDPI(FontDPIPreset);
}

constexpr uint32 UUserInterfaceSettings::ConvertToFontDPI(EFontDPI inFontDPIEntry)
{
	switch (inFontDPIEntry)
	{
	case EFontDPI::Unreal:
		return 96;
	case EFontDPI::Standard:
	case EFontDPI::Custom:
	default:
		return 72;
	}
}

float UUserInterfaceSettings::ConvertFontSizeFromNativeToDisplay(float NativeFontSize) const
{
	const float FontDisplayDPI = static_cast<float>(GetFontDisplayDPI());
	const float DisplayedSize = NativeFontSize * static_cast<float>(FontConstants::RenderDPI) / FontDisplayDPI;
	return DisplayedSize;
}

float UUserInterfaceSettings::ConvertFontSizeFromDisplayToNative(float DisplayFontSize) const
{
	const float FontDisplayDPI = static_cast<float>(GetFontDisplayDPI());
	const float NativeSize = DisplayFontSize * FontDisplayDPI / static_cast<float>(FontConstants::RenderDPI);
	const float RoundedSize = FMath::GridSnap(NativeSize, 0.01f);
	return RoundedSize;
}

#if WITH_EDITOR
FText UUserInterfaceSettings::GetFontDPIDisplayString() const
{
	const uint32 DisplayDPI = GetFontDisplayDPI();

	//Wether the Display DPI is from a custom value or preset, try to find the matching preset.
	const EFontDPI Preset = ConvertToEFontDPI(GetFontDisplayDPI());
	if (Preset != EFontDPI::Custom)
	{
		const UEnum* Enum = StaticEnum<EFontDPI>();
		return Enum->GetDisplayNameTextByValue(static_cast<int64>(Preset));
	}

	//If no preset found, just use the value.
	FFormatNamedArguments Args;
	Args.Add(TEXT("DPI"), FText::AsNumber(DisplayDPI));
	return FText::Format(LOCTEXT("DPI","{DPI} DPI"), Args);
}

constexpr EFontDPI UUserInterfaceSettings::ConvertToEFontDPI(uint32 inFontDPI)
{
	switch (inFontDPI)
	{
		case 72: return EFontDPI::Standard;
		case 96: return EFontDPI::Unreal;
		default: return EFontDPI::Custom;
	}
}

void UUserInterfaceSettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Look for changed properties
	const FName MemberPropertyName = (PropertyChangedEvent.MemberProperty != nullptr) ? PropertyChangedEvent.MemberProperty->GetFName() : NAME_None;

	if (MemberPropertyName == GET_MEMBER_NAME_CHECKED(UUserInterfaceSettings, CustomScalingRuleClass))
	{
		CustomScalingRuleClassInstance = nullptr;
		CustomScalingRule = nullptr;
	}

	LastViewportSize.Reset();
}

#endif

void UUserInterfaceSettings::ForceLoadResources(bool bForceLoadEverything) const
{
	bool bShouldLoadCursors = true;

	if (IsRunningCommandlet())
	{
		bShouldLoadCursors = false;
	}
	else if (IsRunningDedicatedServer())
	{
		bShouldLoadCursors = bLoadWidgetsOnDedicatedServer;
	}

	if (bShouldLoadCursors || bForceLoadEverything)
	{
		SCOPED_BOOT_TIMING("UUserInterfaceSettings::ForceLoadResources");

		TArray<UObject*> LoadedClasses;
		for ( auto& Entry : SoftwareCursors )
		{
			LoadedClasses.Add(Entry.Value.TryLoad());
		}

		for (int32 i = 0; i < LoadedClasses.Num(); ++i)
		{
			UObject* Cursor = LoadedClasses[i];
			if (Cursor)
			{
#if !WITH_EDITOR
				// Add to root in case this was loaded after disregard for GC closes
				Cursor->AddToRoot();
#endif
				CursorClasses.Add(Cursor);
			}
			else
			{
				UE_LOGF(LogLoad, Warning, "UUserInterfaceSettings::ForceLoadResources: Failed to load cursor resource %d.", i);
			}
		}

		CustomScalingRuleClassInstance = CustomScalingRuleClass.TryLoadClass<UDPICustomScalingRule>();
	}
}

bool UUserInterfaceSettings::ShouldDisplayDistanceFieldFontSettings()
{
	return IsSlateSdfTextFeatureEnabled();
}

#undef LOCTEXT_NAMESPACE
