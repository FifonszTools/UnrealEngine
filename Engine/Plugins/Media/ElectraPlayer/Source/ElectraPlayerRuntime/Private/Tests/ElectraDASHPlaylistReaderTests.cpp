// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Base64.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "StreamTypes.h"
#include "SynchronizedClock.h"
#include "Utilities/TimeUtilities.h"
#include "HTTP/HTTPManager.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerEntityCache.h"
#include "Player/PlaylistReader.h"
#include "Player/AdaptiveStreamingPlayerEvents.h"
#include "Player/ContentSteeringHandler.h"
#include "Player/CMCDHandler.h"
#include "Player/DASH/MPDElementsDASH.h"
#include "Player/DASH/OptionKeynamesDASH.h"
#include "Player/DASH/PlayerEventDASH.h"
#include "Player/DASH/PlayerEventDASH_Internal.h"
#include "Player/DASH/PlaylistReaderDASH.h"
#include "Player/DASH/PlaylistReaderDASH_Internal.h"

namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader
{
	/** UTC clock that follows the local clock plus an offset that the playlist reader sets during time synchronization. */
	class FReaderTestClock : public Electra::ISynchronizedUTCTime
	{
	public:
		void SetTime(const Electra::FTimeValue& TimeNow) override
		{
			FScopeLock Lock(&Mutex);
			Offset = TimeNow - Electra::MEDIAutcTime::Current();
			++NumSets;
		}
		void SetTime(const Electra::FTimeValue& LocalTime, const Electra::FTimeValue& UTCTime) override
		{
			FScopeLock Lock(&Mutex);
			Offset = UTCTime - LocalTime;
			++NumSets;
		}
		Electra::FTimeValue GetTime() override
		{
			FScopeLock Lock(&Mutex);
			return Electra::MEDIAutcTime::Current() + Offset;
		}
		Electra::FTimeValue MapToSyncTime(const Electra::FTimeValue& InTimeToMap) override
		{
			FScopeLock Lock(&Mutex);
			return InTimeToMap + Offset;
		}
		int32 GetNumSets()
		{
			FScopeLock Lock(&Mutex);
			return NumSets;
		}
	private:
		FCriticalSection Mutex;
		Electra::FTimeValue Offset { Electra::FTimeValue::GetZero() };
		int32 NumSets = 0;
	};

	/** Event handler that remembers the receivers the reader registers, so a test can send events to the reader. */
	class FReaderTestEventHandler : public Electra::IAdaptiveStreamingPlayerAEMSHandler
	{
	public:
		TArray<Electra::TWeakPtrTS<Electra::IAdaptiveStreamingPlayerAEMSReceiver>> Receivers;
		TArray<FString> Schemes;
		int32 NumRemoved = 0;
		void ExecutePendingEvents(Electra::FTimeValue CurrentPlaybackTime) override {}
		void FlushEverything() override {}
		void FlushDynamic() override {}
		void NewUpcomingPeriod(FString NewPeriodID, Electra::FTimeRange NewPeriodTimeRange) override {}
		void PlaybackStartingUp() override {}
		void PlaybackPeriodTransition(FString NewPeriodID, Electra::FTimeRange NewPeriodTimeRange) override {}
		void PlaybackReachedEnd(Electra::FTimeValue CurrentPlaybackTime) override {}
		void AddEvent(Electra::TSharedPtrTS<Electra::IAdaptiveStreamingPlayerAEMSEvent> InNewEvent, FString InPeriodID, EEventAddMode InAddMode) override {}
		void AddAEMSReceiver(Electra::TWeakPtrTS<Electra::IAdaptiveStreamingPlayerAEMSReceiver> InReceiver, FString InForSchemeIdUri, FString InForValue, Electra::IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode InDispatchMode, bool bIsAppReceiver) override
		{
			Receivers.Emplace(InReceiver);
			Schemes.Emplace(InForSchemeIdUri);
		}
		void RemoveAEMSReceiver(Electra::TWeakPtrTS<Electra::IAdaptiveStreamingPlayerAEMSReceiver> InReceiver, FString InForSchemeIdUri, FString InForValue, Electra::IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode InDispatchMode) override
		{
			++NumRemoved;
		}
	};

	/** One playlist loaded message as the reader sent it. */
	struct FLoadedMessage
	{
		Electra::Playlist::EListType ListType;
		Electra::Playlist::ELoadType LoadType;
		bool bOk;
		FString Message;
	};

	/**
	 * Session services for running the DASH playlist reader without a player. The reader downloads through a real
	 * Electra HTTP manager; the tests only use file:// URLs, so nothing touches the network.
	 */
	class FReaderTestSession : public Electra::IPlayerSessionServices
	{
	public:
		Electra::FParamDictTS Options;
		Electra::FParamDictTS MediaInfo;
		FReaderTestClock Clock;
		FReaderTestEventHandler EventHandler;
		Electra::TSharedPtrTS<Electra::IElectraHttpManager> HTTPManager;
		Electra::TSharedPtrTS<Electra::IPlayerEntityCache> EntityCache;
		Electra::TSharedPtrTS<Electra::FContentSteeringHandler> Steering;
		Electra::TSharedPtrTS<Electra::FCMCDHandler> CMCD;

		FReaderTestSession()
		{
			HTTPManager = Electra::IElectraHttpManager::Create();
			EntityCache = Electra::IPlayerEntityCache::Create(this);
			Steering = Electra::MakeSharedTS<Electra::FContentSteeringHandler>(this);
			CMCD = Electra::MakeSharedTS<Electra::FCMCDHandler>(this);
		}

		TArray<FLoadedMessage> GetLoadedMessages()
		{
			FScopeLock Lock(&Mutex);
			return LoadedMessages;
		}
		int32 CountLoaded(Electra::Playlist::EListType InList, Electra::Playlist::ELoadType InLoad)
		{
			FScopeLock Lock(&Mutex);
			int32 Num = 0;
			for(const FLoadedMessage& Msg : LoadedMessages)
			{
				Num += Msg.ListType == InList && Msg.LoadType == InLoad ? 1 : 0;
			}
			return Num;
		}
		TArray<FString> GetErrors()
		{
			FScopeLock Lock(&Mutex);
			return Errors;
		}
		bool HasLogContaining(const TCHAR* InText)
		{
			FScopeLock Lock(&Mutex);
			return Logs.ContainsByPredicate([InText](const FString& InLog) { return InLog.Contains(InText); });
		}
		TArray<Electra::FTimeValue> GetPlaybackEnds()
		{
			FScopeLock Lock(&Mutex);
			return PlaybackEnds;
		}

		void PostError(const Electra::FErrorDetail& Error) override
		{
			FScopeLock Lock(&Mutex);
			Errors.Emplace(Error.GetMessage());
		}
		void PostLog(Electra::Facility::EFacility, Electra::IInfoLog::ELevel, const FString& InMessage) override
		{
			FScopeLock Lock(&Mutex);
			Logs.Emplace(InMessage);
		}
		void SendMessageToPlayer(Electra::TSharedPtrTS<Electra::IPlayerMessage> PlayerMessage) override
		{
			if (PlayerMessage.IsValid() && PlayerMessage->GetType() == Electra::IPlaylistReader::PlaylistLoadedMessage::Type())
			{
				const Electra::IPlaylistReader::PlaylistLoadedMessage* Msg = static_cast<const Electra::IPlaylistReader::PlaylistLoadedMessage*>(PlayerMessage.Get());
				FScopeLock Lock(&Mutex);
				LoadedMessages.Emplace(FLoadedMessage { Msg->GetListType(), Msg->GetLoadType(), Msg->GetResult().IsOK(), Msg->GetResult().GetMessage() });
			}
		}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		Electra::ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return &Clock; }
		TSharedPtr<Electra::IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::IElectraHttpManager> GetHTTPManager() override { return HTTPManager; }
		Electra::TSharedPtrTS<Electra::IAdaptiveStreamSelector> GetStreamSelector() override { return nullptr; }
		Electra::IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		Electra::IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<Electra::FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<Electra::FCodecSelectionPriorities>(); }
		Electra::TSharedPtrTS<Electra::IPlayerEntityCache> GetEntityCache() override { return EntityCache; }
		Electra::TSharedPtrTS<Electra::IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::IPlaylistReader> GetManifestReader() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::FContentSteeringHandler> GetContentSteeringHandler() override { return Steering; }
		Electra::TSharedPtrTS<Electra::FCMCDHandler> GetCMCDHandler() override { return CMCD; }
		Electra::IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return &EventHandler; }
		Electra::FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		Electra::FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return Options.HaveKey(InOption); }
		const Electra::FVariantValue GetOptionValue(const FName& InOption) override { return Options.GetValue(InOption); }
		Electra::TSharedPtrTS<Electra::FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const Electra::FTimeValue& InEndAtTime, EPlayEndReason InEndingReason, Electra::TSharedPtrTS<IPlayEndReason> InCustomManifestObject) override
		{
			FScopeLock Lock(&Mutex);
			PlaybackEnds.Emplace(InEndAtTime);
		}
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<Electra::FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override
		{
			return ECustomPropertyResult::Default;
		}
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(Electra::EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, Electra::FStreamSelectionAttributes& OutAttributes, Electra::EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }

	private:
		FCriticalSection Mutex;
		TArray<FLoadedMessage> LoadedMessages;
		TArray<FString> Errors;
		TArray<FString> Logs;
		TArray<Electra::FTimeValue> PlaybackEnds;
	};

	/** A folder under the automation transient directory that holds the documents of one test and is deleted afterwards. */
	class FTestFolder
	{
	public:
		FTestFolder()
		{
			Dir = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("ElectraDASHReader"), FGuid::NewGuid().ToString()));
			IFileManager::Get().MakeDirectory(*Dir, true);
		}
		~FTestFolder()
		{
			IFileManager::Get().DeleteDirectory(*Dir, false, true);
		}
		FString Url(const TCHAR* InName) const
		{
			return FString(TEXT("file://")) + FPaths::Combine(Dir, InName);
		}
		FString Write(const TCHAR* InName, const FString& InText) const
		{
			FFileHelper::SaveStringToFile(InText, *FPaths::Combine(Dir, InName), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
			return Url(InName);
		}
		void Delete(const TCHAR* InName) const
		{
			IFileManager::Get().Delete(*FPaths::Combine(Dir, InName));
		}
		FString WriteBytes(const TCHAR* InName, const TArray<uint8>& InBytes) const
		{
			FFileHelper::SaveArrayToFile(InBytes, *FPaths::Combine(Dir, InName));
			return Url(InName);
		}
	private:
		FString Dir;
	};

	/** Runs the reader worker until the condition holds or the time runs out. */
	static bool Pump(Electra::IPlaylistReader& InReader, TFunctionRef<bool()> InDone, double InSeconds = 3.0)
	{
		const double EndTime = FPlatformTime::Seconds() + InSeconds;
		while(FPlatformTime::Seconds() < EndTime)
		{
			InReader.HandleOnce();
			if (InDone())
			{
				return true;
			}
			FPlatformProcess::Sleep(0.005f);
		}
		return false;
	}

	static Electra::TSharedPtrTS<Electra::IPlaylistReader> StartReader(FReaderTestSession& InSession, const FString& InURL)
	{
		Electra::TSharedPtrTS<Electra::IPlaylistReader> Reader = Electra::IPlaylistReaderDASH::Create(&InSession);
		StaticCastSharedPtr<Electra::IPlaylistReaderDASH>(Reader)->LoadAndParse(InURL, Electra::Playlist::FReplayEventParams());
		return Reader;
	}

	static Electra::TSharedPtrTS<Electra::FManifestDASHInternal> CurrentMPD(const Electra::TSharedPtrTS<Electra::IPlaylistReader>& InReader)
	{
		return StaticCastSharedPtr<Electra::IPlaylistReaderDASH>(InReader)->GetCurrentMPD();
	}

	static FString FirstPeriodID(const Electra::TSharedPtrTS<Electra::IPlaylistReader>& InReader)
	{
		Electra::TSharedPtrTS<Electra::FManifestDASHInternal> MPD = CurrentMPD(InReader);
		return MPD.IsValid() && MPD->GetPeriods().Num() ? MPD->GetPeriods()[0]->GetID() : FString();
	}

	static Electra::FTimeValue ParseISO(const TCHAR* InText)
	{
		Electra::FTimeValue Value;
		Electra::ISO8601::ParseDateTime(Value, FString(InText));
		return Value;
	}

	/** Seconds between the session clock and the expected time. */
	static double ClockErrorSeconds(FReaderTestSession& InSession, const Electra::FTimeValue& InExpected)
	{
		return FMath::Abs((InSession.Clock.GetTime() - InExpected).GetAsSeconds());
	}

	static FString DynamicMPD(const TCHAR* InExtraRootAttributes, const TCHAR* InBody, const TCHAR* InPeriodID = TEXT("p1"))
	{
		return FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:00:00Z\"")
			TEXT(" mediaPresentationDuration=\"PT1H\" timeShiftBufferDepth=\"PT30S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\" %s>%s<Period id=\"%s\" start=\"PT0S\"/></MPD>"), InExtraRootAttributes, InBody, InPeriodID);
	}

	static FString StaticMPD(const TCHAR* InExtraRootAttributes, const TCHAR* InBody, const TCHAR* InPeriodID = TEXT("p1"))
	{
		return FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\"")
			TEXT(" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\" %s>%s<Period id=\"%s\"/></MPD>"), InExtraRootAttributes, InBody, InPeriodID);
	}

	static bool InitialLoadDone(FReaderTestSession& InSession)
	{
		return InSession.CountLoaded(Electra::Playlist::EListType::Variant, Electra::Playlist::ELoadType::Initial) > 0 || InSession.GetErrors().Num() > 0;
	}
}

/*********************************************************************************************************************
 * DASHPlaylistReader: MPD download, time synchronization, MPD updates and events in the DASH playlist reader.
 *********************************************************************************************************************/

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderTimeSyncTest, "Media.Electra.Contract.DASHPlaylistReader.UTCTimingSchemesSetTheClock",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderTimeSyncTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// ISO/IEC 23009-1 5.8.4.11 and DASH-IF IOP 4.7: a dynamic MPD is synchronized to the time from its <UTCTiming> element.
	// direct:2014 carries the time in the value, http-xsdate and http-iso fetch it from the URL in the value.
	FTestFolder Folder;
	const FString XsDateURL = Folder.Write(TEXT("xsdate.txt"), TEXT("2033-01-01T00:00:00Z"));
	const FString XsDateEpochURL = Folder.Write(TEXT("xsdate_epoch.txt"), TEXT("2000000000"));
	const FString IsoURL = Folder.Write(TEXT("iso.txt"), TEXT("2034-06-01T12:00:00Z"));
	const FString HeadURL = Folder.Write(TEXT("head.txt"), TEXT("no date header on local files"));
	// 2000000000 and 1956528000 seconds after 1970-01-01T00:00:00Z.
	const FTimeValue Epoch2e9 = ParseISO(TEXT("2033-05-18T03:33:20Z"));
	const FTimeValue Epoch1956528000 = ParseISO(TEXT("2032-01-01T00:00:00Z"));

	struct FCase
	{
		const TCHAR* Name;
		FString UTCTiming;
		FTimeValue Expected;		// invalid: the clock must stay on local time
	};
	const TArray<FCase> Cases =
	{
		{ TEXT("direct ISO time"), TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"2031-05-01T00:00:00Z\"/>"), ParseISO(TEXT("2031-05-01T00:00:00Z")) },
		{ TEXT("direct value that is not a time"), TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"soon\"/>"), FTimeValue() },
		{ TEXT("direct epoch seconds"), TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"1956528000\"/>"), Epoch1956528000 },
		{ TEXT("direct before a fetched scheme"), FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-iso:2014\" value=\"%s\"/><UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"2031-05-01T00:00:00Z\"/>"), *IsoURL), ParseISO(TEXT("2034-06-01T12:00:00Z")) },
		{ TEXT("http-xsdate"), FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-xsdate:2014\" value=\"%s\"/>"), *XsDateURL), ParseISO(TEXT("2033-01-01T00:00:00Z")) },
		{ TEXT("http-xsdate epoch seconds"), FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-xsdate:2014\" value=\"%s\"/>"), *XsDateEpochURL), Epoch2e9 },
		{ TEXT("http-iso"), FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-iso:2014\" value=\"%s\"/>"), *IsoURL), ParseISO(TEXT("2034-06-01T12:00:00Z")) },
		{ TEXT("http-iso epoch seconds"), FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-iso:2014\" value=\"%s\"/>"), *XsDateEpochURL), Epoch2e9 },
		{ TEXT("http-head without Date header"), FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-head:2014\" value=\"%s\"/>"), *HeadURL), FTimeValue() },
		{ TEXT("http-xsdate source missing"), FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-xsdate:2014\" value=\"%s\"/>"), *Folder.Url(TEXT("missing.txt"))), FTimeValue() },
		{ TEXT("unsupported scheme"), TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:ntp:2014\" value=\"pool.example.com\"/>"), FTimeValue() },
		{ TEXT("no UTCTiming"), FString(), FTimeValue() },
	};
	for(int32 i=0; i<Cases.Num(); ++i)
	{
		const FCase& Case = Cases[i];
		const FString Name = FString::Printf(TEXT("mpd%d.mpd"), i);
		const FString URL = Folder.Write(*Name, DynamicMPD(TEXT(""), *Case.UTCTiming));
		FReaderTestSession Session;
		Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
		const bool bDone = Pump(*Reader, [&Session]() { return InitialLoadDone(Session); });
		if (TestTrue(FString::Printf(TEXT("%s: initial load finishes"), Case.Name), bDone))
		{
			TestEqual(FString::Printf(TEXT("%s: no error (%s)"), Case.Name, *FString::Join(Session.GetErrors(), TEXT("; "))), Session.GetErrors().Num(), 0);
			TestEqual(FString::Printf(TEXT("%s: one main playlist loaded message"), Case.Name), Session.CountLoaded(Playlist::EListType::Main, Playlist::ELoadType::Initial), 1);
			if (Case.Expected.IsValid())
			{
				TestTrue(FString::Printf(TEXT("%s: clock follows the timing source (off by %.0f s)"), Case.Name, ClockErrorSeconds(Session, Case.Expected)), ClockErrorSeconds(Session, Case.Expected) < 30.0);
			}
			else
			{
				TestEqual(FString::Printf(TEXT("%s: clock not set"), Case.Name), Session.Clock.GetNumSets(), 0);
			}
			TestEqual(FString::Printf(TEXT("%s: document URL"), Case.Name), CurrentMPD(Reader).IsValid() ? CurrentMPD(Reader)->GetMPDRoot()->GetDocumentURL() : FString(), URL);
		}
		Reader->Close();
	}
	{
		// A static MPD without availabilityStartTime needs no time synchronization; its UTCTiming source is not fetched.
		const FString URL = Folder.Write(TEXT("static.mpd"), StaticMPD(TEXT(""), *FString::Printf(TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-xsdate:2014\" value=\"%s\"/>"), *XsDateURL)));
		FReaderTestSession Session;
		Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
		TestTrue(TEXT("Static: initial load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); }));
		TestEqual(TEXT("Static: clock not set"), Session.Clock.GetNumSets(), 0);
		Reader->Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderUpdateTest, "Media.Electra.Contract.DASHPlaylistReader.MinimumUpdatePeriodReloadsFromLocation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderUpdateTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// ISO/IEC 23009-1 5.4: a dynamic MPD is reloaded after MPD@minimumUpdatePeriod, from <Location> when present (A.11).
	// A relative <Location> is not usable and is ignored. The update keeps the availabilityStartTime of the first MPD.
	FTestFolder Folder;
	const FString UpdateMPD(FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"2026-02-01T00:00:00Z\" publishTime=\"2026-01-01T00:10:00Z\"")
		TEXT(" mediaPresentationDuration=\"PT1H\" timeShiftBufferDepth=\"PT30S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\"><Period id=\"p2\" start=\"PT0S\"/></MPD>")));
	// Only http(s) and data URLs are absolute for <Location>, so the update document is given as a data URL.
	const FTCHARToUTF8 UpdateUtf8(*UpdateMPD);
	const FString UpdateURL = FString(TEXT("data:application/dash+xml;base64,")) + FBase64::Encode(reinterpret_cast<const uint8*>(UpdateUtf8.Get()), UpdateUtf8.Length());
	const FString FirstURL = Folder.Write(TEXT("first.mpd"), DynamicMPD(TEXT("minimumUpdatePeriod=\"PT0.2S\""),
		*FString::Printf(TEXT("<Location>relative.mpd</Location><Location>%s</Location><UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"2026-01-01T00:05:00Z\"/>"), *UpdateURL)));
	FReaderTestSession Session;
	Session.Options.Set(DASH::OptionKey_MinTimeBetweenMPDUpdates, FVariantValue(FTimeValue().SetFromMilliseconds(50)));
	Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, FirstURL);
	if (!TestTrue(TEXT("Initial load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
	{
		Reader->Close();
		return false;
	}
	TestTrue(TEXT("Very small minimumUpdatePeriod is reported"), Session.HasLogContaining(TEXT("really small value")));
	const FTimeValue FirstAST = CurrentMPD(Reader)->GetMPDRoot()->GetAvailabilityStartTime();
	const bool bUpdated = Pump(*Reader, [&Session]() { return Session.CountLoaded(Playlist::EListType::Main, Playlist::ELoadType::Update) > 0; });
	if (TestTrue(TEXT("MPD update loaded"), bUpdated))
	{
		TestTrue(TEXT("Relative Location is reported and ignored"), Session.HasLogContaining(TEXT("not an absolute URL")));
		// Period p2 exists only in the <Location> document; the original URL still serves p1.
		TestEqual(TEXT("Update came from the Location document"), FirstPeriodID(Reader), FString(TEXT("p2")));
		TestEqual(TEXT("availabilityStartTime of the first MPD is kept"), CurrentMPD(Reader)->GetMPDRoot()->GetAvailabilityStartTime().GetAsHNS(), FirstAST.GetAsHNS());
		TestEqual(TEXT("No error"), Session.GetErrors().Num(), 0);
	}
	Reader->Close();
	TestEqual(TEXT("Three event receivers registered"), Session.EventHandler.Receivers.Num(), 3);
	TestEqual(TEXT("Close removes the three event receivers"), Session.EventHandler.NumRemoved, 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderUpdateFailsTest, "Media.Electra.Contract.DASHPlaylistReader.FailedMPDUpdateIsRetriedThenReported",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderUpdateFailsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// An MPD update that keeps failing with 404 is retried once and then reported as a download error.
	FTestFolder Folder;
	const FString FirstURL = Folder.Write(TEXT("first.mpd"), DynamicMPD(TEXT("minimumUpdatePeriod=\"PT1S\""),
		TEXT("<UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"2026-01-01T00:05:00Z\"/>")));
	FReaderTestSession Session;
	Session.Options.Set(DASH::OptionKey_MinTimeBetweenMPDUpdates, FVariantValue(FTimeValue().SetFromMilliseconds(50)));
	Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, FirstURL);
	if (TestTrue(TEXT("Initial load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
	{
		// The document disappears from the server before the update.
		Folder.Delete(TEXT("first.mpd"));
		const bool bFailed = Pump(*Reader, [&Session]() { return Session.GetErrors().Num() > 0; }, 4.5);
		if (TestTrue(TEXT("Update failure reported"), bFailed))
		{
			TestTrue(TEXT("Error names the MPD download"), Session.GetErrors()[0].Contains(TEXT("Failed to download MPD")));
			TestTrue(TEXT("Retry was logged before giving up"), Session.HasLogContaining(TEXT("retrying")));
		}
		TestEqual(TEXT("No update loaded"), Session.CountLoaded(Playlist::EListType::Main, Playlist::ELoadType::Update), 0);
	}
	Reader->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderInitialErrorsTest, "Media.Electra.Contract.DASHPlaylistReader.UnusableMPDDocumentIsReported",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderInitialErrorsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// The MPD must be UTF-8 (ISO/IEC 23009-1 5.2: XML with UTF-8 encoding). A UTF-8 BOM is skipped; UTF-16 and UTF-32
	// documents, a missing document and a document that is not an MPD are reported as errors.
	FTestFolder Folder;
	const FTCHARToUTF8 Utf8(*StaticMPD(TEXT(""), TEXT(""), TEXT("bom")));
	auto WithPrefix = [&Utf8](std::initializer_list<uint8> InPrefix)
	{
		TArray<uint8> Bytes(InPrefix);
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		return Bytes;
	};
	struct FCase
	{
		const TCHAR* Name;
		FString URL;
		const TCHAR* ExpectedError;		// nullptr: the document must load
	};
	const TArray<FCase> Cases =
	{
		{ TEXT("UTF-8 BOM"), Folder.WriteBytes(TEXT("utf8.mpd"), WithPrefix({ 0xEF, 0xBB, 0xBF })), nullptr },
		{ TEXT("UTF-16 BE BOM"), Folder.WriteBytes(TEXT("utf16be.mpd"), WithPrefix({ 0xFE, 0xFF })), TEXT("UTF-16 BE") },
		{ TEXT("UTF-16 LE BOM"), Folder.WriteBytes(TEXT("utf16le.mpd"), WithPrefix({ 0xFF, 0xFE })), TEXT("UTF-16 LE") },
		{ TEXT("UTF-32 BE BOM"), Folder.WriteBytes(TEXT("utf32be.mpd"), WithPrefix({ 0x00, 0x00, 0xFE, 0xFF })), TEXT("UTF-32 BE") },
		{ TEXT("missing document"), Folder.Url(TEXT("missing.mpd")), TEXT("Failed to download MPD") },
		{ TEXT("not an MPD"), Folder.Write(TEXT("other.xml"), TEXT("<Playlist><Entry/></Playlist>")), TEXT("") },
	};
	for(const FCase& Case : Cases)
	{
		FReaderTestSession Session;
		Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, Case.URL);
		const bool bDone = Pump(*Reader, [&Session]() { return InitialLoadDone(Session); });
		if (TestTrue(FString::Printf(TEXT("%s: reader finishes"), Case.Name), bDone))
		{
			const TArray<FString> Errors = Session.GetErrors();
			if (Case.ExpectedError == nullptr)
			{
				TestEqual(FString::Printf(TEXT("%s: no error"), Case.Name), Errors.Num(), 0);
				TestEqual(FString::Printf(TEXT("%s: period parsed"), Case.Name), FirstPeriodID(Reader), FString(TEXT("bom")));
			}
			else if (TestEqual(FString::Printf(TEXT("%s: one error"), Case.Name), Errors.Num(), 1))
			{
				TestTrue(FString::Printf(TEXT("%s: error text (%s)"), Case.Name, *Errors[0]), Errors[0].Contains(Case.ExpectedError));
				TestEqual(FString::Printf(TEXT("%s: no playlist loaded"), Case.Name), Session.CountLoaded(Playlist::EListType::Variant, Playlist::ELoadType::Initial), 0);
			}
		}
		Reader->Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderXLinkTest, "Media.Electra.Contract.DASHPlaylistReader.OnLoadXLinkPeriodsAreFetched",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderXLinkTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// ISO/IEC 23009-1 5.5.3: xlink:actuate="onLoad" elements are fetched before the MPD is used, a relative href is
	// resolved against the MPD URL, and urn:mpeg:dash:resolve-to-zero:2013 removes the element.
	FTestFolder Folder;
	Folder.Write(TEXT("period.xml"), TEXT("<Period id=\"remote\" duration=\"PT5S\"/>"));
	const TCHAR* const XLinkNS = TEXT("xmlns:xlink=\"http://www.w3.org/1999/xlink\"");
	{
		const FString URL = Folder.Write(TEXT("xlink.mpd"), FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" %s type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
			TEXT("<Period id=\"local\" duration=\"PT10S\"/><Period xlink:href=\"period.xml\" xlink:actuate=\"onLoad\"/></MPD>"), XLinkNS));
		FReaderTestSession Session;
		Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
		if (TestTrue(TEXT("Remote: load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
		{
			TestEqual(TEXT("Remote: no error"), Session.GetErrors().Num(), 0);
			Electra::TSharedPtrTS<FManifestDASHInternal> MPD = CurrentMPD(Reader);
			if (TestTrue(TEXT("Remote: two periods"), MPD.IsValid() && MPD->GetPeriods().Num() == 2))
			{
				TestEqual(TEXT("Remote: period from the remote document"), MPD->GetPeriods()[1]->GetID(), FString(TEXT("remote")));
			}
		}
		Reader->Close();
	}
	{
		// A remote element that is not UTF-8 cannot be used and fails the presentation.
		Folder.WriteBytes(TEXT("period16.xml"), TArray<uint8>({ 0xFF, 0xFE, '<', 0, 'P', 0 }));
		const FString URL = Folder.Write(TEXT("bad.mpd"), FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" %s type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
			TEXT("<Period id=\"local\" duration=\"PT10S\"/><Period xlink:href=\"period16.xml\" xlink:actuate=\"onLoad\"/></MPD>"), XLinkNS));
		FReaderTestSession Session;
		Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
		if (TestTrue(TEXT("Bad remote: reader finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
		{
			const TArray<FString> Errors = Session.GetErrors();
			if (TestEqual(TEXT("Bad remote: one error"), Errors.Num(), 1))
			{
				TestTrue(FString::Printf(TEXT("Bad remote: error names the xlink entity (%s)"), *Errors[0]), Errors[0].Contains(TEXT("xlink:onLoad")) && Errors[0].Contains(TEXT("UTF-16 LE")));
			}
			TestEqual(TEXT("Bad remote: no playlist loaded"), Session.CountLoaded(Playlist::EListType::Variant, Playlist::ELoadType::Initial), 0);
		}
		Reader->Close();
	}
	{
		const FString URL = Folder.Write(TEXT("zero.mpd"), FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" %s type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
			TEXT("<Period id=\"local\" duration=\"PT20S\"/><Period xlink:href=\"urn:mpeg:dash:resolve-to-zero:2013\" xlink:actuate=\"onLoad\"/></MPD>"), XLinkNS));
		FReaderTestSession Session;
		Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
		if (TestTrue(TEXT("Resolve to zero: load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
		{
			TestEqual(TEXT("Resolve to zero: no error"), Session.GetErrors().Num(), 0);
			Electra::TSharedPtrTS<FManifestDASHInternal> MPD = CurrentMPD(Reader);
			TestEqual(TEXT("Resolve to zero: period removed"), MPD.IsValid() ? MPD->GetPeriods().Num() : -1, 1);
		}
		Reader->Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderSteeringTest, "Media.Electra.Contract.DASHPlaylistReader.ContentSteeringQueriedBeforeStart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderSteeringTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// ISO/IEC 23009-1 5.8.5.13 / ETSI TS 103 998: with ContentSteering@queryBeforeStart the steering manifest is
	// loaded before the playlist is reported as ready, and its PATHWAY-PRIORITY decides the CDN order.
	FTestFolder Folder;
	const FString SteeringURL = Folder.Write(TEXT("steering.json"), TEXT("{\"VERSION\":1,\"TTL\":300,\"PATHWAY-PRIORITY\":[\"beta\",\"alpha\"]}"));
	const FString URL = Folder.Write(TEXT("steer.mpd"), StaticMPD(TEXT(""),
		*FString::Printf(TEXT("<BaseURL serviceLocation=\"alpha\">https://alpha.example.com/</BaseURL><BaseURL serviceLocation=\"beta\">https://beta.example.com/</BaseURL>")
		TEXT("<ContentSteering defaultServiceLocation=\"alpha\" queryBeforeStart=\"true\">%s</ContentSteering>"), *SteeringURL)));
	FReaderTestSession Session;
	Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
	if (TestTrue(TEXT("Load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
	{
		TestEqual(TEXT("No error"), Session.GetErrors().Num(), 0);
		TestEqual(TEXT("Main playlist loaded once"), Session.CountLoaded(Playlist::EListType::Main, Playlist::ELoadType::Initial), 1);
		TestEqual(TEXT("Variant reported once, after steering"), Session.CountLoaded(Playlist::EListType::Variant, Playlist::ELoadType::Initial), 1);
		TestFalse(TEXT("No steering request outstanding"), Session.Steering->NeedToObtainNewSteeringManifestNow());
		const FString CDNs = Session.Steering->GetCurrentCDNListForDisplay();
		TestTrue(FString::Printf(TEXT("Steering order applied (%s)"), *CDNs), CDNs.Find(TEXT("beta")) != INDEX_NONE && CDNs.Find(TEXT("beta")) < CDNs.Find(TEXT("alpha")));
	}
	Reader->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderCMCDTest, "Media.Electra.Contract.DASHPlaylistReader.ServiceDescriptionCMCDParametersApply",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderCMCDTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// ISO/IEC 23009-1 Annex K: an unscoped MPD level <ServiceDescription> with <ClientDataReporting>/<CMCDParameters>
	// configures CMCD when the player allows playlist parameters. A scoped one is for other clients and is ignored.
	FTestFolder Folder;
	const TCHAR* const Unscoped = TEXT("<ServiceDescription id=\"0\"><ClientDataReporting schemeIdUri=\"urn:example:reporting\" serviceLocations=\"alpha beta\" adaptationSets=\"1 2\">")
		TEXT("<CMCDParameters version=\"1\" mode=\"header\" keys=\"br d ot\" includeInRequests=\"segment mpd steering xlink *\"/>")
		TEXT("<CMCDParameters version=\"1\" mode=\"query\" keys=\"bl\" contentID=\"movie\" sessionID=\"abc\" includeInRequests=\"init chaining callback\"/></ClientDataReporting></ServiceDescription>");
	const TCHAR* const Scoped = TEXT("<ServiceDescription id=\"0\"><Scope schemeIdUri=\"urn:example:scope\"/><ClientDataReporting>")
		TEXT("<CMCDParameters version=\"1\" mode=\"query\" keys=\"br\" contentID=\"c\" sessionID=\"s\"/></ClientDataReporting></ServiceDescription>");
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* Body;
		bool bAllowPlaylist;
		bool bExpectEnabled;
	};
	const FCase Cases[] =
	{
		{ TEXT("unscoped, allowed"), Unscoped, true, true },
		{ TEXT("scoped, allowed"), Scoped, true, false },
		{ TEXT("unscoped, not allowed"), Unscoped, false, false },
	};
	for(const FCase& Case : Cases)
	{
		const FString URL = Folder.Write(TEXT("cmcd.mpd"), StaticMPD(TEXT(""), Case.Body));
		FReaderTestSession Session;
		Session.CMCD->Initialize(TEXT("content-1"), TEXT("session-1"), FString::Printf(TEXT("{\"contentID\":\"content-1\",\"sessionID\":\"session-1\",\"applyPlaylistParams\":%s,\"cmcd\":[]}"), Case.bAllowPlaylist ? TEXT("true") : TEXT("false")));
		Session.CMCD->SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		const bool bEnabledBefore = Session.CMCD->IsEnabled();
		Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
		if (TestTrue(FString::Printf(TEXT("%s: load finishes"), Case.Name), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
		{
			TestFalse(FString::Printf(TEXT("%s: CMCD off before the MPD"), Case.Name), bEnabledBefore);
			TestEqual(FString::Printf(TEXT("%s: CMCD enabled by the MPD"), Case.Name), Session.CMCD->IsEnabled(), Case.bExpectEnabled);
		}
		Reader->Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderEventsTest, "Media.Electra.Contract.DASHPlaylistReader.MPDEventsReloadOrEndThePresentation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderEventsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// ISO/IEC 23009-1 5.10.4: urn:mpeg:dash:event:2012 value 1 asks for an MPD reload, an inband event with a duration
	// ends the presentation at presentation time + duration unless the MPD is newer than the event, and
	// urn:mpeg:dash:event:ttfn:2016 ends the presentation at the event time.
	FTestFolder Folder;
	const TCHAR* const PublishTime = TEXT("publishTime=\"2026-01-01T00:00:00Z\"");
	const FString URL = Folder.Write(TEXT("events.mpd"), StaticMPD(PublishTime, TEXT(""), TEXT("first")));
	FReaderTestSession Session;
	Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
	if (!TestTrue(TEXT("Initial load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
	{
		Reader->Close();
		return false;
	}
	Electra::TSharedPtrTS<IAdaptiveStreamingPlayerAEMSReceiver> Receiver = Session.EventHandler.Receivers.Num() ? Session.EventHandler.Receivers[0].Pin() : nullptr;
	if (!TestTrue(TEXT("Reader registered as event receiver"), Receiver.IsValid()))
	{
		Reader->Close();
		return false;
	}
	auto MakeEvent = [](const TCHAR* InScheme, const TCHAR* InValue, IAdaptiveStreamingPlayerAEMSEvent::EOrigin InOrigin)
	{
		Electra::TSharedPtrTS<DASH::FPlayerEvent> Event = Electra::MakeSharedTS<DASH::FPlayerEvent>();
		Event->SetSchemeIdUri(InScheme);
		Event->SetValue(InValue);
		Event->SetOrigin(InOrigin);
		Event->SetPeriodID(TEXT("first"));
		return Event;
	};
	auto MessageBytes = [](const char* InPublishTime, const char* InTail)
	{
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(InPublishTime), FCStringAnsi::Strlen(InPublishTime));
		Bytes.Add(0);
		Bytes.Append(reinterpret_cast<const uint8*>(InTail), FCStringAnsi::Strlen(InTail));
		return Bytes;
	};
	auto NumUpdates = [&Session]() { return Session.CountLoaded(Playlist::EListType::Main, Playlist::ELoadType::Update); };

	// MPD event value 1: reload the MPD.
	Folder.Write(TEXT("events.mpd"), StaticMPD(PublishTime, TEXT(""), TEXT("second")));
	Receiver->OnMediaPlayerEventReceived(MakeEvent(DASH::Schemes::ManifestEvents::Scheme_urn_mpeg_dash_event_2012, TEXT("1"), IAdaptiveStreamingPlayerAEMSEvent::EOrigin::EventStream), IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode::OnStart);
	if (TestTrue(TEXT("Event value 1 reloads the MPD"), Pump(*Reader, [&]() { return NumUpdates() >= 1; })))
	{
		TestEqual(TEXT("Reloaded MPD is used"), FirstPeriodID(Reader), FString(TEXT("second")));
	}
	// MPD event with another value is not an update request.
	Receiver->OnMediaPlayerEventReceived(MakeEvent(DASH::Schemes::ManifestEvents::Scheme_urn_mpeg_dash_event_2012, TEXT("2"), IAdaptiveStreamingPlayerAEMSEvent::EOrigin::EventStream), IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode::OnStart);
	TestFalse(TEXT("Event value 2 does not reload"), Pump(*Reader, [&]() { return NumUpdates() >= 2; }, 0.3));

	// Inband event without a duration that carries a new MPD: not supported, the MPD is reloaded instead.
	Folder.Write(TEXT("events.mpd"), StaticMPD(PublishTime, TEXT(""), TEXT("third")));
	{
		Electra::TSharedPtrTS<DASH::FPlayerEvent> Event = MakeEvent(DASH::Schemes::ManifestEvents::Scheme_urn_mpeg_dash_event_2012, TEXT("3"), IAdaptiveStreamingPlayerAEMSEvent::EOrigin::InbandEventStream);
		Event->SetPresentationTime(FTimeValue().SetFromSeconds(4.0));
		Event->SetMessageData(MessageBytes("2026-01-01T00:00:10Z", "<MPD/>"));
		Receiver->OnMediaPlayerEventReceived(Event, IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode::OnStart);
	}
	if (TestTrue(TEXT("Inband new-MPD event reloads the MPD"), Pump(*Reader, [&]() { return NumUpdates() >= 2; })))
	{
		TestTrue(TEXT("Unsupported new MPD is reported"), Session.HasLogContaining(TEXT("not supported yet")));
		TestEqual(TEXT("Reloaded MPD after inband event"), FirstPeriodID(Reader), FString(TEXT("third")));
	}
	// A latest-segment request makes the reader reload on its next check.
	Folder.Write(TEXT("events.mpd"), StaticMPD(PublishTime, TEXT(""), TEXT("fourth")));
	StaticCastSharedPtr<IPlaylistReaderDASH>(Reader)->RequestMPDUpdate(IPlaylistReaderDASH::EMPDRequestType::GetLatestSegment);
	if (TestTrue(TEXT("Latest segment request reloads the MPD"), Pump(*Reader, [&]() { return NumUpdates() >= 3; })))
	{
		TestEqual(TEXT("Reloaded MPD after latest segment request"), FirstPeriodID(Reader), FString(TEXT("fourth")));
	}

	// Inband event older than the MPD: ignored.
	{
		Electra::TSharedPtrTS<DASH::FPlayerEvent> Event = MakeEvent(DASH::Schemes::ManifestEvents::Scheme_urn_mpeg_dash_event_2012, TEXT("1"), IAdaptiveStreamingPlayerAEMSEvent::EOrigin::InbandEventStream);
		Event->SetPresentationTime(FTimeValue().SetFromSeconds(5.0));
		Event->SetDuration(FTimeValue().SetFromSeconds(3.0));
		Event->SetMessageData(MessageBytes("2025-12-31T23:00:00Z", ""));
		Receiver->OnMediaPlayerEventReceived(Event, IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode::OnStart);
		Pump(*Reader, []() { return false; }, 0.2);
		TestEqual(TEXT("Event older than the MPD does not end playback"), Session.GetPlaybackEnds().Num(), 0);
	}
	// Inband event newer than the MPD: playback ends at presentation time + duration, the player re-evaluates the timeline.
	{
		const int32 UpdatesBefore = NumUpdates();
		Electra::TSharedPtrTS<DASH::FPlayerEvent> Event = MakeEvent(DASH::Schemes::ManifestEvents::Scheme_urn_mpeg_dash_event_2012, TEXT("1"), IAdaptiveStreamingPlayerAEMSEvent::EOrigin::InbandEventStream);
		Event->SetPresentationTime(FTimeValue().SetFromSeconds(5.0));
		Event->SetDuration(FTimeValue().SetFromSeconds(3.0));
		Event->SetMessageData(MessageBytes("2026-01-01T00:00:30Z", ""));
		Receiver->OnMediaPlayerEventReceived(Event, IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode::OnStart);
		if (TestTrue(TEXT("End event applied"), Pump(*Reader, [&Session]() { return Session.GetPlaybackEnds().Num() > 0; })))
		{
			TestEqual(TEXT("Playback ends at presentation time plus duration"), Session.GetPlaybackEnds()[0].GetAsMilliseconds(), (int64)8000);
			TestEqual(TEXT("Player asked to re-evaluate the timeline"), NumUpdates(), UpdatesBefore + 1);
		}
	}
	// ttfn: playback ends at the event time.
	{
		Electra::TSharedPtrTS<DASH::FPlayerEvent> Event = MakeEvent(DASH::Schemes::ManifestEvents::Scheme_urn_mpeg_dash_event_ttfn_2016, TEXT(""), IAdaptiveStreamingPlayerAEMSEvent::EOrigin::EventStream);
		Event->SetPresentationTime(FTimeValue().SetFromSeconds(6.5));
		Receiver->OnMediaPlayerEventReceived(Event, IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode::OnStart);
		if (TestEqual(TEXT("ttfn ends playback"), Session.GetPlaybackEnds().Num(), 2))
		{
			TestEqual(TEXT("ttfn end time"), Session.GetPlaybackEnds()[1].GetAsMilliseconds(), (int64)6500);
		}
	}
	TestEqual(TEXT("No error"), Session.GetErrors().Num(), 0);
	Reader->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderUpdateErrorsTest, "Media.Electra.Contract.DASHPlaylistReader.UnusableMPDUpdateIsReported",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderUpdateErrorsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// An MPD update that is not UTF-8 or not an MPD is reported as an error. An update with xlink:actuate="onLoad"
	// elements is used once the remote elements are loaded (ISO/IEC 23009-1 5.5.3).
	FTestFolder Folder;
	const FString URL = Folder.Write(TEXT("live.mpd"), StaticMPD(TEXT(""), TEXT(""), TEXT("first")));
	FReaderTestSession Session;
	Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
	if (!TestTrue(TEXT("Initial load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
	{
		Reader->Close();
		return false;
	}
	Electra::TSharedPtrTS<IPlaylistReaderDASH> DashReader = StaticCastSharedPtr<IPlaylistReaderDASH>(Reader);
	const FTCHARToUTF8 Utf8(*StaticMPD(TEXT(""), TEXT(""), TEXT("utf16")));
	TArray<uint8> Utf16Bytes({ 0xFF, 0xFE });
	Utf16Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	Folder.WriteBytes(TEXT("live.mpd"), Utf16Bytes);
	DashReader->RequestMPDUpdate(IPlaylistReaderDASH::EMPDRequestType::MinimumUpdatePeriod);
	if (TestTrue(TEXT("UTF-16 update reported"), Pump(*Reader, [&Session]() { return Session.GetErrors().Num() >= 1; })))
	{
		TestTrue(FString::Printf(TEXT("UTF-16 update error text (%s)"), *Session.GetErrors()[0]), Session.GetErrors()[0].Contains(TEXT("UTF-16 LE")));
		TestEqual(TEXT("Previous MPD stays in use"), FirstPeriodID(Reader), FString(TEXT("first")));
	}
	Folder.Write(TEXT("live.mpd"), TEXT("<Playlist><Entry/></Playlist>"));
	DashReader->RequestMPDUpdate(IPlaylistReaderDASH::EMPDRequestType::MinimumUpdatePeriod);
	TestTrue(TEXT("Update that is not an MPD reported"), Pump(*Reader, [&Session]() { return Session.GetErrors().Num() >= 2; }));
	TestEqual(TEXT("No update loaded after errors"), Session.CountLoaded(Playlist::EListType::Main, Playlist::ELoadType::Update), 0);

	Folder.Write(TEXT("period.xml"), TEXT("<Period id=\"remote\" duration=\"PT5S\"/>"));
	Folder.Write(TEXT("live.mpd"), TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT("<Period id=\"local\" duration=\"PT10S\"/><Period xlink:href=\"period.xml\" xlink:actuate=\"onLoad\"/></MPD>"));
	DashReader->RequestMPDUpdate(IPlaylistReaderDASH::EMPDRequestType::MinimumUpdatePeriod);
	if (TestTrue(TEXT("Update with remote period completes"), Pump(*Reader, [&Session]() { return Session.CountLoaded(Playlist::EListType::Variant, Playlist::ELoadType::Initial) >= 2; })))
	{
		Electra::TSharedPtrTS<FManifestDASHInternal> MPD = CurrentMPD(Reader);
		if (TestTrue(TEXT("Updated MPD has two periods"), MPD.IsValid() && MPD->GetPeriods().Num() == 2))
		{
			TestEqual(TEXT("Remote period of the update resolved"), MPD->GetPeriods()[1]->GetID(), FString(TEXT("remote")));
		}
	}
	TestEqual(TEXT("Only the two bad updates were errors"), Session.GetErrors().Num(), 2);
	Reader->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHReaderElementRequestsTest, "Media.Electra.Contract.DASHPlaylistReader.ElementLoadRequestsComplete",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHReaderElementRequestsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::DASHPlaylistReader;
	using namespace Electra;
	// Index and init segment requests that the manifest hands to the reader are downloaded with their byte range and
	// completed through their callback. A missing segment is retried once and then completed as failed.
	FTestFolder Folder;
	TArray<uint8> Bytes;
	for(int32 i=0; i<64; ++i)
	{
		Bytes.Add((uint8)i);
	}
	const FString SegmentURL = Folder.WriteBytes(TEXT("init.mp4"), Bytes);
	const FString URL = Folder.Write(TEXT("vod.mpd"), StaticMPD(TEXT(""), TEXT("")));
	FReaderTestSession Session;
	Electra::TSharedPtrTS<IPlaylistReader> Reader = StartReader(Session, URL);
	if (!TestTrue(TEXT("Initial load finishes"), Pump(*Reader, [&Session]() { return InitialLoadDone(Session); })))
	{
		Reader->Close();
		return false;
	}
	struct FResult
	{
		int32 NumCalls = 0;
		bool bSuccess = false;
		int64 NumBytes = -1;
		int32 Attempt = 0;
		bool bOwnedByCurrentMPD = false;
	};
	TArray<FResult> Results;
	Results.SetNum(3);
	TArray<Electra::TSharedPtrTS<FMPDLoadRequestDASH>> Requests;
	auto MakeRequest = [&](FMPDLoadRequestDASH::ELoadType InType, const FString& InURL, const TCHAR* InRange, int32 InIndex)
	{
		Electra::TSharedPtrTS<FMPDLoadRequestDASH> Request = Electra::MakeSharedTS<FMPDLoadRequestDASH>();
		Request->LoadType = InType;
		Request->Url.URL = InURL;
		Request->Range = InRange;
		Request->SegmentStreamType = EStreamType::Video;
		Request->Bitrate = 500000;
		Request->CompleteCallback.BindLambda([&Results, &Reader, InIndex](Electra::TSharedPtrTS<FMPDLoadRequestDASH> InRequest, bool bInSuccess)
		{
			FResult& Result = Results[InIndex];
			++Result.NumCalls;
			Result.bSuccess = bInSuccess;
			Result.Attempt = InRequest->Attempt;
			Electra::TSharedPtrTS<FWaitableBuffer> Buffer = InRequest->Request.IsValid() ? InRequest->Request->GetResponseBuffer() : nullptr;
			Result.NumBytes = Buffer.IsValid() ? Buffer->Num() : -1;
			Result.bOwnedByCurrentMPD = InRequest->OwningManifest.Pin() == CurrentMPD(Reader);
		});
		Requests.Emplace(Request);
	};
	MakeRequest(FMPDLoadRequestDASH::ELoadType::InitSegment, SegmentURL, TEXT(""), 0);
	MakeRequest(FMPDLoadRequestDASH::ELoadType::IndexSegment, SegmentURL, TEXT("8-15"), 1);
	MakeRequest(FMPDLoadRequestDASH::ELoadType::Segment, Folder.Url(TEXT("missing.m4s")), TEXT(""), 2);
	TArray<Electra::TWeakPtrTS<FMPDLoadRequestDASH>> WeakRequests;
	for(const Electra::TSharedPtrTS<FMPDLoadRequestDASH>& Request : Requests)
	{
		WeakRequests.Emplace(Request);
	}
	StaticCastSharedPtr<IPlaylistReaderDASH>(Reader)->AddElementLoadRequests(WeakRequests);
	const bool bAllDone = Pump(*Reader, [&Results]() { return Results[0].NumCalls && Results[1].NumCalls && Results[2].NumCalls; }, 4.0);
	if (TestTrue(TEXT("All requests completed"), bAllDone))
	{
		TestTrue(TEXT("Init segment loaded"), Results[0].bSuccess);
		TestEqual(TEXT("Init segment has all bytes"), Results[0].NumBytes, (int64)64);
		TestTrue(TEXT("Request belongs to the current MPD"), Results[0].bOwnedByCurrentMPD);
		TestTrue(TEXT("Index segment loaded"), Results[1].bSuccess);
		TestEqual(TEXT("Index segment honors the byte range"), Results[1].NumBytes, (int64)8);
		TestFalse(TEXT("Missing segment fails"), Results[2].bSuccess);
		TestEqual(TEXT("Missing segment tried twice"), Results[2].Attempt, 2);
		TestEqual(TEXT("Each callback runs once"), Results[0].NumCalls + Results[1].NumCalls + Results[2].NumCalls, 3);
	}
	Reader->Close();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
