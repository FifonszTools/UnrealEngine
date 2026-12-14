// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

// The ffmpeg backends launch ffmpeg as a child process, which only desktop platforms build.
#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_DESKTOP

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Ffmpeg/FfmpegProcess.h"
#include "HAL/FileManager.h"
#include "ImageCore.h"
#include "Math/Color.h"
#include "Math/IntPoint.h"
#include "Math/UnrealMathUtility.h"
#include "MediaToolsetVideo/FfmpegVideoBackends.h"
#include "MediaToolsetVideo/VideoFrameReader.h"
#include "MediaToolsetVideo/VideoTestFixtures.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "VideoBackendSelection.h"

namespace
{
	using FFfmpegTestReaderFactory = TFunction<TUniquePtr<UE::MediaToolsetVideo::IVideoFrameReader>()>;

	bool IsFfmpegTestColorNear(FColor A, FColor B, int32 Tolerance = 40)
	{
		return FMath::Abs(A.R - B.R) <= Tolerance && FMath::Abs(A.G - B.G) <= Tolerance && FMath::Abs(A.B - B.B) <= Tolerance;
	}
}

BEGIN_DEFINE_SPEC(FFfmpegVideoBackendSpec, "AIAssistant.Toolsets.MediaToolset.Ffmpeg",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The fixture directory is unique to this test. */
	FString Path;

	bool PrepareClip()
	{
		FString Error;
		if (!UE::MediaToolsetVideo::IsFfmpegReaderAvailable(Error))
		{
			AddInfo(FString::Printf(TEXT("Skipped: %s"), *Error));
			return false;
		}
		const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Temp"), TEXT("FfmpegBackendTests"), FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		Path = FPaths::Combine(Directory, TEXT("five colors #1.mp4"));
		return TestTrue(TEXT("Fixture written"), IFileManager::Get().MakeDirectory(*Directory, true)
			&& FFileHelper::SaveArrayToFile(UE::MediaToolset::Tests::GetFiveColorVideo(), *Path));
	}

	void CheckFrame(UE::MediaToolsetVideo::IVideoFrameReader& Reader, double Time, int32 Index)
	{
		FImage Image;
		double ActualTime = 0.0;
		FString Error;
		if (!Reader.ReadFrameAt(Time, Image, ActualTime, [] { return false; }, Error))
		{
			AddError(Error);
			return;
		}
		TestEqual(TEXT("Presentation time"), ActualTime, Index / 5.0, 0.001);
		const FColor Colors[] = { FColor::Red, FColor::Green, FColor::Blue, FColor::Yellow, FColor::White };
		if (TestEqual(TEXT("Decoded dimensions"), FIntPoint(Image.SizeX, Image.SizeY), FIntPoint(256, 144)))
		{
			TestTrue(FString::Printf(TEXT("Frame %d at %.3f has the expected color"), Index, Time),
				IsFfmpegTestColorNear(Image.AsBGRA8()[72 * Image.SizeX + 128], Colors[Index / 5]));
		}
	}

	bool OpenClip(UE::MediaToolsetVideo::IVideoFrameReader& Reader)
	{
		FString Error;
		if (!Reader.Open(Path, Error))
		{
			AddError(Error);
			return false;
		}
		return true;
	}

	/** Opens Path with a reader and returns its info, or false. */
	bool ReadVideoInfo(const FFfmpegTestReaderFactory& MakeReader, const FString& VideoPath, UE::MediaToolsetVideo::FVideoFileInfo& OutInfo);
END_DEFINE_SPEC(FFfmpegVideoBackendSpec)

bool FFfmpegVideoBackendSpec::ReadVideoInfo(const FFfmpegTestReaderFactory& MakeReader, const FString& VideoPath, UE::MediaToolsetVideo::FVideoFileInfo& OutInfo)
{
	TUniquePtr<UE::MediaToolsetVideo::IVideoFrameReader> Reader = MakeReader();
	FString Error;
	if (!TestTrue(TEXT("Reader opens"), Reader && Reader->Open(VideoPath, Error)))
	{
		AddError(Error);
		return false;
	}
	OutInfo = Reader->GetInfo();
	return true;
}

void FFfmpegVideoBackendSpec::Define()
{
	AfterEach([this]()
	{
		if (!Path.IsEmpty())
		{
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Path), false, true);
			Path.Reset();
		}
	});

	Describe("Reader", [this]()
	{
		It("ClampsOutOfRangeTimes", [this]()
		{
			TUniquePtr<UE::MediaToolsetVideo::IVideoFrameReader> Reader = UE::MediaToolsetVideo::CreateFfmpegVideoFrameReader();
			if (PrepareClip() && OpenClip(*Reader))
			{
				CheckFrame(*Reader, -5.0, 0);
				CheckFrame(*Reader, 100.0, 24);
			}
		});

		It("ReadsEveryFrameAtItsOwnTime", [this]()
		{
			TUniquePtr<UE::MediaToolsetVideo::IVideoFrameReader> Reader = UE::MediaToolsetVideo::CreateFfmpegVideoFrameReader();
			if (PrepareClip() && OpenClip(*Reader))
			{
				for (int32 Index = 0; Index < 25; ++Index)
				{
					CheckFrame(*Reader, Index / 5.0, Index);
					CheckFrame(*Reader, (Index + 0.5) / 5.0, Index);
				}
			}
		});

		It("ReadsAFileWhoseTimelineStartsLate", [this]()
		{
			if (!PrepareClip())
			{
				return;
			}
			// The same frames on a timeline that starts at 2 seconds, as files from other tools often do.
			FString FfmpegPath;
			FString Error;
			if (!TestTrue(TEXT("ffmpeg resolves"), UE::MediaToolsetVideo::Ffmpeg::ResolveFfmpegExecutable(FfmpegPath, Error)))
			{
				AddError(Error);
				return;
			}
			const FString OffsetPath = FPaths::Combine(FPaths::GetPath(Path), TEXT("offset.mp4"));
			const FString Arguments[] = {
				TEXT("-hide_banner"), TEXT("-nostdin"), TEXT("-loglevel"), TEXT("error"),
				TEXT("-i"), UE::MediaToolsetVideo::Ffmpeg::MakeFfmpegFileUrl(Path),
				TEXT("-c"), TEXT("copy"), TEXT("-output_ts_offset"), TEXT("2"),
				TEXT("-f"), TEXT("mp4"), UE::MediaToolsetVideo::Ffmpeg::MakeFfmpegFileUrl(OffsetPath),
			};
			TArray<uint8> StdOut;
			FString StdErr;
			int32 ReturnCode = 0;
			if (!TestTrue(FString::Printf(TEXT("The offset copy is made (%s %s)"), *Error, *StdErr),
				UE::MediaToolsetVideo::Ffmpeg::RunProcess(FfmpegPath, Arguments, 60.0, StdOut, StdErr, ReturnCode, Error) && ReturnCode == 0))
			{
				return;
			}
			Path = OffsetPath;
			TUniquePtr<UE::MediaToolsetVideo::IVideoFrameReader> Reader = UE::MediaToolsetVideo::CreateFfmpegVideoFrameReader();
			if (OpenClip(*Reader))
			{
				for (int32 Index : { 0, 6, 12, 18, 24 })
				{
					CheckFrame(*Reader, Index / 5.0, Index);
				}
			}
		});

		It("AbortStopsTheReadAndItsProcess", [this]()
		{
			if (!PrepareClip())
			{
				return;
			}
			uint32 ProcessId = 0;
			TUniquePtr<UE::MediaToolsetVideo::IVideoFrameReader> Reader = UE::MediaToolsetVideo::CreateFfmpegVideoFrameReaderForTesting([&ProcessId](uint32 InProcessId)
			{
				ProcessId = InProcessId;
			});
			FString Error;
			if (!TestTrue(TEXT("Reader opens"), Reader->Open(Path, Error)))
			{
				AddError(Error);
				return;
			}
			bool bAbortedWhileRunning = false;
			FImage Image;
			double ActualTime = 0.0;
			const bool bRead = Reader->ReadFrameAt(0.1, Image, ActualTime, [&ProcessId, &bAbortedWhileRunning]
			{
				// Aborts at the first poll after launch, which comes before any read. The frame is far larger than a
				// pipe buffer, so ffmpeg cannot have delivered it and exited by then: the kill is what is tested.
				if (ProcessId == 0)
				{
					return false;
				}
				bAbortedWhileRunning = FPlatformProcess::IsApplicationRunning(ProcessId);
				return true;
			}, Error);
			TestFalse(TEXT("The aborted read fails"), bRead);
			TestTrue(TEXT("The abort came while ffmpeg was running"), bAbortedWhileRunning);
			TestTrue(FString::Printf(TEXT("Error '%s' names the abort"), *Error), Error.Contains(TEXT("stopped")));
			TestTrue(TEXT("No partial frame is returned"), Image.RawData.IsEmpty());
			TestTrue(TEXT("ffmpeg was started"), ProcessId != 0);
			TestFalse(TEXT("ffmpeg is gone after the abort"), FPlatformProcess::IsApplicationRunning(ProcessId));
		});

#if MEDIATOOLSET_WITH_MEDIA_FOUNDATION
		It("GetInfoAgreesWithMediaFoundation", [this]()
		{
			if (!PrepareClip())
			{
				return;
			}
			FString Reason;
			if (!UE::MediaToolsetVideo::IsMediaFoundationInstalled(Reason))
			{
				AddInfo(Reason);
				return;
			}
			const FString AudioPath = FPaths::Combine(FPaths::GetPath(Path), TEXT("with-audio.mp4"));
			if (!TestTrue(TEXT("Audio fixture written"), FFileHelper::SaveArrayToFile(UE::MediaToolset::Tests::GetVideoWithAudio(), *AudioPath)))
			{
				return;
			}
			for (const FString& File : { Path, AudioPath })
			{
				UE::MediaToolsetVideo::FVideoFileInfo FfmpegInfo;
				UE::MediaToolsetVideo::FVideoFileInfo MediaFoundationInfo;
				if (!ReadVideoInfo(&UE::MediaToolsetVideo::CreateFfmpegVideoFrameReader, File, FfmpegInfo)
					|| !ReadVideoInfo(&UE::MediaToolsetVideo::CreateMediaFoundationVideoFrameReader, File, MediaFoundationInfo))
				{
					return;
				}
				const FString Name = FPaths::GetCleanFilename(File);
				TestEqual(FString::Printf(TEXT("%s: dimensions"), *Name), FfmpegInfo.Dimensions, MediaFoundationInfo.Dimensions);
				TestEqual(FString::Printf(TEXT("%s: codec"), *Name), FfmpegInfo.VideoCodec, MediaFoundationInfo.VideoCodec);
				TestEqual(FString::Printf(TEXT("%s: audio"), *Name), FfmpegInfo.bHasAudio, MediaFoundationInfo.bHasAudio);
				TestEqual(FString::Printf(TEXT("%s: frame count"), *Name), FfmpegInfo.FrameCount, MediaFoundationInfo.FrameCount);
				TestTrue(FString::Printf(TEXT("%s: frame rate %.4f against %.4f"), *Name, FfmpegInfo.FrameRate, MediaFoundationInfo.FrameRate),
					FMath::Abs(FfmpegInfo.FrameRate - MediaFoundationInfo.FrameRate) <= 0.01);
				const double FrameInterval = MediaFoundationInfo.FrameRate > 0.0 ? 1.0 / MediaFoundationInfo.FrameRate : 0.1;
				TestTrue(FString::Printf(TEXT("%s: duration %.4f against %.4f"), *Name, FfmpegInfo.DurationSeconds, MediaFoundationInfo.DurationSeconds),
					FMath::Abs(FfmpegInfo.DurationSeconds - MediaFoundationInfo.DurationSeconds) <= FrameInterval);
			}
		});
#endif
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS && PLATFORM_DESKTOP
