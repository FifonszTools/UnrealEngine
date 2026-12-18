// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/EngineTypes.h"
#include "LightComponentId.h"
#include "Math/Color.h"
#include "Math/IntPoint.h"
#include "Math/Rotator.h"
#include "Math/Vector.h"
#include "Misc/ScopedCVar.h"
#include "SceneViewStateReference.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/StrongObjectPtr.h"

class FAutomationTestBase;
class FLightSceneInfo;
class FScene;
class FTextureRenderTargetResource;
class UTextureRenderTarget2D;
class UWorld;
namespace UE::Renderer::Requests { class FRequest; }

namespace UE::Renderer::Tests
{

/** False, after reporting the skip, without a real RHI that can render. */
bool CanRunSceneSystemTests(FAutomationTestBase& Test);

/** The light the scene has added for the component, or null. Render thread, or the game thread after FlushRenderingCommands. */
FLightSceneInfo* FindLightSceneInfo(const FScene& Scene, FLightComponentId LightComponentId);

/** Same threads as FindLightSceneInfo. */
int32 NumSceneLights(const FScene& Scene);

/** The scene renderer leaves a view family target in RTV; FRenderTarget readbacks expect SRVMask. Call after rendering into Resource. */
void RestoreRenderTargetReadAccess(FTextureRenderTargetResource* Resource);

/** Closes World's producer tick without a scene update, so the renderer later consumes several ticks at once. */
void CloseStateStreamTick(UWorld& World);

/** Sets World's time to Time, sends its end-of-frame updates and closes its producer tick, without a scene update. */
void EndStateStreamTick(UWorld& World, double Time);

/** Scene's next update shows the state at Time, blended between the ticks around it, instead of the newest tick. */
void RequestStateStreamInterpolationTime(FScene& Scene, double Time);

/**
 * Transient EditorPreview world with its own renderer scene. It is never ticked: tests end each game frame with UpdateScene,
 * then read the render thread state back.
 */
class FSceneSystemTestWorld
{
public:
	explicit FSceneSystemTestWorld(FAutomationTestBase& InTest);
	/** A world of InWorldType, for scene behaviour that depends on it: a game world (EWorldType::GamePreview) gets a game scene, not an editor scene. */
	FSceneSystemTestWorld(FAutomationTestBase& InTest, EWorldType::Type InWorldType);
	~FSceneSystemTestWorld();

	FSceneSystemTestWorld(const FSceneSystemTestWorld&) = delete;
	FSceneSystemTestWorld& operator=(const FSceneSystemTestWorld&) = delete;

	bool IsValid() const
	{
		return Scene != nullptr;
	}

	UWorld* GetWorld() const
	{
		return World.Get();
	}

	FScene& GetScene() const
	{
		return *Scene;
	}

	/** The end of a game frame and its scene update: deferred render state and transform updates are sent, the renderer applies them. */
	void UpdateScene() const;

	/** The scene update alone: deferred render state, transform and dynamic data updates stay pending. */
	void UpdateSceneWithoutEndOfFrameUpdates() const;

	/** Runs Read on the render thread after the commands queued so far, and waits for it. */
	void ReadRenderThread(TFunction<void(FScene&)> Read) const;

	/** Tears the world and its scene down now, with whatever it still holds; the destructor then does nothing. */
	void Destroy();

	/** Engine plane, scaled to Size, with its top at Z 0. */
	void SpawnFloor(double Size);
	/** Engine cube of Size units at Location. */
	void SpawnCube(const FVector& Location, double Size);
	/** Movable, unshadowed directional light: shadow maps are a capture noise source. */
	void SpawnDirectionalLight(const FRotator& Rotation, float Intensity);
	/** Blocks on asset and shader compilation, so a capture does not render fallback materials. */
	void FinishCompilation() const;

private:
	FAutomationTestBase& Test;
	TStrongObjectPtr<UWorld> World;
	FScene* Scene = nullptr;
};

/** Fixed camera and output of a frame capture. */
struct FFrameCaptureSettings
{
	FIntPoint Size = FIntPoint(256, 144);
	FVector ViewLocation = FVector::ZeroVector;
	FRotator ViewRotation = FRotator::ZeroRotator;
	float HorizontalFOV = 90.0f;
	/** Linear scale applied to scene color before the sRGB encoding: the capture's fixed exposure. */
	float Exposure = 1.0f;
	/** Frames rendered before the first capture, so view state history has converged. */
	int32 NumWarmupFrames = 4;
	/** Keeps the GlobalIllumination show flag, without which IndirectLightingIntensity, and so the specular that reflection captures add, is 0. */
	bool bGlobalIlluminationShowFlag = false;
	/** False: after the first capture's warmup, the render itself consumes the frame's scene changes, as a game frame does, instead of a scene update before it. */
	bool bUpdateSceneBeforeRender = true;
	/** Renders the view as a reflection capture does (FSceneView::bIsReflectionCapture). */
	bool bReflectionCapture = false;
	/** Requests every render of the capture answers, see FSceneViewFamily::RenderRequests. */
	TArray<TSharedRef<const UE::Renderer::Requests::FRequest>> RenderRequests;
};

/** sRGB pixels, alpha 255. */
struct FCapturedFrame
{
	FIntPoint Size = FIntPoint::ZeroValue;
	TArray<FColor> Pixels;
};

/** Absolute per channel differences of two frames, in 8-bit sRGB levels; alpha is unused. */
struct FFrameDifference
{
	FLinearColor Mean = FLinearColor::Transparent;
	FLinearColor Max = FLinearColor::Transparent;

	/** Component-wise maximum. */
	void Accumulate(const FFrameDifference& Other);
	bool IsWithin(const FFrameDifference& Bound) const;
	FString ToString() const;
	FString ToJson() const;
};

/** False, after reporting the error, when the frames are empty or differ in size. */
bool CompareFrames(FAutomationTestBase& Test, const FCapturedFrame& A, const FCapturedFrame& B, FFrameDifference& OutDifference);

/**
 * Renders one scene from a fixed camera into a linear target and reads it back. Temporal and screen space noise sources are off:
 * no post processing (so no temporal AA, auto exposure or bloom), no Lumen, no screen space or distance field effects, fixed game time.
 * Systems with their own temporal noise pin its cvars with PinCVar for the capture's lifetime.
 */
class FSceneFrameCapture
{
public:
	FSceneFrameCapture(const FSceneSystemTestWorld& InWorld, const FFrameCaptureSettings& InSettings);
	~FSceneFrameCapture();

	void PinCVar(const TCHAR* Name, int32 Value);
	void PinCVar(const TCHAR* Name, float Value);

	/** Renders the warmup frames on the first call, then one frame, and reads it back. */
	FCapturedFrame Capture();

private:
	void RenderFrame();

	const FSceneSystemTestWorld& World;
	FFrameCaptureSettings Settings;
	TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;
	FSceneViewStateReference ViewState;
	TArray<TUniquePtr<FScopedCVar<int32>>> IntCVars;
	TArray<TUniquePtr<FScopedCVar<float>>> FloatCVars;
	bool bWarmedUp = false;
};

/**
 * Where a system's captures go and what they are compared against, from the command line:
 * -FrameCaptureDir=<dir> (default <project>/Saved/Automation/FrameCaptures), -FrameCaptureVariant=<label> (default "Default"),
 * -FrameCaptureReference=<dir of an earlier variant> and -FrameCaptureTolerance=<8-bit levels added to the noise bound, default 0>.
 * Frames are written to <dir>/<system>/<variant>/<configuration>_<A|B>.png, the differences to noise.json beside them.
 */
class FFrameCaptureSession
{
public:
	FFrameCaptureSession(FAutomationTestBase& InTest, const FString& InSystem);

	/** Writes the frame as <configuration>_<Take>.png. */
	void Save(const FString& Configuration, const TCHAR* Take, const FCapturedFrame& Frame) const;

	/** Records the difference of two captures of one configuration in one session: the noise floor. */
	void AddNoiseSample(const FString& Configuration, const FFrameDifference& Difference);

	/** Records how far a configuration is from another, and fails unless it is MinMeanDifference levels or more on some channel. */
	void ExpectDifferent(const FString& Configuration, const FString& Other, const FFrameDifference& Difference, float MinMeanDifference);

	/** Records how far a capture is from another of this session, and fails unless it is within the noise bound. Call after every AddNoiseSample. */
	void ExpectWithinNoise(const FString& Configuration, const FString& Other, const FFrameDifference& Difference);

	/**
	 * With -FrameCaptureReference, fails when the frame, captured as Take, is further from the reference take A than the noise bound plus the tolerance.
	 * Call after every AddNoiseSample.
	 */
	void CompareWithReference(const FString& Configuration, const FCapturedFrame& Frame, const TCHAR* Take = TEXT("A"));

	/** Writes noise.json. */
	void Finish() const;

private:
	struct FEntry
	{
		FString Configuration;
		FString Against;
		FFrameDifference Difference;
	};

	FAutomationTestBase& Test;
	FString System;
	FString Variant;
	FString OutputDir;
	FString ReferenceDir;
	float Tolerance = 0.0f;
	FFrameDifference NoiseFloor;
	TArray<FEntry> Entries;
};

} // namespace UE::Renderer::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
