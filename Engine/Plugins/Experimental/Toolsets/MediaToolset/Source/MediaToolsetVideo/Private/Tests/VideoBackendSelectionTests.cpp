// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Ffmpeg/FfmpegProcess.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "MediaToolsetVideo/VideoFrameReader.h"
#include "MediaToolsetVideo/VideoTestFixtures.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Templates/UniquePtr.h"
#include "VideoBackendSelection.h"

namespace
{
	const TCHAR* const BackendSelectionCVarName = TEXT("r.MediaToolsetVideo.Backend");
	const TCHAR* const BackendSelectionFfmpegPathCVarName = TEXT("r.MediaToolsetVideo.FfmpegPath");

	void SetBackendSelectionCVar(const TCHAR* Name, const FString& Value)
	{
		if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			Variable->SetWithCurrentPriority(*Value);
		}
	}

	FString GetBackendSelectionCVar(const TCHAR* Name)
	{
		const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		return Variable ? Variable->GetString() : FString();
	}
}

BEGIN_DEFINE_SPEC(FVideoBackendSelectionSpec, "AIAssistant.Toolsets.MediaToolset.VideoBackend",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	FString SavedBackend;
	FString SavedFfmpegPath;
	FString Directory;

	/** An ffmpeg path that does not exist, so the ffmpeg backends report themselves unavailable. */
	FString GetMissingFfmpegPath() const
	{
		return FPaths::Combine(Directory, TEXT("NoSuchFfmpeg"), TEXT("ffmpeg.exe"));
	}

END_DEFINE_SPEC(FVideoBackendSelectionSpec)

void FVideoBackendSelectionSpec::Define()
{
	using namespace UE::MediaToolsetVideo;

	BeforeEach([this]()
	{
		SavedBackend = GetBackendSelectionCVar(BackendSelectionCVarName);
		SavedFfmpegPath = GetBackendSelectionCVar(BackendSelectionFfmpegPathCVarName);
		Directory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Temp"), TEXT("VideoBackendSelectionTests"),
			FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		IFileManager::Get().MakeDirectory(*Directory, true);
	});

	AfterEach([this]()
	{
		SetBackendSelectionCVar(BackendSelectionCVarName, SavedBackend);
		SetBackendSelectionCVar(BackendSelectionFfmpegPathCVarName, SavedFfmpegPath);
		IFileManager::Get().DeleteDirectory(*Directory, false, true);
	});

	It("ParsesEveryAcceptedValue", [this]()
	{
		const EVideoBackend BuildDefault = MEDIATOOLSET_WITH_MEDIA_FOUNDATION ? EVideoBackend::MediaFoundation : EVideoBackend::Ffmpeg;
		struct FCase
		{
			const TCHAR* Value;
			EVideoBackend Expected;
		};
		const FCase Cases[] = {
			{ TEXT("auto"), BuildDefault },
			{ TEXT(""), BuildDefault },
			{ TEXT(" Auto "), BuildDefault },
			{ TEXT("mediafoundation"), EVideoBackend::MediaFoundation },
			{ TEXT("MediaFoundation"), EVideoBackend::MediaFoundation },
			{ TEXT("ffmpeg"), EVideoBackend::Ffmpeg },
			{ TEXT("FFMPEG"), EVideoBackend::Ffmpeg },
		};
		for (const FCase& Case : Cases)
		{
			SetBackendSelectionCVar(BackendSelectionCVarName, Case.Value);
			EVideoBackend Backend = EVideoBackend::MediaFoundation;
			FString Error;
			const bool bParsed = GetSelectedVideoBackend(Backend, Error);
			TestTrue(FString::Printf(TEXT("'%s' parses (error: '%s')"), Case.Value, *Error), bParsed);
			TestTrue(FString::Printf(TEXT("'%s' selects %s, got %s"), Case.Value, LexToString(Case.Expected), LexToString(Backend)), bParsed && Backend == Case.Expected);
		}
	});

	It("UnknownValueIsUnsupportedNamingIt", [this]()
	{
		SetBackendSelectionCVar(BackendSelectionCVarName, TEXT("quicktime"));
		FString Error;
		EVideoBackend Backend;
		TestFalse(TEXT("Unknown backend rejected"), GetSelectedVideoBackend(Backend, Error));
		TestTrue(FString::Printf(TEXT("Error '%s' names the value and the accepted ones"), *Error),
			Error.Contains(TEXT("quicktime")) && Error.Contains(TEXT("auto, mediafoundation or ffmpeg")));
		TestFalse(TEXT("Create makes no reader"), IVideoFrameReader::Create().IsValid());
	});

#if PLATFORM_DESKTOP
	It("FfmpegReaderReportsMissingExecutable", [this]()
	{
		SetBackendSelectionCVar(BackendSelectionCVarName, TEXT("ffmpeg"));
		SetBackendSelectionCVar(BackendSelectionFfmpegPathCVarName, GetMissingFfmpegPath());
		const TUniquePtr<IVideoFrameReader> Reader = IVideoFrameReader::Create();
		FString Reason;
		TestFalse(TEXT("The reader is unavailable before opening a file"), IVideoFrameReader::IsAvailable(Reason));
		TestTrue(TEXT("The availability check names the missing executable"), Reason.Contains(TEXT("ffmpeg was not found")));
		FString OpenError;
		TestTrue(TEXT("Create makes a reader"), Reader.IsValid());
		TestFalse(TEXT("Opening fails"), Reader && Reader->Open(FPaths::Combine(Directory, TEXT("missing.mp4")), OpenError));
		TestTrue(FString::Printf(TEXT("Because ffmpeg is missing: '%s'"), *OpenError), OpenError.Contains(TEXT("ffmpeg was not found")));
	});
#endif

	It("SelectsMediaFoundationWithoutFfmpeg", [this]()
	{
		for (const TCHAR* Value : { TEXT("mediafoundation"), TEXT("auto") })
		{
			SetBackendSelectionCVar(BackendSelectionCVarName, Value);
			SetBackendSelectionCVar(BackendSelectionFfmpegPathCVarName, GetMissingFfmpegPath());
#if MEDIATOOLSET_WITH_MEDIA_FOUNDATION
			FString InstalledError;
			if (!IsMediaFoundationInstalled(InstalledError))
			{
				AddInfo(FString::Printf(TEXT("Skipped: Media Foundation is not installed. %s"), *InstalledError));
				return;
			}
			TestTrue(TEXT("The selected reader is available without ffmpeg"), IVideoFrameReader::IsAvailable(InstalledError));
			const FString VideoPath = FPaths::Combine(Directory, FString::Printf(TEXT("%s.mp4"), Value));
			if (!TestTrue(TEXT("Fixture written"), FFileHelper::SaveArrayToFile(UE::MediaToolset::Tests::GetFiveColorVideo(), *VideoPath)))
			{
				return;
			}
			const TUniquePtr<IVideoFrameReader> Reader = IVideoFrameReader::Create();
			FString OpenError;
			TestTrue(FString::Printf(TEXT("'%s': Create's reader opens it without ffmpeg (error: '%s')"), Value, *OpenError), Reader && Reader->Open(VideoPath, OpenError));
#else
			FString Reason;
			TestFalse(TEXT("Neither Media Foundation nor ffmpeg is available"), IVideoFrameReader::IsAvailable(Reason));
			if (FCString::Stricmp(Value, TEXT("auto")) == 0)
			{
				continue;
			}
			TestFalse(TEXT("Create makes no reader"), IVideoFrameReader::Create().IsValid());
#endif
		}
	});

#if PLATFORM_WINDOWS
	It("RemembersAFailedProbeUntilTheExecutableChanges", [this]()
	{
		// A real program that exits non-zero when asked for -version, standing in for a broken ffmpeg.
		const FString FakeFfmpegPath = FPaths::Combine(Directory, TEXT("FakeFfmpeg"), TEXT("ffmpeg.exe"));
		const FString SystemDirectory = FPlatformMisc::GetEnvironmentVariable(TEXT("SystemRoot"));
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(FakeFfmpegPath), true);
		if (!TestEqual(TEXT("where.exe copies"), IFileManager::Get().Copy(*FakeFfmpegPath, *FPaths::Combine(SystemDirectory, TEXT("System32"), TEXT("where.exe"))), static_cast<uint32>(COPY_OK)))
		{
			return;
		}

		const int32 ProbesBefore = Ffmpeg::GetProbeCountForTesting();
		FString FirstError;
		TestFalse(TEXT("The broken ffmpeg is unsupported"), Ffmpeg::CanLaunchFfmpegTool(FakeFfmpegPath, FirstError));
		TestTrue(TEXT("The version probe failed"), FirstError.Contains(TEXT("-version failed")));
		TestEqual(TEXT("The first check probed it once"), Ffmpeg::GetProbeCountForTesting(), ProbesBefore + 1);

		FString SecondError;
		const double StartSeconds = FPlatformTime::Seconds();
		TestFalse(TEXT("Still unsupported"), Ffmpeg::CanLaunchFfmpegTool(FakeFfmpegPath, SecondError));
		const double SecondSeconds = FPlatformTime::Seconds() - StartSeconds;
		TestEqual(TEXT("The second check did not probe it again"), Ffmpeg::GetProbeCountForTesting(), ProbesBefore + 1);
		TestEqual(TEXT("And gave the same reason"), SecondError, FirstError);
		AddInfo(FString::Printf(TEXT("The remembered failed check took %.2f ms."), SecondSeconds * 1000.0));

		// A replaced or repaired executable has a new modification time, which must bring a fresh probe.
		const FFileStatData Stat = IFileManager::Get().GetStatData(*FakeFfmpegPath);
		TestTrue(TEXT("The time stamp moves"), IFileManager::Get().SetTimeStamp(*FakeFfmpegPath, Stat.ModificationTime + FTimespan::FromSeconds(10.0)));
		FString ThirdError;
		TestFalse(TEXT("Unsupported after the change too"), Ffmpeg::CanLaunchFfmpegTool(FakeFfmpegPath, ThirdError));
		TestEqual(TEXT("The changed file was probed again"), Ffmpeg::GetProbeCountForTesting(), ProbesBefore + 2);
	});
#endif
}

#endif // WITH_DEV_AUTOMATION_TESTS
