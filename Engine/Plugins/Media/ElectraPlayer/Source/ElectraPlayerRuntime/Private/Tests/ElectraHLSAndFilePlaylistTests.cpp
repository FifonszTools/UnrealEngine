// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/StringConv.h"
#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "StreamTypes.h"
#include "SynchronizedClock.h"
#include "Player/Playlist.h"
#include "Player/PlaylistReader.h"
#include "Player/Manifest.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerStreamFilter.h"
#include "Player/PlayerEntityCache.h"
#include "Player/AdaptiveStreamingPlayerABR.h"
#include "Player/AdaptiveStreamingPlayerResourceRequest.h"
#include "Player/ContentSteeringHandler.h"
#include "Player/CMCDHandler.h"
#include "Player/StreamSegmentReaderCommon.h"
#include "Player/HLS/PlaylistHandlerHLS.h"
#include "Player/mpegaudio/ManifestMPEGAudio.h"
#include "Player/mpegaudio/StreamReaderMPEGAudio.h"
#include "Player/isobmff/PlaylistISOBMFF.h"
#include "MP4Utilities.h"
#include "MP4BoxBase.h"
#include "MP4Boxes.h"

namespace UE::ElectraPlayerRuntimeTests::HLSModel
{
	using namespace Electra;

	static constexpr int64 HLSModelHNS = 10000000;

	/** A clock the test moves by hand. */
	class FHLSFakeClock : public ISynchronizedUTCTime
	{
	public:
		FTimeValue Now { 1000.0, 0 };
		void SetTime(const FTimeValue& InTimeNow) override { Now = InTimeNow; }
		void SetTime(const FTimeValue& InLocalTime, const FTimeValue& InUTCTime) override { Now = InUTCTime; }
		FTimeValue GetTime() override { return Now; }
		FTimeValue MapToSyncTime(const FTimeValue& InTimeToMap) override { return InTimeToMap; }
	};

	/** Accepts every codec except those that start with one of the rejected prefixes. */
	class FHLSStreamFilter : public IPlayerStreamFilter
	{
	public:
		TArray<FString> RejectedCodecPrefixes;
		bool CanDecode(const FCodecTypeFormat& InCodecType) const override
		{
			for(const FString& Prefix : RejectedCodecPrefixes)
			{
				if (InCodecType.RFC6381.StartsWith(Prefix))
				{
					return false;
				}
			}
			return true;
		}
		bool CanDecodeSubtitle(const FString& InMimeType, const FString& InCodec) const override { return true; }
	};

	/** Serves playlists from memory. Unknown URLs are answered with an empty body. */
	class FHLSResourceProvider : public IAdaptiveStreamingPlayerResourceProvider
	{
	public:
		TMap<FString, FString> Files;
		TArray<FString> RequestedURLs;
		void ProvideStaticPlaybackDataForURL(TSharedPtr<IAdaptiveStreamingPlayerResourceRequest, ESPMode::ThreadSafe> InOutRequest) override
		{
			const FString URL = InOutRequest->GetResourceURL();
			RequestedURLs.Add(URL);
			TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> Data = MakeShared<TArray<uint8>, ESPMode::ThreadSafe>();
			if (const FString* Body = Files.Find(URL))
			{
				FTCHARToUTF8 Converted(**Body);
				Data->Append(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
			}
			InOutRequest->SetPlaybackData(Data, Data->Num());
			InOutRequest->SignalDataReady();
		}
		int32 NumRequestsFor(const FString& InURL) const
		{
			int32 Count = 0;
			for(const FString& URL : RequestedURLs)
			{
				Count += URL.Equals(InURL) ? 1 : 0;
			}
			return Count;
		}
	};

	/** Session services with a hand-driven clock, an in-memory playlist source and real steering, CMCD and ABR objects. */
	class FHLSSession : public IPlayerSessionServices
	{
	public:
		FHLSFakeClock Clock;
		FHLSStreamFilter Filter;
		TSharedPtr<FHLSResourceProvider, ESPMode::ThreadSafe> Provider;
		TSharedPtrTS<IPlayerEntityCache> EntityCache;
		TSharedPtrTS<FContentSteeringHandler> Steering;
		TSharedPtrTS<FCMCDHandler> CMCD;
		TSharedPtrTS<IAdaptiveStreamSelector> ABR;
		FParamDictTS Options;
		FParamDictTS MediaInfo;
		int32 NumErrors = 0;
		FString LastError;
		int32 NumMessages = 0;

		FHLSSession()
		{
			Provider = MakeShared<FHLSResourceProvider, ESPMode::ThreadSafe>();
			EntityCache = IPlayerEntityCache::Create(this);
			Steering = MakeSharedTS<FContentSteeringHandler>(this);
			CMCD = MakeSharedTS<FCMCDHandler>(this);
			ABR = IAdaptiveStreamSelector::Create(this);
		}

		void PostError(const FErrorDetail& Error) override
		{
			++NumErrors;
			LastError = Error.GetMessage();
		}
		void PostLog(Facility::EFacility, IInfoLog::ELevel, const FString&) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override { ++NumMessages; }
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return &Clock; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return Provider; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return nullptr; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return ABR; }
		IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		IPlayerStreamFilter* GetStreamFilter() override { return &Filter; }
		TOptional<FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<FCodecSelectionPriorities>(); }
		TSharedPtrTS<IPlayerEntityCache> GetEntityCache() override { return EntityCache; }
		TSharedPtrTS<IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		TSharedPtrTS<IPlaylistReader> GetManifestReader() override { return nullptr; }
		TSharedPtrTS<FContentSteeringHandler> GetContentSteeringHandler() override { return Steering; }
		TSharedPtrTS<FCMCDHandler> GetCMCDHandler() override { return CMCD; }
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
	};

	static const TCHAR* const MainURL = TEXT("https://example.com/hls/main.m3u8");

	static FString URLOf(const TCHAR* InName)
	{
		return FString(TEXT("https://example.com/hls/")) + InName;
	}

	/** Makes a media playlist with segments of equal duration. */
	static FString MakeMediaPlaylist(const TCHAR* InPrefix, int32 InFirstSeq, int32 InNumSegments, double InSegDuration, bool bInEndList, const TCHAR* InExtraHeader = TEXT(""))
	{
		FString Text = FString::Printf(TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:%d\n#EXT-X-MEDIA-SEQUENCE:%d\n%s"), (int32)FMath::CeilToDouble(InSegDuration), InFirstSeq, InExtraHeader);
		if (bInEndList)
		{
			Text += TEXT("#EXT-X-PLAYLIST-TYPE:VOD\n");
		}
		for(int32 i=0; i<InNumSegments; ++i)
		{
			Text += FString::Printf(TEXT("#EXTINF:%.3f,\n%s%d.m4s\n"), InSegDuration, InPrefix, InFirstSeq + i);
		}
		if (bInEndList)
		{
			Text += TEXT("#EXT-X-ENDLIST\n");
		}
		return Text;
	}

	static const TCHAR* const MultiVariantAV =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-VERSION:7\n")
		TEXT("#EXT-X-INDEPENDENT-SEGMENTS\n")
		TEXT("#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,URI=\"a_en.m3u8\"\n")
		TEXT("#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Deutsch\",LANGUAGE=\"de\",DEFAULT=NO,AUTOSELECT=YES,URI=\"a_de.m3u8\"\n")
		TEXT("#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"sub\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=NO,AUTOSELECT=YES,URI=\"s_en.m3u8\"\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=2000000,AVERAGE-BANDWIDTH=1800000,CODECS=\"avc1.64001f,mp4a.40.2\",RESOLUTION=1280x720,FRAME-RATE=30.000,AUDIO=\"aud\",SUBTITLES=\"sub\"\n")
		TEXT("v720.m3u8\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=800000,CODECS=\"avc1.64001e,mp4a.40.2\",RESOLUTION=640x360,FRAME-RATE=30.000,AUDIO=\"aud\",SUBTITLES=\"sub\"\n")
		TEXT("v360.m3u8\n");

	/** Drives the real HLS playlist handler with in-memory playlists. */
	struct FHLSRig
	{
		FHLSSession Session;
		TSharedPtrTS<IPlaylistReader> Reader;
		TSharedPtrTS<IManifest> Manifest;
		TSharedPtrTS<IManifest::IPlayPeriod> Period;

		~FHLSRig()
		{
			Period.Reset();
			Manifest.Reset();
			if (Reader.IsValid())
			{
				Reader->Close();
				Reader.Reset();
			}
		}

		void Serve(const FString& InURL, const FString& InBody)
		{
			Session.Provider->Files.Emplace(InURL, InBody);
		}

		void ServeDefaultAV()
		{
			Serve(MainURL, MultiVariantAV);
			Serve(URLOf(TEXT("v720.m3u8")), MakeMediaPlaylist(TEXT("v720_"), 42, 4, 4.0, true, TEXT("#EXT-X-MAP:URI=\"v720_init.mp4\"\n")));
			Serve(URLOf(TEXT("v360.m3u8")), MakeMediaPlaylist(TEXT("v360_"), 42, 4, 4.0, true, TEXT("#EXT-X-MAP:URI=\"v360_init.mp4\"\n")));
			Serve(URLOf(TEXT("a_en.m3u8")), MakeMediaPlaylist(TEXT("a_en_"), 42, 4, 4.0, true, TEXT("#EXT-X-MAP:URI=\"a_en_init.mp4\"\n")));
			Serve(URLOf(TEXT("a_de.m3u8")), MakeMediaPlaylist(TEXT("a_de_"), 42, 4, 4.0, true, TEXT("#EXT-X-MAP:URI=\"a_de_init.mp4\"\n")));
			Serve(URLOf(TEXT("s_en.m3u8")), MakeMediaPlaylist(TEXT("s_en_"), 42, 4, 4.0, true));
		}

		void Pump(int32 InTimes = 8)
		{
			for(int32 i=0; i<InTimes && Reader.IsValid(); ++i)
			{
				Reader->HandleOnce();
			}
		}

		/** Loads the main playlist and returns the manifest once it exists. */
		bool Load(const FString& InURL = MainURL)
		{
			Reader = IPlaylistHandlerHLS::Create(&Session);
			Reader->LoadAndParse(InURL, Playlist::FReplayEventParams());
			Pump(10);
			Manifest = Reader->GetManifest();
			return Manifest.IsValid();
		}

		/** Gets the play period and waits for its media playlists. */
		bool Prepare(const FTimeValue& InStart = FTimeValue::GetZero())
		{
			if (!Manifest.IsValid())
			{
				return false;
			}
			FPlayStartPosition Start;
			Start.Time = InStart;
			if (Manifest->FindPlayPeriod(Period, Start, IManifest::ESearchType::Closest).GetType() != IManifest::FResult::EType::Found || !Period.IsValid())
			{
				return false;
			}
			Period->Load();
			Period->PrepareForPlay();
			for(int32 i=0; i<20 && Period->GetReadyState() != IManifest::IPlayPeriod::EReadyState::IsReady; ++i)
			{
				Pump(1);
			}
			return Period->GetReadyState() == IManifest::IPlayPeriod::EReadyState::IsReady;
		}

		/** Gets the starting segment, retrying while media playlists are still loading. */
		IManifest::FResult Start(TSharedPtrTS<FStreamSegmentRequestCommon>& OutSegment, double InSeconds, IManifest::ESearchType InSearchType = IManifest::ESearchType::Closest, bool bInFrameAccurate = false)
		{
			IManifest::FResult Result(IManifest::FResult::EType::NotLoaded);
			if (!Period.IsValid())
			{
				return Result;
			}
			FPlayStartPosition StartPos;
			StartPos.Time.SetFromSeconds(InSeconds);
			StartPos.Options.bFrameAccuracy = bInFrameAccurate;
			FPlayerSequenceState SeqState;
			for(int32 i=0; i<20; ++i)
			{
				TSharedPtrTS<IStreamSegment> Seg;
				Result = Period->GetStartingSegment(Seg, SeqState, StartPos, InSearchType);
				if (Result.GetType() != IManifest::FResult::EType::TryAgainLater)
				{
					OutSegment = StaticCastSharedPtr<FStreamSegmentRequestCommon>(Seg);
					break;
				}
				Pump(1);
			}
			return Result;
		}

		IManifest::FResult Next(TSharedPtrTS<FStreamSegmentRequestCommon>& OutSegment, const TSharedPtrTS<FStreamSegmentRequestCommon>& InCurrent)
		{
			TSharedPtrTS<IStreamSegment> Seg;
			FPlayStartOptions Opts;
			IManifest::FResult Result = Period->GetNextSegment(Seg, InCurrent, Opts);
			OutSegment = StaticCastSharedPtr<FStreamSegmentRequestCommon>(Seg);
			return Result;
		}
	};

	/** Returns the stream request of the given type from the start request. */
	static TSharedPtrTS<FStreamSegmentRequestCommon> GetDependent(const TSharedPtrTS<FStreamSegmentRequestCommon>& InStart, EStreamType InType)
	{
		if (InStart.IsValid())
		{
			for(const TSharedPtrTS<FStreamSegmentRequestCommon>& Dep : InStart->DependentStreams)
			{
				if (Dep.IsValid() && Dep->StreamType == InType)
				{
					return Dep;
				}
			}
		}
		return nullptr;
	}

	static FString LangOf(const FTrackMetadata& InTrack)
	{
		return InTrack.LanguageTagRFC5646.Get(true, true, true, false, false, false);
	}

	static const EAutomationTestFlags HLSModelTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

using namespace UE::ElectraPlayerRuntimeTests::HLSModel;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelVODPresentationTest, "Media.Electra.Contract.HLSModel.VODPresentationProperties", HLSModelTestFlags)
bool FElectraHLSModelVODPresentationTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.3.5: EXT-X-PLAYLIST-TYPE VOD, 4.3.3.4: EXT-X-ENDLIST. The presentation is on demand and its
	// duration is the sum of the EXTINF durations (4 x 4 s).
	FHLSRig Rig;
	Rig.ServeDefaultAV();
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TestEqual(TEXT("No errors"), Rig.Session.NumErrors, 0);
	TestTrue(TEXT("Format is HLS"), Rig.Manifest->GetMediaFormatType() == EMediaFormatType::HLS);
	TestTrue(TEXT("On demand"), Rig.Manifest->GetPresentationType() == IManifest::EType::OnDemand);
	TestTrue(TEXT("Not a replay"), Rig.Manifest->GetReplayType() == IManifest::EReplayEventType::NoReplay);
	TestEqual(TEXT("Duration is 16 s"), Rig.Manifest->GetDuration().GetAsHNS(), 16 * HLSModelHNS);
	const FTimeRange Total = Rig.Manifest->GetTotalTimeRange();
	TestEqual(TEXT("Total range starts at 0"), Total.Start.GetAsHNS(), (int64)0);
	TestEqual(TEXT("Total range ends at 16 s"), Total.End.GetAsHNS(), 16 * HLSModelHNS);
	const FTimeRange Seekable = Rig.Manifest->GetSeekableTimeRange();
	TestTrue(TEXT("Seekable range lies inside the total range"), Seekable.Start >= Total.Start && Seekable.End <= Total.End);
	TestEqual(TEXT("Anchor time is zero"), Rig.Manifest->GetAnchorTime().GetAsHNS(), (int64)0);
	TestEqual(TEXT("Minimum buffer time is 2 s"), Rig.Manifest->GetMinBufferTime().GetAsHNS(), 2 * HLSModelHNS);
	TestTrue(TEXT("Playlists are reloaded per variant"), Rig.Manifest->ReloadsPlaylistPeriodically());
	TestTrue(TEXT("Multiple tracks per kind"), Rig.Manifest->SupportsMultipleTracksPerKind());
	TestFalse(TEXT("Track order is fixed"), Rig.Manifest->OrderOfTracksCanChangeDynamically());
	TestTrue(TEXT("No low latency descriptor"), !Rig.Manifest->GetLowLatencyDescriptor().IsValid());
	const TRangeSet<double> Rates = Rig.Manifest->GetPossiblePlaybackRates(IManifest::EPlayRateType::ThinnedRate);
	TestTrue(TEXT("Real time rate is possible"), Rates.Contains(1.0));
	TestTrue(TEXT("Pause is possible"), Rates.Contains(0.0));
	TestFalse(TEXT("Double speed is not possible"), Rates.Contains(2.0));
	// The handler loads only the playlists it needs: the main one, one video and one audio playlist.
	TestEqual(TEXT("Main playlist loaded once"), Rig.Session.Provider->NumRequestsFor(MainURL), 1);
	TestEqual(TEXT("German audio playlist not loaded"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("a_de.m3u8"))), 0);
	TestEqual(TEXT("Subtitle playlist not loaded without a selection"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("s_en.m3u8"))), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelTrackMetadataTest, "Media.Electra.Contract.HLSModel.VariantAndRenditionTracks", HLSModelTestFlags)
bool FElectraHLSModelTrackMetadataTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.4.1 EXT-X-MEDIA renditions become alternative audio and subtitle tracks, 4.3.4.2 EXT-X-STREAM-INF
	// variants of one video group become the streams of one video track.
	FHLSRig Rig;
	Rig.ServeDefaultAV();
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()))
	{
		return false;
	}
	TArray<FTrackMetadata> Video, Audio, Subtitles;
	Rig.Manifest->GetTrackMetadata(Video, EStreamType::Video);
	Rig.Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
	Rig.Manifest->GetTrackMetadata(Subtitles, EStreamType::Subtitle);
	if (TestEqual(TEXT("One video track"), Video.Num(), 1))
	{
		TestEqual(TEXT("Two video streams"), Video[0].StreamDetails.Num(), 2);
		int32 MaxBandwidth = 0, MinBandwidth = TNumericLimits<int32>::Max();
		bool bAllAVC = true;
		for(const FStreamMetadata& Stream : Video[0].StreamDetails)
		{
			MaxBandwidth = FMath::Max(MaxBandwidth, Stream.Bandwidth);
			MinBandwidth = FMath::Min(MinBandwidth, Stream.Bandwidth);
			bAllAVC = bAllAVC && Stream.CodecTypeFormat.RFC6381.StartsWith(TEXT("avc1"));
		}
		TestTrue(TEXT("Video streams use the AVC codec"), bAllAVC);
		TestTrue(TEXT("Highest video bandwidth is at most the variant bandwidth"), MaxBandwidth > 0 && MaxBandwidth <= 2000000);
		TestTrue(TEXT("Lowest video bandwidth is at most the low variant bandwidth"), MinBandwidth > 0 && MinBandwidth <= 800000);
		TestTrue(TEXT("Highest bandwidth codec is AVC"), Video[0].HighestBandwidthCodecTypeFormat.RFC6381.StartsWith(TEXT("avc1")));
		const FCodecTypeFormat::FVideo* VideoProps = Video[0].HighestBandwidthCodecTypeFormat.Properties.TryGet<FCodecTypeFormat::FVideo>();
		TestTrue(TEXT("Highest bandwidth stream has the 1280x720 resolution"), VideoProps && VideoProps->Width == 1280 && VideoProps->Height == 720);
	}
	if (TestEqual(TEXT("Two audio tracks"), Audio.Num(), 2))
	{
		TArray<FString> Langs { LangOf(Audio[0]), LangOf(Audio[1]) };
		TestTrue(TEXT("English audio track"), Langs.Contains(TEXT("en")));
		TestTrue(TEXT("German audio track"), Langs.Contains(TEXT("de")));
		TestTrue(TEXT("Audio track IDs differ"), !Audio[0].ID.Equals(Audio[1].ID));
		TestTrue(TEXT("Audio codec is AAC"), Audio[0].StreamDetails.Num() > 0 && Audio[0].StreamDetails[0].CodecTypeFormat.RFC6381.StartsWith(TEXT("mp4a")));
	}
	if (TestEqual(TEXT("One subtitle track"), Subtitles.Num(), 1))
	{
		TestEqual(TEXT("Subtitle language"), LangOf(Subtitles[0]), FString(TEXT("en")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelUnsupportedCodecTest, "Media.Electra.Contract.HLSModel.UndecodableVariantsAreRemoved", HLSModelTestFlags)
bool FElectraHLSModelUnsupportedCodecTest::RunTest(const FString& Parameters)
{
	// Variants whose codecs the platform cannot decode must not be offered for playback.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=4000000,CODECS=\"hvc1.2.4.L123.B0,mp4a.40.2\",RESOLUTION=1920x1080\n")
		TEXT("hevc.m3u8\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f,mp4a.40.2\",RESOLUTION=1280x720\n")
		TEXT("avc.m3u8\n");
	FHLSRig Rig;
	Rig.Session.Filter.RejectedCodecPrefixes.Add(TEXT("hvc1"));
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("hevc.m3u8")), MakeMediaPlaylist(TEXT("hevc_"), 0, 3, 6.0, true));
	Rig.Serve(URLOf(TEXT("avc.m3u8")), MakeMediaPlaylist(TEXT("avc_"), 0, 3, 6.0, true));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TArray<FTrackMetadata> Video;
	Rig.Manifest->GetTrackMetadata(Video, EStreamType::Video);
	int32 NumStreams = 0;
	bool bHasHEVC = false;
	for(const FTrackMetadata& Track : Video)
	{
		for(const FStreamMetadata& Stream : Track.StreamDetails)
		{
			++NumStreams;
			bHasHEVC = bHasHEVC || Stream.CodecTypeFormat.RFC6381.StartsWith(TEXT("hvc1"));
		}
	}
	TestEqual(TEXT("Only the AVC variant remains"), NumStreams, 1);
	TestFalse(TEXT("No HEVC stream"), bHasHEVC);
	TestEqual(TEXT("HEVC playlist is never loaded"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("hevc.m3u8"))), 0);
	TestEqual(TEXT("Duration from the AVC playlist"), Rig.Manifest->GetDuration().GetAsHNS(), 18 * HLSModelHNS);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelNothingPlayableTest, "Media.Electra.Contract.HLSModel.NothingDecodableIsAnError", HLSModelTestFlags)
bool FElectraHLSModelNothingPlayableTest::RunTest(const FString& Parameters)
{
	// When no variant can be decoded the handler reports an error instead of a usable presentation.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=4000000,CODECS=\"hvc1.2.4.L123.B0\",RESOLUTION=1920x1080\n")
		TEXT("hevc.m3u8\n");
	FHLSRig Rig;
	Rig.Session.Filter.RejectedCodecPrefixes.Add(TEXT("hvc1"));
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("hevc.m3u8")), MakeMediaPlaylist(TEXT("hevc_"), 0, 3, 6.0, true));
	Rig.Load();
	TestTrue(TEXT("An error is posted"), Rig.Session.NumErrors > 0);
	TestEqual(TEXT("No media playlist is loaded"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("hevc.m3u8"))), 0);
	TArray<FTrackMetadata> Video;
	if (Rig.Manifest.IsValid())
	{
		Rig.Manifest->GetTrackMetadata(Video, EStreamType::Video);
	}
	TestEqual(TEXT("No video track is offered"), Video.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelMalformedMainTest, "Media.Electra.Contract.HLSModel.MalformedMainPlaylistIsAnError", HLSModelTestFlags)
bool FElectraHLSModelMalformedMainTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.1.1: the first line must be #EXTM3U. A document without it is not a playlist.
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* Body;
	};
	const FCase Cases[] =
	{
		{ TEXT("no header"), TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000\nv.m3u8\n") },
		{ TEXT("HTML error page"), TEXT("<html><body>404</body></html>") },
	};
	for(const FCase& Case : Cases)
	{
		FHLSRig Rig;
		Rig.Serve(MainURL, Case.Body);
		Rig.Load();
		TestTrue(FString::Printf(TEXT("%s: an error is posted"), Case.Name), Rig.Session.NumErrors > 0);
		TestFalse(FString::Printf(TEXT("%s: no manifest"), Case.Name), Rig.Manifest.IsValid());
		TestEqual(FString::Printf(TEXT("%s: no media playlist request"), Case.Name), Rig.Session.Provider->RequestedURLs.Num(), 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelMediaPlaylistAsMainTest, "Media.Electra.Contract.HLSModel.MediaPlaylistAsMainPlaylist", HLSModelTestFlags)
bool FElectraHLSModelMediaPlaylistAsMainTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.1: a client may be given a media playlist directly. It is then the only variant.
	const FString URL = URLOf(TEXT("direct.m3u8"));
	FHLSRig Rig;
	Rig.Serve(URL, MakeMediaPlaylist(TEXT("d_"), 5, 5, 2.0, true));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load(URL)) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TestEqual(TEXT("No errors"), Rig.Session.NumErrors, 0);
	TestTrue(TEXT("On demand"), Rig.Manifest->GetPresentationType() == IManifest::EType::OnDemand);
	TestEqual(TEXT("Duration is 10 s"), Rig.Manifest->GetDuration().GetAsHNS(), 10 * HLSModelHNS);
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, 0.0);
	if (TestTrue(TEXT("Start segment found"), Result.GetType() == IManifest::FResult::EType::Found) && TestTrue(TEXT("One stream"), StartReq.IsValid() && StartReq->DependentStreams.Num() == 1))
	{
		const TSharedPtrTS<FStreamSegmentRequestCommon> Seg = StartReq->DependentStreams[0];
		TestEqual(TEXT("First media sequence"), Seg->Segment.Number, (int64)5);
		TestEqual(TEXT("Segment URL"), Seg->Segment.MediaURL.Url.URL, URLOf(TEXT("d_5.m4s")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelAudioOnlyTest, "Media.Electra.Contract.HLSModel.AudioOnlyVariants", HLSModelTestFlags)
bool FElectraHLSModelAudioOnlyTest::RunTest(const FString& Parameters)
{
	// Variants that list only an audio codec form an audio-only presentation without a video track.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=128000,CODECS=\"mp4a.40.2\"\n")
		TEXT("a128.m3u8\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=64000,CODECS=\"mp4a.40.5\"\n")
		TEXT("a64.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("a128.m3u8")), MakeMediaPlaylist(TEXT("a128_"), 0, 2, 5.0, true));
	Rig.Serve(URLOf(TEXT("a64.m3u8")), MakeMediaPlaylist(TEXT("a64_"), 0, 2, 5.0, true));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TArray<FTrackMetadata> Video, Audio;
	Rig.Manifest->GetTrackMetadata(Video, EStreamType::Video);
	Rig.Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
	TestEqual(TEXT("No video track"), Video.Num(), 0);
	if (TestTrue(TEXT("Audio tracks exist"), Audio.Num() > 0))
	{
		int32 NumStreams = 0;
		for(const FTrackMetadata& Track : Audio)
		{
			NumStreams += Track.StreamDetails.Num();
		}
		TestEqual(TEXT("Both audio variants are offered"), NumStreams, 2);
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, 0.0);
	TestTrue(TEXT("Start segment found"), Result.GetType() == IManifest::FResult::EType::Found);
	TestTrue(TEXT("Audio stream request"), GetDependent(StartReq, EStreamType::Audio).IsValid());
	TestFalse(TEXT("No video stream request"), GetDependent(StartReq, EStreamType::Video).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelVariableSubstitutionTest, "Media.Electra.Contract.HLSModel.DefineSubstitutesVariantURI", HLSModelTestFlags)
bool FElectraHLSModelVariableSubstitutionTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.3 / 4.3.4.x: EXT-X-DEFINE NAME/VALUE variables are substituted into URI lines and quoted strings.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-VERSION:8\n")
		TEXT("#EXT-X-DEFINE:NAME=\"dir\",VALUE=\"media/v1\"\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("{$dir}/index.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("media/v1/index.m3u8")), MakeMediaPlaylist(TEXT("s"), 0, 2, 4.0, true));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TestTrue(TEXT("Substituted URL is requested"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("media/v1/index.m3u8"))) > 0);
	TestEqual(TEXT("No errors"), Rig.Session.NumErrors, 0);
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	Rig.Start(StartReq, 0.0);
	TSharedPtrTS<FStreamSegmentRequestCommon> Video = GetDependent(StartReq, EStreamType::Video);
	TestTrue(TEXT("Segment URL resolves against the substituted playlist URL"), Video.IsValid() && Video->Segment.MediaURL.Url.URL.Equals(URLOf(TEXT("media/v1/s0.m4s"))));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelUndefinedVariableTest, "Media.Electra.Contract.HLSModel.UndefinedVariableIsAnError", HLSModelTestFlags)
bool FElectraHLSModelUndefinedVariableTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.3 (EXT-X-DEFINE): a variable reference that has no definition is an error and the playlist must fail to parse.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-VERSION:8\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("{$missing}/index.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Load();
	TestTrue(TEXT("An error is posted"), Rig.Session.NumErrors > 0);
	TestEqual(TEXT("Only the main playlist is requested"), Rig.Session.Provider->RequestedURLs.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelLiveTest, "Media.Electra.Contract.HLSModel.LivePlaylistWithoutEndList", HLSModelTestFlags)
bool FElectraHLSModelLiveTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.3.4 / 6.2.1: a media playlist without EXT-X-ENDLIST is live; 6.3.3: playback should not start closer than
	// three target durations to the end. The seekable range must therefore end before the last segment end.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("live.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("live.m3u8")), MakeMediaPlaylist(TEXT("l"), 100, 6, 4.0, false));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TestTrue(TEXT("Live presentation"), Rig.Manifest->GetPresentationType() == IManifest::EType::Live);
	const FTimeRange Total = Rig.Manifest->GetTotalTimeRange();
	const FTimeRange Seekable = Rig.Manifest->GetSeekableTimeRange();
	TestTrue(TEXT("Total range is valid"), Total.Start.IsValid() && Total.End.IsValid());
	if (TestTrue(TEXT("Seekable range is valid"), Seekable.Start.IsValid() && Seekable.End.IsValid()))
	{
		TestTrue(TEXT("Seekable end is before the total end"), Seekable.End < Total.End);
		TestTrue(TEXT("Seekable end keeps three target durations to the end"), (Total.End - Seekable.End).GetAsSeconds() >= 12.0 - 0.001);
	}
	TestTrue(TEXT("Desired live latency is set"), Rig.Manifest->GetDesiredLiveLatency().IsValid() && Rig.Manifest->GetDesiredLiveLatency() > FTimeValue::GetZero());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSModelStartOffsetTest, "Media.Electra.Contract.HLSModel.StartTimeOffset", HLSModelTestFlags)
bool FElectraHLSModelStartOffsetTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.5.2 EXT-X-START TIME-OFFSET: a positive offset is the preferred start point from the beginning of the playlist.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-START:TIME-OFFSET=6.0,PRECISE=YES\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("v.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("v.m3u8")), MakeMediaPlaylist(TEXT("v"), 0, 5, 4.0, true));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TestEqual(TEXT("Default start time is 6 s"), Rig.Manifest->GetDefaultStartTime().GetAsHNS(-1), 6 * HLSModelHNS);
	Rig.Manifest->ClearDefaultStartTime();
	TestFalse(TEXT("Default start time is cleared"), Rig.Manifest->GetDefaultStartTime().IsValid());
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsStartAtZeroTest, "Media.Electra.Contract.HLSSegments.StartSegmentAndURLs", HLSModelTestFlags)
bool FElectraHLSSegmentsStartAtZeroTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.3.2 EXT-X-MEDIA-SEQUENCE numbers the first segment, 4.3.2.5 EXT-X-MAP gives the init segment, and
	// relative URIs resolve against the playlist URL (4.1).
	FHLSRig Rig;
	Rig.ServeDefaultAV();
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, 0.0);
	if (!TestTrue(TEXT("Start segment found"), Result.GetType() == IManifest::FResult::EType::Found && StartReq.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Start request is the initial start request"), StartReq->bIsInitialStartRequest);
	TestEqual(TEXT("Video and audio requests"), StartReq->DependentStreams.Num(), 2);
	TSharedPtrTS<FStreamSegmentRequestCommon> Video = GetDependent(StartReq, EStreamType::Video);
	TSharedPtrTS<FStreamSegmentRequestCommon> Audio = GetDependent(StartReq, EStreamType::Audio);
	if (TestTrue(TEXT("Video request"), Video.IsValid()))
	{
		TestEqual(TEXT("Video sequence number"), Video->Segment.Number, (int64)42);
		TestEqual(TEXT("Video time"), Video->Segment.Time, (int64)0);
		TestEqual(TEXT("Video duration"), Video->Segment.Duration, 4 * HLSModelHNS);
		TestEqual(TEXT("HNS timescale"), Video->Segment.Timescale, (uint32)10000000);
		TestTrue(TEXT("Video segment URL from one of the variants"), Video->Segment.MediaURL.Url.URL.EndsWith(TEXT("_42.m4s")) && Video->Segment.MediaURL.Url.URL.StartsWith(TEXT("https://example.com/hls/v")));
		TestTrue(TEXT("Video init URL"), Video->Segment.InitializationURL.Url.URL.StartsWith(TEXT("https://example.com/hls/v")) && Video->Segment.InitializationURL.Url.URL.EndsWith(TEXT("_init.mp4")));
		TestTrue(TEXT("No byte range"), Video->Segment.MediaURL.Range.IsEmpty());
		TestFalse(TEXT("Not the last segment"), Video->Segment.bIsLastInPeriod);
		TestEqual(TEXT("Next segment URLs for CMCD"), Video->Segment.NextMediaURLS.Num() > 0 ? Video->Segment.NextMediaURLS[0].Url.URL.EndsWith(TEXT("_43.m4s")) : false, true);
		TestFalse(TEXT("Not multiplexed"), Video->bIsMultiplex);
	}
	if (TestTrue(TEXT("Audio request"), Audio.IsValid()))
	{
		TestEqual(TEXT("Default English audio"), Audio->Segment.MediaURL.Url.URL, URLOf(TEXT("a_en_42.m4s")));
		TestEqual(TEXT("Audio init URL"), Audio->Segment.InitializationURL.Url.URL, URLOf(TEXT("a_en_init.mp4")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsSeekTest, "Media.Electra.Contract.HLSSegments.SeekSearchTypes", HLSModelTestFlags)
bool FElectraHLSSegmentsSeekTest::RunTest(const FString& Parameters)
{
	// The segment search honours the search type: Before picks the segment containing the time, After the next segment
	// boundary at or after it, Closest the nearest boundary.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("v.m3u8\n");
	struct FCase
	{
		double Time;
		IManifest::ESearchType Type;
		int64 ExpectedNumber;
	};
	const FCase Cases[] =
	{
		{ 9.0, IManifest::ESearchType::Before, 2 },
		{ 9.0, IManifest::ESearchType::After, 3 },
		{ 9.0, IManifest::ESearchType::Closest, 2 },
		{ 11.0, IManifest::ESearchType::Closest, 3 },
		{ 8.0, IManifest::ESearchType::Same, 2 },
		{ 0.0, IManifest::ESearchType::After, 0 },
	};
	for(const FCase& Case : Cases)
	{
		FHLSRig Rig;
		Rig.Serve(MainURL, Main);
		Rig.Serve(URLOf(TEXT("v.m3u8")), MakeMediaPlaylist(TEXT("v"), 0, 5, 4.0, true));
		if (!Rig.Load() || !Rig.Prepare())
		{
			AddError(TEXT("Setup failed"));
			return false;
		}
		TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
		const IManifest::FResult Result = Rig.Start(StartReq, Case.Time, Case.Type);
		TSharedPtrTS<FStreamSegmentRequestCommon> Video = GetDependent(StartReq, EStreamType::Video);
		const FString What = FString::Printf(TEXT("time %.1f type %d"), Case.Time, (int32)Case.Type);
		if (TestTrue(What + TEXT(": found"), Result.GetType() == IManifest::FResult::EType::Found && Video.IsValid()))
		{
			TestEqual(What + TEXT(": sequence number"), Video->Segment.Number, Case.ExpectedNumber);
			TestEqual(What + TEXT(": segment start"), Video->Segment.Time, Case.ExpectedNumber * 4 * HLSModelHNS);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsNextChainTest, "Media.Electra.Contract.HLSSegments.NextSegmentUntilEnd", HLSModelTestFlags)
bool FElectraHLSSegmentsNextChainTest::RunTest(const FString& Parameters)
{
	// Walking the playlist with GetNextSegment visits every segment once, in order, flags the last one and then ends.
	FHLSRig Rig;
	Rig.ServeDefaultAV();
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	Rig.Start(StartReq, 0.0);
	TSharedPtrTS<FStreamSegmentRequestCommon> Cur = GetDependent(StartReq, EStreamType::Audio);
	if (!TestTrue(TEXT("Audio start segment"), Cur.IsValid()))
	{
		return false;
	}
	TArray<int64> Numbers { Cur->Segment.Number };
	bool bLastFlagSeen = Cur->Segment.bIsLastInPeriod;
	IManifest::FResult Result;
	for(int32 i=0; i<10; ++i)
	{
		TSharedPtrTS<FStreamSegmentRequestCommon> Nxt;
		Result = Rig.Next(Nxt, Cur);
		if (Result.GetType() != IManifest::FResult::EType::Found || !Nxt.IsValid())
		{
			break;
		}
		Numbers.Add(Nxt->Segment.Number);
		TestEqual(FString::Printf(TEXT("Segment %lld start time"), (long long)Nxt->Segment.Number), Nxt->Segment.Time, (Nxt->Segment.Number - 42) * 4 * HLSModelHNS);
		TestEqual(TEXT("Stream type is kept"), (int32)Nxt->StreamType, (int32)EStreamType::Audio);
		bLastFlagSeen = Nxt->Segment.bIsLastInPeriod;
		Cur = Nxt;
	}
	TestEqual(TEXT("All four segments in order"), Numbers, TArray<int64>({ 42, 43, 44, 45 }));
	TestTrue(TEXT("Last segment is flagged as last"), bLastFlagSeen);
	TestTrue(TEXT("After the last segment the stream ends"), Result.GetType() == IManifest::FResult::EType::PastEOS);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsByteRangeTest, "Media.Electra.Contract.HLSSegments.ByteRangesAndInitRange", HLSModelTestFlags)
bool FElectraHLSSegmentsByteRangeTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.2 EXT-X-BYTERANGE n[@o]: without @o the sub-range starts at the next byte after the previous one.
	// 4.3.2.5 EXT-X-MAP BYTERANGE gives the init segment range. HTTP ranges are inclusive (RFC 9110 14.1.2).
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("br.m3u8\n");
	const TCHAR* const Media =
		TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n#EXT-X-PLAYLIST-TYPE:VOD\n")
		TEXT("#EXT-X-MAP:URI=\"all.mp4\",BYTERANGE=\"720@0\"\n")
		TEXT("#EXTINF:4.0,\n#EXT-X-BYTERANGE:1000@720\nall.mp4\n")
		TEXT("#EXTINF:4.0,\n#EXT-X-BYTERANGE:500\nall.mp4\n")
		TEXT("#EXTINF:4.0,\n#EXT-X-BYTERANGE:300@5000\nall.mp4\n")
		TEXT("#EXT-X-ENDLIST\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("br.m3u8")), Media);
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	Rig.Start(StartReq, 0.0);
	TSharedPtrTS<FStreamSegmentRequestCommon> Seg = GetDependent(StartReq, EStreamType::Video);
	if (!TestTrue(TEXT("Start segment"), Seg.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Init segment range"), Seg->Segment.InitializationURL.Range, FString(TEXT("0-719")));
	TestEqual(TEXT("Init segment URL"), Seg->Segment.InitializationURL.Url.URL, URLOf(TEXT("all.mp4")));
	const TCHAR* const ExpectedRanges[] = { TEXT("720-1719"), TEXT("1720-2219"), TEXT("5000-5299") };
	for(int32 i=0; i<3 && Seg.IsValid(); ++i)
	{
		TestEqual(FString::Printf(TEXT("Segment %d range"), i), Seg->Segment.MediaURL.Range, FString(ExpectedRanges[i]));
		TestEqual(FString::Printf(TEXT("Segment %d URL"), i), Seg->Segment.MediaURL.Url.URL, URLOf(TEXT("all.mp4")));
		TSharedPtrTS<FStreamSegmentRequestCommon> Nxt;
		Rig.Next(Nxt, Seg);
		Seg = Nxt;
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsDiscontinuityTest, "Media.Electra.Contract.HLSSegments.DiscontinuitySequence", HLSModelTestFlags)
bool FElectraHLSSegmentsDiscontinuityTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.3.3 EXT-X-DISCONTINUITY-SEQUENCE is the discontinuity number of the first segment; each
	// EXT-X-DISCONTINUITY (4.3.2.3) increments it for the following segments.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("d.m3u8\n");
	const TCHAR* const Media =
		TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:10\n#EXT-X-DISCONTINUITY-SEQUENCE:3\n#EXT-X-PLAYLIST-TYPE:VOD\n")
		TEXT("#EXTINF:4.0,\na.ts\n")
		TEXT("#EXT-X-DISCONTINUITY\n#EXTINF:4.0,\nb.ts\n")
		TEXT("#EXTINF:4.0,\nc.ts\n")
		TEXT("#EXT-X-ENDLIST\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("d.m3u8")), Media);
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	Rig.Start(StartReq, 0.0);
	TSharedPtrTS<FStreamSegmentRequestCommon> Seg = GetDependent(StartReq, EStreamType::Video);
	const int64 ExpectedDisco[] = { 3, 4, 4 };
	const bool ExpectedFlag[] = { false, true, false };
	for(int32 i=0; i<3; ++i)
	{
		if (!TestTrue(FString::Printf(TEXT("Segment %d exists"), i), Seg.IsValid()))
		{
			break;
		}
		TestEqual(FString::Printf(TEXT("Segment %d number"), i), Seg->Segment.Number, (int64)(10 + i));
		TestEqual(FString::Printf(TEXT("Segment %d discontinuity sequence"), i), (int64)Seg->HLS.DiscontinuitySequence, ExpectedDisco[i]);
		TestEqual(FString::Printf(TEXT("Segment %d discontinuity flag"), i), Seg->HLS.bHasDiscontinuity, ExpectedFlag[i]);
		TSharedPtrTS<FStreamSegmentRequestCommon> Nxt;
		Rig.Next(Nxt, Seg);
		Seg = Nxt;
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsPastEndTest, "Media.Electra.Contract.HLSSegments.StartPastEndOfVOD", HLSModelTestFlags)
bool FElectraHLSSegmentsPastEndTest::RunTest(const FString& Parameters)
{
	// A start time beyond the end of an on-demand presentation does not return a real media segment.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("v.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("v.m3u8")), MakeMediaPlaylist(TEXT("v"), 0, 4, 4.0, true));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, 100.0, IManifest::ESearchType::After);
	TSharedPtrTS<FStreamSegmentRequestCommon> Video = GetDependent(StartReq, EStreamType::Video);
	const bool bEnded = Result.GetType() == IManifest::FResult::EType::PastEOS || (Video.IsValid() && Video->bIsEOSSegment);
	TestTrue(TEXT("Start past the end gives end of stream"), bEnded);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsMuxedTest, "Media.Electra.Contract.HLSSegments.MuxedVariantSharesOnePlaylist", HLSModelTestFlags)
bool FElectraHLSSegmentsMuxedTest::RunTest(const FString& Parameters)
{
	// A variant with audio and video codecs and no AUDIO group carries both in the same segments. The start request
	// must contain one multiplexed stream request instead of two requests for the same playlist.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f,mp4a.40.2\",RESOLUTION=1280x720\n")
		TEXT("mux.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("mux.m3u8")), MakeMediaPlaylist(TEXT("m"), 0, 3, 4.0, true));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TArray<FTrackMetadata> Video, Audio;
	Rig.Manifest->GetTrackMetadata(Video, EStreamType::Video);
	Rig.Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
	TestEqual(TEXT("One video track"), Video.Num(), 1);
	TestEqual(TEXT("One audio track"), Audio.Num(), 1);
	TestEqual(TEXT("Muxed playlist loaded once"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("mux.m3u8"))), 1);
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, 0.0);
	if (TestTrue(TEXT("Start segment found"), Result.GetType() == IManifest::FResult::EType::Found && StartReq.IsValid()))
	{
		if (TestEqual(TEXT("One stream request"), StartReq->DependentStreams.Num(), 1))
		{
			const TSharedPtrTS<FStreamSegmentRequestCommon> Seg = StartReq->DependentStreams[0];
			TestTrue(TEXT("Request is multiplexed"), Seg->bIsMultiplex);
			TestFalse(TEXT("Video is not ignored"), Seg->bIgnoreVideo);
			TestFalse(TEXT("Audio is not ignored"), Seg->bIgnoreAudio);
			TestEqual(TEXT("Segment URL"), Seg->Segment.MediaURL.Url.URL, URLOf(TEXT("m0.m4s")));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsEncryptedNoDRMTest, "Media.Electra.Contract.HLSSegments.EncryptedSegmentWithoutDRMFails", HLSModelTestFlags)
bool FElectraHLSSegmentsEncryptedNoDRMTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.4 EXT-X-KEY: segments after an AES-128 key are encrypted. Without a DRM manager the player cannot
	// decrypt them and the start segment lookup must fail with an error instead of returning an undecryptable segment.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("enc.m3u8\n");
	const TCHAR* const Media =
		TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n#EXT-X-PLAYLIST-TYPE:VOD\n")
		TEXT("#EXT-X-KEY:METHOD=AES-128,URI=\"https://keys.example.com/k1\",IV=0x000102030405060708090a0b0c0d0e0f\n")
		TEXT("#EXTINF:4.0,\ne0.ts\n#EXTINF:4.0,\ne1.ts\n")
		TEXT("#EXT-X-ENDLIST\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("enc.m3u8")), Media);
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, 0.0);
	TestTrue(TEXT("Start fails with an error"), Result.GetType() == IManifest::FResult::EType::Error);
	TestTrue(TEXT("Error detail is set"), Result.GetErrorDetail().IsSet());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsKeyNoneTest, "Media.Electra.Contract.HLSSegments.KeyMethodNoneEndsEncryption", HLSModelTestFlags)
bool FElectraHLSSegmentsKeyNoneTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.4: METHOD=NONE means the following segments are not encrypted. A start in the clear part must
	// succeed without DRM.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("enc.m3u8\n");
	const TCHAR* const Media =
		TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n#EXT-X-PLAYLIST-TYPE:VOD\n")
		TEXT("#EXT-X-KEY:METHOD=AES-128,URI=\"https://keys.example.com/k1\"\n")
		TEXT("#EXTINF:4.0,\ne0.ts\n")
		TEXT("#EXT-X-KEY:METHOD=NONE\n")
		TEXT("#EXTINF:4.0,\nc1.ts\n#EXTINF:4.0,\nc2.ts\n")
		TEXT("#EXT-X-ENDLIST\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("enc.m3u8")), Media);
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, 4.0, IManifest::ESearchType::Before);
	TSharedPtrTS<FStreamSegmentRequestCommon> Video = GetDependent(StartReq, EStreamType::Video);
	if (TestTrue(TEXT("Clear segment found"), Result.GetType() == IManifest::FResult::EType::Found && Video.IsValid()))
	{
		TestEqual(TEXT("Clear segment URL"), Video->Segment.MediaURL.Url.URL, URLOf(TEXT("c1.ts")));
		TestFalse(TEXT("No DRM client"), Video->DrmMedia.DrmClient.IsValid());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsProgramDateTimeTest, "Media.Electra.Contract.HLSSegments.ProgramDateTimeTimeline", HLSModelTestFlags)
bool FElectraHLSSegmentsProgramDateTimeTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.6 EXT-X-PROGRAM-DATE-TIME maps the first sample of a segment to an absolute date and time. Later
	// segments without the tag continue from it by adding the EXTINF durations.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("pdt.m3u8\n");
	const TCHAR* const Media =
		TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n#EXT-X-PLAYLIST-TYPE:VOD\n")
		TEXT("#EXT-X-PROGRAM-DATE-TIME:2026-01-01T00:00:00.000Z\n")
		TEXT("#EXTINF:4.0,\np0.ts\n#EXTINF:4.0,\np1.ts\n#EXTINF:4.0,\np2.ts\n")
		TEXT("#EXT-X-ENDLIST\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("pdt.m3u8")), Media);
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	const FTimeRange Total = Rig.Manifest->GetTotalTimeRange();
	TestEqual(TEXT("Duration is 12 s"), Rig.Manifest->GetDuration().GetAsHNS(), 12 * HLSModelHNS);
	TestTrue(TEXT("Total range spans 12 s"), Total.Start.IsValid() && Total.End.IsValid() && (Total.End - Total.Start).GetAsHNS() == 12 * HLSModelHNS);
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, Total.Start.GetAsSeconds() + 5.0, IManifest::ESearchType::Before);
	TSharedPtrTS<FStreamSegmentRequestCommon> Video = GetDependent(StartReq, EStreamType::Video);
	if (TestTrue(TEXT("Segment found"), Result.GetType() == IManifest::FResult::EType::Found && Video.IsValid()))
	{
		TestEqual(TEXT("Second segment contains start + 5 s"), Video->Segment.MediaURL.Url.URL, URLOf(TEXT("p1.ts")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsLiveReloadTest, "Media.Electra.Contract.HLSSegments.LiveReloadAppendsSegments", HLSModelTestFlags)
bool FElectraHLSSegmentsLiveReloadTest::RunTest(const FString& Parameters)
{
	// RFC 8216 6.3.4: the client reloads a live media playlist after a target duration and continues with the segment
	// that follows the last one it loaded, identified by its media sequence number.
	const TCHAR* const Main =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000000,CODECS=\"avc1.64001f\",RESOLUTION=1280x720\n")
		TEXT("live.m3u8\n");
	FHLSRig Rig;
	Rig.Serve(MainURL, Main);
	Rig.Serve(URLOf(TEXT("live.m3u8")), MakeMediaPlaylist(TEXT("l"), 10, 5, 4.0, false));
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()) || !TestTrue(TEXT("Play period becomes ready"), Rig.Prepare()))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	const IManifest::FResult Result = Rig.Start(StartReq, Rig.Manifest->GetSeekableTimeRange().End.GetAsSeconds(), IManifest::ESearchType::Before);
	TSharedPtrTS<FStreamSegmentRequestCommon> Cur = GetDependent(StartReq, EStreamType::Video);
	if (!TestTrue(TEXT("Live start segment found"), Result.GetType() == IManifest::FResult::EType::Found && Cur.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Live start is at least three segments before the end"), Cur->Segment.Number <= 12);
	const int32 NumLoadsBefore = Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("live.m3u8")));
	// The server adds four segments. Move the clock past the reload time and let the handler reload.
	Rig.Serve(URLOf(TEXT("live.m3u8")), MakeMediaPlaylist(TEXT("l"), 12, 7, 4.0, false));
	Rig.Session.Clock.Now = Rig.Session.Clock.Now + FTimeValue(16.0);
	Rig.Pump(10);
	TestTrue(TEXT("Playlist was reloaded"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("live.m3u8"))) > NumLoadsBefore);
	TArray<int64> Numbers;
	for(int32 i=0; i<8 && Cur.IsValid(); ++i)
	{
		TSharedPtrTS<FStreamSegmentRequestCommon> Nxt;
		const IManifest::FResult NextResult = Rig.Next(Nxt, Cur);
		if (NextResult.GetType() != IManifest::FResult::EType::Found || !Nxt.IsValid())
		{
			break;
		}
		Numbers.Add(Nxt->Segment.Number);
		Cur = Nxt;
	}
	if (TestTrue(TEXT("Segments follow after the reload"), Numbers.Num() > 0))
	{
		TestEqual(TEXT("Last reachable segment is the newest one"), Numbers.Last(), (int64)18);
		bool bConsecutive = true;
		for(int32 i=1; i<Numbers.Num(); ++i)
		{
			bConsecutive = bConsecutive && Numbers[i] == Numbers[i-1] + 1;
		}
		TestTrue(TEXT("Sequence numbers are consecutive across the reload"), bConsecutive);
	}
	TestEqual(TEXT("No errors"), Rig.Session.NumErrors, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSSegmentsAlternateAudioTest, "Media.Electra.Contract.HLSSegments.AudioLanguagePreference", HLSModelTestFlags)
bool FElectraHLSSegmentsAlternateAudioTest::RunTest(const FString& Parameters)
{
	// A language preference for audio selects the matching EXT-X-MEDIA rendition (RFC 4647 matching) and its playlist.
	FHLSRig Rig;
	Rig.ServeDefaultAV();
	if (!TestTrue(TEXT("Manifest is created"), Rig.Load()))
	{
		return false;
	}
	FPlayStartPosition Start;
	Start.Time.SetToZero();
	Rig.Manifest->FindPlayPeriod(Rig.Period, Start, IManifest::ESearchType::Closest);
	if (!TestTrue(TEXT("Play period"), Rig.Period.IsValid()))
	{
		return false;
	}
	FStreamSelectionAttributes Sel;
	Sel.Language_RFC4647 = TEXT("de");
	Rig.Period->SetStreamPreferences(EStreamType::Audio, Sel);
	Rig.Period->Load();
	Rig.Period->PrepareForPlay();
	for(int32 i=0; i<20 && Rig.Period->GetReadyState() != IManifest::IPlayPeriod::EReadyState::IsReady; ++i)
	{
		Rig.Pump(1);
	}
	TestTrue(TEXT("Ready"), Rig.Period->GetReadyState() == IManifest::IPlayPeriod::EReadyState::IsReady);
	TSharedPtrTS<FStreamSegmentRequestCommon> StartReq;
	Rig.Start(StartReq, 0.0);
	TSharedPtrTS<FStreamSegmentRequestCommon> Audio = GetDependent(StartReq, EStreamType::Audio);
	if (TestTrue(TEXT("Audio request"), Audio.IsValid()))
	{
		TestEqual(TEXT("German audio segment"), Audio->Segment.MediaURL.Url.URL, URLOf(TEXT("a_de_42.m4s")));
	}
	TestTrue(TEXT("German playlist loaded"), Rig.Session.Provider->NumRequestsFor(URLOf(TEXT("a_de.m3u8"))) > 0);
	TestEqual(TEXT("Selected audio adaptation set is the German one"), Rig.Period->GetSelectedAdaptationSetID(EStreamType::Audio).IsEmpty(), false);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------

namespace UE::ElectraPlayerRuntimeTests::HLSModel
{
	/** A 128 kbit/s MPEG-1 layer 3 file at 44.1 kHz with 1000 frames of 417 bytes after a 1000 byte header. */
	static FMPEGAudioInfoHeader MakeMP3Header()
	{
		FMPEGAudioInfoHeader Hdr;
		Hdr.Type = FMPEGAudioInfoHeader::EType::ISO_11172_3;
		Hdr.MPEGVersion = 1;
		Hdr.MPEGLayer = 3;
		Hdr.SampleRate = 44100;
		Hdr.NumChannels = 2;
		Hdr.Bitrate = 128000;
		Hdr.CBRFrameSize = 417;
		Hdr.SamplesPerFrame = 1152;
		Hdr.NumFrames = 1000;
		Hdr.FirstDataByte = 1000;
		Hdr.LastDataByte = 1000 + 417 * 1000;
		Hdr.EstimatedDuration.SetFromND((int64)1000 * 1152, 44100);
		Hdr.CodecTypeFormat.Type = FCodecTypeFormat::EType::Audio;
		Hdr.CodecTypeFormat.RFC6381 = TEXT("mp4a.40.34");
		return Hdr;
	}

	struct FMPEGAudioRig
	{
		FHLSSession Session;
		TSharedPtr<FManifestMPEGAudioInternal, ESPMode::ThreadSafe> Manifest;
		TSharedPtrTS<IManifest::IPlayPeriod> Period;
		FErrorDetail BuildError;

		bool Build(const FMPEGAudioInfoHeader& InHeader)
		{
			Manifest = MakeShared<FManifestMPEGAudioInternal, ESPMode::ThreadSafe>(&Session);
			BuildError = Manifest->Build(InHeader, TEXT("https://example.com/audio/song.mp3"));
			if (BuildError.IsSet())
			{
				return false;
			}
			FPlayStartPosition Start;
			Start.Time.SetToZero();
			Manifest->FindPlayPeriod(Period, Start, IManifest::ESearchType::Closest);
			if (Period.IsValid())
			{
				Period->Load();
				Period->PrepareForPlay();
			}
			return Period.IsValid();
		}

		IManifest::FResult Start(TSharedPtr<FStreamSegmentRequestMPEGAudio, ESPMode::ThreadSafe>& OutSegment, double InSeconds)
		{
			FPlayStartPosition Start;
			Start.Time.SetFromSeconds(InSeconds);
			FPlayerSequenceState SeqState;
			TSharedPtrTS<IStreamSegment> Seg;
			IManifest::FResult Result = Period->GetStartingSegment(Seg, SeqState, Start, IManifest::ESearchType::Closest);
			OutSegment = StaticCastSharedPtr<FStreamSegmentRequestMPEGAudio>(Seg);
			return Result;
		}
	};

	static TArray<uint8> MP4Box(const char* InType, const TArray<uint8>& InPayload)
	{
		TArray<uint8> Out;
		const uint32 Size = (uint32)(InPayload.Num() + 8);
		Out.Add((uint8)(Size >> 24)); Out.Add((uint8)(Size >> 16)); Out.Add((uint8)(Size >> 8)); Out.Add((uint8)Size);
		Out.Append(reinterpret_cast<const uint8*>(InType), 4);
		Out.Append(InPayload);
		return Out;
	}

	/** A full box payload of the given size with the version, flags and a big-endian 32 bit value at the given offsets. */
	static TArray<uint8> MP4FullBox(const char* InType, int32 InPayloadSize, std::initializer_list<TPair<int32, uint32>> InValues)
	{
		TArray<uint8> Payload;
		Payload.SetNumZeroed(4 + InPayloadSize);
		for(const TPair<int32, uint32>& V : InValues)
		{
			const int32 Pos = 4 + V.Key;
			Payload[Pos] = (uint8)(V.Value >> 24); Payload[Pos + 1] = (uint8)(V.Value >> 16); Payload[Pos + 2] = (uint8)(V.Value >> 8); Payload[Pos + 3] = (uint8)V.Value;
		}
		return MP4Box(InType, Payload);
	}

	static TArray<uint8> MP4Join(std::initializer_list<TArray<uint8>> InParts)
	{
		TArray<uint8> Out;
		for(const TArray<uint8>& Part : InParts)
		{
			Out.Append(Part);
		}
		return Out;
	}

	/** mvhd version 0: timescale at offset 8, duration at offset 12, matrix unity values, next track ID. */
	static TArray<uint8> MP4Mvhd(uint32 InTimescale, uint32 InDuration)
	{
		return MP4FullBox("mvhd", 96, { {8, InTimescale}, {12, InDuration}, {16, 0x00010000U}, {20, 0x01000000U}, {36, 0x00010000U}, {52, 0x00010000U}, {68, 0x40000000U}, {92, 2U} });
	}

	static TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe> MP4Parse(const TArray<uint8>& InBytes)
	{
		TSharedPtr<MP4Utilities::FMP4BoxData, ESPMode::ThreadSafe> Root = MP4Utilities::CreateBoxDataFromBuffer(InBytes, 0);
		if (!Root.IsValid())
		{
			return nullptr;
		}
		MP4Boxes::FMP4BoxTreeParser Parser;
		return Parser.ParseBoxTree(Root) ? Parser.GetBoxTree() : nullptr;
	}

	/** Builds the mp4 manifest from root boxes and returns the error message (empty on success). */
	static FString BuildMP4(FHLSSession& InSession, std::initializer_list<TArray<uint8>> InRootBoxes, bool& bOutParsed)
	{
		TArray<TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe>> Roots;
		bOutParsed = true;
		for(const TArray<uint8>& Bytes : InRootBoxes)
		{
			TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe> Box = MP4Parse(Bytes);
			bOutParsed = bOutParsed && Box.IsValid();
			if (Box.IsValid())
			{
				Roots.Emplace(MoveTemp(Box));
			}
		}
		TSharedPtr<FManifestISOBMFFInternal, ESPMode::ThreadSafe> Manifest = MakeShared<FManifestISOBMFFInternal, ESPMode::ThreadSafe>(&InSession);
		const FErrorDetail Err = Manifest->Build(MoveTemp(Roots), TEXT("https://example.com/movie.mp4"), nullptr, FMP4DataLoader::FCancellationCheckDelegate());
		return Err.IsSet() ? (Err.GetMessage().IsEmpty() ? FString(TEXT("<error>")) : Err.GetMessage()) : FString();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGAudioPlaylistCBRTest, "Media.Electra.Contract.MPEGAudioPlaylist.CBRSeekIsLinearInBytes", HLSModelTestFlags)
bool FElectraMPEGAudioPlaylistCBRTest::RunTest(const FString& Parameters)
{
	// For constant bitrate MPEG audio the byte position of a time is proportional to the time (ISO/IEC 11172-3 2.4.3.1:
	// every frame has the same size). A segment covers about 3 seconds of frames.
	FMPEGAudioRig Rig;
	const FMPEGAudioInfoHeader Hdr = MakeMP3Header();
	if (!TestTrue(TEXT("Manifest builds"), Rig.Build(Hdr)))
	{
		return false;
	}
	TestTrue(TEXT("On demand"), Rig.Manifest->GetPresentationType() == IManifest::EType::OnDemand);
	TestEqual(TEXT("Duration from the header"), Rig.Manifest->GetDuration().GetAsHNS(), Hdr.EstimatedDuration.GetAsHNS());
	TestEqual(TEXT("Total range end"), Rig.Manifest->GetTotalTimeRange().End.GetAsHNS(), Hdr.EstimatedDuration.GetAsHNS());
	TArray<FTrackMetadata> Audio, Video;
	Rig.Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
	Rig.Manifest->GetTrackMetadata(Video, EStreamType::Video);
	TestEqual(TEXT("One audio track"), Audio.Num(), 1);
	TestEqual(TEXT("No video track"), Video.Num(), 0);
	TSharedPtr<FStreamSegmentRequestMPEGAudio, ESPMode::ThreadSafe> Seg;
	IManifest::FResult Result = Rig.Start(Seg, 0.0);
	if (TestTrue(TEXT("Start at 0 found"), Result.GetType() == IManifest::FResult::EType::Found && Seg.IsValid()))
	{
		TestEqual(TEXT("Starts at the first data byte"), Seg->FileStartOffset, (int64)1000);
		TestTrue(TEXT("About three seconds of data"), FMath::Abs((Seg->FileEndOffset - Seg->FileStartOffset) - 47889) <= 1);
		TestTrue(TEXT("First segment"), Seg->bIsFirstSegment);
		TestFalse(TEXT("Not the last segment"), Seg->bIsLastSegment);
		TestEqual(TEXT("Bitrate"), Seg->Bitrate, 128000);
	}
	Result = Rig.Start(Seg, Hdr.EstimatedDuration.GetAsSeconds() / 2.0);
	if (TestTrue(TEXT("Start at half found"), Result.GetType() == IManifest::FResult::EType::Found && Seg.IsValid()))
	{
		TestTrue(TEXT("Half the data bytes"), FMath::Abs(Seg->FileStartOffset - (1000 + 417 * 500)) <= 1);
	}
	Result = Rig.Start(Seg, Hdr.EstimatedDuration.GetAsSeconds() - 1.0);
	if (TestTrue(TEXT("Start one second before the end found"), Result.GetType() == IManifest::FResult::EType::Found && Seg.IsValid()))
	{
		TestEqual(TEXT("Segment ends at the last data byte"), Seg->FileEndOffset, Hdr.LastDataByte);
		TestTrue(TEXT("Last segment"), Seg->bIsLastSegment);
	}
	Result = Rig.Start(Seg, Hdr.EstimatedDuration.GetAsSeconds() + 5.0);
	TestTrue(TEXT("Start past the end gives end of stream"), Result.GetType() == IManifest::FResult::EType::PastEOS);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGAudioPlaylistXingTOCTest, "Media.Electra.Contract.MPEGAudioPlaylist.VBRSeekUsesXingTOC", HLSModelTestFlags)
bool FElectraMPEGAudioPlaylistXingTOCTest::RunTest(const FString& Parameters)
{
	// Xing VBR header: TOC[i] is the byte position at i percent of the duration, in 1/256 of the file data size.
	FMPEGAudioInfoHeader Hdr = MakeMP3Header();
	Hdr.bIsVBR = true;
	Hdr.AverageBitrate = 128000;
	Hdr.bHaveTOC = true;
	Hdr.TOC.SetNumZeroed(100);
	for(int32 i=0; i<100; ++i)
	{
		Hdr.TOC[i] = (uint8)(i * 2);
	}
	FMPEGAudioRig Rig;
	if (!TestTrue(TEXT("Manifest builds"), Rig.Build(Hdr)))
	{
		return false;
	}
	TSharedPtr<FStreamSegmentRequestMPEGAudio, ESPMode::ThreadSafe> Seg;
	const IManifest::FResult Result = Rig.Start(Seg, Hdr.EstimatedDuration.GetAsSeconds() / 2.0);
	if (TestTrue(TEXT("Found"), Result.GetType() == IManifest::FResult::EType::Found && Seg.IsValid()))
	{
		// 50 percent maps to TOC[50] = 100, i.e. 100/256 of the data bytes.
		const int64 Expected = 1000 + (int64)(417000.0 * 100.0 / 256.0);
		TestTrue(FString::Printf(TEXT("Byte offset from the TOC (%lld vs %lld)"), (long long)Seg->FileStartOffset, (long long)Expected), FMath::Abs(Seg->FileStartOffset - Expected) <= 2);
		TestTrue(TEXT("VBR flag"), Seg->bIsVBR);
		TestTrue(TEXT("VBR segment is sized by the average bitrate"), FMath::Abs((Seg->FileEndOffset - Seg->FileStartOffset) - 48000) <= 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGAudioPlaylistVBRITest, "Media.Electra.Contract.MPEGAudioPlaylist.VBRSeekUsesVBRITable", HLSModelTestFlags)
bool FElectraMPEGAudioPlaylistVBRITest::RunTest(const FString& Parameters)
{
	// VBRI header: each seek table entry is the byte size of a fixed number of frames. A seek lands within one entry
	// of the position the table describes.
	FMPEGAudioInfoHeader Hdr = MakeMP3Header();
	Hdr.bIsVBR = true;
	Hdr.AverageBitrate = 128000;
	Hdr.FramesPerSeekTableEntry = 100;
	Hdr.SeekTable = MakeSharedTS<TArray<uint32>>();
	Hdr.SeekTable->Init(41700U, 10);
	FMPEGAudioRig Rig;
	if (!TestTrue(TEXT("Manifest builds"), Rig.Build(Hdr)))
	{
		return false;
	}
	TSharedPtr<FStreamSegmentRequestMPEGAudio, ESPMode::ThreadSafe> Seg;
	IManifest::FResult Result = Rig.Start(Seg, 0.0);
	if (TestTrue(TEXT("Start at 0 found"), Result.GetType() == IManifest::FResult::EType::Found && Seg.IsValid()))
	{
		TestEqual(TEXT("Start at the first data byte"), Seg->FileStartOffset, (int64)1000);
	}
	Result = Rig.Start(Seg, 12.0);
	if (TestTrue(TEXT("Start at 12 s found"), Result.GetType() == IManifest::FResult::EType::Found && Seg.IsValid()))
	{
		const int64 Linear = 1000 + (int64)(417000.0 * 12.0 / Hdr.EstimatedDuration.GetAsSeconds());
		TestTrue(FString::Printf(TEXT("Within one frame of the table position (%lld vs %lld)"), (long long)Seg->FileStartOffset, (long long)Linear), FMath::Abs(Seg->FileStartOffset - Linear) <= 417);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGAudioPlaylistContinuationTest, "Media.Electra.Contract.MPEGAudioPlaylist.NextSegmentContinuesAtLastByte", HLSModelTestFlags)
bool FElectraMPEGAudioPlaylistContinuationTest::RunTest(const FString& Parameters)
{
	// The next segment continues at the byte after the last frame that was used and keeps the original play range.
	FMPEGAudioRig Rig;
	const FMPEGAudioInfoHeader Hdr = MakeMP3Header();
	if (!TestTrue(TEXT("Manifest builds"), Rig.Build(Hdr)))
	{
		return false;
	}
	TSharedPtr<FStreamSegmentRequestMPEGAudio, ESPMode::ThreadSafe> First;
	Rig.Start(First, 0.0);
	if (!TestTrue(TEXT("First segment"), First.IsValid()))
	{
		return false;
	}
	First->LastSuccessfullyUsedBytePos = First->FileEndOffset;
	First->LastSuccessfullyUsedPTS.SetFromSeconds(3.0);
	TSharedPtrTS<IStreamSegment> Next;
	IManifest::FResult Result = Rig.Period->GetNextSegment(Next, First, FPlayStartOptions());
	TSharedPtr<FStreamSegmentRequestMPEGAudio, ESPMode::ThreadSafe> NextSeg = StaticCastSharedPtr<FStreamSegmentRequestMPEGAudio>(Next);
	if (TestTrue(TEXT("Next segment found"), Result.GetType() == IManifest::FResult::EType::Found && NextSeg.IsValid()))
	{
		TestEqual(TEXT("Continues at the last used byte"), NextSeg->FileStartOffset, First->FileEndOffset);
		TestTrue(TEXT("Continuation segment"), NextSeg->bIsContinuationSegment);
		TestFalse(TEXT("Not the first segment"), NextSeg->bIsFirstSegment);
		TestEqual(TEXT("Earliest PTS is kept"), NextSeg->EarliestPTS.GetAsHNS(), First->EarliestPTS.GetAsHNS());
	}
	// A segment that already reached the end of the data has no successor.
	First->FileEndOffset = Hdr.LastDataByte;
	Result = Rig.Period->GetNextSegment(Next, First, FPlayStartOptions());
	TestTrue(TEXT("No segment after the end"), Result.GetType() == IManifest::FResult::EType::PastEOS);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGAudioPlaylistLiveTest, "Media.Electra.Contract.MPEGAudioPlaylist.LiveStreamStartsNow", HLSModelTestFlags)
bool FElectraMPEGAudioPlaylistLiveTest::RunTest(const FString& Parameters)
{
	// An endless (internet radio) stream is live, starts at the current UTC time and never ends.
	FMPEGAudioInfoHeader Hdr = MakeMP3Header();
	// The reader marks an endless stream with an infinite duration.
	Hdr.bIsLive = true;
	Hdr.LastDataByte = -1;
	Hdr.EstimatedDuration.SetToPositiveInfinity();
	Hdr.HTTPResponseHeaders.Add(TEXT("icy-name"), TEXT("Test Radio"));
	Hdr.HTTPResponseHeaders.Add(TEXT("icy-genre"), TEXT("Jazz"));
	FMPEGAudioRig Rig;
	if (!TestTrue(TEXT("Manifest builds"), Rig.Build(Hdr)))
	{
		return false;
	}
	TestTrue(TEXT("Live"), Rig.Manifest->GetPresentationType() == IManifest::EType::Live);
	TestTrue(TEXT("Station metadata is sent to the player"), Rig.Session.NumMessages > 0);
	TSharedPtr<FStreamSegmentRequestMPEGAudio, ESPMode::ThreadSafe> Seg;
	const IManifest::FResult Result = Rig.Start(Seg, 0.0);
	if (TestTrue(TEXT("Found"), Result.GetType() == IManifest::FResult::EType::Found && Seg.IsValid()))
	{
		TestEqual(TEXT("Starts at the clock time"), Seg->FirstPTS.GetAsHNS(), Rig.Session.Clock.Now.GetAsHNS());
		TestTrue(TEXT("Never ends"), Seg->LastPTS.IsPositiveInfinity());
		TestTrue(TEXT("Live flag"), Seg->bIsLive);
		TestFalse(TEXT("Not the last segment"), Seg->bIsLastSegment);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGAudioPlaylistNotDecodableTest, "Media.Electra.Contract.MPEGAudioPlaylist.UndecodableStreamIsRejected", HLSModelTestFlags)
bool FElectraMPEGAudioPlaylistNotDecodableTest::RunTest(const FString& Parameters)
{
	// If the platform cannot decode the codec the manifest build fails with an error and offers no track.
	FMPEGAudioRig Rig;
	Rig.Session.Filter.RejectedCodecPrefixes.Add(TEXT("mp4a"));
	TestFalse(TEXT("Build fails"), Rig.Build(MakeMP3Header()));
	TestTrue(TEXT("Error is set"), Rig.BuildError.IsSet());
	TArray<FTrackMetadata> Audio;
	Rig.Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
	TestEqual(TEXT("No audio track"), Audio.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4PlaylistStructureErrorsTest, "Media.Electra.Contract.MP4Playlist.InvalidMovieStructureIsRejected", HLSModelTestFlags)
bool FElectraMP4PlaylistStructureErrorsTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.2.1: a file needs one moov box, 8.2.2: moov needs mvhd, 8.8.1: a file with movie fragments needs
	// mvex, 8.8.2: a fragmented file without mehd needs a duration in mvhd. Files that break these rules must be rejected
	// with an error, not played.
	const TArray<uint8> Ftyp = MP4Box("ftyp", { 'i','s','o','m', 0,0,2,0, 'i','s','o','m' });
	const TArray<uint8> Mfhd = MP4FullBox("mfhd", 4, { {0, 1U} });
	const TArray<uint8> Trex = MP4FullBox("trex", 20, { {0, 1U}, {4, 1U} });
	struct FCase
	{
		const TCHAR* Name;
		TArray<TArray<uint8>> Boxes;
		const TCHAR* ExpectedWord;
	};
	const FCase Cases[] =
	{
		{ TEXT("no moov"), { Ftyp }, TEXT("moov") },
		{ TEXT("no mvhd"), { Ftyp, MP4Box("moov", MP4Box("udta", TArray<uint8>())) }, TEXT("mvhd") },
		{ TEXT("moof without mvex"), { Ftyp, MP4Box("moov", MP4Mvhd(1000, 5000)), MP4Box("moof", Mfhd) }, TEXT("mvex") },
		{ TEXT("fragmented without duration"), { Ftyp, MP4Box("moov", MP4Join({ MP4Mvhd(1000, 0), MP4Box("mvex", Trex) })) }, TEXT("mehd") },
		{ TEXT("no usable track"), { Ftyp, MP4Box("moov", MP4Mvhd(1000, 5000)) }, TEXT("") },
	};
	for(const FCase& Case : Cases)
	{
		FHLSSession Session;
		TArray<TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe>> Roots;
		bool bParsed = true;
		for(const TArray<uint8>& Bytes : Case.Boxes)
		{
			TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe> Box = MP4Parse(Bytes);
			bParsed = bParsed && Box.IsValid();
			if (Box.IsValid())
			{
				Roots.Emplace(MoveTemp(Box));
			}
		}
		TestTrue(FString::Printf(TEXT("%s: boxes parse"), Case.Name), bParsed);
		TSharedPtr<FManifestISOBMFFInternal, ESPMode::ThreadSafe> Manifest = MakeShared<FManifestISOBMFFInternal, ESPMode::ThreadSafe>(&Session);
		const FErrorDetail Err = Manifest->Build(MoveTemp(Roots), TEXT("https://example.com/movie.mp4"), nullptr, FMP4DataLoader::FCancellationCheckDelegate());
		if (TestTrue(FString::Printf(TEXT("%s: rejected"), Case.Name), Err.IsSet()))
		{
			TestTrue(FString::Printf(TEXT("%s: message names the problem (%s)"), Case.Name, *Err.GetMessage()), Err.GetMessage().Contains(Case.ExpectedWord));
		}
		TArray<FTrackMetadata> Video, Audio;
		Manifest->GetTrackMetadata(Video, EStreamType::Video);
		Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
		TestEqual(FString::Printf(TEXT("%s: no tracks"), Case.Name), Video.Num() + Audio.Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4PlaylistUnknownCodecTrackTest, "Media.Electra.Contract.MP4Playlist.TrackWithUnknownCodecIsSkipped", HLSModelTestFlags)
bool FElectraMP4PlaylistUnknownCodecTrackTest::RunTest(const FString& Parameters)
{
	// A track whose sample description holds no known codec cannot be played. With no other track the file is rejected.
	const TArray<uint8> Tkhd = MP4FullBox("tkhd", 80, { {8, 1U}, {16, 5000U}, {36, 0x00010000U}, {52, 0x00010000U}, {68, 0x40000000U} });
	const TArray<uint8> Mdhd = MP4FullBox("mdhd", 20, { {8, 1000U}, {12, 5000U}, {16, 0x55C40000U} });
	const TArray<uint8> Hdlr = MP4FullBox("hdlr", 21, { {4, 0x76696465U} });
	TArray<uint8> StsdPayload;
	StsdPayload.SetNumZeroed(8);
	StsdPayload[7] = 1;
	StsdPayload.Append(MP4Box("zzzz", TArray<uint8>({ 0,0,0,0,0,0,0,1 })));
	const TArray<uint8> Stbl = MP4Box("stbl", MP4Box("stsd", StsdPayload));
	const TArray<uint8> Trak = MP4Box("trak", MP4Join({ Tkhd, MP4Box("mdia", MP4Join({ Mdhd, Hdlr, MP4Box("minf", Stbl) })) }));
	FHLSSession Session;
	bool bParsed = false;
	const FString Err = BuildMP4(Session, { MP4Box("ftyp", { 'i','s','o','m', 0,0,2,0, 'i','s','o','m' }), MP4Box("moov", MP4Join({ MP4Mvhd(1000, 5000), Trak })) }, bParsed);
	TestTrue(TEXT("Boxes parse"), bParsed);
	TestFalse(TEXT("File with only an unknown codec track is rejected"), Err.IsEmpty());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
