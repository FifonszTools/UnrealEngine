// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LandscapeMaterialExporter.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/PostProcessShowFlags.h"

#if WITH_EDITOR

#include "CanvasTypes.h"
#include "EngineModule.h"
#include "LandscapeComponent.h"
#include "LandscapeProxy.h"
#include "LegacyScreenPercentageDriver.h"
#include "MaterialUtilities.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "PrimitiveSceneProxy.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "RenderRequest.h"
#include "RenderResponseReadback.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "SceneViewStateReference.h"
#include "TextureResource.h"
#include "Engine/Engine.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"

DEFINE_LOG_CATEGORY_STATIC(LogLandscapeMaterialExporter, Log, All);

static TAutoConsoleVariable<int32> CVarMaterialUtilitiesWarmupFrames(
	TEXT("MaterialUtilities.WarmupFrames"),
	10,
	TEXT("Number of frames to render before each capture in order to warmup various rendering systems (VT/Nanite/etc)."));

namespace
{
	/** Gamma of buffers stored linearly. */
	constexpr float LinearGamma = 1.0f;

	/** Gamma of buffers stored in gamma space, e.g. base color. */
	constexpr float DisplayGamma = 2.2f;

	/**
	 * Renders the scene a number of times equal to the value specified in CVarMaterialUtilitiesWarmupFrames.
	 * This is needed to ensure various rendering systems are primed properly before capturing.
	 * The family's requests also run in the warmup renders, e.g. so their materials prime virtual textures. Their responses are dropped,
	 * returning them to the pools so every warmup render answers the requests, and AddReadback is called right before the final render,
	 * so it reads that render's response.
	 */
	void PerformSceneRender(FCanvas& Canvas, FSceneViewFamily& ViewFamily, FSceneView& View, bool bWithWarmup, TFunctionRef<void()> AddReadback)
	{
		if (bWithWarmup)
		{
			for (int32 i = 0; i < CVarMaterialUtilitiesWarmupFrames.GetValueOnGameThread(); i++)
			{
				// Increment frame index when warming up virtual textures.
				// This is necessary to jitter the virtual texture feedback location.
				View.OverrideFrameIndexValue = i;

				GetRendererModule().BeginRenderingViewFamily(&Canvas, &ViewFamily);

				ENQUEUE_RENDER_COMMAND(DropWarmupResponses)([Requests = ViewFamily.RenderRequests](FRHICommandListImmediate&)
				{
					for (const TSharedRef<const UE::Renderer::Requests::FRequest>& Request : Requests)
					{
						while (Request->DequeueResponse())
						{
						}
					}
				});
			}
		}

		// Do final capture with deterministic frame index 0.
		View.OverrideFrameIndexValue = 0;

		AddReadback();
		GetRendererModule().BeginRenderingViewFamily(&Canvas, &ViewFamily);
	}

	FORCEINLINE FLinearColor ToLinearColor(const FFloat16Color& Pixel)
	{
		return Pixel.GetFloats();
	}

	FORCEINLINE FLinearColor ToLinearColor(const FLinearColor& Pixel)
	{
		return Pixel;
	}

	/** Converts float pixels to opaque 8-bit samples. Templated so the per-pixel loop has no format or gamma branches. */
	template<typename TPixel, bool bApplyInverseGamma>
	void ConvertPixelsToSamples(const UE::Renderer::Requests::Readback::FPixels& Pixels, float InverseGamma, TArray<FColor>& OutSamples)
	{
		const int64 RowPitchInBytes = int64(Pixels.RowPitchInPixels) * sizeof(TPixel);
		OutSamples.SetNumUninitialized(Pixels.Size.X * Pixels.Size.Y);
		for (int32 Y = 0; Y < Pixels.Size.Y; ++Y)
		{
			const TPixel* Row = reinterpret_cast<const TPixel*>(Pixels.Data + Y * RowPitchInBytes);
			FColor* SampleRow = OutSamples.GetData() + int64(Y) * Pixels.Size.X;
			for (int32 X = 0; X < Pixels.Size.X; ++X)
			{
				FLinearColor Sample = ToLinearColor(Row[X]);
				Sample.R = FMath::Max(Sample.R, 0.0f);
				Sample.G = FMath::Max(Sample.G, 0.0f);
				Sample.B = FMath::Max(Sample.B, 0.0f);
				if constexpr (bApplyInverseGamma)
				{
					Sample.R = FMath::Pow(Sample.R, InverseGamma);
					Sample.G = FMath::Pow(Sample.G, InverseGamma);
					Sample.B = FMath::Pow(Sample.B, InverseGamma);
				}

				// The response's alpha is the material's (0 unless it outputs opacity as alpha); flattened property samples are opaque.
				Sample.A = 1.0f;
				SampleRow[X] = Sample.ToFColor(false);
			}
		}
	}

	template<typename TPixel>
	void ConvertPixelsToSamples(const UE::Renderer::Requests::Readback::FPixels& Pixels, float InverseGamma, TArray<FColor>& OutSamples)
	{
		if (InverseGamma != LinearGamma)
		{
			ConvertPixelsToSamples<TPixel, true>(Pixels, InverseGamma, OutSamples);
		}
		else
		{
			ConvertPixelsToSamples<TPixel, false>(Pixels, InverseGamma, OutSamples);
		}
	}

	/**
	 * Returns false, with transparent OutSamples, when the buffer couldn't be captured.
	 * Buffers before tonemapping are encoded with Gamma (1 keeps them linear).
	 */
	bool RenderSceneToTexture(
		FSceneInterface* Scene,
		const FName& BufferMaterialEntryName,
		const FVector& ViewOrigin,
		const FMatrix& ViewRotationMatrix,
		const FMatrix& ProjectionMatrix,
		const TSet<FPrimitiveComponentId>& ShowOnlyPrimitives,
		const TSet<FPrimitiveComponentId>& HiddenPrimitives,
		FIntPoint TargetSize,
		float Gamma,
		bool bPerformWarmpup,
		TArray<FColor>& OutSamples)
	{
		using namespace UE;

		auto RenderTargetTexture = NewObject<UTextureRenderTarget2D>();
		check(RenderTargetTexture);
		RenderTargetTexture->AddToRoot();
		RenderTargetTexture->ClearColor = FLinearColor::Transparent;
		RenderTargetTexture->InitCustomFormat(TargetSize.X, TargetSize.Y, PF_FloatRGBA, false);
		FTextureRenderTargetResource* RenderTargetResource = RenderTargetTexture->GameThread_GetRenderTargetResource();

		FSceneViewFamilyContext ViewFamily(
			FSceneViewFamily::ConstructionValues(RenderTargetResource, Scene, FEngineShowFlags(ESFIM_Game))
				.SetTime(FGameTime::GetTimeSinceAppStart())
			);

		// The buffer visualization materials render in the post-process chain.
		ViewFamily.EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetPostProcessing(true);
		ViewFamily.EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTonemapper(false);
		ViewFamily.EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetScreenPercentage(false);
		ViewFamily.EngineShowFlags.AsMutable<FLightingShowFlags>().SetMegaLights(false);

		FSceneViewStateReference ViewState;

		FSceneViewInitOptions ViewInitOptions;
		ViewInitOptions.SetViewRectangle(FIntRect(0, 0, TargetSize.X, TargetSize.Y));
		ViewInitOptions.ViewFamily = &ViewFamily;
		ViewInitOptions.ViewOrigin = ViewOrigin;
		ViewInitOptions.ViewRotationMatrix = ViewRotationMatrix;
		ViewInitOptions.ProjectionMatrix = ProjectionMatrix;
		ViewInitOptions.SceneViewStateInterface = ViewState.GetForWorld(Scene->GetWorld());

		// If no "show only" primitives are provided, we must pass an unset TOptional - otherwise an empty set will mean no primitive should be visible.
		ViewInitOptions.ShowOnlyPrimitives = !ShowOnlyPrimitives.IsEmpty() ? TOptional<TSet<FPrimitiveComponentId>>(ShowOnlyPrimitives) : TOptional<TSet<FPrimitiveComponentId>>();
		ViewInitOptions.HiddenPrimitives = HiddenPrimitives;

		FSceneView* NewView = new FSceneView(ViewInitOptions);
		ViewFamily.Views.Add(NewView);

		using namespace UE::Renderer::Requests;
		TSharedRef<FRequest> Request = MakeShared<FRequest>();
		Request->Endpoint = Renderer::BufferMaterials::Endpoints::GetEndpointName(BufferMaterialEntryName);
		Request->AcceptedAccess = ERenderEndpointAccess::Internal;
		Request->CreateDefaultResponsePool(1);
		ViewFamily.RenderRequests.Add(Request);

		// The sink runs on the rendering thread, and Readback::Flush below waits until it got its outcome.
		struct FCapture
		{
			TArray<FColor> Samples;
			FString Reason;
		};
		const TSharedRef<FCapture, ESPMode::ThreadSafe> Capture = MakeShared<FCapture, ESPMode::ThreadSafe>();

		const auto AddReadback = [&Request, Capture, TargetSize, Gamma]()
		{
			Readback::Add(Request, Renderer::BufferMaterials::Endpoints::Output,
				[Capture, TargetSize, Gamma](const Readback::FResult& Result)
			{
				if (!Result.HasPixels())
				{
					Capture->Reason = Result.Reason.ToString();
					return;
				}

				const Readback::FPixels& Pixels = Result.Pixels;
				if (Pixels.Size != TargetSize || (Pixels.Format != PF_FloatRGBA && Pixels.Format != PF_A32B32G32R32F))
				{
					Capture->Reason = FString::Printf(TEXT("Unexpected %dx%d %s output."), Pixels.Size.X, Pixels.Size.Y, GPixelFormats[Pixels.Format].Name);
					return;
				}

				const FPostProcessMaterialResponseData* Data = Result.Data.GetPtr<FPostProcessMaterialResponseData>();
				const float InverseGamma = (Data && Data->bBeforeTonemapping) ? 1.0f / Gamma : LinearGamma;

				if (Pixels.Format == PF_FloatRGBA)
				{
					ConvertPixelsToSamples<FFloat16Color>(Pixels, InverseGamma, Capture->Samples);
				}
				else
				{
					ConvertPixelsToSamples<FLinearColor>(Pixels, InverseGamma, Capture->Samples);
				}
			});
		};

		ViewFamily.SetScreenPercentageInterface(new FLegacyScreenPercentageDriver(
			ViewFamily, /* GlobalResolutionFraction = */ 1.0f));

		FCanvas Canvas(RenderTargetResource, NULL, FGameTime::GetTimeSinceAppStart(), Scene->GetShaderPlatform());
		Canvas.Clear(FLinearColor::Transparent);

		ViewFamily.ViewExtensions = GEngine->ViewExtensions->GatherActiveExtensions(FSceneViewExtensionContext(Scene));
		for (const FSceneViewExtensionRef& Extension : ViewFamily.ViewExtensions)
		{
			Extension->SetupViewFamily(ViewFamily);
			Extension->SetupView(ViewFamily, *NewView);
		}

		PerformSceneRender(Canvas, ViewFamily, *NewView, bPerformWarmpup, AddReadback);
		Readback::Flush({Request});

		RenderTargetTexture->RemoveFromRoot();
		RenderTargetTexture = nullptr;

		if (Capture->Samples.Num() != TargetSize.X * TargetSize.Y)
		{
			const FString Reason = Capture->Reason.IsEmpty() ? FString(TEXT("No render answered the request.")) : Capture->Reason;
			UE_LOGF(LogLandscapeMaterialExporter, Error, "RenderSceneToTexture - Failed to render buffer %ls: %ls", *BufferMaterialEntryName.ToString(), *Reason);
			OutSamples.Init(FColor::Transparent, TargetSize.X * TargetSize.Y);
			return false;
		}

		OutSamples = MoveTemp(Capture->Samples);
		return true;
	}

	/** Returns false when a property couldn't be captured. */
	bool RenderSceneToTextures(
		FSceneInterface* Scene,
		const FVector& ViewOrigin,
		const FMatrix& ViewRotationMatrix,
		const FMatrix& ProjectionMatrix,
		const TSet<FPrimitiveComponentId>& ShowOnlyPrimitives,
		const TSet<FPrimitiveComponentId>& HiddenPrimitives,
		FFlattenMaterial& OutFlattenMaterial)
	{
		TMap<EFlattenMaterialProperties, TPair<FName, float>> SupportedProperties; // Property -> BufferMaterialEntryName|Gamma
		SupportedProperties.Add(EFlattenMaterialProperties::Diffuse) = TPair<FName, float>(FName("BaseColor"), DisplayGamma);	// BaseColor to gamma space
		SupportedProperties.Add(EFlattenMaterialProperties::Normal) = TPair<FName, float>(FName("WorldNormal"), LinearGamma);	// Dump normal texture in linear space
		SupportedProperties.Add(EFlattenMaterialProperties::Metallic) = TPair<FName, float>(FName("Metallic"), LinearGamma);	// Dump metallic texture in linear space
		SupportedProperties.Add(EFlattenMaterialProperties::Roughness) = TPair<FName, float>(FName("Roughness"), DisplayGamma);	// Roughness material powers color by 2.2, transform it back to linear
		SupportedProperties.Add(EFlattenMaterialProperties::Specular) = TPair<FName, float>(FName("Specular"), LinearGamma);	// Dump specular texture in linear space

		// A failed property still gets (transparent) samples of its size and the others are still captured, so callers that bake the
		// result regardless get complete data.
		bool bSuccess = true;
		bool bPerformWarmpup = true;
		for (int32 PropertyIndex = 0; PropertyIndex < (int32)EFlattenMaterialProperties::NumFlattenMaterialProperties; ++PropertyIndex)
		{
			const EFlattenMaterialProperties Property = (EFlattenMaterialProperties)PropertyIndex;
			if (OutFlattenMaterial.ShouldGenerateDataForProperty(Property))
			{
				const TPair<FName, float>* PropertyInfo = SupportedProperties.Find(Property);
				if (PropertyInfo)
				{
					TArray<FColor>& Samples = OutFlattenMaterial.GetPropertySamples(Property);
					const FIntPoint& Size = OutFlattenMaterial.GetPropertySize(Property);

					bSuccess &= RenderSceneToTexture(Scene, PropertyInfo->Key, ViewOrigin, ViewRotationMatrix, ProjectionMatrix, ShowOnlyPrimitives, HiddenPrimitives, Size, PropertyInfo->Value, bPerformWarmpup, Samples);
					bPerformWarmpup = false; // Perform warmup only on first render
				}
				else
				{
					UE_LOGF(LogLandscapeMaterialExporter, Error, "RenderSceneToTextures - Ignoring unsupported property");
				}
			}
		}

		return bSuccess;
	}

	bool ExportLandscapeMaterial_Internal(const ALandscapeProxy* InLandscape, const TSet<FPrimitiveComponentId>& ShowOnlyPrimitives, const TSet<FPrimitiveComponentId>& HiddenPrimitives, FFlattenMaterial& OutFlattenMaterial)
	{
		check(InLandscape);

		FIntRect LandscapeRect = InLandscape->GetBoundingRect();
		FVector MidPoint = FVector(LandscapeRect.Min, 0.f) + FVector(LandscapeRect.Size(), 0.f)*0.5f;

		FVector LandscapeCenter = InLandscape->GetTransform().TransformPosition(MidPoint);
		FVector LandscapeExtent = FVector(LandscapeRect.Size(), 0.f)*InLandscape->GetActorScale()*0.5f;

		FVector ViewOrigin = LandscapeCenter;
		FMatrix ViewRotationMatrix = FInverseRotationMatrix(InLandscape->GetActorRotation());
		ViewRotationMatrix*= FMatrix(FPlane(1,	0,	0,	0),
								FPlane(0,	-1,	0,	0),
								FPlane(0,	0,	-1,	0),
								FPlane(0,	0,	0,	1));

		const FMatrix::FReal ZOffset = UE_OLD_WORLD_MAX;
		FMatrix ProjectionMatrix =  FReversedZOrthoMatrix(
			LandscapeExtent.X,
			LandscapeExtent.Y,
			0.5f / ZOffset,
			ZOffset);

		FSceneInterface* Scene = InLandscape->GetWorld()->Scene;

		const bool bSuccess = RenderSceneToTextures(Scene, ViewOrigin, ViewRotationMatrix, ProjectionMatrix, ShowOnlyPrimitives, HiddenPrimitives, OutFlattenMaterial);

		OutFlattenMaterial.MaterialId = InLandscape->GetLandscapeGuid();
		return bSuccess;
	}
}

bool FLandscapeMaterialExporter::ExportLandscapeMaterial(const ALandscapeProxy* InLandscape, FFlattenMaterial& OutFlattenMaterial)
{
	bool bExportSuccess = false;

	if (InLandscape)
	{
		TSet<FPrimitiveComponentId> ShowOnlyPrimitives;

		// Include all landscape components scene proxies
		for (ULandscapeComponent* LandscapeComponent : InLandscape->LandscapeComponents)
		{
			if (LandscapeComponent && LandscapeComponent->SceneProxy)
			{
				ShowOnlyPrimitives.Add(LandscapeComponent->SceneProxy->GetPrimitiveComponentId());
			}
		}

		// Include Nanite landscape scene proxy - these are the ones that are actually visible when rendering LS with Nanite support
		if (InLandscape->HasNaniteComponents())
		{
			ShowOnlyPrimitives.Append(InLandscape->GetNanitePrimitiveComponentIds());
		}

		bExportSuccess = ExportLandscapeMaterial_Internal(InLandscape, ShowOnlyPrimitives, {}, OutFlattenMaterial);
	}

	if (!bExportSuccess)
	{
		UE_LOGF(LogLandscapeMaterialExporter, Warning, "ExportLandscapeMaterial: Failed to export material for the provided ALandcapeProxy (%ls)", InLandscape ? *InLandscape->GetName() : TEXT("<null>"));
	}

	return bExportSuccess;
}

bool FLandscapeMaterialExporter::ExportLandscapeMaterial(const ALandscapeProxy* InLandscape, const TSet<FPrimitiveComponentId>& HiddenPrimitives, FFlattenMaterial& OutFlattenMaterial)
{
	return ExportLandscapeMaterial_Internal(InLandscape, {}, HiddenPrimitives, OutFlattenMaterial);
}

bool FLandscapeMaterialExporter::ExportBaseColor(ULandscapeComponent* LandscapeComponent, int32 TextureSize, TArray<FColor>& OutSamples)
{
	ALandscapeProxy* LandscapeProxy = LandscapeComponent->GetLandscapeProxy();

	FIntPoint ComponentOrigin = LandscapeComponent->GetSectionBase() - LandscapeProxy->GetSectionBase();
	FIntPoint ComponentSize(LandscapeComponent->ComponentSizeQuads, LandscapeComponent->ComponentSizeQuads);
	FVector MidPoint = FVector(ComponentOrigin, 0.f) + FVector(ComponentSize, 0.f)*0.5f;

	FVector LandscapeCenter = LandscapeProxy->GetTransform().TransformPosition(MidPoint);
	FVector LandscapeExtent = FVector(ComponentSize, 0.f)*LandscapeProxy->GetActorScale()*0.5f;

	FVector ViewOrigin = LandscapeCenter;
	FMatrix ViewRotationMatrix = FInverseRotationMatrix(LandscapeProxy->GetActorRotation());
	ViewRotationMatrix *= FMatrix(FPlane(1, 0, 0, 0),
		FPlane(0, -1, 0, 0),
		FPlane(0, 0, -1, 0),
		FPlane(0, 0, 0, 1));

	const FMatrix::FReal ZOffset = UE_OLD_WORLD_MAX;
	FMatrix ProjectionMatrix = FReversedZOrthoMatrix(
		LandscapeExtent.X,
		LandscapeExtent.Y,
		0.5f / ZOffset,
		ZOffset);

	if (!LandscapeComponent->SceneProxy)
	{
		return false;
	}

	FSceneInterface* Scene = LandscapeProxy->GetWorld()->Scene;

	// Hide all but the component
	TSet<FPrimitiveComponentId> ShowOnlyPrimitives = { LandscapeComponent->SceneProxy->GetPrimitiveComponentId() };
	TSet<FPrimitiveComponentId> HiddenPrimitives;

	FIntPoint TargetSize(TextureSize, TextureSize);

	// Render diffuse texture using the BufferMaterials.BaseColor endpoint
	static const FName BaseColorName("BaseColor");
	return RenderSceneToTexture(Scene, BaseColorName, ViewOrigin, ViewRotationMatrix, ProjectionMatrix, ShowOnlyPrimitives, HiddenPrimitives, TargetSize, DisplayGamma, true, OutSamples);
}

#endif // WITH_EDITOR
