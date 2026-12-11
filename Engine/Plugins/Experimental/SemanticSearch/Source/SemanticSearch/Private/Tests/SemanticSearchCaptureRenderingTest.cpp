// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "AssetProcessors/StaticMeshAssetProcessor.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "CaptureVisuals/CaptureResult.h"
#include "CaptureVisuals/CaptureSettings.h"
#include "CaptureVisuals/CaptureVisuals.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataRequestTypes.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "ISemanticSearchModule.h"
#include "Interfaces/IAssetProcessor.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Logging/LogVerbosity.h"
#include "Math/Rotator.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "Modules/ModuleManager.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"

// These tests render for real, so they carry NonNullRHI: the automation framework drops them under -nullrhi, in
// commandlets and on dedicated servers. They live outside System.SemanticSearch because a cold shader or DDC cache can
// take them past a second. Run them with "Automation RunTests SemanticSearchRendering" and -RenderOffscreen.

namespace UE::SemanticSearch::Private::Tests
{
/** What an FCaptureVisuals entry point delivered to its OnComplete callback. */
struct FCaptureRenderingTestOutcome
{
	int32 CallCount = 0;
	TArray<FCaptureResult> Results;
	FString Error;
};

static FCaptureVisualsCallback CaptureRenderingTestRecordOutcome(const TSharedRef<FCaptureRenderingTestOutcome>& Outcome)
{
	return [Outcome](TArray<FCaptureResult>&& Results, const FString& Error)
	{
		++Outcome->CallCount;
		Outcome->Results = MoveTemp(Results);
		Outcome->Error = Error;
	};
}

/**
 * Checks that Media is a PNG that decodes, has at least one pixel that is not black, and is ExpectedWidth x
 * ExpectedHeight. A zero expected size only requires a size between 1 and MaxSize.
 */
static void CaptureRenderingTestExpectImage(FAutomationTestBase& Test, const FString& What, const FAssetMedia& Media, int32 ExpectedWidth, int32 ExpectedHeight, int32 MaxSize = 0)
{
	Test.TestEqual(FString::Printf(TEXT("%s is a PNG"), *What), Media.MimeType, FString(TEXT("image/png")));
	IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(FName(TEXT("ImageWrapper")));
	const TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
	TArray64<uint8> Pixels;
	if (!Test.TestTrue(FString::Printf(TEXT("%s decodes as a PNG"), *What),
		Wrapper.IsValid() && Wrapper->SetCompressed(Media.Data.GetData(), Media.Data.Num()) && Wrapper->GetRaw(ERGBFormat::BGRA, 8, Pixels)))
	{
		return;
	}

	const int32 Width = int32(Wrapper->GetWidth());
	const int32 Height = int32(Wrapper->GetHeight());
	if (ExpectedWidth > 0)
	{
		Test.TestEqual(FString::Printf(TEXT("%s has the requested width"), *What), Width, ExpectedWidth);
		Test.TestEqual(FString::Printf(TEXT("%s has the requested height"), *What), Height, ExpectedHeight);
	}
	else
	{
		Test.TestTrue(FString::Printf(TEXT("%s is between 1 and %d pixels on each side (%d x %d)"), *What, MaxSize, Width, Height),
			Width >= 1 && Height >= 1 && Width <= MaxSize && Height <= MaxSize);
	}

	bool bHasNonBlackPixel = false;
	for (int64 Index = 0; Index + 2 < Pixels.Num(); Index += 4)
	{
		if (Pixels[Index] != 0 || Pixels[Index + 1] != 0 || Pixels[Index + 2] != 0)
		{
			bHasNonBlackPixel = true;
			break;
		}
	}
	Test.TestTrue(FString::Printf(TEXT("%s has a pixel that is not black"), *What), bHasNonBlackPixel);
}

/**
 * Enqueues a latent command that waits until IsDone returns true or TimeoutSeconds pass, recording an error on timeout,
 * then calls Finish with whether IsDone returned true. The lambdas must hold whatever has to outlive RunTest.
 */
static void CaptureRenderingTestWaitThen(FAutomationTestBase& Test, const FString& What, double TimeoutSeconds, TFunction<bool()> IsDone, TFunction<void(bool bCompleted)> Finish)
{
	FAutomationTestBase* TestPtr = &Test;
	const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([TestPtr, What, TimeoutSeconds, Deadline, IsDone = MoveTemp(IsDone), Finish = MoveTemp(Finish)]()
	{
		const bool bCompleted = IsDone();
		if (!bCompleted && FPlatformTime::Seconds() < Deadline)
		{
			return false;
		}
		if (!bCompleted)
		{
			TestPtr->AddError(FString::Printf(TEXT("%s did not complete within %.0f seconds."), *What, TimeoutSeconds));
		}
		Finish(bCompleted);
		return true;
	}));
}

/**
 * Tolerates the error the shader compiler's distributed (UBA/Horde) backend logs when it can't reach its remote agents,
 * as in an unattended session that can't log in. Whichever test renders first compiles the shaders and would catch it.
 */
static void CaptureRenderingTestIgnoreShaderCompilerBackendErrors(FAutomationTestBase& Test)
{
	Test.AddExpectedMessagePlain(TEXT("Failed to create HttpClient for UbaAgent"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, -1);
}

/** The loaded BasicShapes Cube, or null after recording why: an error if it is missing, an info skip if it is hidden. */
static UObject* CaptureRenderingTestLoadCube(FAutomationTestBase& Test)
{
	const FAssetData CubeData = GetBasicShapeAsset(TEXT("Cube"));
	if (!Test.TestTrue(TEXT("The Cube fixture asset is registered"), CubeData.IsValid()) || SkipIfAssetsHidden(Test, {CubeData}))
	{
		return nullptr;
	}
	UObject* Cube = CubeData.GetAsset();
	Test.TestNotNull(TEXT("The Cube fixture asset loads"), Cube);
	return Cube;
}

/** What the Orbit test keeps alive across frames. */
struct FCaptureRenderingTestOrbitRun
{
	// Debug captures would write image folders under Saved.
	FScopedConsoleVariable Debug{TEXT("SemanticSearch.CaptureVisuals.Debug"), TEXT("0")};
	TSharedRef<FCaptureRenderingTestOutcome> Outcome = MakeShared<FCaptureRenderingTestOutcome>();
	TStrongObjectPtr<UObject> Asset;
	int32 CustomDepthValue = 0;
	EConsoleVariableFlags CustomDepthFlags = ECVF_Default;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureRenderingOrbitTest,
	"SemanticSearchRendering.CaptureVisuals.OrbitDeliversRequestedImages",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FSemanticSearchCaptureRenderingOrbitTest::RunTest(const FString& Parameters)
{
	CaptureRenderingTestIgnoreShaderCompilerBackendErrors(*this);
	UObject* Cube = CaptureRenderingTestLoadCube(*this);
	IConsoleVariable* CustomDepth = IConsoleManager::Get().FindConsoleVariable(TEXT("r.CustomDepth"));
	if (!Cube || !TestNotNull(TEXT("r.CustomDepth exists"), CustomDepth))
	{
		return true;
	}

	const TSharedRef<FCaptureRenderingTestOrbitRun> Run = MakeShared<FCaptureRenderingTestOrbitRun>();
	Run->Asset.Reset(Cube);
	Run->CustomDepthValue = CustomDepth->GetInt();
	Run->CustomDepthFlags = CustomDepth->GetFlags();

	constexpr int32 NumShots = 2;
	constexpr int32 Resolution = 128;
	FOrbitSettings Settings;
	Settings.NumShots = NumShots;
	Settings.Resolution = Resolution;
	FCaptureVisuals::Orbit({Cube}, Settings, true, CaptureRenderingTestRecordOutcome(Run->Outcome));

	CaptureRenderingTestWaitThen(*this, TEXT("Orbit of the Cube"), 60.0,
		[Run]()
		{
			return Run->Outcome->CallCount > 0;
		},
		[this, Run, CustomDepth, NumShots, Resolution](bool bCompleted)
		{
			if (!bCompleted)
			{
				return;
			}
			const FCaptureRenderingTestOutcome& Outcome = *Run->Outcome;
			TestEqual(TEXT("Orbit calls OnComplete once"), Outcome.CallCount, 1);
			TestEqual(TEXT("Orbit reports no error"), Outcome.Error, FString());
			if (TestEqual(TEXT("Orbit delivers the requested number of images"), Outcome.Results.Num(), NumShots))
			{
				for (int32 Index = 0; Index < Outcome.Results.Num(); ++Index)
				{
					CaptureRenderingTestExpectImage(*this, FString::Printf(TEXT("Orbit image %d"), Index), Outcome.Results[Index].Media, Resolution, Resolution);
				}
			}
			TestEqual(TEXT("Orbit restores the value of r.CustomDepth"), CustomDepth->GetInt(), Run->CustomDepthValue);
			TestEqual(TEXT("Orbit restores how r.CustomDepth was set"), uint32(CustomDepth->GetFlags()), uint32(Run->CustomDepthFlags));
		});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureRenderingPOVTest,
	"SemanticSearchRendering.CaptureVisuals.POVRendersEachTransform",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FSemanticSearchCaptureRenderingPOVTest::RunTest(const FString& Parameters)
{
	CaptureRenderingTestIgnoreShaderCompilerBackendErrors(*this);
	// Level cameras looking at the horizon, so the editor map's sky is in view even if nothing is placed there.
	const TArray<FTransform> Cameras = {
		FTransform(FRotator(0.0, 0.0, 0.0), FVector(0.0, 0.0, 200.0)),
		FTransform(FRotator(10.0, 180.0, 0.0), FVector(0.0, 0.0, 200.0))};
	int32 CallCount = 0;
	TArray<FCaptureResult> Results;
	FString Error;
	// POV completes before it returns, so the callback may capture locals.
	FCaptureVisuals::POV(Cameras, 64, 64, 90.0f, true, [&CallCount, &Results, &Error](TArray<FCaptureResult>&& InResults, const FString& InError)
	{
		++CallCount;
		Results = MoveTemp(InResults);
		Error = InError;
	});

	TestEqual(TEXT("POV calls OnComplete once"), CallCount, 1);
	TestEqual(TEXT("POV reports no error"), Error, FString());
	if (TestEqual(TEXT("POV delivers one image per transform"), Results.Num(), Cameras.Num()))
	{
		for (int32 Index = 0; Index < Results.Num(); ++Index)
		{
			CaptureRenderingTestExpectImage(*this, FString::Printf(TEXT("POV image %d"), Index), Results[Index].Media, 64, 64);
			TestTrue(FString::Printf(TEXT("POV image %d records its camera position"), Index), Results[Index].CameraPosition.Equals(Cameras[Index].GetLocation()));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureRenderingAssetThumbnailTest,
	"SemanticSearchRendering.CaptureVisuals.AssetThumbnailDeliversOneImage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FSemanticSearchCaptureRenderingAssetThumbnailTest::RunTest(const FString& Parameters)
{
	CaptureRenderingTestIgnoreShaderCompilerBackendErrors(*this);
	UObject* Cube = CaptureRenderingTestLoadCube(*this);
	if (!Cube)
	{
		return true;
	}

	constexpr int32 Resolution = 64;
	const TSharedRef<FCaptureRenderingTestOutcome> Outcome = MakeShared<FCaptureRenderingTestOutcome>();
	FCaptureVisuals::AssetThumbnail(Cube, Resolution, CaptureRenderingTestRecordOutcome(Outcome));

	// AssetThumbnail gives up by itself after 10 seconds.
	CaptureRenderingTestWaitThen(*this, TEXT("AssetThumbnail of the Cube"), 15.0,
		[Outcome]()
		{
			return Outcome->CallCount > 0;
		},
		[this, Outcome, Resolution](bool bCompleted)
		{
			if (!bCompleted)
			{
				return;
			}
			TestEqual(TEXT("AssetThumbnail calls OnComplete once"), Outcome->CallCount, 1);
			TestEqual(TEXT("AssetThumbnail reports no error"), Outcome->Error, FString());
			if (TestEqual(TEXT("AssetThumbnail delivers one image"), Outcome->Results.Num(), 1))
			{
				CaptureRenderingTestExpectImage(*this, TEXT("The thumbnail"), Outcome->Results[0].Media, Resolution, Resolution);
			}
		});
	return true;
}

/** What the slow-path test keeps alive across frames. The ticker that renders holds raw references to both. */
struct FCaptureRenderingTestSlowPathRun
{
	FScopedConsoleVariable Debug{TEXT("SemanticSearch.CaptureVisuals.Debug"), TEXT("0")};
	TUniquePtr<FStaticMeshProcessor> Processor;
	TUniquePtr<DerivedData::FRequestOwner> Owner = MakeUnique<DerivedData::FRequestOwner>(DerivedData::EPriority::Normal);
	int32 CallCount = 0;
	bool bSucceeded = false;
	FCaptionRequest Request;
	FString Error;
	EAssetIndexFailureReason Reason = EAssetIndexFailureReason::None;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureRenderingSlowPathTest,
	"SemanticSearchRendering.ProcessorBase.SlowPathCapturesTwoOrbitImages",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FSemanticSearchCaptureRenderingSlowPathTest::RunTest(const FString& Parameters)
{
	CaptureRenderingTestIgnoreShaderCompilerBackendErrors(*this);
	const FAssetData CubeData = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The Cube fixture asset is registered"), CubeData.IsValid()) || SkipIfAssetsHidden(*this, {CubeData}))
	{
		return true;
	}

	const TSharedRef<FCaptureRenderingTestSlowPathRun> Run = MakeShared<FCaptureRenderingTestSlowPathRun>();
	Run->Processor = MakeUnique<FStaticMeshProcessor>();
	Run->Processor->GenerateCaptionRequest(MakeShared<FAssetData>(CubeData), true, *Run->Owner,
		[Run](bool bHasGeneratedCaptionRequest, FCaptionRequest&& CaptionRequest, FString&& ErrorMessage, EAssetIndexFailureReason Reason)
		{
			++Run->CallCount;
			Run->bSucceeded = bHasGeneratedCaptionRequest;
			Run->Request = MoveTemp(CaptionRequest);
			Run->Error = MoveTemp(ErrorMessage);
			Run->Reason = Reason;
		});

	CaptureRenderingTestWaitThen(*this, TEXT("The slow-path caption request for the Cube"), 60.0,
		[Run]()
		{
			return Run->CallCount > 0;
		},
		[this, Run, CubeData](bool bCompleted)
		{
			if (!bCompleted)
			{
				// A late completion would still use the processor and the request owner.
				(void)Run->Processor.Release();
				(void)Run->Owner.Release();
				return;
			}
			Run->Owner->Wait();
			TestEqual(TEXT("The slow path completes once"), Run->CallCount, 1);
			TestTrue(TEXT("The slow path generates a caption request"), Run->bSucceeded);
			TestEqual(TEXT("The slow path reports no error"), Run->Error, FString());
			TestTrue(TEXT("The slow path reports no failure reason"), Run->Reason == EAssetIndexFailureReason::None);
			TestEqual(TEXT("The caption request names the Cube"), Run->Request.AssetPath, CubeData.GetObjectPathString());
			TestEqual(TEXT("The caption request has the Cube's class"), Run->Request.AssetType, CubeData.AssetClassPath.ToString());
			TestTrue(TEXT("The caption request has the static mesh metadata"), Run->Request.Metadata.IsValid());
			if (TestEqual(TEXT("The slow path captions two orbit images"), Run->Request.AssetMedia.Num(), 2))
			{
				for (int32 Index = 0; Index < Run->Request.AssetMedia.Num(); ++Index)
				{
					// The slow path keeps the default orbit resolution.
					const int32 Resolution = FOrbitSettings().Resolution;
					CaptureRenderingTestExpectImage(*this, FString::Printf(TEXT("Slow-path image %d"), Index), Run->Request.AssetMedia[Index], Resolution, Resolution);
				}
			}
		});
	return true;
}

/**
 * The shortest animation sequence under /Engine whose own or skeleton's preview mesh is set, with that mesh in OutMesh,
 * or null if there is none or the editor hides it.
 */
static UAnimSequence* CaptureRenderingTestFindShortEngineAnimation(USkeletalMesh*& OutMesh)
{
	FARFilter Filter;
	Filter.ClassPaths.Add(UAnimSequence::StaticClass()->GetClassPathName());
	Filter.PackagePaths.Add(FName(TEXT("/Engine")));
	Filter.bRecursivePaths = true;
	TArray<FAssetData> Candidates;
	IAssetRegistry::GetChecked().GetAssets(Filter, Candidates);

	UAnimSequence* Shortest = nullptr;
	OutMesh = nullptr;
	for (const FAssetData& Candidate : Candidates)
	{
		if (!ISemanticSearchModule::IsAssetVisible(Candidate))
		{
			continue;
		}
		UAnimSequence* Anim = Cast<UAnimSequence>(Candidate.GetAsset());
		if (!Anim || (Shortest && Anim->GetPlayLength() >= Shortest->GetPlayLength()))
		{
			continue;
		}
		// The const overloads only read the preview mesh; the others may look one up and dirty the asset.
		const UAnimSequence& ConstAnim = *Anim;
		USkeletalMesh* Mesh = ConstAnim.GetPreviewMesh();
		const USkeleton* Skeleton = ConstAnim.GetSkeleton();
		if (!Mesh && Skeleton)
		{
			Mesh = Skeleton->GetPreviewMesh();
		}
		if (Mesh)
		{
			Shortest = Anim;
			OutMesh = Mesh;
		}
	}
	return Shortest;
}

/** What the Animation test keeps alive across frames. */
struct FCaptureRenderingTestAnimationRun
{
	TSharedRef<FCaptureRenderingTestOutcome> Outcome = MakeShared<FCaptureRenderingTestOutcome>();
	TStrongObjectPtr<USkeletalMesh> Mesh;
	TStrongObjectPtr<UAnimSequence> Anim;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureRenderingAnimationTest,
	"SemanticSearchRendering.CaptureVisuals.AnimationDeliversFrames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FSemanticSearchCaptureRenderingAnimationTest::RunTest(const FString& Parameters)
{
	CaptureRenderingTestIgnoreShaderCompilerBackendErrors(*this);
	USkeletalMesh* Mesh = nullptr;
	UAnimSequence* Anim = CaptureRenderingTestFindShortEngineAnimation(Mesh);
	if (!Anim)
	{
		AddInfo(TEXT("Skipped: no visible animation sequence under /Engine has a preview mesh."));
		return true;
	}

	constexpr int32 Resolution = 64;
	const int32 ExpectedFrames = FMath::Clamp(FMath::RoundToInt32(Anim->GetPlayLength() * 30.0f), 1, 120);
	AddInfo(FString::Printf(TEXT("Capturing %s (%.2f s, %d frames) on %s."), *Anim->GetPathName(), Anim->GetPlayLength(), ExpectedFrames, *Mesh->GetPathName()));

	const TSharedRef<FCaptureRenderingTestAnimationRun> Run = MakeShared<FCaptureRenderingTestAnimationRun>();
	Run->Mesh.Reset(Mesh);
	Run->Anim.Reset(Anim);
	FCaptureVisuals::Animation(Mesh, Anim, Resolution, CaptureRenderingTestRecordOutcome(Run->Outcome));

	// Animation gives up by itself after 120 seconds.
	CaptureRenderingTestWaitThen(*this, TEXT("Animation capture"), 125.0,
		[Run]()
		{
			return Run->Outcome->CallCount > 0;
		},
		[this, Run, ExpectedFrames, Resolution](bool bCompleted)
		{
			if (!bCompleted)
			{
				return;
			}
			const FCaptureRenderingTestOutcome& Outcome = *Run->Outcome;
			TestEqual(TEXT("Animation calls OnComplete once"), Outcome.CallCount, 1);
			TestEqual(TEXT("Animation reports no error"), Outcome.Error, FString());
			if (TestEqual(TEXT("Animation delivers one image per frame"), Outcome.Results.Num(), ExpectedFrames))
			{
				for (int32 Index = 0; Index < Outcome.Results.Num(); ++Index)
				{
					// Frames are cropped to the animation's screen bounds.
					CaptureRenderingTestExpectImage(*this, FString::Printf(TEXT("Animation frame %d"), Index), Outcome.Results[Index].Media, 0, 0, Resolution);
				}
			}
		});
	return true;
}
}

#endif // WITH_DEV_AUTOMATION_TESTS
