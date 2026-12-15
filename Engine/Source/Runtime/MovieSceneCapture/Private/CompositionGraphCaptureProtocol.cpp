// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Protocols/CompositionGraphCaptureProtocol.h"
#include "ShowFlags/PostProcessShowFlags.h"
#include "Materials/MaterialInterfaceEngineData.h"
#include "Misc/CommandLine.h"
#include "EngineGlobals.h"
#include "Engine/Scene.h"
#include "Materials/MaterialInterface.h"
#include "SceneView.h"
#include "Slate/SceneViewport.h"
#include "Engine/Engine.h"
#include "SceneViewExtension.h"
#include "Materials/Material.h"
#include "BufferVisualizationData.h"
#include "PostProcessMaterialCapture.h"
#include "MovieSceneCaptureModule.h"
#include "MovieSceneCaptureSettings.h"
#include "Widgets/SWindow.h"
#include "HDRHelper.h"
#include "IImageWrapper.h"
#include "Algo/AllOf.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CompositionGraphCaptureProtocol)


struct FFrameCaptureViewExtension : public FSceneViewExtensionBase
{
	FFrameCaptureViewExtension( const FAutoRegister& AutoRegister, const TArray<FString>& InRenderPasses, bool bInCaptureFramesInHDR, int32 InHDRCompressionQuality, int32 InCaptureGamut, UMaterialInterface* InPostProcessingMaterial, bool bInDisableScreenPercentage)
		: FSceneViewExtensionBase(AutoRegister)
		, RenderPasses(InRenderPasses)
		, bNeedsCapture(false)
		, bCaptureFramesInHDR(bInCaptureFramesInHDR)
		, HDRCompressionQuality(InHDRCompressionQuality)
		, CaptureGamut(InCaptureGamut)
		, PostProcessingMaterial(InPostProcessingMaterial)
		, bDisableScreenPercentage(bInDisableScreenPercentage)
	{
	}

	bool IsEnabled() const
	{
		return bNeedsCapture;
	}

	void Enable(FString&& InFilename)
	{
		OutputFilename = MoveTemp(InFilename);

		bNeedsCapture = true;
	}

	void Disable()
	{
		bNeedsCapture = false;
	}

	/** Whether the render passes of the captured frames are written, or failed. */
	bool HasWrittenCaptures() const
	{
		return Algo::AllOf(PendingCaptures, [](const TFuture<void>& Capture) { return Capture.IsReady(); });
	}

	/** Reads back and writes the captures of the frames rendered so far, for a finalize that doesn't wait for HasWrittenCaptures. */
	void FlushCaptures()
	{
		UE::PostProcessMaterialCapture::FlushCaptures(PendingRequests);
		PendingRequests.Reset();

		// The file writes run on the image write queue's threads.
		for (const TFuture<void>& Capture : PendingCaptures)
		{
			Capture.Wait();
		}
		PendingCaptures.Reset();
	}

	virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override
	{
		using namespace UE;

		if (!bNeedsCapture)
		{
			return;
		}

		PendingCaptures.RemoveAll([](const TFuture<void>& Capture) { return Capture.IsReady(); });
		PendingRequests.RemoveAll([](const TWeakPtr<const Renderer::Requests::FRequest>& Request) { return !Request.IsValid(); });

		// HDRCompressionQuality is 0 for no compression, 1 for the default.
		const EImageCompressionQuality CompressionQuality = bCaptureFramesInHDR && HDRCompressionQuality == 0 ? EImageCompressionQuality::Uncompressed : EImageCompressionQuality::Default;
		const PostProcessMaterialCapture::FFileCaptureOptions Options
		{
			bCaptureFramesInHDR ? EImageFormat::EXR : EImageFormat::PNG,
			int32(CompressionQuality)
		};

		struct FIterator
		{
			FSceneViewFamily& ViewFamily;
			const FSceneView& View;
			const TArray<FString>& RenderPasses;
			const FString BaseFilename;
			const PostProcessMaterialCapture::FFileCaptureOptions Options;
			TArray<TFuture<void>>& PendingCaptures;
			TArray<TWeakPtr<const Renderer::Requests::FRequest>>& PendingRequests;

			void ProcessValue(const FString& InName, UMaterialInterface* Material, const FText& InText)
			{
				if (!RenderPasses.Num() || RenderPasses.Contains(InName) || RenderPasses.Contains(InText.ToString()))
				{
					const TSharedPtr<const Renderer::Requests::FRequest> Request = PostProcessMaterialCapture::CreateRequest(ViewFamily, View, Material, {Options.Format == EImageFormat::EXR});
					if(!ensure(Request))
					{
						return;
					}

					PendingRequests.Add(Request);
					PendingCaptures.Add(
						PostProcessMaterialCapture::AddFileCapture(Request.ToSharedRef(), BaseFilename, Options)
							.Next([MaterialName = Material->GetName(), BaseFilename = BaseFilename](bool bWritten)
						{
							if (!bWritten)
							{
								UE_LOGF(LogMovieSceneCapture, Warning, "Failed to capture render pass %ls of %ls.", *MaterialName, *BaseFilename);
							}
						}));
				}
			}
		} Iterator{InViewFamily, InView, RenderPasses, MoveTemp(OutputFilename), Options, PendingCaptures, PendingRequests};
		GetBufferVisualizationData().IterateOverAvailableMaterials(Iterator);

		if (PostProcessingMaterial)
		{
			FWeightedBlendable Blendable(1.f, PostProcessingMaterial);
			PostProcessingMaterial->GetPartial<FMaterialInterfaceEngineData>().OverrideBlendableSettings(InView, 1.f);
		}

		bNeedsCapture = false;
	}

	virtual void SetupViewFamily(FSceneViewFamily& InViewFamily) override
	{
		if (bDisableScreenPercentage)
		{
			// Ensure we're rendering at full size.
			InViewFamily.EngineShowFlags.AsMutable<FPostProcessShowFlags>().ScreenPercentage = false;
		}
	}

	virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override {}
	virtual void PreRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& InViewFamily) override {}
	virtual void PreRenderView_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& InView) override {}

	virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext&) const override { return IsEnabled(); }

private:
	const TArray<FString>& RenderPasses;

	bool bNeedsCapture;
	FString OutputFilename;

	/** The captures are read back and written after their frame's render, asynchronously. */
	TArray<TFuture<void>> PendingCaptures;
	TArray<TWeakPtr<const UE::Renderer::Requests::FRequest>> PendingRequests;

	bool bCaptureFramesInHDR;
	int32 HDRCompressionQuality;
	int32 CaptureGamut;

	UMaterialInterface* PostProcessingMaterial;

	bool bDisableScreenPercentage;
};

bool UCompositionGraphCaptureProtocol::SetupImpl()
{
	SceneViewport = InitSettings->SceneViewport;

	FString OverrideRenderPasses;
	if (FParse::Value(FCommandLine::Get(), TEXT("-CustomRenderPasses="), OverrideRenderPasses, /*bShouldStopOnSeparator*/ false))
	{
		OverrideRenderPasses.ParseIntoArray(IncludeRenderPasses.Value, TEXT(","), true);
	}

	int32 OverrideCaptureGamut = (int32)CaptureGamut;
	FParse::Value(FCommandLine::Get(), TEXT("-CaptureGamut="), OverrideCaptureGamut);
	FParse::Value(FCommandLine::Get(), TEXT( "-HDRCompressionQuality=" ), HDRCompressionQuality);
	FParse::Bool(FCommandLine::Get(), TEXT("-CaptureFramesInHDR="), bCaptureFramesInHDR);
	FParse::Bool(FCommandLine::Get(), TEXT("-DisableScreenPercentage="), bDisableScreenPercentage);

	FString OverridePostProcessingMaterial;
	if (FParse::Value(FCommandLine::Get(), TEXT("-PostProcessingMaterial="), OverridePostProcessingMaterial, /*bShouldStopOnSeparator*/ false))
	{
		PostProcessingMaterial.SetPath(OverridePostProcessingMaterial);
	}
	PostProcessingMaterialPtr = Cast<UMaterialInterface>(PostProcessingMaterial.TryLoad());
	ViewExtension = FSceneViewExtensions::NewExtension<FFrameCaptureViewExtension>(IncludeRenderPasses.Value, bCaptureFramesInHDR, HDRCompressionQuality, OverrideCaptureGamut, PostProcessingMaterialPtr, bDisableScreenPercentage);

	EDisplayOutputFormat DisplayOutputFormat = HDRGetDefaultDisplayOutputFormat();
	EDisplayColorGamut DisplayColorGamut = HDRGetDefaultDisplayColorGamut();
	bool bHDREnabled = IsHDREnabled() && GRHISupportsHDROutput;

	if (CaptureGamut == HCGM_Linear)
	{
		DisplayColorGamut = EDisplayColorGamut::DCIP3_D65;
		DisplayOutputFormat = EDisplayOutputFormat::HDR_LinearEXR;
	}
	else
	{
		DisplayColorGamut = (EDisplayColorGamut)CaptureGamut.GetValue();
	}

	TSharedPtr<SWindow> CustomWindow = InitSettings->SceneViewport->FindWindow();
	HDRAddCustomMetaData(CustomWindow->GetNativeWindow()->GetOSWindowHandle(), DisplayOutputFormat, DisplayColorGamut, bHDREnabled);

	return true;
}

void UCompositionGraphCaptureProtocol::OnReleaseConfigImpl(FMovieSceneCaptureSettings& InSettings)
{
	// Remove {material} if it exists
	InSettings.OutputFormat = InSettings.OutputFormat.Replace(TEXT("{material}"), TEXT(""));

	// Remove .{frame} if it exists
	InSettings.OutputFormat = InSettings.OutputFormat.Replace(TEXT(".{frame}"), TEXT(""));
}

void UCompositionGraphCaptureProtocol::OnLoadConfigImpl(FMovieSceneCaptureSettings& InSettings)
{
	// Add .{frame} if it doesn't already exist
	FString OutputFormat = InSettings.OutputFormat;

	// Ensure the format string tries to always export a uniquely named frame so the file doesn't overwrite itself if the user doesn't add it.
	bool bHasFrameFormat = OutputFormat.Contains(TEXT("{frame}")) || OutputFormat.Contains(TEXT("{shot_frame}"));
	if (!bHasFrameFormat)
	{
		OutputFormat.Append(TEXT(".{frame}"));

		InSettings.OutputFormat = OutputFormat;
		UE_LOGF(LogMovieSceneCapture, Display, "Automatically appended .{frame} to the format string as specified format string did not provide a way to differentiate between frames via {frame} or {shot_frame}!");
	}

	// Add {material} if it doesn't already exist
	if (!OutputFormat.Contains(TEXT("{material}")))
	{
		int32 FramePosition = OutputFormat.Find(TEXT(".{frame}"));
		if (FramePosition != INDEX_NONE)
		{
			OutputFormat.InsertAt(FramePosition, TEXT("{material}"));
		}
		else
		{
			OutputFormat.Append(TEXT("{material}"));
		}

		InSettings.OutputFormat = OutputFormat;
	}
}

void UCompositionGraphCaptureProtocol::FinalizeImpl()
{
	TSharedPtr<SWindow> CustomWindow = InitSettings->SceneViewport->FindWindow();
	HDRRemoveCustomMetaData(CustomWindow->GetNativeWindow()->GetOSWindowHandle());

	ViewExtension->FlushCaptures();
	ViewExtension->Disable();
}

void UCompositionGraphCaptureProtocol::CaptureFrameImpl(const FFrameMetrics& FrameMetrics)
{
	ViewExtension->Enable(GenerateFilenameImpl(FrameMetrics, TEXT("")));
}

bool UCompositionGraphCaptureProtocol::HasFinishedProcessingImpl() const
{
	return !ViewExtension->IsEnabled() && ViewExtension->HasWrittenCaptures();
}
