// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ISceneViewHost.h"

#include "Engine/Engine.h"
#include "Engine/RendererSettings.h"
#include "Engine/World.h"
#include "HighResScreenshot.h"
#include "IXRTrackingSystem.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "SceneInterface.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "Slate/SceneViewport.h"
#include "StereoRendering.h"

static struct FEngineSceneViewHost final : ISceneViewHost
{
	FEngineSceneViewHost()
	{
		ISceneViewHost::Set(this);
	}

	~FEngineSceneViewHost()
	{
		ISceneViewHost::Set(nullptr);
	}

	virtual IStereoRendering* GetStereoRenderingDevice() override
	{
		return GEngine->StereoRenderingDevice.Get();
	}

	virtual bool GetRelativeEyePose(int32 StereoViewIndex, FQuat& OutOrientation, FVector& OutPosition) override
	{
		return GEngine->XRSystem.IsValid() && GEngine->XRSystem->GetRelativeEyePose(IXRTrackingSystem::HMDDeviceId, StereoViewIndex, OutOrientation, OutPosition);
	}

	virtual FVector GetTranslucentSortAxis() override
	{
		return GetDefault<URendererSettings>()->TranslucentSortAxis;
	}

	virtual FLinearColor GetLightingOnlyBrightness() override
	{
		return GEngine->LightingOnlyBrightness;
	}

	virtual bool IsGameWorld(const FSceneInterface* Scene) override
	{
		const UWorld* World = GetWorld(Scene);
		return World && World->IsGameWorld();
	}

	virtual bool GetWorldTime(const FSceneInterface* Scene, FGameTime& OutTime) override
	{
		const UWorld* World = GetWorld(Scene);
		if (!World)
		{
			return false;
		}

		OutTime = World->GetTime();
		return true;
	}

	virtual void AddPostProcessVolumeSettings(FSceneView& View, const FVector& ViewLocation) override
	{
		// Some views have no world (e.g. material preview).
		if (UWorld* World = GetWorld(View.Family ? View.Family->Scene : nullptr))
		{
			World->AddPostProcessingSettings(ViewLocation, &View);
		}
	}

#if WITH_EDITOR
	virtual void SetupHighResScreenshotMaterials(FSceneView& View) override
	{
		FHighResScreenshotConfig& Config = GetHighResScreenshotConfig();
		FFinalPostProcessSettings& FinalPostProcessSettings = View.FinalPostProcessSettings;

		// Pass highres screenshot materials through post process settings
		FinalPostProcessSettings.HighResScreenshotMaterial = Config.HighResScreenshotMaterial;
		FinalPostProcessSettings.HighResScreenshotMaskMaterial = Config.HighResScreenshotMaskMaterial;
		FinalPostProcessSettings.HighResScreenshotCaptureRegionMaterial = NULL;

		// If the highres screenshot UI is open and we're not taking a highres screenshot this frame
		if (Config.bDisplayCaptureRegion && !GIsHighResScreenshot)
		{
			// Only enable the capture region effect if the capture region is different from the view rectangle...
			if ((Config.UnscaledCaptureRegion != View.UnscaledViewRect) && (Config.UnscaledCaptureRegion.Area() > 0) && (View.State != NULL))
			{
				// ...and if this is the viewport associated with the highres screenshot UI
				auto ConfigViewport = Config.TargetViewport.Pin();
				if (ConfigViewport.IsValid() && View.Family->RenderTarget == ConfigViewport.Get())
				{
					static const FName ParamName = "RegionRect";
					FLinearColor NormalizedCaptureRegion;

					// Normalize capture region into view rectangle
					NormalizedCaptureRegion.R = (float)Config.UnscaledCaptureRegion.Min.X / (float)View.UnscaledViewRect.Width();
					NormalizedCaptureRegion.G = (float)Config.UnscaledCaptureRegion.Min.Y / (float)View.UnscaledViewRect.Height();
					NormalizedCaptureRegion.B = (float)Config.UnscaledCaptureRegion.Max.X / (float)View.UnscaledViewRect.Width();
					NormalizedCaptureRegion.A = (float)Config.UnscaledCaptureRegion.Max.Y / (float)View.UnscaledViewRect.Height();

					// Get a MID for drawing this frame and push the capture region into the shader parameter
					FinalPostProcessSettings.HighResScreenshotCaptureRegionMaterial = View.State->GetReusableMID(Config.HighResScreenshotCaptureRegionMaterial);
					FinalPostProcessSettings.HighResScreenshotCaptureRegionMaterial->SetVectorParameterValue(ParamName, NormalizedCaptureRegion);
				}
			}
		}
	}

	virtual FLinearColor GetSelectionOutlineColor() override
	{
		return GEngine->GetSelectionOutlineColor();
	}

	virtual FLinearColor GetSubduedSelectionOutlineColor() override
	{
		return GEngine->GetSubduedSelectionOutlineColor();
	}

	virtual bool IsWorldPaused(const FSceneInterface* Scene) override
	{
		// If a single frame step or toggling between Play-in-Editor and Simulate-in-Editor happened this frame, then unpause for this frame.
		const UWorld* World = GetWorld(Scene);
		return World && !(World->IsCameraMoveable() || World->bDebugFrameStepExecutedThisFrame || World->bToggledBetweenPIEandSIEThisFrame);
	}
#endif // WITH_EDITOR

private:
	static UWorld* GetWorld(const FSceneInterface* Scene)
	{
		return Scene ? Scene->GetWorld() : nullptr;
	}
} GEngineSceneViewHost;
