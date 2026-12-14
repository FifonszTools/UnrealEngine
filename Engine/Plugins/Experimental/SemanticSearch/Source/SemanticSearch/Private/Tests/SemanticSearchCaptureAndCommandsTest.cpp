// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "CaptureVisuals/CaptureOrbitScoring.h"
#include "CaptureVisuals/CaptureResult.h"
#include "CaptureVisuals/CaptureSettings.h"
#include "CaptureVisuals/CaptureVisuals.h"
#include "CaptureVisuals/CaptureVisualsShared.h"
#include "CaptureVisuals/SequenceToVideo.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GameFramework/Actor.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "HybridSearchIndex.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Implementations/ThumbnailBaseProcessor.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Logging/LogVerbosity.h"
#include "Math/Box.h"
#include "Math/Color.h"
#include "Math/IntPoint.h"
#include "Math/RotationMatrix.h"
#include "Math/Rotator.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/OutputDevice.h"
#include "Misc/Optional.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "SemanticSearchModule.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

#include <initializer_list>

namespace UE::SemanticSearch::Private::Tests
{
/** Records the LogSemanticSearch lines logged while it exists, from any thread. Game thread only to construct and destroy. */
class FCaptureAndCommandsTestLogCapture : public FOutputDevice
{
public:
	FCaptureAndCommandsTestLogCapture()
		: CategoryName(LogSemanticSearch.GetCategoryName())
	{
		GLog->AddOutputDevice(this);
	}

	virtual ~FCaptureAndCommandsTestLogCapture()
	{
		GLog->RemoveOutputDevice(this);
	}

	using FOutputDevice::Serialize;

	virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		if (Category == CategoryName)
		{
			FScopeLock Lock(&LinesLock);
			Lines.Emplace(V);
		}
	}

	virtual bool CanBeUsedOnAnyThread() const override
	{
		return true;
	}

	virtual bool CanBeUsedOnMultipleThreads() const override
	{
		return true;
	}

	/** Whether any recorded line contains Text. */
	bool HasLineContaining(const FString& Text) const
	{
		FScopeLock Lock(&LinesLock);
		for (const FString& Line : Lines)
		{
			if (Line.Contains(Text))
			{
				return true;
			}
		}
		return false;
	}

	/** Runs game thread tasks until a recorded line contains Text. Returns false on timeout. */
	bool WaitForLineContaining(const FString& Text) const
	{
		return PumpGameThreadUntil([this, &Text]() { return HasLineContaining(Text); });
	}

private:
	const FName CategoryName;
	mutable FCriticalSection LinesLock;
	TArray<FString> Lines;
};

/** A unique directory under the project's Intermediate folder, deleted with its content when the scope ends. */
class FCaptureAndCommandsTestTempDirectory : public FNoncopyable
{
public:
	explicit FCaptureAndCommandsTestTempDirectory(bool bCreate = true)
		: Path(FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / FGuid::NewGuid().ToString()))
	{
		if (bCreate)
		{
			IFileManager::Get().MakeDirectory(*Path, true);
		}
	}

	~FCaptureAndCommandsTestTempDirectory()
	{
		IFileManager::Get().DeleteDirectory(*Path, false, true);
	}

	const FString& GetPath() const
	{
		return Path;
	}

	/** A file path inside the directory, with native separators. */
	FString GetFilePath(const TCHAR* FileName) const
	{
		FString FilePath = Path / FileName;
		FPaths::MakePlatformFilename(FilePath);
		return FilePath;
	}

private:
	FString Path;
};

/** PNG bytes for a Width x Height image of a single color, or an empty array if encoding failed. */
static TArray<uint8> CaptureAndCommandsTestMakePNG(int32 Width, int32 Height, const FColor& Color)
{
	TArray<FColor> Pixels;
	Pixels.Init(Color, Width * Height);
	IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(FName(TEXT("ImageWrapper")));
	const TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
	if (!Wrapper.IsValid() || !Wrapper->SetRaw(Pixels.GetData(), int64(Pixels.Num()) * int64(sizeof(FColor)), Width, Height, ERGBFormat::BGRA, 8))
	{
		return TArray<uint8>();
	}
	const TArray64<uint8> Compressed = Wrapper->GetCompressed();
	return TArray<uint8>(Compressed);
}

/** A capture result holding PNG bytes for a Width x Height image of a single color. */
static FCaptureResult CaptureAndCommandsTestMakeFrame(int32 Width, int32 Height, const FColor& Color)
{
	FCaptureResult Result;
	Result.Media.MimeType = TEXT("image/png");
	Result.Media.Data = CaptureAndCommandsTestMakePNG(Width, Height, Color);
	return Result;
}

/** What an FCaptureVisuals entry point delivered to its OnComplete callback. */
struct FCaptureAndCommandsTestCaptureOutcome
{
	int32 CallCount = 0;
	int32 ResultCount = INDEX_NONE;
	FString Error;
};

static FCaptureVisualsCallback CaptureAndCommandsTestRecordOutcome(const TSharedRef<FCaptureAndCommandsTestCaptureOutcome>& Outcome)
{
	return [Outcome](TArray<FCaptureResult>&& Results, const FString& Error)
	{
		++Outcome->CallCount;
		Outcome->ResultCount = Results.Num();
		Outcome->Error = Error;
	};
}

/** Checks the failure contract of FCaptureVisualsCallback: called once, no results, a non-empty error. */
static void CaptureAndCommandsTestExpectCaptureError(FAutomationTestBase& Test, const TCHAR* What, const TSharedRef<FCaptureAndCommandsTestCaptureOutcome>& Outcome)
{
	const bool bCompleted = PumpGameThreadUntil([Outcome]() { return Outcome->CallCount > 0; });
	Test.TestTrue(FString::Printf(TEXT("%s calls OnComplete"), What), bCompleted);
	Test.TestEqual(FString::Printf(TEXT("%s calls OnComplete once"), What), Outcome->CallCount, 1);
	Test.TestEqual(FString::Printf(TEXT("%s delivers no results"), What), Outcome->ResultCount, 0);
	Test.TestFalse(FString::Printf(TEXT("%s reports an error"), What), Outcome->Error.IsEmpty());
}

/** Runs a registered console command with Args. Returns false, with a test error, when it is not registered. */
static bool CaptureAndCommandsTestExecuteCommand(FAutomationTestBase& Test, const TCHAR* Name, const TArray<FString>& Args)
{
	IConsoleObject* Object = IConsoleManager::Get().FindConsoleObject(Name);
	IConsoleCommand* Command = Object ? Object->AsCommand() : nullptr;
	if (!Test.TestNotNull(*FString::Printf(TEXT("The %s console command is registered"), Name), Command))
	{
		return false;
	}
	Command->Execute(Args, nullptr, *GLog);
	return true;
}

/** The number of distinct assets the registry holds under Folder, recursively. */
static int32 CaptureAndCommandsTestCountFolderAssets(const TCHAR* Folder)
{
	TArray<FAssetData> Assets;
	IAssetRegistry::GetChecked().GetAssetsByPath(FName(Folder), Assets, true);
	TSet<FSoftObjectPath> Unique;
	for (const FAssetData& Asset : Assets)
	{
		Unique.Add(Asset.GetSoftObjectPath());
	}
	return Unique.Num();
}

static TArray<FDirectoryPath> CaptureAndCommandsTestBasicShapesFolder()
{
	FDirectoryPath BasicShapes;
	BasicShapes.Path = TEXT("/Engine/BasicShapes");
	return TArray<FDirectoryPath>{BasicShapes};
}

/** The summary line SemanticSearch.IndexStats prints for the given counts. */
static FString CaptureAndCommandsTestIndexStatsLine(int32 VectorCount, int32 Total, int32 Indexed, int32 Dimension)
{
	return FString::Printf(TEXT("Index: %d entries | Folder assets: %d total, %d indexed, %d not indexed (%d dims)"),
		VectorCount, Total, Indexed, Total - Indexed, Dimension);
}

// ---------------------------------------------------------------------------
// Encode*ToMP4
// ---------------------------------------------------------------------------

#if PLATFORM_WINDOWS

/**
 * Returns true, with an info entry, when Media Foundation cannot encode H.264 here, as on Windows N editions or server
 * images without the encoder. Probes once per process; only the test that probes expects the probe's HRESULT warnings.
 * It skips right after a failed probe, and after a passed one any encode failure still fails the test's result checks.
 */
static bool CaptureAndCommandsTestSkipWithoutMP4Encoder(FAutomationTestBase& Test)
{
	static const bool bCanEncode = [&Test]()
	{
		const FCaptureAndCommandsTestTempDirectory Directory;
		const FCaptureResult Frame = CaptureAndCommandsTestMakeFrame(64, 64, FColor::Black);
		Test.AddExpectedMessage(TEXT("SequenceToVideo: .+ failed \\(HRESULT 0x"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		return EncodeCaptureResultsToMP4(TConstArrayView<FCaptureResult>(&Frame, 1), Directory.GetFilePath(TEXT("probe.mp4")));
	}();
	if (!bCanEncode)
	{
		Test.AddInfo(TEXT("Skipped: Media Foundation H.264 encoding is unavailable on this machine."));
		return true;
	}
	return false;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeResultsInvalidInputTest,
	"System.SemanticSearch.CaptureVisuals.EncodeCaptureResultsRejectsInvalidInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeResultsInvalidInputTest::RunTest(const FString& Parameters)
{
	const FCaptureAndCommandsTestTempDirectory Directory;
	const FString OutPath = Directory.GetFilePath(TEXT("out.mp4"));

	AddExpectedMessagePlain(TEXT("SequenceToVideo: empty results, nothing to encode"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Encoding no frames fails"), EncodeCaptureResultsToMP4(TConstArrayView<FCaptureResult>(), OutPath));

	AddExpectedMessagePlain(TEXT("SequenceToVideo: failed to decode PNG (frame 0)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	TArray<FCaptureResult> EmptyFrame;
	EmptyFrame.AddDefaulted();
	TestFalse(TEXT("Encoding a frame without image bytes fails"), EncodeCaptureResultsToMP4(EmptyFrame, OutPath));

	TArray<FCaptureResult> NotPNG;
	FCaptureResult& Garbage = NotPNG.AddDefaulted_GetRef();
	Garbage.Media.MimeType = TEXT("image/png");
	Garbage.Media.Data.Init(0xAB, 64);
	TestFalse(TEXT("Encoding a frame whose bytes are not a PNG fails"), EncodeCaptureResultsToMP4(NotPNG, OutPath));

	TestFalse(TEXT("Rejected input writes no output file"), IFileManager::Get().FileExists(*OutPath));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeSequenceInvalidInputTest,
	"System.SemanticSearch.CaptureVisuals.EncodeImageSequenceRejectsInvalidInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeSequenceInvalidInputTest::RunTest(const FString& Parameters)
{
	const FCaptureAndCommandsTestTempDirectory Output;
	const FString OutPath = Output.GetFilePath(TEXT("out.mp4"));

	AddExpectedMessagePlain(TEXT("SequenceToVideo: no image_*.png found in"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	const FCaptureAndCommandsTestTempDirectory Missing(false);
	TestFalse(TEXT("Encoding from a missing directory fails"), EncodeImageSequenceToMP4(Missing.GetPath(), OutPath));
	const FCaptureAndCommandsTestTempDirectory Empty;
	TestFalse(TEXT("Encoding from a directory without numbered PNGs fails"), EncodeImageSequenceToMP4(Empty.GetPath(), OutPath));

	AddExpectedMessagePlain(TEXT("SequenceToVideo: failed to decode PNG"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const FCaptureAndCommandsTestTempDirectory Corrupt;
	TArray<uint8> Garbage;
	Garbage.Init(0xAB, 64);
	if (!TestTrue(TEXT("The corrupt frame file is written"), FFileHelper::SaveArrayToFile(Garbage, *(Corrupt.GetPath() / TEXT("image_0.png")))))
	{
		return false;
	}
	TestFalse(TEXT("Encoding a sequence whose first frame is not a PNG fails"), EncodeImageSequenceToMP4(Corrupt.GetPath(), OutPath));

	TestFalse(TEXT("Rejected input writes no output file"), IFileManager::Get().FileExists(*OutPath));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeResultsMismatchTest,
	"System.SemanticSearch.CaptureVisuals.EncodeCaptureResultsRejectsMismatchedFrames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeResultsMismatchTest::RunTest(const FString& Parameters)
{
	if (CaptureAndCommandsTestSkipWithoutMP4Encoder(*this))
	{
		return true;
	}
	TArray<FCaptureResult> Frames;
	Frames.Add(CaptureAndCommandsTestMakeFrame(64, 64, FColor::Red));
	Frames.Add(CaptureAndCommandsTestMakeFrame(32, 32, FColor::Blue));
	if (!TestFalse(TEXT("The first test frame is encoded as PNG"), Frames[0].Media.Data.IsEmpty())
		|| !TestFalse(TEXT("The second test frame is encoded as PNG"), Frames[1].Media.Data.IsEmpty()))
	{
		return false;
	}

	const FCaptureAndCommandsTestTempDirectory Directory;
	AddExpectedMessagePlain(TEXT("SequenceToVideo: frame 1 size 32x32 differs from first 64x64"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Encoding frames of different sizes fails"), EncodeCaptureResultsToMP4(Frames, Directory.GetFilePath(TEXT("out.mp4"))));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeSequenceMismatchTest,
	"System.SemanticSearch.CaptureVisuals.EncodeImageSequenceRejectsMismatchedFrames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeSequenceMismatchTest::RunTest(const FString& Parameters)
{
	if (CaptureAndCommandsTestSkipWithoutMP4Encoder(*this))
	{
		return true;
	}
	const FCaptureAndCommandsTestTempDirectory Frames;
	const bool bFirstSaved = FFileHelper::SaveArrayToFile(CaptureAndCommandsTestMakePNG(64, 64, FColor::Red), *(Frames.GetPath() / TEXT("image_0.png")));
	const bool bSecondSaved = FFileHelper::SaveArrayToFile(CaptureAndCommandsTestMakePNG(32, 32, FColor::Blue), *(Frames.GetPath() / TEXT("image_1.png")));
	if (!TestTrue(TEXT("The first frame file is written"), bFirstSaved) || !TestTrue(TEXT("The second frame file is written"), bSecondSaved))
	{
		return false;
	}

	const FCaptureAndCommandsTestTempDirectory Output;
	AddExpectedMessagePlain(TEXT("SequenceToVideo: frame 1 size 32x32 differs from first 64x64"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Encoding a sequence of different frame sizes fails"), EncodeImageSequenceToMP4(Frames.GetPath(), Output.GetFilePath(TEXT("out.mp4"))));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeMissingOutputDirTest,
	"System.SemanticSearch.CaptureVisuals.EncodeCaptureResultsRejectsMissingOutputDirectory",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeMissingOutputDirTest::RunTest(const FString& Parameters)
{
	TArray<FCaptureResult> Frames;
	Frames.Add(CaptureAndCommandsTestMakeFrame(64, 64, FColor::Green));
	if (!TestFalse(TEXT("The test frame is encoded as PNG"), Frames[0].Media.Data.IsEmpty()))
	{
		return false;
	}

	const FCaptureAndCommandsTestTempDirectory Missing(false);
	const FString OutPath = Missing.GetFilePath(TEXT("out.mp4"));
	// The Media Foundation call that fails first is not part of the contract, only that a failed HRESULT is logged.
	AddExpectedMessage(TEXT("SequenceToVideo: .+ failed \\(HRESULT 0x"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	TestFalse(TEXT("Encoding into a missing directory fails"), EncodeCaptureResultsToMP4(Frames, OutPath));
	TestFalse(TEXT("Encoding into a missing directory writes no file"), IFileManager::Get().FileExists(*OutPath));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeResultsWritesFileTest,
	"System.SemanticSearch.CaptureVisuals.EncodeCaptureResultsWritesFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeResultsWritesFileTest::RunTest(const FString& Parameters)
{
	if (CaptureAndCommandsTestSkipWithoutMP4Encoder(*this))
	{
		return true;
	}
	TArray<FCaptureResult> Frames;
	Frames.Add(CaptureAndCommandsTestMakeFrame(64, 64, FColor::Red));
	Frames.Add(CaptureAndCommandsTestMakeFrame(64, 64, FColor::Blue));
	if (!TestFalse(TEXT("The first test frame is encoded as PNG"), Frames[0].Media.Data.IsEmpty())
		|| !TestFalse(TEXT("The second test frame is encoded as PNG"), Frames[1].Media.Data.IsEmpty()))
	{
		return false;
	}

	const FCaptureAndCommandsTestTempDirectory Directory;
	const FString OutPath = Directory.GetFilePath(TEXT("out.mp4"));
	TestTrue(TEXT("Encoding two frames of the same size succeeds"), EncodeCaptureResultsToMP4(Frames, OutPath));
	TestTrue(TEXT("The encoded video file is written"), IFileManager::Get().FileSize(*OutPath) > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeClampsFrameRateTest,
	"System.SemanticSearch.CaptureVisuals.EncodeCaptureResultsClampsInvalidFrameRate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeClampsFrameRateTest::RunTest(const FString& Parameters)
{
	if (CaptureAndCommandsTestSkipWithoutMP4Encoder(*this))
	{
		return true;
	}
	TArray<FCaptureResult> Frames;
	Frames.Add(CaptureAndCommandsTestMakeFrame(64, 64, FColor::White));
	if (!TestFalse(TEXT("The test frame is encoded as PNG"), Frames[0].Media.Data.IsEmpty()))
	{
		return false;
	}

	const FCaptureAndCommandsTestTempDirectory Directory;
	const FString OutPath = Directory.GetFilePath(TEXT("out.mp4"));
	AddExpectedMessagePlain(TEXT("invalid FPS 0, clamping to 30"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestTrue(TEXT("Encoding at zero frames per second falls back to the default rate"), EncodeCaptureResultsToMP4(Frames, OutPath, 0));
	TestTrue(TEXT("The video encoded at the default rate is written"), IFileManager::Get().FileSize(*OutPath) > 0);
	return true;
}

#else // PLATFORM_WINDOWS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsEncodeUnsupportedTest,
	"System.SemanticSearch.CaptureVisuals.EncodeToMP4UnsupportedPlatform",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsEncodeUnsupportedTest::RunTest(const FString& Parameters)
{
	const FCaptureAndCommandsTestTempDirectory Directory;
	const FString OutPath = Directory.GetFilePath(TEXT("out.mp4"));
	AddExpectedMessagePlain(TEXT("SequenceToVideo: only implemented on Windows"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 2);
	TestFalse(TEXT("Encoding a PNG sequence fails off Windows"), EncodeImageSequenceToMP4(Directory.GetPath(), OutPath));
	TestFalse(TEXT("Encoding capture results fails off Windows"), EncodeCaptureResultsToMP4(TConstArrayView<FCaptureResult>(), OutPath));
	return true;
}

#endif // PLATFORM_WINDOWS

// ---------------------------------------------------------------------------
// FCaptureVisuals invalid input. Every case returns before any rendering, so these hold under -nullrhi.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsOrbitInvalidInputTest,
	"System.SemanticSearch.CaptureVisuals.OrbitRejectsMissingObjects",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsOrbitInvalidInputTest::RunTest(const FString& Parameters)
{
	// Debug captures would create a folder under Saved before the input is checked.
	const FScopedConsoleVariable Debug(TEXT("SemanticSearch.CaptureVisuals.Debug"), TEXT("0"));

	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> NoObjects = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::Orbit(TArray<UObject*>(), FOrbitSettings(), false, CaptureAndCommandsTestRecordOutcome(NoObjects));
	CaptureAndCommandsTestExpectCaptureError(*this, TEXT("Orbit without objects"), NoObjects);

	TArray<UObject*> Nulls;
	Nulls.Add(nullptr);
	Nulls.Add(nullptr);
	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> NullObjects = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::Orbit(Nulls, FOrbitSettings(), false, CaptureAndCommandsTestRecordOutcome(NullObjects));
	CaptureAndCommandsTestExpectCaptureError(*this, TEXT("Orbit with only null objects"), NullObjects);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsPOVInvalidInputTest,
	"System.SemanticSearch.CaptureVisuals.POVRejectsMissingTransforms",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsPOVInvalidInputTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> Outcome = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::POV(TArray<FTransform>(), 64, 64, 90.0f, false, CaptureAndCommandsTestRecordOutcome(Outcome));
	CaptureAndCommandsTestExpectCaptureError(*this, TEXT("POV without transforms"), Outcome);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsThumbnailInvalidInputTest,
	"System.SemanticSearch.CaptureVisuals.AssetThumbnailRejectsInvalidAsset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsThumbnailInvalidInputTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> NullAsset = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::AssetThumbnail(nullptr, 64, CaptureAndCommandsTestRecordOutcome(NullAsset));
	CaptureAndCommandsTestExpectCaptureError(*this, TEXT("AssetThumbnail of a null asset"), NullAsset);

	// The class default object is an actor that needs no world.
	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> Actor = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::AssetThumbnail(GetMutableDefault<AActor>(), 64, CaptureAndCommandsTestRecordOutcome(Actor));
	CaptureAndCommandsTestExpectCaptureError(*this, TEXT("AssetThumbnail of an actor"), Actor);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsAnimationInvalidInputTest,
	"System.SemanticSearch.CaptureVisuals.AnimationRejectsMissingAssets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsAnimationInvalidInputTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> Outcome = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::Animation(nullptr, nullptr, 64, CaptureAndCommandsTestRecordOutcome(Outcome));
	CaptureAndCommandsTestExpectCaptureError(*this, TEXT("Animation without a mesh or animation"), Outcome);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsOrbitStepClampTest,
	"System.SemanticSearch.CaptureVisuals.OrbitClampsNonPositiveAngleSteps",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsOrbitStepClampTest::RunTest(const FString& Parameters)
{
	const FScopedConsoleVariable Debug(TEXT("SemanticSearch.CaptureVisuals.Debug"), TEXT("0"));
	// The class default object has no world, so Orbit builds the candidate grid and then fails before any capture.
	AActor* WorldlessActor = GetMutableDefault<AActor>();
	AddExpectedMessagePlain(TEXT("AngleGrid.Step below minimum"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

	FOrbitSettings ZeroPitchStep;
	ZeroPitchStep.AngleGrid.Pitch.Step = 0.0f;
	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> ZeroPitch = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::Orbit({WorldlessActor}, ZeroPitchStep, false, CaptureAndCommandsTestRecordOutcome(ZeroPitch));
	TestEqual(TEXT("Orbit with a zero pitch step finishes before it returns"), ZeroPitch->CallCount, 1);
	TestEqual(TEXT("Orbit with a zero pitch step fails for the worldless actor"), ZeroPitch->Error, FString(TEXT("No editor world available.")));

	FOrbitSettings NegativeYawStep;
	NegativeYawStep.AngleGrid.Yaw.Step = -5.0f;
	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> NegativeYaw = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::Orbit({WorldlessActor}, NegativeYawStep, false, CaptureAndCommandsTestRecordOutcome(NegativeYaw));
	TestEqual(TEXT("Orbit with a negative yaw step finishes before it returns"), NegativeYaw->CallCount, 1);
	TestEqual(TEXT("Orbit with a negative yaw step fails for the worldless actor"), NegativeYaw->Error, FString(TEXT("No editor world available.")));
	TestEqual(TEXT("Orbit with a negative yaw step delivers no results"), NegativeYaw->ResultCount, 0);
	return true;
}

// ---------------------------------------------------------------------------
// Capture helpers: camera framing, view scoring and PNG packing. Pure functions, so they run without rendering.
// ---------------------------------------------------------------------------

/** Pins the orbit scoring weights to their defaults for the scope. */
struct FCaptureAndCommandsTestDefaultScoreWeights
{
	FScopedConsoleVariable Coverage{TEXT("SemanticSearch.CaptureVisuals.Score.WeightCoverage"), TEXT("0.3")};
	FScopedConsoleVariable Visibility{TEXT("SemanticSearch.CaptureVisuals.Score.WeightVisibility"), TEXT("1.0")};
	FScopedConsoleVariable Depth{TEXT("SemanticSearch.CaptureVisuals.Score.WeightDepth"), TEXT("0.3")};
	FScopedConsoleVariable Normals{TEXT("SemanticSearch.CaptureVisuals.Score.WeightNormals"), TEXT("0.1")};
};

/** An 8x8 mask, black except for the white pixels at the given (X, Y) positions. */
static TArray<FColor> CaptureAndCommandsTestMakeMask(std::initializer_list<FIntPoint> WhitePixels)
{
	TArray<FColor> Mask;
	Mask.Init(FColor::Black, 64);
	for (const FIntPoint& Pixel : WhitePixels)
	{
		Mask[Pixel.Y * 8 + Pixel.X] = FColor::White;
	}
	return Mask;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsCameraForBoxTest,
	"System.SemanticSearch.CaptureVisuals.ComputeCameraForBoxFramesTheBox",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsCameraForBoxTest::RunTest(const FString& Parameters)
{
	const FVector Target(10.0, -20.0, 30.0);
	const FBox Box(Target - FVector(50.0), Target + FVector(50.0));
	constexpr float FovDeg = 60.0f;
	constexpr float PitchDeg = 30.0f;
	constexpr float YawDeg = 45.0f;
	const FCamSettings Tight = ComputeCameraForBox({Box}, Target, FovDeg, 0.0f, PitchDeg, YawDeg);
	const FCamSettings Padded = ComputeCameraForBox({Box}, Target, FovDeg, 0.2f, PitchDeg, YawDeg);

	TestTrue(TEXT("The camera looks down by the pitch, along the yaw"), Tight.CamRot.Equals(FRotator(-PitchDeg, YawDeg, 0.0f), 0.001f));
	const FRotationMatrix Rotation(Tight.CamRot);
	const FVector Forward = Rotation.GetScaledAxis(EAxis::X);
	const FVector Right = Rotation.GetScaledAxis(EAxis::Y);
	const FVector Up = Rotation.GetScaledAxis(EAxis::Z);
	TestTrue(TEXT("The camera looks at the centre of a box centred on the target"), (Tight.CamPos + Forward * Tight.CamDist).Equals(Target, 0.01));

	const float TanHalfFov = FMath::Tan(FMath::DegreesToRadians(FovDeg * 0.5f));
	double LargestRatio = 0.0;
	bool bAllInFront = true;
	for (int32 Corner = 0; Corner < 8; ++Corner)
	{
		const FVector Point((Corner & 1) ? Box.Max.X : Box.Min.X, (Corner & 2) ? Box.Max.Y : Box.Min.Y, (Corner & 4) ? Box.Max.Z : Box.Min.Z);
		const FVector Offset = Point - Tight.CamPos;
		const double Depth = FVector::DotProduct(Offset, Forward);
		bAllInFront &= Depth > 0.0;
		LargestRatio = FMath::Max(LargestRatio, FMath::Max(FMath::Abs(FVector::DotProduct(Offset, Right)), FMath::Abs(FVector::DotProduct(Offset, Up))) / Depth);
	}
	TestTrue(TEXT("Every corner of the box is in front of the camera"), bAllInFront);
	TestTrue(TEXT("Every corner of the box is inside the field of view"), LargestRatio <= TanHalfFov * 1.001);
	TestTrue(TEXT("Without padding the box touches the edge of the view"), LargestRatio >= TanHalfFov * 0.999);
	TestTrue(TEXT("Padding moves the camera back by 1 / (1 - 2 * Padding)"), FMath::IsNearlyEqual(Padded.CamDist, Tight.CamDist / 0.6f, Tight.CamDist * 0.001f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsScoreMaskTest,
	"System.SemanticSearch.CaptureVisuals.ScoreViewScoresAMask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsScoreMaskTest::RunTest(const FString& Parameters)
{
	const FCaptureAndCommandsTestDefaultScoreWeights Weights;

	const FCaptureVisualsCandidateScore Black = ScoreView(CaptureAndCommandsTestMakeMask({}), 8, 8, 1);
	TestTrue(TEXT("An all-black mask is reported as all black"), Black.bAllBlack);
	TestEqual(TEXT("An all-black mask has no white pixels"), Black.WhiteRatio, 0.0f);

	TArray<FColor> Faint = CaptureAndCommandsTestMakeMask({});
	Faint[0] = FColor(29, 29, 29);
	TestTrue(TEXT("A pixel below the mask threshold is background"), ScoreView(Faint, 8, 8, 1).bAllBlack);

	TArray<FColor> HalfWhite = CaptureAndCommandsTestMakeMask({});
	for (int32 Y = 0; Y < 8; ++Y)
	{
		for (int32 X = 0; X < 4; ++X)
		{
			HalfWhite[Y * 8 + X] = FColor::White;
		}
	}
	const FCaptureVisualsCandidateScore Half = ScoreView(HalfWhite, 8, 8, 2);
	TestFalse(TEXT("A half-white mask is not all black"), Half.bAllBlack);
	TestEqual(TEXT("A half-white mask has a white ratio of 0.5"), Half.WhiteRatio, 0.5f);
	TestEqual(TEXT("A half-white mask has a coverage of 0.5"), Half.CoverageScore, 0.5f);
	TestEqual(TEXT("One region of two expected gives a visibility of 0.5"), Half.VisibilityScore, 0.5f);
	TestTrue(TEXT("The score is the weighted mean of coverage and visibility"), FMath::IsNearlyEqual(Half.Score, (0.3f * 0.5f + 1.0f * 0.5f) / 1.3f, 0.0001f));

	const FCaptureVisualsCandidateScore Apart = ScoreView(CaptureAndCommandsTestMakeMask({{0, 0}, {1, 0}, {5, 5}, {6, 5}}), 8, 8, 2);
	TestEqual(TEXT("Two blobs that don't touch are two regions"), Apart.VisibilityScore, 1.0f);
	const FCaptureVisualsCandidateScore Diagonal = ScoreView(CaptureAndCommandsTestMakeMask({{0, 0}, {1, 1}}), 8, 8, 2);
	TestEqual(TEXT("Pixels that touch only diagonally are one region"), Diagonal.VisibilityScore, 0.5f);

	const FCaptureVisualsCandidateScore Short = ScoreView(TArray<FColor>{FColor::White}, 8, 8, 1);
	TestTrue(TEXT("A mask smaller than the image gives the default score"), Short.bAllBlack && Short.Score == 0.0f && Short.WhiteRatio == 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsScoreStencilTest,
	"System.SemanticSearch.CaptureVisuals.ScoreViewScoresAStencilMap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsScoreStencilTest::RunTest(const FString& Parameters)
{
	const FCaptureAndCommandsTestDefaultScoreWeights Weights;

	// R * 255 is the primitive ID: 6 pixels of ID 1 on row 0, 4 pixels of ID 2 on row 3, and one pixel of ID 3.
	TArray<FLinearColor> Stencil;
	Stencil.Init(FLinearColor::Black, 64);
	for (int32 X = 0; X < 6; ++X)
	{
		Stencil[X] = FLinearColor(1.0f / 255.0f, 0.0f, 0.0f);
	}
	for (int32 X = 0; X < 4; ++X)
	{
		Stencil[3 * 8 + X] = FLinearColor(2.0f / 255.0f, 0.0f, 0.0f);
	}
	Stencil[6 * 8 + 7] = FLinearColor(3.0f / 255.0f, 0.0f, 0.0f);

	const FCaptureVisualsCandidateScore Score = ScoreView(Stencil, 8, 8, 2);
	TestFalse(TEXT("A stencil map with primitive pixels is not all black"), Score.bAllBlack);
	TestEqual(TEXT("Only IDs up to the primitive count are foreground"), Score.WhiteRatio, 10.0f / 64.0f);
	// One of two primitives has the 5 pixels it needs to count as visible, and there are two regions for two primitives.
	TestEqual(TEXT("Visibility averages the visible-primitive and region fractions"), Score.VisibilityScore, 0.75f);

	TestTrue(TEXT("No primitives gives the default score"), ScoreView(Stencil, 8, 8, 0).bAllBlack);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsNormalizeScoresTest,
	"System.SemanticSearch.CaptureVisuals.NormalizeAndScoreRanksCandidates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsNormalizeScoresTest::RunTest(const FString& Parameters)
{
	const FCaptureAndCommandsTestDefaultScoreWeights Weights;

	TArray<FCaptureVisualsCandidateScore> Single;
	FCaptureVisualsCandidateScore& Only = Single.AddDefaulted_GetRef();
	Only.Score = 0.42f;
	Only.CoverageScore = 0.6f;
	Only.VisibilityScore = 1.0f;
	NormalizeAndScore(Single);
	TestEqual(TEXT("A single candidate keeps its raw score"), Single[0].Score, 0.42f);

	TArray<FCaptureVisualsCandidateScore> Pair;
	FCaptureVisualsCandidateScore& Better = Pair.AddDefaulted_GetRef();
	Better.CoverageScore = 0.6f;
	Better.VisibilityScore = 1.0f;
	Better.DepthCVScore = 0.5f;
	Better.NormalDiversityScore = 0.5f;
	FCaptureVisualsCandidateScore& Worse = Pair.AddDefaulted_GetRef();
	Worse.CoverageScore = 0.2f;
	Worse.VisibilityScore = 0.5f;
	Worse.DepthCVScore = 0.1f;
	Worse.NormalDiversityScore = 0.5f;
	NormalizeAndScore(Pair);
	TestEqual(TEXT("The candidate at least as good on every term scores 1"), Pair[0].Score, 1.0f);
	TestEqual(TEXT("The candidate at most as good on every term scores 0"), Pair[1].Score, 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsBitmapToPNGTest,
	"System.SemanticSearch.CaptureVisuals.BitmapToPNGRoundTrips",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsBitmapToPNGTest::RunTest(const FString& Parameters)
{
	TArray<FColor> Pixels;
	Pixels.Init(FColor(10, 20, 30, 255), 7 * 5);
	TArray<uint8> PNG;
	if (!TestTrue(TEXT("A 7x5 bitmap is packed as a PNG"), BitmapToPNG(Pixels, FIntPoint(7, 5), PNG)))
	{
		return false;
	}

	IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(FName(TEXT("ImageWrapper")));
	const TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
	TArray<uint8> Raw;
	if (!TestTrue(TEXT("The packed bytes decode as a PNG"), Wrapper.IsValid() && Wrapper->SetCompressed(PNG.GetData(), PNG.Num())))
	{
		return false;
	}
	TestEqual(TEXT("The PNG keeps the bitmap width"), int32(Wrapper->GetWidth()), 7);
	TestEqual(TEXT("The PNG keeps the bitmap height"), int32(Wrapper->GetHeight()), 5);
	if (TestTrue(TEXT("The PNG decodes to BGRA"), Wrapper->GetRaw(ERGBFormat::BGRA, 8, Raw) && Raw.Num() == 7 * 5 * 4))
	{
		TestTrue(TEXT("The PNG keeps the pixel color"), Raw[0] == 30 && Raw[1] == 20 && Raw[2] == 10 && Raw[3] == 255);
	}
	return true;
}

// ---------------------------------------------------------------------------
// FCaptureVisuals runs that reach the render step. Under -nullrhi no render target gets a resource, so they fail there.
// ---------------------------------------------------------------------------

/** The names of the packages that are dirty now. */
static TSet<FName> CaptureAndCommandsTestDirtyPackageNames()
{
	TSet<FName> Names;
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (It->IsDirty())
		{
			Names.Add(It->GetFName());
		}
	}
	return Names;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsPOVLeavesMapCleanTest,
	"System.SemanticSearch.CaptureVisuals.POVLeavesNoPackageDirty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsPOVLeavesMapCleanTest::RunTest(const FString& Parameters)
{
	const TSet<FName> DirtyBefore = CaptureAndCommandsTestDirtyPackageNames();
	const bool bCanRender = FApp::CanEverRender();
	if (!bCanRender)
	{
		AddExpectedMessagePlain(TEXT("[POVCapture] ReadPixels failed for POV 0"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	}

	const FTransform Camera(FRotator(-20.0, 45.0, 0.0), FVector(-300.0, 100.0, 200.0));
	int32 CallCount = 0;
	TArray<FCaptureResult> Results;
	FString Error;
	// POV completes before it returns, so the callback may capture locals.
	FCaptureVisuals::POV({Camera}, 64, 48, 200.0f, false, [&CallCount, &Results, &Error](TArray<FCaptureResult>&& InResults, const FString& InError)
	{
		++CallCount;
		Results = MoveTemp(InResults);
		Error = InError;
	});
	TestEqual(TEXT("POV calls OnComplete once, before it returns"), CallCount, 1);

	if (!bCanRender)
	{
		TestEqual(TEXT("POV without rendering delivers no results"), Results.Num(), 0);
		TestEqual(TEXT("POV without rendering reports that nothing was captured"), Error, FString(TEXT("No POV images were captured.")));
	}
	else if (TestEqual(TEXT("POV delivers one image per transform"), Results.Num(), 1))
	{
		TestTrue(TEXT("POV reports no error"), Error.IsEmpty());
		const FCaptureResult& Result = Results[0];
		TestEqual(TEXT("The POV image is a PNG"), Result.Media.MimeType, FString(TEXT("image/png")));
		IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(FName(TEXT("ImageWrapper")));
		const TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
		if (TestTrue(TEXT("The POV image decodes as a PNG"), Wrapper.IsValid() && Wrapper->SetCompressed(Result.Media.Data.GetData(), Result.Media.Data.Num())))
		{
			TestEqual(TEXT("The POV image has the requested width"), int32(Wrapper->GetWidth()), 64);
			TestEqual(TEXT("The POV image has the requested height"), int32(Wrapper->GetHeight()), 48);
		}
		TestTrue(TEXT("The POV result records the camera position"), Result.CameraPosition.Equals(Camera.GetLocation()));
		TestTrue(TEXT("The POV result records the camera rotation"), Result.CameraRotation.Equals(Camera.Rotator(), 0.01));
		TestEqual(TEXT("The POV result records the field of view clamped to 170 degrees"), Result.FOVDegrees, 170.0f);
	}

	TArray<FString> NewlyDirty;
	for (const FName& Name : CaptureAndCommandsTestDirtyPackageNames())
	{
		if (!DirtyBefore.Contains(Name))
		{
			NewlyDirty.Add(Name.ToString());
		}
	}
	TestTrue(FString::Printf(TEXT("POV dirties no package (newly dirty: %s)"), *FString::Join(NewlyDirty, TEXT(", "))), NewlyDirty.IsEmpty());
	return true;
}

/** What the headless Orbit test waits on; the latent command holds it after RunTest returns. */
struct FCaptureAndCommandsTestOrbitRun
{
	// Debug captures would write image folders under Saved.
	FScopedConsoleVariable Debug{TEXT("SemanticSearch.CaptureVisuals.Debug"), TEXT("0")};
	TSharedRef<FCaptureAndCommandsTestCaptureOutcome> Outcome = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	int32 CustomDepthValue = 0;
	EConsoleVariableFlags CustomDepthFlags = ECVF_Default;
	double StartTime = 0.0;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsOrbitRestoresCustomDepthTest,
	"System.SemanticSearch.CaptureVisuals.OrbitRestoresCustomDepthCVar",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsOrbitRestoresCustomDepthTest::RunTest(const FString& Parameters)
{
	if (FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: with rendering, an orbit capture renders every candidate, which the rendering tests cover."));
		return true;
	}
	const FAssetData CubeData = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The Cube fixture asset is registered"), CubeData.IsValid()) || SkipIfAssetsHidden(*this, {CubeData}))
	{
		return true;
	}
	UObject* Cube = CubeData.GetAsset();
	IConsoleVariable* CustomDepth = IConsoleManager::Get().FindConsoleVariable(TEXT("r.CustomDepth"));
	if (!TestNotNull(TEXT("The Cube fixture asset loads"), Cube) || !TestNotNull(TEXT("r.CustomDepth exists"), CustomDepth))
	{
		return false;
	}

	const TSharedRef<FCaptureAndCommandsTestOrbitRun> Run = MakeShared<FCaptureAndCommandsTestOrbitRun>();
	Run->CustomDepthValue = CustomDepth->GetInt();
	Run->CustomDepthFlags = CustomDepth->GetFlags();
	Run->StartTime = FPlatformTime::Seconds();

	FOrbitSettings Settings;
	Settings.NumShots = 1;
	Settings.Resolution = 64;
	FCaptureVisuals::Orbit({Cube}, Settings, false, CaptureAndCommandsTestRecordOutcome(Run->Outcome));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Run, CustomDepth]()
	{
		if (Run->Outcome->CallCount == 0)
		{
			if (FPlatformTime::Seconds() - Run->StartTime < 10.0)
			{
				return false;
			}
			AddError(TEXT("Orbit without rendering did not call OnComplete within 10 seconds."));
			return true;
		}
		TestEqual(TEXT("Orbit without rendering calls OnComplete once"), Run->Outcome->CallCount, 1);
		TestEqual(TEXT("Orbit without rendering delivers no results"), Run->Outcome->ResultCount, 0);
		TestFalse(TEXT("Orbit without rendering reports an error"), Run->Outcome->Error.IsEmpty());
		TestEqual(TEXT("Orbit restores the value of r.CustomDepth"), CustomDepth->GetInt(), Run->CustomDepthValue);
		TestEqual(TEXT("Orbit restores how r.CustomDepth was set, so lower-priority sets apply again"),
			uint32(CustomDepth->GetFlags()), uint32(Run->CustomDepthFlags));
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsThumbnailWithoutRenderingTest,
	"System.SemanticSearch.CaptureVisuals.AssetThumbnailFailsWithoutRendering",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsThumbnailWithoutRenderingTest::RunTest(const FString& Parameters)
{
	if (FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: with rendering, the thumbnail renders, which the rendering tests cover."));
		return true;
	}
	const FAssetData CubeData = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The Cube fixture asset is registered"), CubeData.IsValid()) || SkipIfAssetsHidden(*this, {CubeData}))
	{
		return true;
	}
	UObject* Cube = CubeData.GetAsset();
	if (!TestNotNull(TEXT("The Cube fixture asset loads"), Cube))
	{
		return false;
	}

	const TSharedRef<FCaptureAndCommandsTestCaptureOutcome> Outcome = MakeShared<FCaptureAndCommandsTestCaptureOutcome>();
	FCaptureVisuals::AssetThumbnail(Cube, 64, CaptureAndCommandsTestRecordOutcome(Outcome));
	const FString ExpectedError = FString::Printf(TEXT("Failed to render thumbnail for: %s"), *Cube->GetPathName());

	// The capture runs on the core ticker, which only ticks between latent commands.
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Outcome, ExpectedError, StartTime = FPlatformTime::Seconds()]()
	{
		if (Outcome->CallCount == 0)
		{
			if (FPlatformTime::Seconds() - StartTime < 10.0)
			{
				return false;
			}
			AddError(TEXT("AssetThumbnail without rendering did not call OnComplete within 10 seconds."));
			return true;
		}
		TestEqual(TEXT("AssetThumbnail without rendering calls OnComplete once"), Outcome->CallCount, 1);
		TestEqual(TEXT("AssetThumbnail without rendering delivers no results"), Outcome->ResultCount, 0);
		TestEqual(TEXT("AssetThumbnail without rendering reports that the render failed"), Outcome->Error, ExpectedError);
		return true;
	}));
	return true;
}

// ---------------------------------------------------------------------------
// Console commands
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsIndexStatsEmptyTest,
	"System.SemanticSearch.Commands.IndexStatsReportsEmptyIndex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsIndexStatsEmptyTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, CaptureAndCommandsTestBasicShapesFolder());
	const FCaptureAndCommandsTestLogCapture LogCapture;

	const FSemanticSearchIndexStats Stats = Fixture.GetIndex().GetCachedIndexStats();
	TestTrue(TEXT("The fixture index is initialized"), Stats.bIsInitialized);
	TestEqual(TEXT("The fixture index is empty"), Stats.VectorCount, 0);
	const int32 Total = CaptureAndCommandsTestCountFolderAssets(TEXT("/Engine/BasicShapes"));
	TestTrue(TEXT("The indexed folder holds assets"), Total > 0);

	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.IndexStats"), TArray<FString>()))
	{
		return false;
	}
	const FString Expected = CaptureAndCommandsTestIndexStatsLine(0, Total, 0, Stats.Dimension);
	TestTrue(TEXT("IndexStats reports the folder assets as not indexed"), LogCapture.WaitForLineContaining(Expected));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsIndexStatsNoFoldersTest,
	"System.SemanticSearch.Commands.IndexStatsWithoutIndexedFolders",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsIndexStatsNoFoldersTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, TArray<FDirectoryPath>());
	const FCaptureAndCommandsTestLogCapture LogCapture;
	const FSemanticSearchIndexStats Stats = Fixture.GetIndex().GetCachedIndexStats();

	AddExpectedMessagePlain(TEXT("no indexed paths configured"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.IndexStats"), TArray<FString>()))
	{
		return false;
	}
	const FString Expected = CaptureAndCommandsTestIndexStatsLine(Stats.VectorCount, 0, 0, Stats.Dimension);
	TestTrue(TEXT("IndexStats reports no folder assets"), LogCapture.WaitForLineContaining(Expected));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsIndexStatsUnloadedTest,
	"System.SemanticSearch.Commands.IndexStatsWithoutIndex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsIndexStatsUnloadedTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, CaptureAndCommandsTestBasicShapesFolder());
	const FCaptureAndCommandsTestLogCapture LogCapture;

	// The fixture restores the index state on scope exit.
	Fixture.GetIndex().Unload();
	if (!TestFalse(TEXT("The unloaded index reports itself uninitialized"), Fixture.GetIndex().GetCachedIndexStats().bIsInitialized))
	{
		return false;
	}

	AddExpectedMessagePlain(TEXT("No vector index is registered."), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.IndexStats"), TArray<FString>()))
	{
		return false;
	}
	TestFalse(TEXT("IndexStats prints no summary without an index"), LogCapture.HasLineContaining(TEXT("Folder assets:")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsIndexStatsCountsTest,
	"System.SemanticSearch.Commands.IndexStatsCountsIndexedAssets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsIndexStatsCountsTest::RunTest(const FString& Parameters)
{
	const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
	{
		return false;
	}
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	// Keeps the /Engine fixture asset resident where the editor's rules hide it (UEFN).
	Fixture.ShowAllAssets();
	const TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, CaptureAndCommandsTestBasicShapesFolder());
	const FCaptureAndCommandsTestLogCapture LogCapture;

	Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("stats cube"));
	if (!TestTrue(TEXT("The added asset becomes resident"), Fixture.WaitForVectorCount(1)))
	{
		return false;
	}
	const int32 Total = CaptureAndCommandsTestCountFolderAssets(TEXT("/Engine/BasicShapes"));
	const int32 Dimension = Fixture.GetIndex().GetCachedIndexStats().Dimension;

	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.IndexStats"), TArray<FString>()))
	{
		return false;
	}
	const FString Expected = CaptureAndCommandsTestIndexStatsLine(1, Total, 1, Dimension);
	TestTrue(TEXT("IndexStats counts the indexed folder asset"), LogCapture.WaitForLineContaining(Expected));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsTestSearchUsageTest,
	"System.SemanticSearch.Commands.TestSearchWithoutQueryPrintsUsage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsTestSearchUsageTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	const FScopedModuleEmbeddingProvider ScopedProvider(Provider);

	AddExpectedMessagePlain(TEXT("Usage: SemanticSearch.TestSearch <query text> [K=10]"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.TestSearch"), TArray<FString>()))
	{
		return false;
	}
	TestEqual(TEXT("TestSearch without a query requests no embedding"), Provider->EmbeddingRequestCount.load(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsTestSearchResultsTest,
	"System.SemanticSearch.Commands.TestSearchPrintsResults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsTestSearchResultsTest::RunTest(const FString& Parameters)
{
	const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
	{
		return false;
	}
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	// Keeps the /Engine fixture asset resident where the editor's rules hide it (UEFN).
	Fixture.ShowAllAssets();
	const TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, CaptureAndCommandsTestBasicShapesFolder());

	Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("search cube"));
	if (!TestTrue(TEXT("The added asset becomes resident"), Fixture.WaitForVectorCount(1)))
	{
		return false;
	}
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	// Swapping the provider cancels indexing, which reapplies the shipped index; the Flat fixture has no shipped codebook.
	AddExpectedMessagePlain(TEXT("Ignoring shipped index"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
#endif
	const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	const FScopedModuleEmbeddingProvider ScopedProvider(Provider);
	const FCaptureAndCommandsTestLogCapture LogCapture;

	// A trailing number is the result count, the rest is the query.
	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.TestSearch"), TArray<FString>{TEXT("cube"), TEXT("1")}))
	{
		return false;
	}
	TestTrue(TEXT("TestSearch reads a trailing number as the result count"), LogCapture.HasLineContaining(TEXT("Searching for: \"cube\" (K=1)")));
	TestTrue(TEXT("TestSearch prints the asset path of the match"), LogCapture.WaitForLineContaining(TEXT("/Engine/BasicShapes/Cube.Cube")));
	TestTrue(TEXT("TestSearch prints the result count"), LogCapture.HasLineContaining(TEXT("Top 1 results:")));
	TestEqual(TEXT("TestSearch embeds the query once with the module's provider"), Provider->EmbeddingRequestCount.load(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsAddAfterCancelTest,
	"System.SemanticSearch.Commands.AddAfterCancelIndexingBecomesResident",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsAddAfterCancelTest::RunTest(const FString& Parameters)
{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	// The cooked editor's visibility rules can hide the /Engine fixture asset, so it never becomes resident.
	AddInfo(TEXT("Skipped in the cooked editor: the fixture asset may not be visible there."));
	return true;
#else
	const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
	const FAssetData Cone = GetBasicShapeAsset(TEXT("Cone"));
	if (!TestTrue(TEXT("The fixture assets are registered"), Cube.IsValid() && Cone.IsValid()))
	{
		return false;
	}
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, CaptureAndCommandsTestBasicShapesFolder());

	Fixture.Add(Cone, {0.0f, 1.0f}, TEXT("cancel cone"));
	if (!TestTrue(TEXT("The asset added before the cancel becomes resident"), Fixture.WaitForVectorCount(1)))
	{
		return false;
	}

	// The cancel's discard request is usually still queued here, so the add can land in the same consumer batch.
	ISemanticSearchModule::Get().CancelIndexing();
	Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("cancel cube"));
	TestTrue(TEXT("An add queued after the cancel becomes resident"), Fixture.WaitForVectorCount(2));
	return true;
#endif
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsOtherUsageTest,
	"System.SemanticSearch.Commands.CommandsWithoutArgumentsPrintUsage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsOtherUsageTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	const FScopedModuleEmbeddingProvider ScopedProvider(Provider);

	AddExpectedMessagePlain(TEXT("Usage: SemanticSearch.TestCaption <image_file_path>"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.TestCaption"), TArray<FString>());
	AddExpectedMessagePlain(TEXT("Usage: SemanticSearch.ShowAssetCaption <asset object path>"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.ShowAssetCaption"), TArray<FString>());
	AddExpectedMessagePlain(TEXT("SequenceToVideo: missing <inDir> argument"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.CaptureVisuals.SequenceToVideo"), TArray<FString>());

	TestEqual(TEXT("Commands without arguments request no caption"), Provider->CaptionRequestCount.load(), 0);
	TestEqual(TEXT("Commands without arguments request no embedding"), Provider->EmbeddingRequestCount.load(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsTestEmbeddingTest,
	"System.SemanticSearch.Commands.TestEmbeddingPrintsTheEmbedding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsTestEmbeddingTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	const TSharedRef<FString> EmbeddedText = MakeShared<FString>();
	Provider->MakeEmbedding = [EmbeddedText](FStringView Text)
	{
		*EmbeddedText = FString(Text);
		FEmbeddingResponse Response;
		Response.Embedding = {0.25f, -0.5f};
		Response.ModelVersion = TEXT("test-model");
		return Response;
	};
	const FScopedModuleEmbeddingProvider ScopedProvider(Provider);
	const FCaptureAndCommandsTestLogCapture LogCapture;

	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.TestEmbedding"), TArray<FString>{TEXT("red"), TEXT("chair")}))
	{
		return false;
	}
	TestEqual(TEXT("TestEmbedding embeds once with the module's provider"), Provider->EmbeddingRequestCount.load(), 1);
	TestEqual(TEXT("TestEmbedding joins its arguments into the text"), *EmbeddedText, FString(TEXT("red chair")));
	TestTrue(TEXT("TestEmbedding prints the text"), LogCapture.HasLineContaining(TEXT("Generating embedding for: \"red chair\"")));
	TestTrue(TEXT("TestEmbedding prints the dimension"), LogCapture.WaitForLineContaining(TEXT("Embedding: 2 dimensions")));
	TestTrue(TEXT("TestEmbedding prints the model"), LogCapture.HasLineContaining(TEXT("Model: test-model")));
	TestTrue(TEXT("TestEmbedding prints the first values"), LogCapture.HasLineContaining(TEXT("First 2 values: [0.250000, -0.500000, ...]")));

	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.TestEmbedding"), TArray<FString>()))
	{
		return false;
	}
	TestEqual(TEXT("TestEmbedding without arguments embeds once more"), Provider->EmbeddingRequestCount.load(), 2);
	TestEqual(TEXT("TestEmbedding without arguments embeds its sample text"), *EmbeddedText, FString(TEXT("A red wooden chair with four legs")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsTestCaptionTest,
	"System.SemanticSearch.Commands.TestCaptionCaptionsAnImageFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsTestCaptionTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const FCaptureAndCommandsTestTempDirectory Directory;
	const FString ImagePath = Directory.GetFilePath(TEXT("caption.png"));
	const TArray<uint8> Image = CaptureAndCommandsTestMakePNG(4, 4, FColor::Red);
	if (!TestTrue(TEXT("The test image is written"), !Image.IsEmpty() && FFileHelper::SaveArrayToFile(Image, *ImagePath)))
	{
		return false;
	}

	const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	const TSharedRef<TArray<FString>> SeenMedia = MakeShared<TArray<FString>>();
	Provider->MakeCaption = [SeenMedia](const FCaptionRequest& Request)
	{
		for (const FAssetMedia& Media : Request.AssetMedia)
		{
			SeenMedia->Add(FString::Printf(TEXT("%s, %d bytes"), *Media.MimeType, Media.Data.Num()));
		}
		FCaptionResponse Response;
		Response.Caption = TEXT("a red square");
		Response.Keywords = {TEXT("red"), TEXT("square")};
		return Response;
	};
	const FScopedModuleEmbeddingProvider ScopedProvider(Provider);
	const FCaptureAndCommandsTestLogCapture LogCapture;

	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.TestCaption"), TArray<FString>{ImagePath}))
	{
		return false;
	}
	const FString ExpectedMedia = FString::Printf(TEXT("image/png, %d bytes"), Image.Num());
	TestEqual(TEXT("TestCaption sends one caption request"), Provider->CaptionRequestCount.load(), 1);
	if (TestEqual(TEXT("TestCaption sends one media item"), SeenMedia->Num(), 1))
	{
		TestEqual(TEXT("TestCaption sends the file's bytes as a PNG"), (*SeenMedia)[0], ExpectedMedia);
	}
	TestTrue(TEXT("TestCaption prints what it sends"), LogCapture.HasLineContaining(FString::Printf(TEXT("Sending caption request (%s)..."), *ExpectedMedia)));
	TestTrue(TEXT("TestCaption prints the caption"), LogCapture.WaitForLineContaining(TEXT("Caption: a red square")));
	TestTrue(TEXT("TestCaption prints the keywords"), LogCapture.HasLineContaining(TEXT("Keywords: red, square")));

	AddExpectedMessagePlain(TEXT("File not found:"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.TestCaption"), TArray<FString>{Directory.GetFilePath(TEXT("missing.png"))}))
	{
		return false;
	}
	TestEqual(TEXT("TestCaption with a missing file sends no request"), Provider->CaptionRequestCount.load(), 1);
	return true;
}

/** The folder CaptureSelectedAssets writes its timestamped output folders into. */
static FString CaptureAndCommandsTestCaptureRoot()
{
	return FPaths::ProjectSavedDir() / TEXT("SemanticSearchCapture");
}

/** The names of the folders directly under the capture root. */
static TArray<FString> CaptureAndCommandsTestCaptureFolders()
{
	TArray<FString> Folders;
	IFileManager::Get().FindFiles(Folders, *(CaptureAndCommandsTestCaptureRoot() / TEXT("*")), false, true);
	return Folders;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsCaptureUnknownAssetTest,
	"System.SemanticSearch.Commands.CaptureSelectedAssetsWithUnknownAssetCapturesNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsCaptureUnknownAssetTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	const FScopedModuleEmbeddingProvider ScopedProvider(Provider);
	const int32 FolderCount = CaptureAndCommandsTestCaptureFolders().Num();

	AddExpectedMessagePlain(TEXT("--Assets entry '/Game/SemanticSearchTests/DoesNotExist.DoesNotExist' not found"),
		ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("no assets selected"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.CaptureVisuals.CaptureSelectedAssets"),
		TArray<FString>{TEXT("--Assets=/Game/SemanticSearchTests/DoesNotExist.DoesNotExist"), TEXT("--WithCaption")}))
	{
		return false;
	}
	TestEqual(TEXT("An unknown asset creates no output folder"), CaptureAndCommandsTestCaptureFolders().Num(), FolderCount);
	TestEqual(TEXT("An unknown asset requests no caption"), Provider->CaptionRequestCount.load(), 0);
	return true;
}

/** What the CaptureSelectedAssets caption test waits on; the latent command holds it after RunTest returns. */
struct FCaptureAndCommandsTestCaptureCommandRun
{
	TOptional<FScopedSemanticSearchIndexFixture> Fixture;
	TSharedPtr<FTestEmbeddingProvider> Provider;
	TOptional<FScopedModuleEmbeddingProvider> ScopedProvider;
	FString OutputFolder;
	bool bDeleteCaptureRoot = false;
	int32 ExpectedImageCount = 0;
	double StartTime = 0.0;

	/** Undoes the overrides and deletes the folders the command created. */
	void Finish()
	{
		ScopedProvider.Reset();
		Fixture.Reset();
		if (!OutputFolder.IsEmpty())
		{
			IFileManager::Get().DeleteDirectory(*OutputFolder, false, true);
		}
		if (bDeleteCaptureRoot)
		{
			IFileManager::Get().DeleteDirectory(*CaptureAndCommandsTestCaptureRoot(), false, true);
		}
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchCaptureAndCommandsCaptureWithCaptionTest,
	"System.SemanticSearch.Commands.CaptureSelectedAssetsCaptionsAThumbnail",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchCaptureAndCommandsCaptureWithCaptionTest::RunTest(const FString& Parameters)
{
	const FAssetData CubeData = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The Cube fixture asset is registered"), CubeData.IsValid()) || SkipIfAssetsHidden(*this, {CubeData}))
	{
		return true;
	}

	const TSharedRef<FCaptureAndCommandsTestCaptureCommandRun> Run = MakeShared<FCaptureAndCommandsTestCaptureCommandRun>();
	Run->Fixture.Emplace(*this);
	if (!Run->Fixture->IsReady())
	{
		return false;
	}
	Run->Provider = MakeShared<FTestEmbeddingProvider>(Run->Fixture->GetDimension());
	Run->ScopedProvider.Emplace(Run->Provider.ToSharedRef());

	// The command sends the saved package thumbnail, if any, and the rendered one, which fails without rendering.
	FAssetMedia PackageThumbnail;
	FString PackageThumbnailError;
	const bool bHasPackageThumbnail = LoadPackageThumbnail(CubeData, PackageThumbnail, PackageThumbnailError);
	const bool bCanRender = FApp::CanEverRender();
	Run->ExpectedImageCount = (bHasPackageThumbnail ? 1 : 0) + (bCanRender ? 1 : 0);
	if (!bCanRender)
	{
		AddExpectedMessagePlain(TEXT("Cube rendered thumbnail failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	}

	const bool bCaptureRootExisted = IFileManager::Get().DirectoryExists(*CaptureAndCommandsTestCaptureRoot());
	const TArray<FString> FoldersBefore = CaptureAndCommandsTestCaptureFolders();
	if (!CaptureAndCommandsTestExecuteCommand(*this, TEXT("SemanticSearch.CaptureVisuals.CaptureSelectedAssets"),
		TArray<FString>{TEXT("--Assets=/Engine/BasicShapes/Cube.Cube"), TEXT("--WithCaption"), TEXT("--OnlyThumbnail")}))
	{
		return false;
	}
	for (const FString& Folder : CaptureAndCommandsTestCaptureFolders())
	{
		if (!FoldersBefore.Contains(Folder))
		{
			Run->OutputFolder = CaptureAndCommandsTestCaptureRoot() / Folder;
		}
	}
	Run->bDeleteCaptureRoot = !bCaptureRootExisted;
	// Output folders are named by the second, so a run that reused an existing folder can't be told apart from it.
	if (!TestFalse(TEXT("The command creates a new output folder"), Run->OutputFolder.IsEmpty()))
	{
		return false;
	}
	Run->StartTime = FPlatformTime::Seconds();

	// The thumbnail capture runs on the core ticker, which only ticks between latent commands.
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Run]()
	{
		const FString MetadataPath = Run->OutputFolder / TEXT("Asset_0_Cube") / TEXT("thumbnail") / TEXT("metadata.json");
		if (!IFileManager::Get().FileExists(*MetadataPath))
		{
			if (FPlatformTime::Seconds() - Run->StartTime < 10.0)
			{
				return false;
			}
			AddError(TEXT("CaptureSelectedAssets did not write metadata.json within 10 seconds."));
			Run->Finish();
			return true;
		}

		FString Json;
		TSharedPtr<FJsonObject> Metadata;
		const bool bParsed = FFileHelper::LoadFileToString(Json, *MetadataPath)
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Metadata) && Metadata.IsValid();
		if (TestTrue(TEXT("metadata.json is a JSON object"), bParsed))
		{
			FString AssetPath;
			FString Caption;
			const TArray<TSharedPtr<FJsonValue>>* Images = nullptr;
			double EmbeddingDimension = 0.0;
			TestTrue(TEXT("metadata.json names the asset"), Metadata->TryGetStringField(TEXT("AssetPath"), AssetPath) && AssetPath == TEXT("/Engine/BasicShapes/Cube.Cube"));
			TestTrue(TEXT("metadata.json holds the provider's caption"), Metadata->TryGetStringField(TEXT("Caption"), Caption) && Caption == TEXT("test caption"));
			if (TestTrue(TEXT("metadata.json lists the saved images"), Metadata->TryGetArrayField(TEXT("Images"), Images)))
			{
				TestEqual(TEXT("metadata.json lists the package thumbnail and the rendered thumbnail that exist"), Images->Num(), Run->ExpectedImageCount);
			}
			TestTrue(TEXT("metadata.json records the caption's embedding"), Metadata->TryGetNumberField(TEXT("EmbeddingDimension"), EmbeddingDimension)
				&& int32(EmbeddingDimension) == Run->Fixture->GetDimension());
		}
		TestEqual(TEXT("The command captions the asset once"), Run->Provider->CaptionRequestCount.load(), 1);
		TestEqual(TEXT("The command embeds the caption once"), Run->Provider->EmbeddingRequestCount.load(), 1);
		Run->Finish();
		return true;
	}));
	return true;
}
}

#endif // WITH_DEV_AUTOMATION_TESTS
