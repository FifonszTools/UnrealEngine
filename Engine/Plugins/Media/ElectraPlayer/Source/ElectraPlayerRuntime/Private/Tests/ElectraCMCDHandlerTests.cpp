// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/IConsoleManager.h"
#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "SynchronizedClock.h"
#include "HTTP/HTTPManager.h"
#include "Utilities/URLParser.h"
#include "Player/PlayerSessionServices.h"
#include "Player/AdaptiveStreamingPlayerABR.h"
#include "Player/AdaptiveStreamingPlayerMetrics.h"
#include "Player/CMCDHandler.h"

namespace UE::ElectraPlayerRuntimeTests::CMCDKeys
{
	using namespace Electra;

	/** Player state the CMCD handler reads: buffer levels, play speed, play position and latency, all set by the test. */
	class FCMCDTestLiveControl : public IPlayerABRLiveControl
	{
	public:
		double VideoBufferSeconds = 12.349;
		double AudioBufferSeconds = 8.25;
		double MaxBufferSeconds = 30.0;
		double PlaySpeed = 1.0;
		double PlayPositionSeconds = 10.0;
		double LatencySeconds = 3.0;

		FTimeValue ABRGetPlayPosition() const override { return FTimeValue(PlayPositionSeconds); }
		FTimeRange ABRGetTimeline() const override { return FTimeRange(); }
		FTimeValue ABRGetWallclockTime() const override { return FTimeValue(5000.0); }
		bool ABRIsLive() const override { return false; }
		bool ABRShouldPlayOnLiveEdge() const override { return false; }
		TSharedPtrTS<const FLowLatencyDescriptor> ABRGetLowLatencyDescriptor() const override { return nullptr; }
		FTimeValue ABRGetDesiredLiveEdgeLatency() const override { return FTimeValue(); }
		FTimeValue ABRGetLatency() const override { return FTimeValue(LatencySeconds); }
		FTimeValue ABRGetPlaySpeed() const override { return FTimeValue(PlaySpeed); }
		void ABRGetStreamBufferStats(FABRBufferStats& OutBufferStats, EStreamType ForStream) override
		{
			OutBufferStats.PlayableContentDuration.SetFromSeconds(ForStream == EStreamType::Video ? VideoBufferSeconds : AudioBufferSeconds);
			OutBufferStats.MaxBufferContentDuration.SetFromSeconds(MaxBufferSeconds);
		}
		FTimeRange ABRGetSupportedRenderRateScale() override { return FTimeRange(); }
		void ABRSetRenderRateScale(double InRenderRateScale) override {}
		double ABRGetRenderRateScale() const override { return 1.0; }
		void ABRTriggerClockSync(EClockSyncType InClockSyncType) override {}
		void ABRTriggerPlaylistRefresh() override {}
	};

	/** Session services with a hand-driven player state and a real stream selector. Every other service is absent. */
	class FCMCDTestSession : public IPlayerSessionServices
	{
	public:
		FCMCDTestLiveControl Live;
		TSharedPtrTS<IAdaptiveStreamSelector> Selector;
		FParamDictTS Options;
		FParamDictTS MediaInfo;

		void PostError(const FErrorDetail& Error) override {}
		void PostLog(Facility::EFacility FromFacility, IInfoLog::ELevel /*InLevel*/, const FString& Message) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override {}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return nullptr; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return nullptr; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return Selector; }
		IPlayerABRLiveControl* GetPlayerARBControl() override { return &Live; }
		IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<FCodecSelectionPriorities>(); }
		TSharedPtrTS<IPlayerEntityCache> GetEntityCache() override { return nullptr; }
		TSharedPtrTS<IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		TSharedPtrTS<IPlaylistReader> GetManifestReader() override { return nullptr; }
		TSharedPtrTS<FContentSteeringHandler> GetContentSteeringHandler() override { return nullptr; }
		TSharedPtrTS<FCMCDHandler> GetCMCDHandler() override { return nullptr; }
		IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return nullptr; }
		FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return false; }
		const FVariantValue GetOptionValue(const FName& InOption) override { return FVariantValue(); }
		TSharedPtrTS<FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const FTimeValue& InEndAtTime, EPlayEndReason InEndingReason, TSharedPtrTS<IPlayEndReason> InCustomManifestObject) override {}
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override { return ECustomPropertyResult::Default; }
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, FStreamSelectionAttributes& OutAttributes, EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }

		/** Creates the real stream selector for an on-demand DASH presentation with the given starting bandwidth. */
		void CreateSelector(int64 InBandwidth)
		{
			Selector = IAdaptiveStreamSelector::Create(this);
			Selector->SetFormatType(EMediaFormatType::DASH);
			Selector->SetBandwidth(InBandwidth);
		}
	};

	static const TCHAR* const CMCDSegmentURL = TEXT("https://cdn.example.com/v/seg-1.m4s?token=abc");

	/** What a request looks like after the handler modified it. */
	struct FCMCDResult
	{
		FString URL;
		TMap<FString, TArray<FString>> Headers;

		bool Has(const TCHAR* InHeader, const TCHAR* InEntry) const
		{
			const TArray<FString>* Entries = Headers.Find(InHeader);
			return Entries && Entries->Contains(InEntry);
		}
		bool HasKey(const TCHAR* InKey) const
		{
			for (const TPair<FString, TArray<FString>>& Hdr : Headers)
			{
				for (const FString& Entry : Hdr.Value)
				{
					if (Entry.Equals(InKey) || Entry.StartsWith(FString(InKey) + TEXT("=")))
					{
						return true;
					}
				}
			}
			return false;
		}
		FString Joined(const TCHAR* InHeader) const
		{
			const TArray<FString>* Entries = Headers.Find(InHeader);
			return Entries ? FString::Join(*Entries, TEXT(",")) : FString();
		}
	};

	/** Runs one request through the handler. The extra header the request already has must be kept. */
	static FCMCDResult CMCDRun(FCMCDHandler& InHandler, FCMCDHandler::ERequestType InRequestType, FCMCDHandler::EObjectType InObject, const FCMCDHandler::FRequestObjectInfo& InInfo, const TCHAR* InURL = CMCDSegmentURL, const TCHAR* InCDN = TEXT(""))
	{
		FCMCDResult Result;
		Result.URL = InURL;
		TArray<HTTP::FHTTPHeader> Headers;
		HTTP::FHTTPHeader Keep;
		Keep.Header = TEXT("X-Keep");
		Keep.Value = TEXT("1");
		Headers.Emplace(MoveTemp(Keep));
		InHandler.SetupRequestObject(InRequestType, InObject, Result.URL, Headers, InCDN, InInfo);
		for (int32 i = 1; i < Headers.Num(); ++i)
		{
			TArray<FString> Entries;
			Headers[i].Value.ParseIntoArray(Entries, TEXT(","), true);
			Result.Headers.Emplace(Headers[i].Header, MoveTemp(Entries));
		}
		return Result;
	}

	/** A video media segment of 2.5 Mbps and 2 s with a known next segment. */
	static FCMCDHandler::FRequestObjectInfo CMCDVideoInfo()
	{
		FCMCDHandler::FRequestObjectInfo Info;
		Info.MediaStreamType = EStreamType::Video;
		Info.EncodedBitrate = 2500000;
		Info.ObjectDuration = 2000;
		Info.Deadline = 4000;
		Info.RequestedMaximumThroughput = 9000000;
		FCMCDHandler::FRequestObjectInfo::FNextObjectRequest Next;
		Next.URL = TEXT("https://cdn.example.com/v/seg-2.m4s");
		Info.NextObjectRequest.Emplace(MoveTemp(Next));
		return Info;
	}

	/** Builds a global configuration with content and session ID, no platform key and the given `cmcd` array body. */
	static FString CMCDConfig(const TCHAR* InElements, const TCHAR* InExtra = TEXT(""))
	{
		return FString::Printf(TEXT("{\"contentID\":\"content-1\",\"sessionID\":\"session-1\",\"platformKey\":\"\"%s,\"cmcd\":[%s]}"), InExtra, InElements);
	}

	/** Sends a metrics event through the listener interface the player uses. */
	static IAdaptiveStreamingPlayerMetrics& CMCDMetrics(FCMCDHandler& InHandler)
	{
		return InHandler;
	}
}

using namespace UE::ElectraPlayerRuntimeTests::CMCDKeys;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDKeysV1VideoSegment, "Media.Electra.Contract.CMCDKeys.V1VideoSegmentHeadersCarryEveryKey",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDKeysV1VideoSegment::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	// 2.449999 Mbps must round to 2400 kbps (nearest 100 kbps).
	Session.CreateSelector(2449999);
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("ignored"), TEXT("ignored"), CMCDConfig(TEXT("{}")));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
	Handler.SetStreamType(FCMCDHandler::EStreamType::VOD);
	Handler.SetPlayableBitrateRange(EStreamType::Video, 500000, 6000000);
	TestTrue(TEXT("Handler is enabled"), Handler.IsEnabled());

	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestEqual(TEXT("Header mode leaves the URL alone"), R.URL, FString(CMCDSegmentURL));
	// 12.349 s of video rounds to 12300 ms (nearest 100 ms).
	TestEqual(TEXT("CMCD-Request: buffer length, throughput, next object and startup, sorted"), R.Joined(TEXT("CMCD-Request")), FString(TEXT("bl=12300,mtp=2400,nor=\".%2Fseg-2.m4s\",su")));
	TestEqual(TEXT("CMCD-Object: bitrate and top bitrate in kbps, duration, object type"), R.Joined(TEXT("CMCD-Object")), FString(TEXT("br=2500,d=2000,ot=v,tb=6000")));
	TestEqual(TEXT("CMCD-Session: content id, format, session id, stream type (no v for version 1)"), R.Joined(TEXT("CMCD-Session")), FString(TEXT("cid=\"content-1\",sf=d,sid=\"session-1\",st=v")));
	TestFalse(TEXT("No CMCD-Status without a buffer starvation"), R.Headers.Contains(TEXT("CMCD-Status")));
	TestFalse(TEXT("Deadline is never sent"), R.HasKey(TEXT("dl")));
	TestFalse(TEXT("Requested maximum throughput is never sent"), R.HasKey(TEXT("rtp")));
	TestFalse(TEXT("Play rate 1 is not sent"), R.HasKey(TEXT("pr")));

	// 2.45 Mbps rounds up to 2500 kbps.
	Session.Selector->SetBandwidth(2450000);
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("mtp rounds half up"), R.Has(TEXT("CMCD-Request"), TEXT("mtp=2500")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDKeysObjectTypes, "Media.Electra.Contract.CMCDKeys.ObjectTypesSelectTheirKeys",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDKeysObjectTypes::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{}")));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::HLS);
	Handler.SetStreamType(FCMCDHandler::EStreamType::Live);
	Handler.SetPlayableBitrateRange(EStreamType::Audio, 64000, 128000);

	FCMCDHandler::FRequestObjectInfo Audio;
	Audio.MediaStreamType = EStreamType::Audio;
	Audio.EncodedBitrate = 128999;
	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::AudioOnly, Audio);
	TestTrue(TEXT("Audio: ot=a"), R.Has(TEXT("CMCD-Object"), TEXT("ot=a")));
	TestTrue(TEXT("Audio: bitrate is truncated to kbps"), R.Has(TEXT("CMCD-Object"), TEXT("br=128")));
	TestTrue(TEXT("Audio: top bitrate of the audio range"), R.Has(TEXT("CMCD-Object"), TEXT("tb=128")));
	TestTrue(TEXT("Audio: buffer length from the audio buffer (8.25 s rounds to 8300)"), R.Has(TEXT("CMCD-Request"), TEXT("bl=8300")));
	TestTrue(TEXT("HLS: sf=h"), R.Has(TEXT("CMCD-Session"), TEXT("sf=h")));
	TestTrue(TEXT("Live: st=l"), R.Has(TEXT("CMCD-Session"), TEXT("st=l")));
	TestFalse(TEXT("No selector: no mtp"), R.HasKey(TEXT("mtp")));
	TestFalse(TEXT("No next object: no nor"), R.HasKey(TEXT("nor")));

	FCMCDHandler::FRequestObjectInfo Muxed = CMCDVideoInfo();
	Muxed.NextObjectRequest.Reset();
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::MuxedAudioAndVideo, Muxed);
	TestTrue(TEXT("Muxed: ot=av"), R.Has(TEXT("CMCD-Object"), TEXT("ot=av")));
	TestTrue(TEXT("Muxed: version 1 buffer length is video plus audio"), R.Has(TEXT("CMCD-Request"), TEXT("bl=20600")));
	TestFalse(TEXT("Muxed video without a video range: no tb"), R.HasKey(TEXT("tb")));

	FCMCDHandler::FRequestObjectInfo Init;
	Init.MediaStreamType = EStreamType::Audio;
	Init.EncodedBitrate = 64000;
	Init.ObjectDuration = 2000;
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::InitSegment, FCMCDHandler::EObjectType::InitSegment, Init);
	TestTrue(TEXT("Init: ot=i"), R.Has(TEXT("CMCD-Object"), TEXT("ot=i")));
	TestTrue(TEXT("Init: br is sent"), R.Has(TEXT("CMCD-Object"), TEXT("br=64")));
	TestFalse(TEXT("Init: no buffer length"), R.HasKey(TEXT("bl")));
	TestFalse(TEXT("Init: no duration"), R.HasKey(TEXT("d")));

	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Playlist, FCMCDHandler::EObjectType::ManifestOrPlaylist, CMCDVideoInfo());
	TestTrue(TEXT("Playlist: ot=m"), R.Has(TEXT("CMCD-Object"), TEXT("ot=m")));
	TestFalse(TEXT("Playlist: no media keys"), R.HasKey(TEXT("br")) || R.HasKey(TEXT("bl")) || R.HasKey(TEXT("d")) || R.HasKey(TEXT("nor")));
	TestTrue(TEXT("Playlist: common session keys"), R.Has(TEXT("CMCD-Session"), TEXT("sid=\"session-1\"")));

	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Other, FCMCDHandler::EObjectType::Other, FCMCDHandler::FRequestObjectInfo());
	TestTrue(TEXT("Other: ot=o"), R.Has(TEXT("CMCD-Object"), TEXT("ot=o")));

	FCMCDHandler::FRequestObjectInfo Sub;
	Sub.MediaStreamType = EStreamType::Subtitle;
	Sub.EncodedBitrate = 3000;
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::CaptionOrSubtitle, Sub);
	TestTrue(TEXT("Subtitle: ot=c"), R.Has(TEXT("CMCD-Object"), TEXT("ot=c")));
	TestFalse(TEXT("Subtitle: no buffer length"), R.HasKey(TEXT("bl")));
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::TimedTextTrack, Sub);
	TestTrue(TEXT("Timed text: ot=tt"), R.Has(TEXT("CMCD-Object"), TEXT("ot=tt")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDKeysQueryMode, "Media.Electra.Contract.CMCDKeys.QueryModeAddsOneSortedEncodedArgument",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDKeysQueryMode::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"mode\":\"query\",\"keys\":\"br,bl,cid,ot,sf,sid\"}")));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestEqual(TEXT("Query mode adds no header"), R.Headers.Num(), 0);

	FURL_RFC3986 Parsed;
	TestTrue(TEXT("Result URL parses"), Parsed.Parse(R.URL));
	TArray<FURL_RFC3986::FQueryParam> Params;
	Parsed.GetQueryParams(Params, true, false);
	FString Token, CMCD;
	int32 NumCMCD = 0;
	for (const FURL_RFC3986::FQueryParam& P : Params)
	{
		if (P.Name == TEXT("token")) { Token = P.Value; }
		if (P.Name == TEXT("CMCD")) { CMCD = P.Value; ++NumCMCD; }
	}
	TestEqual(TEXT("Existing query argument is kept"), Token, FString(TEXT("abc")));
	TestEqual(TEXT("Exactly one CMCD argument"), NumCMCD, 1);
	TestEqual(TEXT("All keys of all groups in one alphabetically sorted list"), CMCD, FString(TEXT("bl=12300,br=2500,cid=\"content-1\",ot=v,sf=d,sid=\"session-1\"")));
	TestFalse(TEXT("Reserved characters are percent-encoded in the URL"), R.URL.Contains(TEXT("\"")));

	// A second pass on the same URL replaces the argument instead of adding another one.
	FCMCDResult R2 = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo(), *R.URL);
	Parsed.Parse(R2.URL);
	Params.Reset();
	Parsed.GetQueryParams(Params, true, false);
	NumCMCD = 0;
	for (const FURL_RFC3986::FQueryParam& P : Params)
	{
		NumCMCD += P.Name == TEXT("CMCD") ? 1 : 0;
	}
	TestEqual(TEXT("Second pass keeps a single CMCD argument"), NumCMCD, 1);

	// The player strips the argument again from a URL it reuses.
	const FString Stripped = Handler.RemoveParamsFromURL(R.URL);
	TestFalse(TEXT("RemoveParamsFromURL drops CMCD"), Stripped.Contains(TEXT("CMCD=")));
	TestTrue(TEXT("RemoveParamsFromURL keeps other arguments"), Stripped.Contains(TEXT("token=abc")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDKeysPlayStates, "Media.Electra.Contract.CMCDKeys.PlayRateStartupAndStarvationFollowPlayback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDKeysPlayStates::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{}")));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
	Handler.SetStreamType(FCMCDHandler::EStreamType::LowLatencyLive);

	Session.Live.PlaySpeed = 1.5;
	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("Version 1 play rate goes to the session group"), R.Has(TEXT("CMCD-Session"), TEXT("pr=1.5")));
	TestTrue(TEXT("Version 1 reports low-latency live as st=l"), R.Has(TEXT("CMCD-Session"), TEXT("st=l")));
	TestTrue(TEXT("Startup flag before the first buffering ends"), R.Has(TEXT("CMCD-Request"), TEXT("su")));
	Session.Live.PlaySpeed = 2.0;
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("Whole play rate has no fraction"), R.Has(TEXT("CMCD-Session"), TEXT("pr=2")));
	Session.Live.PlaySpeed = 1.0;

	CMCDMetrics(Handler).ReportBufferingStart(Metrics::EBufferingReason::Initial);
	CMCDMetrics(Handler).ReportBufferingEnd(Metrics::EBufferingReason::Initial);
	CMCDMetrics(Handler).ReportPlaybackStart();
	CMCDMetrics(Handler).ReportPlaybackResumed();
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestFalse(TEXT("No startup flag after buffering ended"), R.HasKey(TEXT("su")));
	TestFalse(TEXT("No starvation yet"), R.HasKey(TEXT("bs")));

	// The video buffer runs dry: the next request reports the starvation and the startup phase again, once.
	Session.Live.VideoBufferSeconds = 0.0;
	CMCDMetrics(Handler).ReportBufferingStart(Metrics::EBufferingReason::Rebuffering);
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("Rebuffering: bs in the status group"), R.Has(TEXT("CMCD-Status"), TEXT("bs")));
	TestTrue(TEXT("Rebuffering: startup flag again"), R.Has(TEXT("CMCD-Request"), TEXT("su")));
	TestTrue(TEXT("Rebuffering: empty buffer reported as bl=0"), R.Has(TEXT("CMCD-Request"), TEXT("bl=0")));
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestFalse(TEXT("bs is sent only once per starvation"), R.HasKey(TEXT("bs")));
	CMCDMetrics(Handler).ReportBufferingEnd(Metrics::EBufferingReason::Rebuffering);

	// Bandwidth limits add the custom limit reason key to the object group, and removing the limit removes it.
	Handler.SetBandwidthLimit(EStreamType::Video, 3000000, TEXT("hdcp"));
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("Limit reason uses the default custom key"), R.Has(TEXT("CMCD-Object"), TEXT("com.epicgames.limit-reason=\"hdcp\"")));
	Handler.SetBandwidthLimit(EStreamType::Video, 0, TEXT("hdcp"));
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestFalse(TEXT("Limit removed: no reason"), R.HasKey(TEXT("com.epicgames.limit-reason")));
	CMCDMetrics(Handler).ReportPlaybackPaused();
	CMCDMetrics(Handler).ReportPlaybackEnded();
	CMCDMetrics(Handler).ReportPlaybackStopped();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDKeysV2Lists, "Media.Electra.Contract.CMCDKeys.V2KeysUseInnerListsAndSequenceNumbers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDKeysV2Lists::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"v\":2}")));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
	Handler.SetStreamType(FCMCDHandler::EStreamType::LowLatencyLive);
	Handler.SetPlayableBitrateRange(EStreamType::Video, 500000, 6000000);
	Handler.SetBandwidthLimit(EStreamType::Video, 3000000, TEXT("hdcp"));

	FCMCDHandler::FRequestObjectInfo Info = CMCDVideoInfo();
	FCMCDHandler::FRequestObjectInfo::FNextObjectRequest Part;
	Part.Range = TEXT("100-199");
	Info.NextObjectRequest.Emplace(MoveTemp(Part));
	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info);
	TestTrue(TEXT("v=2 in the session group"), R.Has(TEXT("CMCD-Session"), TEXT("v=2")));
	TestTrue(TEXT("Low-latency live is st=ll in version 2"), R.Has(TEXT("CMCD-Session"), TEXT("st=ll")));
	TestTrue(TEXT("br carries the stream type"), R.Has(TEXT("CMCD-Object"), TEXT("br=(2500;v)")));
	TestTrue(TEXT("tb carries the stream type"), R.Has(TEXT("CMCD-Object"), TEXT("tb=(6000;v)")));
	TestTrue(TEXT("lb is the lowest bitrate"), R.Has(TEXT("CMCD-Object"), TEXT("lb=(500;v)")));
	TestTrue(TEXT("bl carries the stream type"), R.Has(TEXT("CMCD-Request"), TEXT("bl=(12300;v)")));
	TestTrue(TEXT("Live latency in ms"), R.Has(TEXT("CMCD-Request"), TEXT("ltc=3000")));
	TestTrue(TEXT("Playhead time in ms"), R.Has(TEXT("CMCD-Status"), TEXT("pt=10000")));
	TestTrue(TEXT("First request has sequence number 0"), R.Has(TEXT("CMCD-Request"), TEXT("sn=0")));
	FString NextEnc, CurEnc;
	FURL_RFC3986::UrlEncode(NextEnc, TEXT("./seg-2.m4s"), FString());
	FURL_RFC3986::UrlEncode(CurEnc, TEXT("seg-1.m4s?token=abc"), FString());
	const FString ExpectedNor = FString::Printf(TEXT("nor=(\"%s\" \"%s\";r=\"100-199\")"), *NextEnc, *CurEnc);
	TestTrue(FString::Printf(TEXT("nor is a list; a range-only entry names the current object with r (want %s, got %s)"), *ExpectedNor, *R.Joined(TEXT("CMCD-Request"))), R.Has(TEXT("CMCD-Request"), *ExpectedNor));
	TestFalse(TEXT("nrr is dropped in version 2"), R.HasKey(TEXT("nrr")));
	TestFalse(TEXT("tpb is not part of the default key set"), R.HasKey(TEXT("tpb")));
	TestFalse(TEXT("No target buffer length before any buffering"), R.HasKey(TEXT("tbl")));

	CMCDMetrics(Handler).ReportBufferingStart(Metrics::EBufferingReason::Initial);
	CMCDMetrics(Handler).ReportBufferingEnd(Metrics::EBufferingReason::Initial);
	CMCDMetrics(Handler).ReportPlaybackResumed();
	CMCDMetrics(Handler).ReportPlaybackStart();
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("Second request has sequence number 1"), R.Has(TEXT("CMCD-Request"), TEXT("sn=1")));
	TestTrue(TEXT("Target buffer length from the max buffer duration"), R.Has(TEXT("CMCD-Request"), TEXT("tbl=(30000;v)")));
	TestTrue(TEXT("State is playing"), R.Has(TEXT("CMCD-Request"), TEXT("sta=p")));
	TestTrue(TEXT("Media start delay is sent once"), R.HasKey(TEXT("msd")));
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestFalse(TEXT("Media start delay is not repeated"), R.HasKey(TEXT("msd")));

	FCMCDHandler::FRequestObjectInfo Audio;
	Audio.MediaStreamType = EStreamType::Audio;
	Audio.EncodedBitrate = 128000;
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::AudioOnly, Audio);
	TestTrue(TEXT("Audio br carries a"), R.Has(TEXT("CMCD-Object"), TEXT("br=(128;a)")));
	TestTrue(TEXT("Audio bl carries a"), R.Has(TEXT("CMCD-Request"), TEXT("bl=(8300;a)")));
	TestTrue(TEXT("Audio tbl"), R.Has(TEXT("CMCD-Request"), TEXT("tbl=(30000;a)")));

	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::MuxedAudioAndVideo, CMCDVideoInfo());
	TestTrue(TEXT("Muxed bl lists both"), R.Has(TEXT("CMCD-Request"), TEXT("bl=(12300;v 8300;a)")));

	CMCDMetrics(Handler).ReportPlaybackPaused();
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("State is paused"), R.Has(TEXT("CMCD-Request"), TEXT("sta=a")));
	CMCDMetrics(Handler).ReportPlaybackEnded();
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("State is ended"), R.Has(TEXT("CMCD-Request"), TEXT("sta=e")));
	CMCDMetrics(Handler).ReportPlaybackStopped();
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("Stop after the end keeps the ended state"), R.Has(TEXT("CMCD-Request"), TEXT("sta=e")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDKeysV2Starvation, "Media.Electra.Contract.CMCDKeys.V2StarvationCountsOnlyRebuffering",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDKeysV2Starvation::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"v\":2,\"keys\":\"bs,bsa,bsd,bsda\"}")));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);

	// One short video rebuffering.
	Session.Live.VideoBufferSeconds = 0.0;
	CMCDMetrics(Handler).ReportBufferingStart(Metrics::EBufferingReason::Rebuffering);
	Session.Live.VideoBufferSeconds = 4.0;
	CMCDMetrics(Handler).ReportBufferingEnd(Metrics::EBufferingReason::Rebuffering);
	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(TEXT("bsa counts one video starvation"), R.Has(TEXT("CMCD-Status"), TEXT("bsa=(1;v)")));
	TestTrue(TEXT("bsd lists one video starvation"), R.Joined(TEXT("CMCD-Status")).Contains(TEXT("bsd=(")));
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestFalse(TEXT("bsd is reported once"), R.Joined(TEXT("CMCD-Status")).Contains(TEXT("bsd=")));

	// A seek is not a buffer starvation. Its buffering must not add a starvation duration.
	CMCDMetrics(Handler).ReportBufferingStart(Metrics::EBufferingReason::Seeking);
	CMCDMetrics(Handler).ReportBufferingEnd(Metrics::EBufferingReason::Seeking);
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	const FString Status = R.Joined(TEXT("CMCD-Status"));
	TestFalse(FString::Printf(TEXT("No starvation duration after a seek (status: %s)"), *Status), Status.Contains(TEXT("bsd=")));
	TestTrue(FString::Printf(TEXT("Starvation count unchanged after a seek (status: %s)"), *Status), Status.Contains(TEXT("bsa=(1;v)")));
	// The total starvation duration must stay below one second (the rebuffering above took no time).
	int32 TotalMs = -1;
	int32 Pos = Status.Find(TEXT("bsda=("));
	if (Pos >= 0)
	{
		LexFromString(TotalMs, *Status.Mid(Pos + 6));
	}
	TestTrue(FString::Printf(TEXT("Total starvation duration stays small (%d ms)"), TotalMs), TotalMs >= 0 && TotalMs < 1000);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDKeysEscapedStrings, "Media.Electra.Contract.CMCDKeys.ContentAndSessionIdAreEscapedStrings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDKeysEscapedStrings::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// CMCD string values are Structured Field strings: a double quote or a backslash inside must be escaped with a backslash.
	FCMCDTestSession Session;
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("movie \"one\""), TEXT("a\\b"), TEXT("{\"platformKey\":\"\",\"cmcd\":[{\"keys\":\"cid,sid\"}]}"));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
	TestTrue(TEXT("Handler is enabled"), Handler.IsEnabled());
	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestTrue(FString::Printf(TEXT("cid escapes the quotes (got %s)"), *R.Joined(TEXT("CMCD-Session"))), R.Has(TEXT("CMCD-Session"), TEXT("cid=\"movie \\\"one\\\"\"")));
	TestTrue(FString::Printf(TEXT("sid escapes the backslash (got %s)"), *R.Joined(TEXT("CMCD-Session"))), R.Has(TEXT("CMCD-Session"), TEXT("sid=\"a\\\\b\"")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDConfigKeyLists, "Media.Electra.Contract.CMCDConfig.KeyListDisableListAndVersionGates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDConfigKeyLists::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"keys\":\"br, ot ,sn,nokey\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
		TestEqual(TEXT("Only listed keys; unknown and version 2 keys are ignored in version 1"), R.Joined(TEXT("CMCD-Object")), FString(TEXT("br=2500,ot=v")));
		TestEqual(TEXT("Only the object group is sent"), R.Headers.Num(), 1);
	}
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"keys\":\"*\",\"disable\":\"br,sid,sn\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
		TestFalse(TEXT("Disabled br"), R.HasKey(TEXT("br")));
		TestFalse(TEXT("Disabled sid"), R.HasKey(TEXT("sid")));
		TestTrue(TEXT("Other keys stay"), R.HasKey(TEXT("cid")) && R.HasKey(TEXT("ot")) && R.HasKey(TEXT("d")));
	}
	{
		// Version 2 keeps v enabled even if disabled, and an explicit key list can enable tpb.
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"v\":2,\"keys\":\"tpb,nrr,ot\",\"disable\":\"v\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		Handler.SetBandwidthLimit(EStreamType::Video, 3000000, TEXT("hdcp"));
		Handler.SetBandwidthLimit(EStreamType::Audio, 96000, TEXT("hdcp"));
		FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
		TestTrue(TEXT("v cannot be disabled in version 2"), R.Has(TEXT("CMCD-Session"), TEXT("v=2")));
		TestTrue(TEXT("tpb enabled explicitly"), R.Has(TEXT("CMCD-Object"), TEXT("tpb=(3000;v)")));
		TestFalse(TEXT("nrr is removed in version 2 even if listed"), R.HasKey(TEXT("nrr")));
		FCMCDHandler::FRequestObjectInfo Audio;
		Audio.MediaStreamType = EStreamType::Audio;
		R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::AudioOnly, Audio);
		TestTrue(TEXT("Audio tpb"), R.Has(TEXT("CMCD-Object"), TEXT("tpb=(96;a)")));
	}
	{
		// Version 1 range requests: nrr alone for a range in the same object, nor plus nrr for a range in another object.
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"keys\":\"nor,nrr\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		FCMCDHandler::FRequestObjectInfo Info;
		Info.NextObjectRequest.AddDefaulted();
		Info.NextObjectRequest[0].Range = TEXT("200-299");
		FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info);
		TestEqual(TEXT("Range only: nrr"), R.Joined(TEXT("CMCD-Request")), FString(TEXT("nrr=200-299")));
		Info.NextObjectRequest[0].URL = TEXT("https://cdn.example.com/v/sub/seg 3.m4s");
		R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info);
		TestEqual(TEXT("URL and range: nor relative and encoded, plus nrr"), R.Joined(TEXT("CMCD-Request")), FString(TEXT("nor=\".%2Fsub%2Fseg%203.m4s\",nrr=200-299")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDConfigRequestFilters, "Media.Electra.Contract.CMCDConfig.IncludeCDNAndHostFiltersPickTheElement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDConfigRequestFilters::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	const FCMCDHandler::FRequestObjectInfo Info = CMCDVideoInfo();
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"include\":\"segment\",\"keys\":\"ot\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestEqual(TEXT("segment: media segment"), CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info).Headers.Num(), 1);
		TestEqual(TEXT("segment: init segment"), CMCDRun(Handler, FCMCDHandler::ERequestType::InitSegment, FCMCDHandler::EObjectType::InitSegment, Info).Headers.Num(), 1);
		TestEqual(TEXT("segment: index segment"), CMCDRun(Handler, FCMCDHandler::ERequestType::IndexSegment, FCMCDHandler::EObjectType::InitSegment, Info).Headers.Num(), 1);
		TestEqual(TEXT("segment: no playlist"), CMCDRun(Handler, FCMCDHandler::ERequestType::Playlist, FCMCDHandler::EObjectType::ManifestOrPlaylist, Info).Headers.Num(), 0);
		TestEqual(TEXT("segment: no DRM"), CMCDRun(Handler, FCMCDHandler::ERequestType::DRM, FCMCDHandler::EObjectType::Other, Info).Headers.Num(), 0);
	}
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"include\":\"playlist,steering,drm,other\",\"keys\":\"ot\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestEqual(TEXT("playlist: first playlist"), CMCDRun(Handler, FCMCDHandler::ERequestType::FirstPlaylist, FCMCDHandler::EObjectType::ManifestOrPlaylist, Info).Headers.Num(), 1);
		TestEqual(TEXT("playlist: update"), CMCDRun(Handler, FCMCDHandler::ERequestType::PlaylistUpdate, FCMCDHandler::EObjectType::ManifestOrPlaylist, Info).Headers.Num(), 1);
		TestEqual(TEXT("steering"), CMCDRun(Handler, FCMCDHandler::ERequestType::Steering, FCMCDHandler::EObjectType::Other, Info).Headers.Num(), 1);
		TestEqual(TEXT("drm"), CMCDRun(Handler, FCMCDHandler::ERequestType::DRM, FCMCDHandler::EObjectType::Other, Info).Headers.Num(), 1);
		TestEqual(TEXT("other"), CMCDRun(Handler, FCMCDHandler::ERequestType::Other, FCMCDHandler::EObjectType::Other, Info).Headers.Num(), 1);
		TestEqual(TEXT("no segment"), CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info).Headers.Num(), 0);
	}
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"include\":\"firstplaylist\",\"keys\":\"ot\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestEqual(TEXT("firstplaylist: first playlist"), CMCDRun(Handler, FCMCDHandler::ERequestType::FirstPlaylist, FCMCDHandler::EObjectType::ManifestOrPlaylist, Info).Headers.Num(), 1);
		TestEqual(TEXT("firstplaylist: not later playlists"), CMCDRun(Handler, FCMCDHandler::ERequestType::Playlist, FCMCDHandler::EObjectType::ManifestOrPlaylist, Info).Headers.Num(), 0);
	}
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"cdns\":\"cdn-a, .\",\"keys\":\"ot\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestEqual(TEXT("CDN match is case-insensitive"), CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, CMCDSegmentURL, TEXT("CDN-A")).Headers.Num(), 1);
		TestEqual(TEXT("Dot matches the default (empty) CDN"), CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, CMCDSegmentURL, TEXT("")).Headers.Num(), 1);
		TestEqual(TEXT("Dot matches the dot pathway"), CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, CMCDSegmentURL, TEXT(".")).Headers.Num(), 1);
		TestEqual(TEXT("Other CDN is not touched"), CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, CMCDSegmentURL, TEXT("cdn-b")).Headers.Num(), 0);
	}
	{
		// First element only for hosts under example.net (query mode), second for exactly cdn.example.com (headers).
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"hosts\":\"*.example.net\",\"mode\":\"query\",\"keys\":\"ot\"},{\"hosts\":\"cdn.example.com, other.example.org\",\"keys\":\"ot,sid\",\"sessionID\":\"element-session\"}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, TEXT("https://edge7.example.net/v/seg-1.m4s"));
		TestTrue(TEXT("Wildcard host uses the first element (query)"), R.URL.Contains(TEXT("CMCD=ot%3Dv")) && R.Headers.Num() == 0);
		R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, TEXT("https://cdn.example.com/v/seg-1.m4s"));
		TestTrue(TEXT("Exact host uses the second element (headers)"), R.Has(TEXT("CMCD-Object"), TEXT("ot=v")));
		TestTrue(TEXT("Element session ID overrides the global one"), R.Has(TEXT("CMCD-Session"), TEXT("sid=\"element-session\"")));
		R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, TEXT("https://unknown.example.com/v/seg-1.m4s"));
		TestEqual(TEXT("Unlisted host is not touched"), R.Headers.Num(), 0);
		TestFalse(TEXT("Unlisted host URL is not touched"), R.URL.Contains(TEXT("CMCD")));
		R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, Info, TEXT("https://exampleXnet/v/seg-1.m4s"));
		TestEqual(TEXT("A dot in a wildcard host is literal"), R.Headers.Num(), 0);
		TestFalse(TEXT("A dot in a wildcard host is literal (URL)"), R.URL.Contains(TEXT("CMCD")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDConfigRejects, "Media.Electra.Contract.CMCDConfig.InvalidElementsAreSkippedAndGlobalsApply",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDConfigRejects::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	{
		// Every element is invalid: wrong type, request version 3, event version 1, unknown mode, event without events,
		// event without a target URL, event with a bad URL filter, a non-object entry. Nothing is left, so CMCD is off.
		AddExpectedMessagePlain(TEXT("CMCD element"), EAutomationExpectedMessageFlags::Contains, 0);
		AddExpectedMessagePlain(TEXT("CMCD request element mode"), EAutomationExpectedMessageFlags::Contains, 0);
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(
			TEXT("{\"type\":\"bogus\"},{\"v\":3},{\"type\":\"event\",\"v\":1,\"events\":\"ps\"},{\"mode\":\"body\"},")
			TEXT("{\"type\":\"event\"},{\"type\":\"event\",\"events\":\"ps,t\"},{\"type\":\"event\",\"events\":\"ps\",\"target\":\"https://report.example.com/\",\"urlfilter\":\"bogus\"},")
			TEXT("{\"type\":\"event\",\"events\":\" , \",\"target\":\"https://report.example.com/\"},42")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestFalse(TEXT("No valid element: disabled"), Handler.IsEnabled());
	}
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), TEXT("{\"cmcd\":[]}"));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestFalse(TEXT("Empty element list: disabled until the playlist provides one"), Handler.IsEnabled());
		TestTrue(TEXT("Playlist parameters are allowed by default"), Handler.UseParametersFromPlaylist());
		TestEqual(TEXT("Default playlist import key"), Handler.UsePlaylistParametersFromKey(), FString(TEXT("EPIC-CMCD")));
	}
	{
		// The configuration's own IDs win over the arguments, and global switches are read.
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT(""), TEXT(""), TEXT("{\"contentID\":\"cfg-content\",\"sessionID\":\"cfg-session\",\"platformKey\":\"\",\"applyPlaylistParams\":false,\"importFromPlaylistKey\":\"MY-KEY\",\"cmcd\":[{\"keys\":\"cid,sid\"}]}"));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::HLS);
		TestTrue(TEXT("IDs from the configuration enable the handler"), Handler.IsEnabled());
		TestFalse(TEXT("applyPlaylistParams false"), Handler.UseParametersFromPlaylist());
		TestEqual(TEXT("Custom import key"), Handler.UsePlaylistParametersFromKey(), FString(TEXT("MY-KEY")));
		FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
		TestEqual(TEXT("Configuration IDs are used"), R.Joined(TEXT("CMCD-Session")), FString(TEXT("cid=\"cfg-content\",sid=\"cfg-session\"")));
	}
	{
		// A custom platform key names the platform identifier entry.
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), TEXT("{\"platformKey\":\"com.example.plat\",\"cmcd\":[{\"keys\":\"ot\"}]}"));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
		const FString SessionGroup = R.Joined(TEXT("CMCD-Session"));
		TestTrue(FString::Printf(TEXT("Platform entry uses the custom key or is absent without a platform id (%s)"), *SessionGroup), SessionGroup.IsEmpty() || SessionGroup.StartsWith(TEXT("com.example.plat=\"")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDConfigPlaylistUpdate, "Media.Electra.Contract.CMCDConfig.PlaylistUpdateGoesFirstWithoutGlobalOnlyKeys",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDConfigPlaylistUpdate::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCMCDTestSession Session;
	FCMCDHandler Handler(&Session);
	Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{\"keys\":\"ot\"}")));
	Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);

	// A broken update is ignored and the global element stays.
	Handler.UpdateParameters(TEXT("{\"cmcd\":["));
	FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestEqual(TEXT("Broken update: global element still applies"), R.Joined(TEXT("CMCD-Object")), FString(TEXT("ot=v")));

	// A playlist element goes before the global one. Hosts and disable lists are only allowed globally and are ignored here.
	Handler.UpdateParameters(TEXT("{\"contentID\":\"ignored\",\"cmcd\":[{\"mode\":\"query\",\"keys\":\"br,cid\",\"hosts\":\"nomatch.example.org\",\"disable\":\"br\"}]}"));
	R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
	TestEqual(TEXT("Playlist element wins: no headers"), R.Headers.Num(), 0);
	FURL_RFC3986 Parsed;
	Parsed.Parse(R.URL);
	TArray<FURL_RFC3986::FQueryParam> Params;
	Parsed.GetQueryParams(Params, true, false);
	FString CMCD;
	for (const FURL_RFC3986::FQueryParam& P : Params)
	{
		if (P.Name == TEXT("CMCD")) { CMCD = P.Value; }
	}
	TestEqual(TEXT("Playlist element: br kept, global content ID used"), CMCD, FString(TEXT("br=2500,cid=\"content-1\"")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDConfigCVarDefaults, "Media.Electra.Contract.CMCDConfig.CVarSelectsBuiltInConfiguration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDConfigCVarDefaults::RunTest(const FString& Parameters)
{
	using namespace Electra;
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Electra.CMCDMetrics"));
	if (!TestNotNull(TEXT("CMCD console variable exists"), CVar))
	{
		return false;
	}
	const int32 Saved = CVar->GetInt();
	FCMCDTestSession Session;
	struct FCase
	{
		int32 Value;
		bool bEnabled;
		const TCHAR* Version;
	};
	const FCase Cases[] = { { 0, false, nullptr }, { 1, false, nullptr }, { 2, true, nullptr }, { 3, true, TEXT("v=2") } };
	for (const FCase& Case : Cases)
	{
		CVar->Set(Case.Value, ECVF_SetByCode);
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), FString());
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestEqual(FString::Printf(TEXT("CVar %d: enabled state"), Case.Value), Handler.IsEnabled(), Case.bEnabled);
		if (Case.bEnabled)
		{
			FCMCDResult R = CMCDRun(Handler, FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, CMCDVideoInfo());
			TestTrue(FString::Printf(TEXT("CVar %d: content ID from the arguments"), Case.Value), R.Has(TEXT("CMCD-Session"), TEXT("cid=\"content-1\"")));
			TestEqual(FString::Printf(TEXT("CVar %d: version"), Case.Value), R.Has(TEXT("CMCD-Session"), TEXT("v=2")), Case.Version != nullptr);
		}
	}
	// Disabled by the CVar even with a valid configuration.
	CVar->Set(0, ECVF_SetByCode);
	{
		FCMCDHandler Handler(&Session);
		Handler.Initialize(TEXT("content-1"), TEXT("session-1"), CMCDConfig(TEXT("{}")));
		Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		TestFalse(TEXT("CVar 0 overrides a configuration"), Handler.IsEnabled());
	}
	CVar->Set(Saved, ECVF_SetByCode);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
