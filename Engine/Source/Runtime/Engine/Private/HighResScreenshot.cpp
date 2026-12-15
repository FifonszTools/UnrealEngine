// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "HighResScreenshot.h"
#include "PostProcessMaterialCapture.h"
#include "FinalPostProcessSettings.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/Paths.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ShowFlags/EditorShowFlags.h"
#include "UnrealClient.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "ImageWriteTask.h"
#include "Modules/ModuleManager.h"
#include "Materials/Material.h"
#include "Slate/SceneViewport.h"
#include "ImageWriteQueue.h"

static TAutoConsoleVariable<int32> CVarSaveEXRCompressionQuality(
	TEXT("r.SaveEXR.CompressionQuality"),
	1,
	TEXT("Defines how we save HDR screenshots in the EXR format.\n")
	TEXT(" 0: no compression\n")
	TEXT(" 1: default compression which can be slow (default)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<FString> CVarHighResScreenshotCmd(
	TEXT("r.HighResScreenshot.AdditionalCmds"), TEXT(""),
	TEXT("Additional command to execute when a high res screenshot is requested."),
	ECVF_Default);

static void RunHighResScreenshotAdditionalCommands()
{
	FString Cmds = CVarHighResScreenshotCmd.GetValueOnGameThread();

	if (!Cmds.IsEmpty())
	{
		GEngine->Exec(GWorld, *Cmds);
	}
}

DEFINE_LOG_CATEGORY(LogHighResScreenshot);

FHighResScreenshotConfig& GetHighResScreenshotConfig()
{
	static FHighResScreenshotConfig Instance;
	return Instance;
}

const float FHighResScreenshotConfig::MinResolutionMultipler = 1.0f;
const float FHighResScreenshotConfig::MaxResolutionMultipler = 10.0f;

FHighResScreenshotConfig::FHighResScreenshotConfig()
	: ResolutionMultiplier(FHighResScreenshotConfig::MinResolutionMultipler)
	, ResolutionMultiplierScale(0.0f)
	, bMaskEnabled(false)
	, bDateTimeBasedNaming(false)
	, bDumpBufferVisualizationTargets(false)
{
	ChangeViewport(TWeakPtr<FSceneViewport>());
	SetHDRCapture(false);
	SetForce128BitRendering(false);
}

void FHighResScreenshotConfig::Init()
{
	ImageWriteQueue = &FModuleManager::LoadModuleChecked<IImageWriteQueueModule>("ImageWriteQueue").GetWriteQueue();

#if WITH_EDITOR
	HighResScreenshotMaterial = LoadObject<UMaterial>(NULL, TEXT("/Engine/EngineMaterials/HighResScreenshot.HighResScreenshot"));
	HighResScreenshotMaskMaterial = LoadObject<UMaterial>(NULL, TEXT("/Engine/EngineMaterials/HighResScreenshotMask.HighResScreenshotMask"));
	HighResScreenshotCaptureRegionMaterial = LoadObject<UMaterial>(NULL, TEXT("/Engine/EngineMaterials/HighResScreenshotCaptureRegion.HighResScreenshotCaptureRegion"));

	if (HighResScreenshotMaterial)
	{
		HighResScreenshotMaterial->AddToRoot();
	}
	if (HighResScreenshotMaskMaterial)
	{
		HighResScreenshotMaskMaterial->AddToRoot();
	}
	if (HighResScreenshotCaptureRegionMaterial)
	{
		HighResScreenshotCaptureRegionMaterial->AddToRoot();
	}
#endif
}

void FHighResScreenshotConfig::GetImageFormat(EImageFormat& OutFormat, int32& OutCompressionQuality) const
{
	static const TConsoleVariableData<int32>* CVarDumpFramesAsHDR = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.BufferVisualizationDumpFramesAsHDR"));

	const bool bCaptureHDREnabledInUI = bCaptureHDR && bDumpBufferVisualizationTargets;

	const bool bLocalCaptureHDR = bCaptureHDREnabledInUI || CVarDumpFramesAsHDR->GetValueOnAnyThread();

	OutFormat = bLocalCaptureHDR ? EImageFormat::EXR : EImageFormat::PNG;

	OutCompressionQuality = (int32)EImageCompressionQuality::Default;
	if (bLocalCaptureHDR && CVarSaveEXRCompressionQuality.GetValueOnAnyThread() == 0)
	{
		OutCompressionQuality = (int32)EImageCompressionQuality::Uncompressed;
	}
}

void FHighResScreenshotConfig::PopulateImageTaskParams(FImageWriteTask& InOutTask)
{
	GetImageFormat(InOutTask.Format, InOutTask.CompressionQuality);
}

void FHighResScreenshotConfig::PopulateCaptureOptions(UE::PostProcessMaterialCapture::FFileCaptureOptions& InOutOptions) const
{
	GetImageFormat(InOutOptions.Format, InOutOptions.CompressionQuality);
}

/** The high resolution screenshot's capture region, as the crop of the view. Empty if the region is outside the view. */
static TOptional<FBox2f> GetCaptureRegionCrop(const FSceneView& View)
{
	const FIntRect CaptureRegion = GetHighResScreenshotConfig().CaptureRegion;
	const FIntRect ViewRect = View.UnscaledViewRect;
	if (!GIsHighResScreenshot || CaptureRegion.Area() == 0 || ViewRect.Area() == 0)
	{
		return {};
	}

	// The region is in render target pixels, but buffers only cover the view: dumps can't include parts of the region outside it,
	// such as letterbox bars, so they can be smaller than the screenshot.
	FIntRect ViewCaptureRegion = CaptureRegion;
	ViewCaptureRegion.Clip(ViewRect);
	if (ViewCaptureRegion != CaptureRegion)
	{
		UE_LOGF(LogHighResScreenshot, Warning, "The screenshot capture region extends outside the view, buffer dumps only cover the part inside it.");
	}

	const FVector2f ViewSize(ViewRect.Size());
	const FVector2f Min = FVector2f(ViewCaptureRegion.Min - ViewRect.Min) / ViewSize;
	const FVector2f Max = FVector2f(ViewCaptureRegion.Max - ViewRect.Min) / ViewSize;
	return FBox2f(Min, Max);
}

namespace UE::HighResScreenshot::Private
{

/** Whether the families rendered this frame dump their buffer visualization materials. */
static bool IsBufferVisualizationDumpRequested()
{
	static const TConsoleVariableData<int32>* CVarDumpFrames = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.BufferVisualizationDumpFrames"));

	const bool bDumpHighResolutionScreenshot = GIsHighResScreenshot && GetHighResScreenshotConfig().bDumpBufferVisualizationTargets;
	const bool bScreenshot = FScreenshotRequest::IsScreenshotRequested() || GIsHighResScreenshot || GIsDumpingMovie;
	return bScreenshot && (CVarDumpFrames->GetValueOnGameThread() != 0 || bDumpHighResolutionScreenshot);
}

/**
 * Dumps the views' BufferVisualizationOverviewMaterials to files, cropped to the high resolution screenshot's capture region.
 * FilenameSuffix is appended to the screenshot's base filename; the view index is appended too when the family has several views.
 */
static void AddBufferVisualizationDumps(FSceneViewFamily& ViewFamily, const FString& FilenameSuffix)
{
	using namespace UE;

	static const TConsoleVariableData<int32>* CVarPostProcessingColorFormat = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.PostProcessingColorFormat"));

	const FString FamilyBaseFilename = FPaths::GetBaseFilename(FScreenshotRequest::GetFilename(), false) + FilenameSuffix;

	PostProcessMaterialCapture::FFileCaptureOptions Options;
	GetHighResScreenshotConfig().PopulateCaptureOptions(Options);

	// EXR dumps were half float, full float with 32-bit post processing.
	const bool bFloat32 = Options.Format == EImageFormat::EXR && CVarPostProcessingColorFormat->GetValueOnGameThread() == 1;

	for (int32 ViewIndex = 0; ViewIndex < ViewFamily.Views.Num(); ++ViewIndex)
	{
		const FSceneView* View = ViewFamily.Views[ViewIndex];
		const FString BaseFilename = ViewFamily.Views.Num() > 1 ? FString::Printf(TEXT("%s_View%d"), *FamilyBaseFilename, ViewIndex) : FamilyBaseFilename;
		const TOptional<FBox2f> Crop = GetCaptureRegionCrop(*View);
		if (Crop.IsSet() && Crop->GetArea() <= 0.0f)
		{
			continue;
		}
		for (UMaterialInterface* Material : View->FinalPostProcessSettings.BufferVisualizationOverviewMaterials)
		{
			// Empty overview slots are null.
			if (!Material)
			{
				continue;
			}

			const TSharedPtr<const Renderer::Requests::FRequest> Request = PostProcessMaterialCapture::CreateRequest(ViewFamily, *View, Material, {bFloat32, Crop});
			if (!ensure(Request))
			{
				continue;
			}
			PostProcessMaterialCapture::AddFileCapture(Request.ToSharedRef(), BaseFilename, Options).Next([MaterialName = Material->GetName(), BaseFilename](bool bWritten)
			{
				if (!bWritten)
				{
					UE_LOGF(LogHighResScreenshot, Warning, "Failed to dump buffer visualization material %ls of screenshot %ls.", *MaterialName, *BaseFilename);
				}
			});
		}
	}
}

/**
 * Dumps the buffer visualization materials of the families rendered while a screenshot is taken or a movie is dumped, so that viewport
 * clients don't each have to. Added on the game thread before the family is captured for rendering, when its views are final.
 */
class FBufferVisualizationDumpExtension final : public FSceneViewExtensionBase
{
public:
	FBufferVisualizationDumpExtension(const FAutoRegister& AutoRegister)
		: FSceneViewExtensionBase(AutoRegister)
	{
	}

	virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
	{
		return IsInGameThread() && IsBufferVisualizationDumpRequested();
	}

	virtual void BeginRenderViewFamily(FSceneViewFamily& ViewFamily) override
	{
		if (!IsInGameThread() || !IsDumpedFamily(ViewFamily))
		{
			return;
		}

		if (FamilyFrameNumber != GFrameCounter)
		{
			FamilyFrameNumber = GFrameCounter;
			NumFamiliesThisFrame = 0;
		}
		const int32 FamilyIndex = NumFamiliesThisFrame++;

		AddBufferVisualizationDumps(ViewFamily, GetFilenameSuffix(ViewFamily, FamilyIndex));
	}

private:
	static bool IsDumpedFamily(const FSceneViewFamily& ViewFamily)
	{
		// Only the presented image is dumped: not hit proxies, thumbnails, or captures that only feed into it.
		if (ViewFamily.Views.IsEmpty() || ViewFamily.bThumbnailRendering || ViewFamily.EngineShowFlags.As<FEditorShowFlags>().HitProxies)
		{
			return false;
		}
		const FSceneView* FirstView = ViewFamily.Views[0];
		return !FirstView->bIsSceneCapture && !FirstView->bIsReflectionCapture && !FirstView->bIsPlanarReflection;
	}

	/** Tells apart the dumps of the families rendered for one screenshot, e.g. split viewports or nDisplay viewports and eyes. */
	static FString GetFilenameSuffix(const FSceneViewFamily& ViewFamily, int32 FamilyIndex)
	{
		FString Suffix;
		if (!ViewFamily.ProfileDescription.IsEmpty())
		{
			// nDisplay renders a family for each viewport and eye, with the viewport ID as profile description.
			Suffix = TEXT("_") + ViewFamily.ProfileDescription;
			const int32 StereoViewIndex = ViewFamily.Views[0]->StereoViewIndex;
			if (StereoViewIndex != INDEX_NONE)
			{
				Suffix += FString::Printf(TEXT("_Eye%d"), StereoViewIndex);
			}
		}
		else if (FamilyIndex > 0)
		{
			Suffix = FString::Printf(TEXT("_Family%d"), FamilyIndex);
		}
		return FPaths::MakeValidFileName(Suffix);
	}

	uint64 FamilyFrameNumber = 0;
	int32 NumFamiliesThisFrame = 0;
};

static FDelayedAutoRegisterHelper GBufferVisualizationDumpRegistration(EDelayedRegisterRunPhase::EndOfEngineInit, []
{
	static TSharedPtr<FBufferVisualizationDumpExtension, ESPMode::ThreadSafe> Extension = FSceneViewExtensions::NewExtension<FBufferVisualizationDumpExtension>();
});

} // namespace UE::HighResScreenshot::Private

void FHighResScreenshotConfig::ChangeViewport(TWeakPtr<FSceneViewport> InViewport)
{
	if (FSceneViewport* Viewport = TargetViewport.Pin().Get())
	{
		// Force an invalidate on the old viewport to make sure we clear away the capture region effect
		Viewport->Invalidate();
	}

	UnscaledCaptureRegion = FIntRect(0, 0, 0, 0);
	CaptureRegion = UnscaledCaptureRegion;
	bMaskEnabled = false;
	bDateTimeBasedNaming = false;
	bDumpBufferVisualizationTargets = false;
	ResolutionMultiplier = FHighResScreenshotConfig::MinResolutionMultipler;
	ResolutionMultiplierScale = 0.0f;
	TargetViewport = InViewport;
}

bool FHighResScreenshotConfig::ParseConsoleCommand(const FString& InCmd, FOutputDevice& Ar)
{
	GScreenshotResolutionX = 0;
	GScreenshotResolutionY = 0;
	ResolutionMultiplier = FHighResScreenshotConfig::MinResolutionMultipler;
	ResolutionMultiplierScale = 0.0f;

	if( GetHighResScreenShotInput(*InCmd, Ar, GScreenshotResolutionX, GScreenshotResolutionY, ResolutionMultiplier, CaptureRegion, bMaskEnabled, bDumpBufferVisualizationTargets, bCaptureHDR, FilenameOverride, bDateTimeBasedNaming) )
	{
		GScreenshotResolutionX *= ResolutionMultiplier;
		GScreenshotResolutionY *= ResolutionMultiplier;

		uint32 MaxTextureDimension = GetMax2DTextureDimension();

		// Check that we can actually create a destination texture of this size
		if ( GScreenshotResolutionX > MaxTextureDimension || GScreenshotResolutionY > MaxTextureDimension )
		{
			Ar.Logf(TEXT("Error: Screenshot size exceeds the maximum allowed texture size (%d x %d)"), GetMax2DTextureDimension(), GetMax2DTextureDimension());
			return false;
		}

		GIsHighResScreenshot = true;
		RunHighResScreenshotAdditionalCommands();
		return true;
	}

	return false;
}

template<class FColorType, typename TChannelType>
bool MergeMaskIntoAlphaInternal(TArray<FColorType>& InBitmap, const FIntRect& ViewRect, bool bMaskEnabled, TChannelType AlphaMultipler)
{
	bool bWritten = false;

	TArray<FColor>* MaskArray = FScreenshotRequest::GetHighresScreenshotMaskColorArray();
	const FIntPoint& MaskExtents = FScreenshotRequest::GetHighresScreenshotMaskExtents();

	bool bMaskMatches = !bMaskEnabled || (InBitmap.Num() == MaskArray->Num()) || (InBitmap.Num() == ViewRect.Area() && ViewRect.Max.X <= MaskExtents.X && ViewRect.Max.Y <= MaskExtents.Y);
	ensureMsgf(bMaskMatches, TEXT("Highres screenshot MaskArray doesn't match screenshot size.  Skipping Masking. MaskSize: %i, ScreenshotSize: %i"), MaskArray->Num(), InBitmap.Num());
	if (bMaskEnabled && bMaskMatches)
	{
		// If this is a high resolution screenshot and we are using the masking feature,
		// Get the results of the mask rendering pass and insert into the alpha channel of the screenshot.
		if (InBitmap.Num() == MaskArray->Num())
		{
			// Exact match, copy verbatim
			for (int32 i = 0; i < InBitmap.Num(); ++i)
			{
				InBitmap[i].A = TChannelType((*MaskArray)[i].R) * AlphaMultipler;
			}
		}
		else
		{
			// Need to pull a rectangle out of the mask array
			int32 RectOffsetX = ViewRect.Min.X;
			int32 RectOffsetY = ViewRect.Min.Y;
			int32 OutputOffset = 0;
			int32 MaskStride = MaskExtents.X;

			for (int32 j = ViewRect.Min.Y; j < ViewRect.Max.Y; j++)
			{
				for (int32 i = ViewRect.Min.X; i < ViewRect.Max.X; i++, OutputOffset++)
				{
					InBitmap[OutputOffset].A = TChannelType((*MaskArray)[j * MaskStride + i].R) * AlphaMultipler;
				}
			}
		}
		bWritten = true;
	}
	else
	{
		// Ensure that all pixels' alpha is set to 255
		for (auto& Color : InBitmap)
		{
			Color.A = TChannelType(255) * AlphaMultipler;
		}
	}

	return bWritten;
}

bool FHighResScreenshotConfig::MergeMaskIntoAlpha(TArray<FColor>& InBitmap, const FIntRect& ViewRect)
{
	return MergeMaskIntoAlphaInternal<FColor, uint8>(InBitmap, ViewRect, bMaskEnabled, 1);
}

bool FHighResScreenshotConfig::MergeMaskIntoAlpha(TArray<FLinearColor>& InBitmap, const FIntRect& ViewRect)
{
	return MergeMaskIntoAlphaInternal<FLinearColor, float>(InBitmap, ViewRect, bMaskEnabled, 1.0f / 255.0f);
}

void FHighResScreenshotConfig::SetHDRCapture(bool bCaptureHDRIN)
{
	bCaptureHDR = bCaptureHDRIN;
}

void FHighResScreenshotConfig::SetForce128BitRendering(bool bForce)
{
	bForce128BitRendering = bForce;
}

bool FHighResScreenshotConfig::SetResolution(uint32 ResolutionX, uint32 ResolutionY, float ResolutionScale)
{
	if ((ResolutionX * ResolutionScale) > GetMax2DTextureDimension() || (ResolutionY * ResolutionScale) > GetMax2DTextureDimension())
	{
		// TODO LOG
		//Ar.Logf(TEXT("Error: Screenshot size exceeds the maximum allowed texture size (%d x %d)"), GetMax2DTextureDimension(), GetMax2DTextureDimension());
		return false;
	}

	UnscaledCaptureRegion = FIntRect(0, 0, 0, 0);
	CaptureRegion = UnscaledCaptureRegion;
	bMaskEnabled = false;

	GScreenshotResolutionX = (ResolutionX * ResolutionScale);
	GScreenshotResolutionY = (ResolutionY * ResolutionScale);
	GIsHighResScreenshot = true;
	RunHighResScreenshotAdditionalCommands();

	return true;
}

void FHighResScreenshotConfig::SetFilename(FString Filename)
{
	FilenameOverride = Filename;
}

void FHighResScreenshotConfig::SetMaskEnabled(bool bShouldMaskBeEnabled)
{
	bMaskEnabled = bShouldMaskBeEnabled;
}
