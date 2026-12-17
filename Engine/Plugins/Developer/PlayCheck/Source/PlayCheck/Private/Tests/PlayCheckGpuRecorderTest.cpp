// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/EngineCustomTimeStep.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "PlayCheckCaptureTypes.h"
#include "PlayCheckConsoleCommands.h"
#include "PlayCheckMp4Decoder.h"
#include "PlayCheckMp4Encoder.h"
#include "PlayCheckRealtimeRecorder.h"
#include "RenderingThread.h"
#include "Tests/PlayCheckCaptureTestHelpers.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

// Fixed and Dilation captures under capture.GpuRecorder 1, filmed in a world with no viewport: each frame reaches the
// run's recorder as its viewport's draw would deliver it, using a texture upload and the shared VP9 path.
namespace PlayCheckGpuRecorderTest
{
	using namespace PlayCheckCaptureTestHelpers;

	constexpr EAutomationTestFlags CpuFlags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;
	constexpr EAutomationTestFlags Flags = CpuFlags | EAutomationTestFlags::NonNullRHI;
	const FIntPoint FrameSize(Width, Height);

	// A recorder run, unless a test turns it off.
	struct FRecorderRunSpec : FRunSpec
	{
		FRecorderRunSpec() { bRecorder = true; }
	};

	bool FilmRun(FAutomationTestBase& Test, const FString& Tag, const int32 FrameCount, FFilmedRun& OutRun, const FRunSpec& Spec = FRecorderRunSpec())
	{
		return FilmNumberedRun(Test, Tag, FrameSize, FrameCount, nullptr, OutRun, Spec);
	}

	TArray<int32> MakeFrameRange(const int32 Count)
	{
		TArray<int32> Frames;
		for (int32 Frame = 0; Frame < Count; ++Frame)
		{
			Frames.Add(Frame);
		}
		return Frames;
	}

	// The lines of a JSON-lines file, each parsed; a line that does not parse is a null entry.
	TArray<TSharedPtr<FJsonObject>> LoadJsonLines(const FString& Path)
	{
		TArray<TSharedPtr<FJsonObject>> Lines;
		FString Text;
		FFileHelper::LoadFileToString(Text, *Path);
		TArray<FString> TextLines;
		Text.ParseIntoArrayLines(TextLines, /*bCullEmpty=*/true);
		for (const FString& TextLine : TextLines)
		{
			TSharedPtr<FJsonObject> Line;
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(TextLine), Line);
			Lines.Add(MoveTemp(Line));
		}
		return Lines;
	}

	void DeleteRun(const FString& Tag)
	{
		IFileManager::Get().DeleteDirectory(*(FPaths::ProjectSavedDir() / TEXT("Capture") / Tag), /*RequireExists=*/false, /*Tree=*/true);
	}

	TArray<FString> ReadStringArray(const FJsonObject& Object, const TCHAR* const Field)
	{
		TArray<FString> Strings;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Object.TryGetArrayField(Field, Values))
		{
			for (const TSharedPtr<FJsonValue>& Value : *Values)
			{
				Strings.Add(Value->AsString());
			}
		}
		return Strings;
	}

	int32 ReadInt(const FJsonObject& Object, const TCHAR* const Field)
	{
		int32 Value = INDEX_NONE;
		Object.TryGetNumberField(Field, Value);
		return Value;
	}

	// The names of Object's fields, sorted.
	TArray<FString> ListFields(const FJsonObject& Object)
	{
		TArray<FString> Fields;
		for (const auto& Field : Object.Values)
		{
			Fields.Emplace(*Field.Key);
		}
		Fields.Sort();
		return Fields;
	}

	FString DescribeFrames(const TArray<int32>& Frames)
	{
		return FString::JoinBy(Frames, TEXT(","), [](const int32 Frame) { return FString::FromInt(Frame); });
	}

	// The run's mp4, rows and frame index agree: Frames lists the frame number each mp4 frame shows, in order. The mp4
	// holds them, pixels and all; frame_timings[] has their rows, each naming its frame's PNG and its mp4 frame; and
	// mp4_frames.jsonl has their lines.
	void CheckMp4HoldsFrames(FAutomationTestBase& Test, const FFilmedRun& Run, const TArray<int32>& Frames, const FIntPoint Size)
	{
		const FString& Tag = Run.Result.Tag;
		Test.TestEqual(TEXT("forced software uses the shared VP9 encoder"), Run.Manifest->GetStringField(TEXT("mp4_codec_used")), FString(TEXT("vp9")));
		Test.TestEqual(FString::Printf(TEXT("%s: mp4_status"), *Tag), Run.Result.Mp4Status, FString(TEXT("ok")));
		Test.TestEqual(FString::Printf(TEXT("%s: frames the result counts"), *Tag), Run.Result.FrameCount, Frames.Num());
		Test.TestTrue(TEXT("MP4 contains data"), IFileManager::Get().FileSize(*Run.Mp4Path()) > 0);
		if (IsPlayCheckMediaFoundationAvailable())
		{
			Test.TestEqual(FString::Printf(TEXT("%s: samples in the mp4"), *Tag), ReadPlayCheckMp4Samples(Run.Mp4Path()).Num(), Frames.Num());
			const FReadFrames Read = ReadFramesOnWorker(Run.Mp4Path(), MakeFrameRange(Frames.Num()), Size);
			Test.TestTrue(FString::Printf(TEXT("%s: the mp4 decodes (%s)"), *Tag, *Read.OpenError), Read.OpenError.IsEmpty());
			Test.TestEqual(FString::Printf(TEXT("%s: the mp4's frames show the frames filmed, in order (%s; shown: %s)"), *Tag, *DescribeFrames(Frames), *DescribeFrames(Read.Numbers)),
				Read.Numbers, Frames);
		}

		Test.TestEqual(FString::Printf(TEXT("%s: delivered_frames"), *Tag), ReadInt(*Run.Manifest, TEXT("delivered_frames")), Frames.Num());
		Test.TestEqual(FString::Printf(TEXT("%s: mp4_frame_count"), *Tag), ReadInt(*Run.Manifest, TEXT("mp4_frame_count")), Frames.Num());
		const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
		if (Test.TestTrue(FString::Printf(TEXT("%s: the manifest holds frame_timings"), *Tag), Run.Manifest->TryGetArrayField(TEXT("frame_timings"), Rows))
			&& Test.TestEqual(FString::Printf(TEXT("%s: frame_timings[] rows"), *Tag), Rows->Num(), Frames.Num()))
		{
			for (int32 Mp4Frame = 0; Mp4Frame < Frames.Num(); ++Mp4Frame)
			{
				const TSharedPtr<FJsonObject> Row = (*Rows)[Mp4Frame]->AsObject();
				Test.TestEqual(FString::Printf(TEXT("%s: row %d names its frame's PNG"), *Tag, Mp4Frame), Row->GetStringField(TEXT("file")), Run.FrameName(Frames[Mp4Frame]));
				Test.TestEqual(FString::Printf(TEXT("%s: row %d names its mp4 frame"), *Tag, Mp4Frame), ReadInt(*Row, TEXT("mp4_frame")), Mp4Frame);
			}
		}
		FString IndexName;
		if (Test.TestTrue(FString::Printf(TEXT("%s: mp4_frames_path names the index"), *Tag), Run.Manifest->TryGetStringField(TEXT("mp4_frames_path"), IndexName)))
		{
			const TArray<TSharedPtr<FJsonObject>> Lines = LoadJsonLines(Run.Directory / IndexName);
			if (Test.TestEqual(FString::Printf(TEXT("%s: lines in %s"), *Tag, *IndexName), Lines.Num(), Frames.Num()))
			{
				for (int32 Mp4Frame = 0; Mp4Frame < Frames.Num(); ++Mp4Frame)
				{
					Test.TestTrue(FString::Printf(TEXT("%s: index line %d is mp4 frame %d"), *Tag, Mp4Frame, Mp4Frame),
						Lines[Mp4Frame].IsValid() && ReadInt(*Lines[Mp4Frame], TEXT("mp4_frame")) == Mp4Frame);
				}
			}
		}
	}

	// A JSON value as text, with the run's own names taken out so two runs' values compare.
	FString DescribeJsonValue(const TSharedPtr<FJsonValue>& Value, const FFilmedRun& Run)
	{
		if (!Value.IsValid())
		{
			return TEXT("<absent>");
		}
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Value, FString(), Writer);
		Writer->Close();
		const TSharedPtr<FJsonObject>* FilmedPlayer = nullptr;
		FString World;
		if (Run.Manifest->TryGetObjectField(TEXT("filmed_player"), FilmedPlayer) && (*FilmedPlayer)->TryGetStringField(TEXT("world"), World) && !World.IsEmpty())
		{
			Text.ReplaceInline(*World, TEXT("<world>"));
		}
		return Text.Replace(*Run.Result.RunTimestamp, TEXT("<run>")).Replace(*Run.Result.Tag, TEXT("<tag>"));
	}

	// The engine's custom time step and fixed-step flags, which a capture leaves as it found them.
	struct FEngineTimeStepState
	{
		const UEngineCustomTimeStep* TimeStep = GEngine->GetCustomTimeStep();
		bool bUseFixedTimeStep = FApp::UseFixedTimeStep();
		double FixedDeltaTime = FApp::GetFixedDeltaTime();

		bool operator==(const FEngineTimeStepState&) const = default;
	};
}

// A Fixed capture's mp4 shows frame n at exactly n / playback rate, whatever Every and the rate are, and holds every
// frame with its row and its index line.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckGpuRecorderFixedTimesTest,
	"PlayCheck.GpuRecorder.FixedFramesAreTimedExactly", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckGpuRecorderFixedTimesTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (PLATFORM_WINDOWS && !IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	struct FCase
	{
		const TCHAR* Tag;
		int32 FixedFps;
		int32 Every;
		int32 PlaybackFps;
		// The rate the mp4 plays at: FixedFps / Every, or PlaybackFps when asked.
		int32 ExpectedFps;
	};
	const FCase Cases[] =
	{
		{ TEXT("playcheck_recorder_fixed_30_1"), 30, 1, 0, 30 },
		{ TEXT("playcheck_recorder_fixed_30_2"), 30, 2, 0, 15 },
		{ TEXT("playcheck_recorder_fixed_30_1_at_10"), 30, 1, 10, 10 },
	};
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, static_cast<int32>(UE_ARRAY_COUNT(Cases)));
	constexpr int32 FrameCount = 18;
	for (const FCase& Case : Cases)
	{
		ON_SCOPE_EXIT { DeleteRun(Case.Tag); };
		FRecorderRunSpec Spec;
		Spec.FixedFps = Case.FixedFps;
		Spec.Every = Case.Every;
		Spec.PlaybackFps = Case.PlaybackFps;
		FFilmedRun Run;
		if (!FilmRun(*this, Case.Tag, FrameCount, Run, Spec))
		{
			return false;
		}
		TestTrue(FString::Printf(TEXT("%s: the run succeeded (%s)"), Case.Tag, *Run.Result.FailureReason), Run.Result.bSuccess);
		CheckMp4HoldsFrames(*this, Run, MakeFrameRange(FrameCount), FrameSize);
		TestEqual(FString::Printf(TEXT("%s: playback_fps_used"), Case.Tag), ReadInt(*Run.Manifest, TEXT("playback_fps_used")), Case.ExpectedFps);
		TestEqual(FString::Printf(TEXT("%s: nothing is missing"), Case.Tag), ReadStringArray(*Run.Manifest, TEXT("missing_frames")).Num(), 0);

		const TArray<FPlayCheckMp4Sample> Samples = ReadPlayCheckMp4Samples(Run.Mp4Path());
		const TArray<TSharedPtr<FJsonObject>> Lines = LoadJsonLines(Run.Directory / TEXT("mp4_frames.jsonl"));
		for (int32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			// n / fps to the nearest 100 ns, so an error that grew with n would show.
			const int64 ExpectedHns = (static_cast<int64>(Frame) * 10000000 + Case.ExpectedFps / 2) / Case.ExpectedFps;
			if (Samples.IsValidIndex(Frame))
			{
				TestEqual(FString::Printf(TEXT("%s: mp4 frame %d is shown at %d/%d s, in 100 ns units"), Case.Tag, Frame, Frame, Case.ExpectedFps), Samples[Frame].TimeHns, ExpectedHns);
			}
			double IndexSeconds = -1.0;
			TestTrue(FString::Printf(TEXT("%s: index line %d gives that time"), Case.Tag, Frame),
				Lines.IsValidIndex(Frame) && Lines[Frame].IsValid() && Lines[Frame]->TryGetNumberField(TEXT("mp4_time_seconds"), IndexSeconds)
					&& FMath::Abs(IndexSeconds - static_cast<double>(Frame) / Case.ExpectedFps) < 1.0e-6);
		}
	}
	return true;
}

// A Dilation capture's mp4 shows each frame when it was drawn: unevenly spaced frames keep their spacing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckGpuRecorderDilationTimesTest,
	"PlayCheck.GpuRecorder.DilationFramesKeepTheirOwnTimes", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckGpuRecorderDilationTimesTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const FString Tag = TEXT("playcheck_recorder_dilation");
	ON_SCOPE_EXIT { DeleteRun(Tag); };
	constexpr int32 FrameCount = 12;
	// Every third frame comes after a long gap; the others are drawn back to back, and shown 2 ms apart at the least.
	const auto Gap = [](const int32 Frame) { return Frame % 3 == 0 ? 0.120 : 0.0; };
	constexpr double MinStepSeconds = 0.002;

	FRecorderRunSpec Spec;
	Spec.bFixed = false;
	Spec.SleepBeforeFrame = Gap;
	FFilmedRun Run;
	if (!FilmRun(*this, Tag, FrameCount, Run, Spec))
	{
		return false;
	}
	TestTrue(FString::Printf(TEXT("the run succeeded (%s)"), *Run.Result.FailureReason), Run.Result.bSuccess);
	CheckMp4HoldsFrames(*this, Run, MakeFrameRange(FrameCount), FrameSize);
	TestEqual(TEXT("timing_mode"), Run.Manifest->GetStringField(TEXT("timing_mode")), FString(TEXT("dilation")));
	const TArray<FPlayCheckMp4Sample> Samples = ReadPlayCheckMp4Samples(Run.Mp4Path());
	const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
	if (TestEqual(TEXT("samples in the mp4"), Samples.Num(), FrameCount) && TestTrue(TEXT("rows"), Run.Manifest->TryGetArrayField(TEXT("frame_timings"), Rows) && Rows->Num() == FrameCount))
	{
		TestEqual(TEXT("the mp4 starts at 0"), Samples[0].TimeHns, static_cast<int64>(0));
		const double FirstWallClock = (*Rows)[0]->AsObject()->GetNumberField(TEXT("wall_clock_time"));
		for (int32 Frame = 1; Frame < FrameCount; ++Frame)
		{
			const double StepSeconds = static_cast<double>(Samples[Frame].TimeHns - Samples[Frame - 1].TimeHns) / 1.0e7;
			// In order, a tick of the mp4's clock allowed on the smallest step; a gap keeps at least half its length,
			// whatever the timer and the machine's load did to it.
			TestTrue(FString::Printf(TEXT("frame %d follows frame %d by 2 ms at the least, and by over half of the %.0f ms it was drawn after it (%.2f ms)"), Frame, Frame - 1, Gap(Frame) * 1000.0, StepSeconds * 1000.0),
				StepSeconds > FMath::Max(Gap(Frame) / 2.0, MinStepSeconds - 0.0001));
			const double WallSeconds = (*Rows)[Frame]->AsObject()->GetNumberField(TEXT("wall_clock_time")) - FirstWallClock;
			TestTrue(FString::Printf(TEXT("frame %d is shown %.1f ms in, as its row's wall clock says (%.1f ms)"), Frame, static_cast<double>(Samples[Frame].TimeHns) / 1.0e4, WallSeconds * 1000.0),
				FMath::Abs(static_cast<double>(Samples[Frame].TimeHns) / 1.0e7 - WallSeconds) < Gap(3) / 2.0);
		}
	}
	return true;
}

// An encoder slower than the frames arrive is waited for: every frame is in the mp4, and the waits are counted.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckGpuRecorderSlowEncoderTest,
	"PlayCheck.GpuRecorder.SlowEncoderDropsNoFrame", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckGpuRecorderSlowEncoderTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const FString Tag = TEXT("playcheck_recorder_slow_encoder");
	ON_SCOPE_EXIT { DeleteRun(Tag); };
	constexpr int32 FrameCount = 30;
	FRecorderRunSpec Spec;
	// Frames arrive as fast as the test delivers them, so the encoder's queue fills after the first few.
	Spec.EncodeDelayMs = 40;
	FFilmedRun Run;
	if (!FilmRun(*this, Tag, FrameCount, Run, Spec))
	{
		return false;
	}
	TestTrue(FString::Printf(TEXT("the run succeeded (%s)"), *Run.Result.FailureReason), Run.Result.bSuccess);
	CheckMp4HoldsFrames(*this, Run, MakeFrameRange(FrameCount), FrameSize);
	TestEqual(TEXT("nothing is missing"), ReadStringArray(*Run.Manifest, TEXT("missing_frames")).Num(), 0);
	TestEqual(TEXT("frames the result counts missing"), Run.Result.MissingFrameCount, 0);
	TestTrue(FString::Printf(TEXT("frames waited for the encoder (capture_encoder_waits %d)"), ReadInt(*Run.Manifest, TEXT("capture_encoder_waits"))),
		ReadInt(*Run.Manifest, TEXT("capture_encoder_waits")) >= FrameCount / 2);
	TestTrue(FString::Printf(TEXT("the longest wait is about one encode (capture_encoder_longest_wait_ms %d)"), ReadInt(*Run.Manifest, TEXT("capture_encoder_longest_wait_ms"))),
		ReadInt(*Run.Manifest, TEXT("capture_encoder_longest_wait_ms")) >= Spec.EncodeDelayMs / 2 && ReadInt(*Run.Manifest, TEXT("capture_encoder_longest_wait_ms")) < 1000);
	const TArray<FPlayCheckMp4Sample> Samples = ReadPlayCheckMp4Samples(Run.Mp4Path());
	for (int32 Frame = 0; Frame < Samples.Num(); ++Frame)
	{
		TestEqual(FString::Printf(TEXT("mp4 frame %d is shown at %d/30 s though it waited"), Frame, Frame), Samples[Frame].TimeHns, (static_cast<int64>(Frame) * 10000000 + 15) / 30);
	}
	return true;
}

// A wait for the encoder that runs out loses its frame and those behind it until the encoder takes one again, and the
// run says so: each is listed missing with that reason, and the rows, the index and the mp4 hold the same frames.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckGpuRecorderWaitTimeoutTest,
	"PlayCheck.GpuRecorder.WaitThatRunsOutIsCountedAndListed", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckGpuRecorderWaitTimeoutTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	// One for each frame lost, however many that is.
	AddExpectedMessagePlain(TEXT("did not reach its recorder"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("the encoder refused or returned no packet for"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const FString Tag = TEXT("playcheck_recorder_wait_timeout");
	ON_SCOPE_EXIT { DeleteRun(Tag); };
	constexpr int32 FrameCount = 12;
	FRecorderRunSpec Spec;
	// Longer than a frame waits for the encoder, so the queue is still full when the first wait ends.
	Spec.EncodeDelayMs = 1300;
	FFilmedRun Run;
	if (!FilmRun(*this, Tag, FrameCount, Run, Spec))
	{
		return false;
	}
	TestTrue(FString::Printf(TEXT("the run succeeded with the frames it has (%s)"), *Run.Result.FailureReason), Run.Result.bSuccess);

	const TArray<FString> Missing = ReadStringArray(*Run.Manifest, TEXT("missing_frames"));
	TArray<int32> Filmed;
	for (int32 Frame = 0; Frame < FrameCount; ++Frame)
	{
		if (!Missing.Contains(Run.FrameName(Frame)))
		{
			Filmed.Add(Frame);
		}
	}
	TestTrue(FString::Printf(TEXT("some frames were lost and some filmed (%d missing of %d)"), Missing.Num(), FrameCount), Missing.Num() > 0 && Missing.Num() < FrameCount);
	TestEqual(TEXT("frames the result counts missing"), Run.Result.MissingFrameCount, Missing.Num());
	CheckMp4HoldsFrames(*this, Run, Filmed, FrameSize);

	const TSharedPtr<FJsonObject>* Reasons = nullptr;
	if (TestTrue(TEXT("the manifest gives the reasons"), Run.Manifest->TryGetObjectField(TEXT("missing_frame_reasons"), Reasons)))
	{
		TestEqual(TEXT("every missing frame was lost to a wait for the encoder that ran out"), ReadInt(**Reasons, TEXT("encoder_wait_timeout")), Missing.Num());
	}
	return true;
}

// The recorder is the path a capture takes unless capture.GpuRecorder is turned off.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckGpuRecorderDefaultTest,
	"PlayCheck.GpuRecorder.IsTheDefault", PlayCheckGpuRecorderTest::CpuFlags)

bool FPlayCheckGpuRecorderDefaultTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* const Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("capture.GpuRecorder"));
	if (TestNotNull(TEXT("capture.GpuRecorder exists"), Variable))
	{
		TestEqual(TEXT("its default"), Variable->GetDefaultValue(), FString(TEXT("1")));
	}
	return true;
}

// A capture leaves its mp4 and its manifest, with the recorder its frame index too, and no picture, on either path and
// whatever the deprecated Stills setting asks for; Auto and Sheets are each warned of once.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckGpuRecorderFilesTest,
	"PlayCheck.GpuRecorder.CaptureLeavesItsMp4AndManifestOnly", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckGpuRecorderFilesTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	struct FCase
	{
		const TCHAR* Tag;
		bool bRecorder;
		EPlayCheckCaptureStills Stills;
	};
	const FCase Cases[] =
	{
		{ TEXT("playcheck_files_recorder"), true, EPlayCheckCaptureStills::None },
		{ TEXT("playcheck_files_pngs"), false, EPlayCheckCaptureStills::None },
		{ TEXT("playcheck_files_recorder_auto"), true, EPlayCheckCaptureStills::Auto },
		{ TEXT("playcheck_files_pngs_sheets"), false, EPlayCheckCaptureStills::Sheets },
	};
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, static_cast<int32>(UE_ARRAY_COUNT(Cases)));
	AddExpectedMessagePlain(TEXT("Stills is deprecated and ignored"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	constexpr int32 FrameCount = 12;
	for (const FCase& Case : Cases)
	{
		const FString Tag = Case.Tag;
		const bool bRecorder = Case.bRecorder;
		ON_SCOPE_EXIT { DeleteRun(Tag); };
		FRunSpec Spec;
		Spec.bRecorder = bRecorder;
		Spec.Stills = Case.Stills;
		FFilmedRun Run;
		if (!FilmRun(*this, Tag, FrameCount, Run, Spec))
		{
			return false;
		}
		TestTrue(FString::Printf(TEXT("%s: the run succeeded with its mp4 (%s)"), *Tag, *Run.Result.FailureReason), Run.Result.bSuccess && Run.Result.Mp4Status == TEXT("ok"));
		TArray<FString> Expected = { TEXT("manifest.json"), Tag + TEXT(".mp4") };
		if (bRecorder)
		{
			Expected.Add(TEXT("mp4_frames.jsonl"));
			TestEqual(FString::Printf(TEXT("%s: frame PNGs on disk while filming"), *Tag), Run.FramePngsWhileFilming.Num(), 0);
		}
		Expected.Sort();
		TestEqual(FString::Printf(TEXT("%s: the files the run leaves (%s)"), *Tag, *FString::Join(ListFiles(Run.Directory), TEXT(","))), ListFiles(Run.Directory), Expected);
		TestTrue(FString::Printf(TEXT("%s: frames[] is an empty array"), *Tag),
			Run.Manifest->HasTypedField<EJson::Array>(TEXT("frames")) && ReadStringArray(*Run.Manifest, TEXT("frames")).IsEmpty());
		TestTrue(FString::Printf(TEXT("%s: stills_pixels is null"), *Tag), Run.Manifest->HasTypedField<EJson::Null>(TEXT("stills_pixels")));
		for (const TCHAR* const Gone : { TEXT("stills"), TEXT("contact_sheets"), TEXT("overview_sheet"), TEXT("sheet_grid"), TEXT("tile_size") })
		{
			TestFalse(FString::Printf(TEXT("%s: the manifest has no %s"), *Tag, Gone), Run.Manifest->HasField(Gone));
		}
	}
	return true;
}

// A run that films several players leaves a folder for each and the run's own manifest, and nothing made across them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckCapturePlayersFilesTest,
	"PlayCheck.Capture.SeveralPlayersLeaveTheirFoldersAndOneManifest", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckCapturePlayersFilesTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	const FString Tag = TEXT("playcheck_files_players");
	ON_SCOPE_EXIT { DeleteRun(Tag); };
	// The recorder films a viewport's own draws, and these draw nothing.
	FRunSpec Spec;
	Spec.Players = { 1, 2 };
	FFilmedRun Run;
	if (!FilmRun(*this, Tag, 6, Run, Spec))
	{
		return false;
	}
	TestTrue(FString::Printf(TEXT("the run succeeded (%s)"), *Run.Result.FailureReason), Run.Result.bSuccess);
	TestEqual(TEXT("players filmed"), Run.Result.Clients.Num(), Spec.Players.Num());
	TestTrue(TEXT("the run has no mp4 of its own"), Run.Result.Mp4Path.IsEmpty());
	TestEqual(TEXT("the run's mp4_status is its players'"), Run.Result.Mp4Status, FString(TEXT("ok")));
	TestEqual(TEXT("manifest_kind"), Run.Manifest->GetStringField(TEXT("manifest_kind")), FString(TEXT("multi_client")));
	TestFalse(TEXT("the manifest has no cross_client_grid"), Run.Manifest->HasField(TEXT("cross_client_grid")));
	TestFalse(TEXT("the manifest has no combined"), Run.Manifest->HasField(TEXT("combined")));
	TArray<FString> Expected;
	for (const int32 Player : Spec.Players)
	{
		const FString Folder = FString::Printf(TEXT("client_%d"), Player);
		Expected.Add(Folder / TEXT("manifest.json"));
		Expected.Add(Folder / (Tag + TEXT(".mp4")));
	}
	Expected.Add(TEXT("manifest.json"));
	TestEqual(TEXT("the run's files"), ListFiles(Run.Directory), Expected);
	return true;
}

// The same frames filmed without the recorder and with it leave manifests that differ in the fields listed here and
// in no other: a field a reader of the old manifest uses is there, with the same value unless this table says how it
// changed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckGpuRecorderManifestTest,
	"PlayCheck.GpuRecorder.ManifestDiffersFromTheOldPathAsListed", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckGpuRecorderManifestTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	const FString OldTag = TEXT("playcheck_recorder_manifest_old");
	const FString NewTag = TEXT("playcheck_recorder_manifest_new");
	ON_SCOPE_EXIT
	{
		DeleteRun(OldTag);
		DeleteRun(NewTag);
	};
	constexpr int32 FrameCount = 24;
	const FRunSpec OldSpec;
	const FRecorderRunSpec NewSpec;
	FFilmedRun Old;
	FFilmedRun New;
	if (!FilmRun(*this, OldTag, FrameCount, Old, OldSpec) || !FilmRun(*this, NewTag, FrameCount, New, NewSpec))
	{
		return false;
	}
	TestTrue(FString::Printf(TEXT("old: the run succeeded (%s)"), *Old.Result.FailureReason), Old.Result.bSuccess && Old.Result.Mp4Status == TEXT("ok"));
	TestTrue(FString::Printf(TEXT("new: the run succeeded (%s)"), *New.Result.FailureReason), New.Result.bSuccess && New.Result.Mp4Status == TEXT("ok"));

	// Readings of the moment, which no two runs share.
	const TSet<FString> Volatile = { TEXT("frame_timings"), TEXT("log_summary") };
	// Fields the recorder changes, with the value the recorder run has.
	const TMap<FString, FString> Changed =
	{
		{ TEXT("mp4_codec_used"), TEXT("\"vp9\"") },
		// One line per mp4 frame, as a Realtime run has.
		{ TEXT("mp4_frames_path"), TEXT("\"mp4_frames.jsonl\"") },
		{ TEXT("mp4_frame_count"), FString::FromInt(FrameCount) },
		// The recorder keys its mp4 by time, not by a fixed count of frames.
		{ TEXT("mp4_keyframe_interval_frames"), TEXT("null") },
		// No still was lost; the old path has no such count.
		{ TEXT("realtime_dropped_stills"), TEXT("0") },
		// The recorder's encoder dropped no frame and saw every copy complete.
		{ TEXT("realtime_encoder_dropped_frames"), TEXT("0") },
		{ TEXT("realtime_encoder_fence_timeouts"), TEXT("0") },
	};
	// Fields only the recorder run has; an empty value is a count of the moment, checked to be a number.
	const TMap<FString, FString> Added =
	{
		{ TEXT("gpu_recorder"), TEXT("true") },
		{ TEXT("capture_encoder_waits"), FString() },
		{ TEXT("capture_encoder_longest_wait_ms"), FString() },
	};
	// Present on both with a value of the moment: checked for presence here.
	const TSet<FString> ChangedPerRun = { TEXT("realtime_first_frame_wall_clock"), TEXT("capture_readback_waits"), TEXT("capture_readback_longest_wait_ms") };
	const int32 ReadbackWaits = ReadInt(*New.Manifest, TEXT("capture_readback_waits"));
	const int32 LongestReadbackMs = ReadInt(*New.Manifest, TEXT("capture_readback_longest_wait_ms"));
	TestTrue(TEXT("staging waits are included in push waits"), ReadbackWaits >= 0 && ReadbackWaits <= ReadInt(*New.Manifest, TEXT("capture_encoder_waits")));
	TestTrue(TEXT("staging wait duration matches count"), ReadbackWaits == 0 ? LongestReadbackMs == 0 : LongestReadbackMs > 0);
	TestTrue(TEXT("staging wait fits inside push wait"), LongestReadbackMs <= ReadInt(*New.Manifest, TEXT("capture_encoder_longest_wait_ms")));

	for (const FString& Field : ListFields(*Old.Manifest))
	{
		const TSharedPtr<FJsonValue> NewValue = New.Manifest->TryGetField(Field);
		if (!TestTrue(FString::Printf(TEXT("%s: the recorder run's manifest has the field"), *Field), NewValue.IsValid()) || Volatile.Contains(Field)
			|| ChangedPerRun.Contains(Field))
		{
			continue;
		}
		const FString OldText = DescribeJsonValue(Old.Manifest->TryGetField(Field), Old);
		const FString NewText = DescribeJsonValue(NewValue, New);
		if (const FString* const Expected = Changed.Find(Field))
		{
			TestEqual(FString::Printf(TEXT("%s: changed as listed (was %s)"), *Field, *OldText.Left(200)), NewText, *Expected);
		}
		else
		{
			TestEqual(FString::Printf(TEXT("%s: the same on both paths (old %s; new %s)"), *Field, *OldText.Left(300), *NewText.Left(300)), NewText, OldText);
		}
	}
	for (const FString& Field : ListFields(*New.Manifest))
	{
		if (Old.Manifest->HasField(Field))
		{
			continue;
		}
		const FString* const Expected = Added.Find(Field);
		if (TestNotNull(FString::Printf(TEXT("%s: a field only the recorder run has is one listed"), *Field), Expected))
		{
			TestTrue(FString::Printf(TEXT("%s: added as listed"), *Field),
				Expected->IsEmpty() ? New.Manifest->HasTypedField<EJson::Number>(Field) : DescribeJsonValue(New.Manifest->TryGetField(Field), New) == *Expected);
		}
	}
	for (const TPair<FString, FString>& AddedField : Added)
	{
		TestTrue(FString::Printf(TEXT("%s: the recorder run has the field listed as added"), *AddedField.Key), New.Manifest->HasField(AddedField.Key));
	}
	TestTrue(TEXT("realtime_first_frame_wall_clock: a number on the recorder run"), New.Manifest->HasTypedField<EJson::Number>(TEXT("realtime_first_frame_wall_clock")));

	// The rows: the same fields, row for row, each naming the same frame and mp4 frame.
	const TArray<TSharedPtr<FJsonValue>>* OldRows = nullptr;
	const TArray<TSharedPtr<FJsonValue>>* NewRows = nullptr;
	// The pointers are tested here too: static analysis does not see that TestTrue returns its condition.
	if (TestTrue(TEXT("both manifests hold frame_timings"), Old.Manifest->TryGetArrayField(TEXT("frame_timings"), OldRows) && New.Manifest->TryGetArrayField(TEXT("frame_timings"), NewRows))
		&& OldRows != nullptr && NewRows != nullptr && TestEqual(TEXT("rows on both paths"), NewRows->Num(), OldRows->Num()))
	{
		for (int32 RowIndex = 0; RowIndex < OldRows->Num(); ++RowIndex)
		{
			const TSharedPtr<FJsonObject> OldRow = (*OldRows)[RowIndex]->AsObject();
			const TSharedPtr<FJsonObject> NewRow = (*NewRows)[RowIndex]->AsObject();
			TestEqual(FString::Printf(TEXT("row %d: the same fields on both paths (old %s; new %s)"), RowIndex, *FString::Join(ListFields(*OldRow), TEXT(",")),
				*FString::Join(ListFields(*NewRow), TEXT(","))), ListFields(*NewRow), ListFields(*OldRow));
			TestEqual(FString::Printf(TEXT("row %d: file"), RowIndex), DescribeJsonValue(NewRow->TryGetField(TEXT("file")), New), DescribeJsonValue(OldRow->TryGetField(TEXT("file")), Old));
			TestEqual(FString::Printf(TEXT("row %d: mp4_frame"), RowIndex), ReadInt(*NewRow, TEXT("mp4_frame")), ReadInt(*OldRow, TEXT("mp4_frame")));
		}
	}
	return true;
}

// A fixed-timestep capture sets the engine's fixed time step to 1 / fps while it films and puts it back as it found it
// once it finishes, is aborted or fails. It is refused while a custom time step paces the engine, and fails when one is
// installed under it; either way that step is left alone.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckPacingFixedStepTest,
	"PlayCheck.Pacing.FixedStepIsSetAndPutBack", PlayCheckGpuRecorderTest::Flags)

bool FPlayCheckPacingFixedStepTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddWarning(SkippedWithoutMediaFoundation);
		return true;
	}
	// A step class of the engine's own time management module, found by name, stands for another owner's.
	UClass* const StepClass = FindObject<UClass>(nullptr, TEXT("/Script/TimeManagement.GenlockedFixedRateCustomTimeStep"));
	const FEngineTimeStepState Before;
	if (!TestNotNull(TEXT("the engine has a custom time step class"), StepClass)
		|| !TestNull(TEXT("no custom time step paces the engine before the test"), Before.TimeStep))
	{
		return false;
	}
	const FString Tag = TEXT("playcheck_pacing_fixed_step");
	ON_SCOPE_EXIT { DeleteRun(Tag); };
	constexpr int32 Fps = 50;
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	AddExpectedMessagePlain(TEXT("stopping the in-flight run"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	AddExpectedMessagePlain(TEXT("was not drawn before the run was aborted"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("reason=module_shutdown"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("so the run fails"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("reason=custom_time_step_during_capture"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("refused -- WorldTime pacing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	// Finished: the fixed time step is 1 / Fps before every tick of the filming.
	bool bSetWhileFilming = true;
	FRecorderRunSpec Spec;
	Spec.FixedFps = Fps;
	Spec.SleepBeforeFrame = [&bSetWhileFilming](int32)
	{
		bSetWhileFilming &= FApp::UseFixedTimeStep() && FApp::GetFixedDeltaTime() == 1.0 / Fps;
		return 0.0;
	};
	FFilmedRun Run;
	if (!FilmRun(*this, Tag, 6, Run, Spec))
	{
		return false;
	}
	TestTrue(TEXT("the engine's fixed time step is 1 / fps while the run films"), bSetWhileFilming);
	TestTrue(TEXT("a finished run leaves the engine's fixed-step flags as before"), FEngineTimeStepState() == Before);

	FPlayCheckBurstOptions Options;
	Options.bFixedTimestep = true;
	Options.FixedFps = Fps;
	Options.bSettleLighting = false;
	const FScopedTestGameWorld TestWorld;
	FPlayCheckBurstManager Manager;
	ON_SCOPE_EXIT
	{
		Manager.AbortForShutdown();
		GEngine->SetCustomTimeStep(nullptr);
	};
	FPlayCheckBurstResult Result;
	FString Error;
	uint64 Token = Manager.Begin(Tag, Options, Error);
	if (!TestNotEqual(FString::Printf(TEXT("the run begins (%s)"), *Error), Token, uint64(0)))
	{
		return false;
	}
	Manager.AbortForShutdown();
	TestTrue(TEXT("the aborted run's result is served"), Manager.TryConsumeResult(Token, Result));
	TestTrue(TEXT("an abort leaves the engine's fixed-step flags as before"), FEngineTimeStepState() == Before);

	// A custom time step installed under the run paces the engine from then on, the run's last frame included: it is drawn
	// after the run stops asking for frames.
	const TStrongObjectPtr<UEngineCustomTimeStep> OtherStep(NewObject<UEngineCustomTimeStep>(GetTransientPackageAsObject(), StepClass));
	FEngineTimeStepState WithOtherStep = Before;
	WithOtherStep.TimeStep = OtherStep.Get();
	Token = Manager.Begin(Tag, Options, Error);
	if (!TestNotEqual(FString::Printf(TEXT("the second run begins (%s)"), *Error), Token, uint64(0)))
	{
		return false;
	}
	Manager.Tick(1.0f / 60.0f);
	Manager.RequestEnd(Token);
	Manager.Tick(1.0f / 60.0f);
	GEngine->SetCustomTimeStep(OtherStep.Get());
	Manager.Tick(1.0f / 60.0f);
	TestTrue(TEXT("the run a custom time step was installed under has failed"), Manager.TryConsumeResult(Token, Result) && !Result.bSuccess);
	TestTrue(FString::Printf(TEXT("its failure names the step (%s)"), *Result.FailureReason),
		Result.FailureReason.StartsWith(TEXT("custom_time_step_during_capture")) && Result.FailureReason.Contains(StepClass->GetName()));
	TestTrue(TEXT("the failed run leaves the step installed and the fixed-step flags as before"), FEngineTimeStepState() == WithOtherStep);

	TestEqual(TEXT("a capture is refused while a custom time step paces the engine"), Manager.Begin(Tag, Options, Error), uint64(0));
	TestTrue(FString::Printf(TEXT("the refusal names the step (%s)"), *Error), Error.Contains(StepClass->GetName()));
	TestTrue(TEXT("the refused capture changes nothing"), FEngineTimeStepState() == WithOtherStep);
	return true;
}

// t.OverrideFPS replaces the step a fixed-timestep capture sets: the capture fails when the variable is set under it and
// is refused while it is set. A Realtime capture is not refused for it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckPacingOverrideFpsTest,
	"PlayCheck.Pacing.FixedStepRefusesOverrideFps", PlayCheckGpuRecorderTest::CpuFlags)

bool FPlayCheckPacingOverrideFpsTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	const FString Tag = TEXT("playcheck_pacing_override_fps");
	ON_SCOPE_EXIT { DeleteRun(Tag); };
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	AddExpectedMessagePlain(TEXT("stopping the in-flight run"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	AddExpectedMessagePlain(TEXT("so the run fails"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("reason=override_fps_during_capture"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("refused -- WorldTime pacing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("reason=module_shutdown"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);

	FPlayCheckBurstOptions Options;
	Options.bFixedTimestep = true;
	Options.bSettleLighting = false;
	const FScopedTestGameWorld TestWorld;
	FPlayCheckBurstManager Manager;
	ON_SCOPE_EXIT { Manager.AbortForShutdown(); };
	FPlayCheckBurstResult Result;
	FString Error;
	uint64 Token = Manager.Begin(Tag, Options, Error);
	if (!TestNotEqual(FString::Printf(TEXT("the run begins (%s)"), *Error), Token, uint64(0)))
	{
		return false;
	}
	Manager.Tick(1.0f / 60.0f);
	const FScopedConsoleVariable OverrideFps(TEXT("t.OverrideFPS"), 60);
	Manager.Tick(1.0f / 60.0f);
	TestTrue(TEXT("the run t.OverrideFPS was set under has failed"), Manager.TryConsumeResult(Token, Result) && !Result.bSuccess);
	TestTrue(FString::Printf(TEXT("its failure names the variable and its value (%s)"), *Result.FailureReason),
		Result.FailureReason.StartsWith(TEXT("override_fps_during_capture")) && Result.FailureReason.Contains(TEXT("t.OverrideFPS was set to 60")));

	TestEqual(TEXT("a fixed-timestep capture is refused while t.OverrideFPS is set"), Manager.Begin(Tag, Options, Error), uint64(0));
	TestTrue(FString::Printf(TEXT("the refusal names the variable, its value and the ways out (%s)"), *Error),
		Error.Contains(TEXT("t.OverrideFPS (60")) && Error.Contains(TEXT("set t.OverrideFPS 0")) && Error.Contains(TEXT("Realtime pacing")));

	Options.bFixedTimestep = false;
	Options.bRealtime = true;
	Token = Manager.Begin(Tag, Options, Error);
	TestNotEqual(FString::Printf(TEXT("a Realtime capture begins while t.OverrideFPS is set (%s)"), *Error), Token, uint64(0));
	Manager.Tick(1.0f / 60.0f);
	TestTrue(TEXT("and goes on filming under it"), Manager.IsCapturing());
	return true;
}

// A capture that sets a pacing takes its path and its rate from it. One that sets none films as its timing always did,
// names the pacing in its manifest beside timing_mode, and logs once which pacing to set.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckPacingTimingMapsTest,
	"PlayCheck.Pacing.TimingMapsOntoPacing", PlayCheckGpuRecorderTest::CpuFlags)

bool FPlayCheckPacingTimingMapsTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckGpuRecorderTest;
	if (!FPlayCheckModule::Get().IsIdle() || UE::PlayCheckScene::GetPlayWorld() != nullptr)
	{
		AddError(TEXT("a capture is in flight or a play session is open -- run this with neither"));
		return false;
	}
	FPlayCheckBurstOptions Burst;
	FString Error;

	// The console's keys, then the conversion every entry point shares. Timing and its two rates are not used.
	FPlayCheckCaptureOptions Paced;
	Paced.Seconds = 2.0f;
	Paced.Timing = EPlayCheckCaptureTiming::Realtime;
	Paced.FixedFps = 0;
	Paced.RecordFps = 0;
	TestTrue(TEXT("pacing=worldtime fps=60 parses"), FPlayCheckConsoleCommands::ParseOptions({ TEXT("pacing=worldtime"), TEXT("fps=60") }, 0, Paced)
		&& Paced.Pacing == EPlayCheckCapturePacing::WorldTime && Paced.Fps == 60);
	TestTrue(FString::Printf(TEXT("WorldTime at 60 is the fixed-timestep path at 60, 120 frames for 2 s (%s)"), *Error), Paced.ToBurstOptions(Burst, Error)
		&& Burst.bFixedTimestep && !Burst.bRealtime && Burst.FixedFps == 60 && Burst.StopAfterFrames == 120 && !Burst.bDeprecatedTiming);
	Paced.Timing = EPlayCheckCaptureTiming::Fixed;
	TestTrue(TEXT("pacing=realtime fps=24 parses"), FPlayCheckConsoleCommands::ParseOptions({ TEXT("pacing=realtime"), TEXT("fps=24") }, 0, Paced)
		&& Paced.Pacing == EPlayCheckCapturePacing::Realtime && Paced.Fps == 24);
	TestTrue(FString::Printf(TEXT("Realtime at 24 is the realtime path at 24, with no frame target (%s)"), *Error), Paced.ToBurstOptions(Burst, Error)
		&& Burst.bRealtime && !Burst.bFixedTimestep && Burst.RecordFps == 24 && Burst.StopAfterFrames == 0 && !Burst.bDeprecatedTiming);
	Paced.Fps = 0;
	TestTrue(FString::Printf(TEXT("an fps out of range is refused by name (%s)"), *Error), !Paced.ToBurstOptions(Burst, Error) && Error.Contains(TEXT("fps must be")));
	TestTrue(TEXT("a capture that names neither a pacing nor a timing is not told to set one"), FPlayCheckCaptureOptions().ToBurstOptions(Burst, Error) && !Burst.bDeprecatedTiming);

	struct FCase
	{
		const TCHAR* TimingMode;
		const TCHAR* Pacing;
		// What the run's one deprecation line says to set.
		const TCHAR* Advice;
	};
	const FCase Cases[] =
	{
		{ TEXT("fixed"), TEXT("world_time"), TEXT("timing=fixed is deprecated -- set pacing=worldtime fps=25") },
		{ TEXT("realtime"), TEXT("realtime"), TEXT("timing=realtime is deprecated -- set pacing=realtime fps=20") },
		{ TEXT("dilation"), TEXT("realtime"), TEXT("timing=dilation is deprecated -- set pacing=realtime, and the game's own time dilation") },
	};
	const FString Tag = TEXT("playcheck_pacing_timing_maps");
	ON_SCOPE_EXIT { DeleteRun(Tag); };
	const FScopedTestGameWorld TestWorld;
	constexpr int32 NumCases = static_cast<int32>(UE_ARRAY_COUNT(Cases));
	AddExpectedMessagePlain(TEXT("which has no game viewport"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumCases);
	AddExpectedMessagePlain(TEXT("stopping the in-flight run"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumCases);
	AddExpectedMessagePlain(TEXT("reason=module_shutdown"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, NumCases);
	// The Realtime run's recorder has no viewport to record.
	AddExpectedMessagePlain(TEXT("realtime capture unavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("failed to start"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("delivered no frames: its recorder could not start"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	for (const FCase& Case : Cases)
	{
		AddExpectedMessagePlain(Case.Advice, ELogVerbosity::Display, EAutomationExpectedMessageFlags::Contains, 1);
		FPlayCheckCaptureOptions Options;
		Options.FixedFps = 25;
		Options.RecordFps = 20;
		Options.bSettleLighting = false;
		// Named as a caller names it: only a capture that names its timing is told what to set.
		if (!TestTrue(FString::Printf(TEXT("%s: parses and converts (%s)"), Case.TimingMode, *Error),
			FPlayCheckConsoleCommands::ParseOptions({ FString::Printf(TEXT("timing=%s"), Case.TimingMode) }, 0, Options) && Options.ToBurstOptions(Burst, Error)))
		{
			continue;
		}

		// Begun and aborted: the abort's manifest says how the run was paced.
		FPlayCheckBurstManager Manager;
		const uint64 Token = Manager.Begin(Tag, Burst, Error);
		FPlayCheckBurstResult Result;
		if (!TestNotEqual(FString::Printf(TEXT("%s: the run begins (%s)"), Case.TimingMode, *Error), Token, uint64(0)))
		{
			continue;
		}
		Manager.AbortForShutdown();
		const TSharedPtr<FJsonObject> Manifest = Manager.TryConsumeResult(Token, Result) ? LoadJson(Result.ManifestPath) : nullptr;
		if (TestTrue(FString::Printf(TEXT("%s: the aborted run's manifest reads back"), Case.TimingMode), Manifest.IsValid()))
		{
			TestEqual(FString::Printf(TEXT("%s: timing_mode"), Case.TimingMode), Manifest->GetStringField(TEXT("timing_mode")), FString(Case.TimingMode));
			TestEqual(FString::Printf(TEXT("%s: pacing"), Case.TimingMode), Manifest->GetStringField(TEXT("pacing")), FString(Case.Pacing));
			if (Burst.bRealtime)
			{
				TestEqual(TEXT("no recorder opened in the viewportless world"), Result.Mp4CodecUsed, FString(TEXT("none")));
				TestEqual(TEXT("manifest has no codec"), Manifest->GetStringField(TEXT("mp4_codec_used")), FString(TEXT("none")));
			}
		}
	}
	return true;
}

// A Realtime run's schedule gives every client that asks about an engine frame the same answer and the same time,
// whenever the client starts asking.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckPacingRealtimeScheduleTest,
	"PlayCheck.Pacing.RealtimeScheduleAnswersEveryClientAlike", PlayCheckGpuRecorderTest::CpuFlags)

bool FPlayCheckPacingRealtimeScheduleTest::RunTest(const FString& Parameters)
{
	// One second of engine frames at 120 a second, filmed at 30, so every fourth is due. The second client starts asking
	// ten engine frames in.
	constexpr int32 EngineFps = 120;
	constexpr int32 RecordFps = 30;
	constexpr int32 SecondClientFirstFrame = 10;
	const FPlayCheckRealtimeFrameSchedule Schedule(RecordFps);
	bool bDueBeforeAnyFrame = false;
	TArray<double> FirstClientTimes;
	TArray<double> SecondClientTimes;
	TArray<double> ExpectedFirstClientTimes;
	TArray<double> ExpectedSecondClientTimes;
	ENQUEUE_RENDER_COMMAND(PlayCheckRealtimeScheduleTestBefore)(
		[&](FRHICommandListImmediate& /*RHICmdList*/)
		{
			double Seconds = -1.0;
			bDueBeforeAnyFrame = Schedule.IsFrameDue_RenderThread(Seconds);
		});
	for (int32 Frame = 0; Frame < EngineFps; ++Frame)
	{
		const double FrameSeconds = 1000.0 + static_cast<double>(Frame) / EngineFps;
		if (Frame % (EngineFps / RecordFps) == 0)
		{
			ExpectedFirstClientTimes.Add(FrameSeconds);
			if (Frame >= SecondClientFirstFrame)
			{
				ExpectedSecondClientTimes.Add(FrameSeconds);
			}
		}
		Schedule.BeginFrame(FrameSeconds);
		ENQUEUE_RENDER_COMMAND(PlayCheckRealtimeScheduleTestFrame)(
			[&, Frame](FRHICommandListImmediate& /*RHICmdList*/)
			{
				double FirstSeconds = -1.0;
				if (Schedule.IsFrameDue_RenderThread(FirstSeconds))
				{
					FirstClientTimes.Add(FirstSeconds);
				}
				double SecondSeconds = -1.0;
				if (Frame >= SecondClientFirstFrame && Schedule.IsFrameDue_RenderThread(SecondSeconds))
				{
					SecondClientTimes.Add(SecondSeconds);
				}
			});
	}
	FlushRenderingCommands();

	TestFalse(TEXT("no frame is due before an engine frame has begun"), bDueBeforeAnyFrame);
	TestTrue(TEXT("every fourth engine frame is filmed, at the time it began"), FirstClientTimes == ExpectedFirstClientTimes);
	TestTrue(TEXT("the client that starts later films the same frames from then on, at the same times"), SecondClientTimes == ExpectedSecondClientTimes);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
