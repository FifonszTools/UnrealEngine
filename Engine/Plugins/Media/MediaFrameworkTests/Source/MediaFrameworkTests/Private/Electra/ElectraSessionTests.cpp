// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ElectraSessionTestSupport.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaTracks.h"
#include "MediaPlayerOptions.h"

namespace ElectraSessionTests
{
	constexpr EAutomationTestFlags SessionTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Progressive MP3 of 125 frames, exactly 3.0 seconds. */
	constexpr int32 NumMP3Frames = 125;
	constexpr double MP3Seconds = 3.0;
	constexpr double OpenTimeout = 4.0;

	static void AddMP3(FLoopbackServer& InServer, const FString& InPath = TEXT("/audio.mp3"), double InDelaySeconds = 0.0)
	{
		InServer.SetRoute(InPath, TEXT("audio/mpeg"), Content::MakeMP3Frames(NumMP3Frames), InDelaySeconds);
	}

	/** Multivariant playlist with one audio-only variant, so the player knows the codec before it loads segments. */
	static FString MakeHLSMultivariant(const FString& InMediaURI)
	{
		return FString::Printf(TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-INDEPENDENT-SEGMENTS\n#EXT-X-STREAM-INF:BANDWIDTH=140000,CODECS=\"mp4a.6B\"\n%s\n"), *InMediaURI);
	}

	static void AddHLS(FLoopbackServer& InServer, int32 InNumSegments)
	{
		InServer.SetRoute(TEXT("/hls/multivariant.m3u8"), TEXT("application/vnd.apple.mpegurl"), MakeHLSMultivariant(TEXT("media.m3u8")));
		InServer.SetRoute(TEXT("/hls/media.m3u8"), TEXT("application/vnd.apple.mpegurl"), Content::MakeHLSMediaPlaylist(InNumSegments));
		Content::AddSegments(InServer, TEXT("/hls/"), InNumSegments);
	}

	static void AddDASH(FLoopbackServer& InServer, int32 InNumSegments, const TArray<FString>& InLanguages)
	{
		InServer.SetRoute(TEXT("/dash/manifest.mpd"), TEXT("application/dash+xml"), Content::MakeDASHManifest(InNumSegments, InLanguages));
		for(const FString& Lang : InLanguages)
		{
			Content::AddSegments(InServer, FString::Printf(TEXT("/dash/%s/"), *Lang), InNumSegments, Lang == TEXT("de") ? "deu" : "eng");
		}
	}

	/** Opens the URL and waits for MediaOpened. Reports what happened instead when it fails. */
	static bool OpenAndWait(FAutomationTestBase& InTest, FSession& InSession, const FString& InURL, const FMediaPlayerOptions* InPlayerOptions = nullptr)
	{
		if (!InTest.TestTrue(TEXT("Open() accepts the URL"), InSession.Open(InURL, InPlayerOptions)))
		{
			return false;
		}
		const bool bDone = InSession.WaitForAnyEvent({ EMediaEvent::MediaOpened, EMediaEvent::MediaOpenFailed }, OpenTimeout);
		InTest.TestTrue(TEXT("The open finishes in time"), bDone);
		return InTest.TestTrue(TEXT("MediaOpened is sent and MediaOpenFailed is not"), InSession.HasEvent(EMediaEvent::MediaOpened) && !InSession.HasEvent(EMediaEvent::MediaOpenFailed));
	}

	/** Starts playback and waits until the player reports it is playing. */
	static bool PlayAndWait(FAutomationTestBase& InTest, FSession& InSession)
	{
		InTest.TestTrue(TEXT("SetRate(1) is accepted"), InSession.Get().GetControls().SetRate(1.0f));
		return InTest.TestTrue(TEXT("PlaybackResumed is sent after SetRate(1)"), InSession.WaitForEvent(EMediaEvent::PlaybackResumed, OpenTimeout));
	}

	/** Plays to the end and checks the end of stream contract. */
	static void CheckPlaysToEnd(FAutomationTestBase& InTest, FSession& InSession, double InExpectedDuration)
	{
		if (!PlayAndWait(InTest, InSession))
		{
			return;
		}
		InTest.TestTrue(TEXT("PlaybackEndReached is sent at the end of the media"), InSession.WaitForEvent(EMediaEvent::PlaybackEndReached, OpenTimeout));
		InTest.TestTrue(TEXT("Decoded audio samples were delivered"), InSession.NumAudioSamplesFetched > 0);
		InTest.TestTrue(FString::Printf(TEXT("The last audio sample is near the end (%.3f of %.3f)"), InSession.MaxSampleTimeSeconds, InExpectedDuration),
			InSession.MaxSampleTimeSeconds > InExpectedDuration - 0.2 && InSession.MaxSampleTimeSeconds < InExpectedDuration + 0.05);
		InTest.TestFalse(TEXT("The player is not playing after the end"), InSession.State() == EMediaState::Playing);
		InTest.TestFalse(TEXT("No error event at the end"), InSession.HasEvent(EMediaEvent::MediaOpenFailed));
	}
}

namespace ElectraSessionTests
{

// -------------------------------------------------------------------------------------------------
// Session
// -------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionMP3OpenTest, "Media.Electra.Contract.Session.ProgressiveMP3OpensWithDurationAndOneAudioTrack", SessionTestFlags)
bool FElectraSessionMP3OpenTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	const FString URL = Server.URL(TEXT("/audio.mp3"));
	if (OpenAndWait(*this, Session, URL))
	{
		TestTrue(TEXT("MediaConnecting comes before MediaOpened"), Session.IndexOfEvent(EMediaEvent::MediaConnecting) != INDEX_NONE && Session.IndexOfEvent(EMediaEvent::MediaConnecting) < Session.IndexOfEvent(EMediaEvent::MediaOpened));
		TestEqual(TEXT("GetUrl returns the opened URL"), Session.Get().GetUrl(), URL);
		TestTrue(FString::Printf(TEXT("Duration is 3.0 s (got %.3f)"), Session.DurationSeconds()), FMath::IsNearlyEqual(Session.DurationSeconds(), MP3Seconds, 0.05));
		TestEqual(TEXT("State after open is Stopped"), (int32)Session.State(), (int32)EMediaState::Stopped);
		IMediaTracks& Tracks = Session.Get().GetTracks();
		// Tracks become known with TracksChanged; wait for it if it has not come yet.
		Session.PumpUntil([&Tracks]() { return Tracks.GetNumTracks(EMediaTrackType::Audio) > 0; }, 2.0);
		TestEqual(TEXT("One audio track"), Tracks.GetNumTracks(EMediaTrackType::Audio), 1);
		TestEqual(TEXT("No video track"), Tracks.GetNumTracks(EMediaTrackType::Video), 0);
		FMediaAudioTrackFormat Format;
		if (TestTrue(TEXT("Audio track format is available"), Tracks.GetAudioTrackFormat(0, 0, Format)))
		{
			TestEqual(TEXT("Sample rate"), (int32)Format.SampleRate, 48000);
			TestEqual(TEXT("Channels"), (int32)Format.NumChannels, 1);
		}
	}
	TestTrue(TEXT("Close finishes and releases the player"), Session.CloseAndWait());
	TestEqual(TEXT("State after close is Closed"), (int32)Session.State(), (int32)EMediaState::Closed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionMP3PlayToEndTest, "Media.Electra.Contract.Session.ProgressiveMP3PlaysToEndOfStream", SessionTestFlags)
bool FElectraSessionMP3PlayToEndTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))))
	{
		CheckPlaysToEnd(*this, Session, MP3Seconds);
		TestTrue(FString::Printf(TEXT("Play position at the end is the duration (%.3f)"), Session.TimeSeconds()), Session.TimeSeconds() > MP3Seconds - 0.1);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionPauseResumeTest, "Media.Electra.Contract.Session.PauseAndResumeChangeStateAndRate", SessionTestFlags)
bool FElectraSessionPauseResumeTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	// Keep the samples in the queue so playback cannot run to the end while the test changes the rate.
	Session.bConsumeAudio = false;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))) && PlayAndWait(*this, Session))
	{
		IMediaControls& Controls = Session.Get().GetControls();
		TestEqual(TEXT("State is Playing"), (int32)Session.State(), (int32)EMediaState::Playing);
		TestEqual(TEXT("Rate is 1"), Controls.GetRate(), 1.0f);
		Session.ClearEvents();
		TestTrue(TEXT("SetRate(0) is accepted"), Controls.SetRate(0.0f));
		TestTrue(TEXT("PlaybackSuspended is sent"), Session.WaitForEvent(EMediaEvent::PlaybackSuspended, 2.0));
		TestEqual(TEXT("State is Paused"), (int32)Session.State(), (int32)EMediaState::Paused);
		TestEqual(TEXT("Rate is 0 while paused"), Controls.GetRate(), 0.0f);
		Session.ClearEvents();
		TestTrue(TEXT("SetRate(1) is accepted again"), Controls.SetRate(1.0f));
		TestTrue(TEXT("PlaybackResumed is sent again"), Session.WaitForEvent(EMediaEvent::PlaybackResumed, 2.0));
		TestEqual(TEXT("State is Playing again"), (int32)Session.State(), (int32)EMediaState::Playing);
		TestEqual(TEXT("Rate is 1 again"), Controls.GetRate(), 1.0f);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionControlsTest, "Media.Electra.Contract.Session.ControlsAndRatesReportedAfterOpen", SessionTestFlags)
bool FElectraSessionControlsTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	IMediaControls& Controls = Session.Get().GetControls();
	TestFalse(TEXT("SetRate on a closed player is rejected"), Controls.SetRate(1.0f));
	TestEqual(TEXT("Duration of a closed player is zero"), Controls.GetDuration(), FTimespan::Zero());
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))))
	{
		TestFalse(TEXT("Pause is not offered while stopped"), Controls.CanControl(EMediaControl::Pause));
		TestTrue(TEXT("Resume is offered while stopped"), Controls.CanControl(EMediaControl::Resume));
		TestTrue(TEXT("A playback range can be set"), Controls.CanControl(EMediaControl::PlaybackRange));
		TestTrue(TEXT("Can seek a VOD file"), Controls.CanControl(EMediaControl::Seek));
		const TRangeSet<float> Rates = Controls.GetSupportedRates(EMediaRateThinning::Unthinned);
		TestTrue(TEXT("Rate 1 is supported"), Rates.Contains(1.0f));
		TestTrue(TEXT("Rate 0 is supported"), Rates.Contains(0.0f));
		TestFalse(TEXT("Not looping by default"), Controls.IsLooping());
		TestTrue(TEXT("SetLooping(true) is accepted"), Controls.SetLooping(true));
		TestTrue(TEXT("IsLooping after SetLooping(true)"), Controls.IsLooping());
		TestTrue(TEXT("SetLooping(false) is accepted"), Controls.SetLooping(false));
		TestFalse(TEXT("Not looping after SetLooping(false)"), Controls.IsLooping());
		const TRange<FTimespan> Range = Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Absolute);
		TestTrue(FString::Printf(TEXT("Absolute range ends at the duration (%.3f)"), Range.HasUpperBound() ? Range.GetUpperBoundValue().GetTotalSeconds() : -1.0), Range.HasUpperBound() && FMath::IsNearlyEqual(Range.GetUpperBoundValue().GetTotalSeconds(), MP3Seconds, 0.05));
		TestTrue(TEXT("Absolute range starts at zero"), Range.HasLowerBound() && Range.GetLowerBoundValue() == FTimespan::Zero());
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionHLSTest, "Media.Electra.Contract.Session.HLSMediaPlaylistWithFragmentedMP4PlaysToEnd", SessionTestFlags)
bool FElectraSessionHLSTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddHLS(Server, 3);
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/hls/multivariant.m3u8"))))
	{
		const double Expected = Content::SegmentSeconds() * 3;
		TestTrue(FString::Printf(TEXT("Duration is the sum of EXTINF (got %.3f)"), Session.DurationSeconds()), FMath::IsNearlyEqual(Session.DurationSeconds(), Expected, 0.05));
		CheckPlaysToEnd(*this, Session, Expected);
		TestEqual(TEXT("The init segment is loaded once"), Server.CountRequests(TEXT("/hls/init.mp4")), 1);
		TestTrue(TEXT("Every media segment is loaded"), Server.CountRequests(TEXT("/hls/seg1.m4s")) >= 1 && Server.CountRequests(TEXT("/hls/seg2.m4s")) >= 1 && Server.CountRequests(TEXT("/hls/seg3.m4s")) >= 1);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionDASHTest, "Media.Electra.Contract.Session.DASHStaticManifestPlaysToEnd", SessionTestFlags)
bool FElectraSessionDASHTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddDASH(Server, 3, { TEXT("en") });
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/dash/manifest.mpd"))))
	{
		const double Expected = Content::SegmentSeconds() * 3;
		TestTrue(FString::Printf(TEXT("Duration is mediaPresentationDuration (got %.3f)"), Session.DurationSeconds()), FMath::IsNearlyEqual(Session.DurationSeconds(), Expected, 0.05));
		CheckPlaysToEnd(*this, Session, Expected);
		TestTrue(TEXT("The last segment from the template is loaded"), Server.CountRequests(TEXT("/dash/en/seg3.m4s")) >= 1);
		TestEqual(TEXT("No segment past the end is requested"), Server.CountRequests(TEXT("/dash/en/seg4.m4s")), 0);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionMP4Test, "Media.Electra.Contract.Session.ProgressiveMP4PlaysToEnd", SessionTestFlags)
bool FElectraSessionMP4Test::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	Server.SetRoute(TEXT("/movie.mp4"), TEXT("video/mp4"), Content::MakeProgressiveMP4(NumMP3Frames));
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/movie.mp4"))))
	{
		TestTrue(FString::Printf(TEXT("Duration from the moov is 3.0 s (got %.3f)"), Session.DurationSeconds()), FMath::IsNearlyEqual(Session.DurationSeconds(), MP3Seconds, 0.05));
		CheckPlaysToEnd(*this, Session, MP3Seconds);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionHeadMimeTest, "Media.Electra.Contract.Session.URLWithoutExtensionUsesContentType", SessionTestFlags)
bool FElectraSessionHeadMimeTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddHLS(Server, 3);
	Server.SetRoute(TEXT("/stream"), TEXT("application/vnd.apple.mpegurl"), MakeHLSMultivariant(TEXT("/hls/media.m3u8")));
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/stream"))))
	{
		TestTrue(TEXT("The player asked for the type with a HEAD request"), Server.CountRequests(TEXT("HEAD /stream")) >= 1);
		TestTrue(TEXT("The duration is the HLS duration"), FMath::IsNearlyEqual(Session.DurationSeconds(), Content::SegmentSeconds() * 3, 0.05));
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionCloseDuringOpenTest, "Media.Electra.Contract.Session.CloseWhileManifestIsLoadingDoesNotHang", SessionTestFlags)
bool FElectraSessionCloseDuringOpenTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server, TEXT("/slow.mp3"), 2.0);
	FSession Session;
	TestTrue(TEXT("Open() accepts the URL"), Session.Open(Server.URL(TEXT("/slow.mp3"))));
	Session.Pump(0.2);
	TestEqual(TEXT("State is Preparing while the server holds the response"), (int32)Session.State(), (int32)EMediaState::Preparing);
	const double Start = FPlatformTime::Seconds();
	TestTrue(TEXT("Close sends MediaClosed and releases the player"), Session.CloseAndWait(1.5));
	TestTrue(TEXT("Close does not wait for the server response"), FPlatformTime::Seconds() - Start < 1.5);
	TestFalse(TEXT("MediaOpened is never sent"), Session.HasEvent(EMediaEvent::MediaOpened));
	TestFalse(TEXT("A closed open is not a failed open"), Session.HasEvent(EMediaEvent::MediaOpenFailed));
	Session.Pump(0.1);
	TestEqual(TEXT("State stays Closed"), (int32)Session.State(), (int32)EMediaState::Closed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionCloseDuringPlayTest, "Media.Electra.Contract.Session.CloseDuringPlaybackDoesNotHang", SessionTestFlags)
bool FElectraSessionCloseDuringPlayTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddHLS(Server, 6);
	// The last segment is held back so playback is still running when the test closes.
	Server.SetRoute(TEXT("/hls/seg6.m4s"), TEXT("video/iso.segment"), Content::MakeMediaSegment(5), 3.0);
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/hls/multivariant.m3u8"))) && PlayAndWait(*this, Session))
	{
		Session.Pump(0.1);
		TestFalse(TEXT("Playback has not ended yet"), Session.HasEvent(EMediaEvent::PlaybackEndReached));
		const double Start = FPlatformTime::Seconds();
		TestTrue(TEXT("Close sends MediaClosed and releases the player"), Session.CloseAndWait(2.0));
		TestTrue(TEXT("Close does not wait for the held segment"), FPlatformTime::Seconds() - Start < 2.0);
		TestEqual(TEXT("State is Closed"), (int32)Session.State(), (int32)EMediaState::Closed);
		TestEqual(TEXT("Time of a closed player is zero"), Session.Get().GetControls().GetTime(), FTimespan::Zero());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionReopenTest, "Media.Electra.Contract.Session.SamePlayerOpensSecondMediaAfterClose", SessionTestFlags)
bool FElectraSessionReopenTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	AddHLS(Server, 3);
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))))
	{
		TestTrue(TEXT("First close finishes"), Session.CloseAndWait());
		Session.ClearEvents();
		if (OpenAndWait(*this, Session, Server.URL(TEXT("/hls/multivariant.m3u8"))))
		{
			TestTrue(TEXT("The second media has its own duration"), FMath::IsNearlyEqual(Session.DurationSeconds(), Content::SegmentSeconds() * 3, 0.05));
			TestTrue(TEXT("GetUrl returns the second URL"), Session.Get().GetUrl().EndsWith(TEXT("/hls/multivariant.m3u8")));
			CheckPlaysToEnd(*this, Session, Content::SegmentSeconds() * 3);
		}
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionPlaybackRangeTest, "Media.Electra.Contract.Session.PlaybackRangeEndStopsEarly", SessionTestFlags)
bool FElectraSessionPlaybackRangeTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	Session.bConsumeAudio = false;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))) && PlayAndWait(*this, Session))
	{
		IMediaControls& Controls = Session.Get().GetControls();
		Controls.SetRate(0.0f);
		TestTrue(TEXT("Paused"), Session.WaitForEvent(EMediaEvent::PlaybackSuspended, 2.0));
		// A range set while paused takes effect with the next seek.
		TestTrue(TEXT("SetPlaybackTimeRange is accepted"), Controls.SetPlaybackTimeRange(TRange<FTimespan>(FTimespan::Zero(), FTimespan::FromSeconds(1.5))));
		const TRange<FTimespan> Current = Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Current);
		TestTrue(FString::Printf(TEXT("Current range ends at 1.5 s (%.3f)"), Current.HasUpperBound() ? Current.GetUpperBoundValue().GetTotalSeconds() : -1.0), Current.HasUpperBound() && FMath::IsNearlyEqual(Current.GetUpperBoundValue().GetTotalSeconds(), 1.5, 0.01));
		Session.ClearEvents();
		TestTrue(TEXT("Seek is accepted"), Session.Seek(0.0));
		TestTrue(TEXT("SeekCompleted is sent"), Session.WaitForEvent(EMediaEvent::SeekCompleted, OpenTimeout));
		Session.bConsumeAudio = true;
		Controls.SetRate(1.0f);
		TestTrue(TEXT("PlaybackEndReached at the range end"), Session.WaitForEvent(EMediaEvent::PlaybackEndReached, OpenTimeout));
		TestTrue(FString::Printf(TEXT("Play position at the end is the range end (%.3f)"), Session.TimeSeconds()), FMath::IsNearlyEqual(Session.TimeSeconds(), 1.5, 0.05));
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

// -------------------------------------------------------------------------------------------------
// Session errors
// -------------------------------------------------------------------------------------------------

	/** Opens a URL that must fail and checks the failure contract. */
	static void CheckOpenFails(FAutomationTestBase& InTest, FSession& InSession, const FString& InURL, double InTimeoutSeconds = OpenTimeout)
	{
		InTest.TestTrue(TEXT("Open() starts the asynchronous open"), InSession.Open(InURL));
		InTest.TestTrue(TEXT("MediaOpenFailed is sent in time"), InSession.WaitForEvent(EMediaEvent::MediaOpenFailed, InTimeoutSeconds));
		InTest.TestFalse(TEXT("MediaOpened is not sent"), InSession.HasEvent(EMediaEvent::MediaOpened));
		InTest.TestEqual(TEXT("State is Error"), (int32)InSession.State(), (int32)EMediaState::Error);
		InTest.TestFalse(TEXT("SetRate after a failed open is rejected"), InSession.Get().GetControls().SetRate(1.0f));
		InTest.TestTrue(TEXT("Close after a failed open finishes"), InSession.CloseAndWait());
	}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrors404Test, "Media.Electra.Contract.SessionErrors.ManifestNotFoundFailsOpen", SessionTestFlags)
bool FElectraSessionErrors404Test::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	CheckOpenFails(*this, Session, Server.URL(TEXT("/missing.m3u8")));
	TestTrue(TEXT("The playlist was requested"), Server.CountRequests(TEXT("/missing.m3u8")) >= 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsBadHLSTest, "Media.Electra.Contract.SessionErrors.PlaylistWithoutHeaderFailsOpen", SessionTestFlags)
bool FElectraSessionErrorsBadHLSTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	Server.SetRoute(TEXT("/bad.m3u8"), TEXT("application/vnd.apple.mpegurl"), FString(TEXT("this is not a playlist\nseg1.m4s\n")));
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	CheckOpenFails(*this, Session, Server.URL(TEXT("/bad.m3u8")));
	TestEqual(TEXT("No segment is requested from a rejected playlist"), Server.CountRequests(TEXT("seg1.m4s")), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsBadMPDTest, "Media.Electra.Contract.SessionErrors.ManifestThatIsNotXMLFailsOpen", SessionTestFlags)
bool FElectraSessionErrorsBadMPDTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	Server.SetRoute(TEXT("/bad.mpd"), TEXT("application/dash+xml"), FString(TEXT("{ \"not\": \"xml\" }")));
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("No root <MPD> element found"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	CheckOpenFails(*this, Session, Server.URL(TEXT("/bad.mpd")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsCodecTest, "Media.Electra.Contract.SessionErrors.UnsupportedCodecFailsOpen", SessionTestFlags)
bool FElectraSessionErrorsCodecTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	FString MPD = Content::MakeDASHManifest(3, { TEXT("en") });
	MPD.ReplaceInline(TEXT("codecs=\"mp4a.6B\""), TEXT("codecs=\"zzzz.1\""));
	Server.SetRoute(TEXT("/dash/manifest.mpd"), TEXT("application/dash+xml"), MPD);
	Content::AddSegments(Server, TEXT("/dash/en/"), 3);
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	TestTrue(TEXT("Open() starts"), Session.Open(Server.URL(TEXT("/dash/manifest.mpd"))));
	// The DASH player sends MediaOpened for a manifest whose streams it cannot play and fails when it selects streams.
	TestTrue(TEXT("The session ends with MediaOpenFailed or MediaClosed"), Session.WaitForAnyEvent({ EMediaEvent::MediaOpenFailed, EMediaEvent::MediaClosed }, OpenTimeout));
	TestEqual(TEXT("State is Error"), (int32)Session.State(), (int32)EMediaState::Error);
	TestEqual(TEXT("No audio track is offered"), Session.Get().GetTracks().GetNumTracks(EMediaTrackType::Audio), 0);
	TestFalse(TEXT("Playback never starts"), Session.HasEvent(EMediaEvent::PlaybackResumed));
	TestEqual(TEXT("No media segment is loaded for an unplayable stream"), Server.CountRequests(TEXT("/dash/en/seg")), 0);
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsNoMoovTest, "Media.Electra.Contract.SessionErrors.ProgressiveMP4WithoutMoovFailsOpen", SessionTestFlags)
bool FElectraSessionErrorsNoMoovTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	Server.SetRoute(TEXT("/nomoov.mp4"), TEXT("video/mp4"), Content::MakeFtypOnly());
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	CheckOpenFails(*this, Session, Server.URL(TEXT("/nomoov.mp4")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsRefusedTest, "Media.Electra.Contract.SessionErrors.ConnectionRefusedFailsOpen", SessionTestFlags)
bool FElectraSessionErrorsRefusedTest::RunTest(const FString& Parameters)
{
	// Start and stop a server to get a port that nothing listens on.
	FString URL;
	{
		FLoopbackServer Server;
		if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
		URL = Server.URL(TEXT("/gone.m3u8"));
	}
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("Failed due to connection error"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	// A refused connect takes about 2 seconds on Windows and the playlist download is retried, so allow more time.
	CheckOpenFails(*this, Session, URL, 20.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsNoOptionsTest, "Media.Electra.Contract.SessionErrors.OpenWithoutOptionsIsRejected", SessionTestFlags)
bool FElectraSessionErrorsNoOptionsTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("Options == nullptr"), EAutomationExpectedErrorFlags::Contains, 1);
	FSession Session;
	TestFalse(TEXT("Open() without options returns false"), Session.Get().Open(TEXT("http://127.0.0.1:1/a.mp3"), nullptr));
	TestTrue(TEXT("MediaOpenFailed is sent at once"), Session.HasEvent(EMediaEvent::MediaOpenFailed));
	TestEqual(TEXT("State stays Closed"), (int32)Session.State(), (int32)EMediaState::Closed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsUnknownTypeTest, "Media.Electra.Contract.SessionErrors.UnknownContentTypeFailsOpen", SessionTestFlags)
bool FElectraSessionErrorsUnknownTypeTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	Server.SetRoute(TEXT("/thing"), TEXT("application/x-unknown-thing"), FString(TEXT("hello")));
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	CheckOpenFails(*this, Session, Server.URL(TEXT("/thing")));
	TestTrue(TEXT("The type was asked with HEAD"), Server.CountRequests(TEXT("HEAD /thing")) >= 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionErrorsInitMissingTest, "Media.Electra.Contract.SessionErrors.MissingInitSegmentStopsPlaybackWithError", SessionTestFlags)
bool FElectraSessionErrorsInitMissingTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddHLS(Server, 3);
	FRoute Missing;
	Missing.Status = 404;
	Server.SetRoute(TEXT("/hls/init.mp4"), Missing);
	AddExpectedError(TEXT("ReportError"), EAutomationExpectedErrorFlags::Contains, 0);
	FSession Session;
	TestTrue(TEXT("Open() starts"), Session.Open(Server.URL(TEXT("/hls/multivariant.m3u8"))));
	Session.WaitForAnyEvent({ EMediaEvent::MediaOpened, EMediaEvent::MediaOpenFailed }, OpenTimeout);
	if (Session.HasEvent(EMediaEvent::MediaOpened))
	{
		Session.Get().GetControls().SetRate(1.0f);
	}
	TestTrue(TEXT("The session ends with MediaOpenFailed or MediaClosed"), Session.WaitForAnyEvent({ EMediaEvent::MediaOpenFailed, EMediaEvent::MediaClosed }, OpenTimeout));
	TestEqual(TEXT("State is Error"), (int32)Session.State(), (int32)EMediaState::Error);
	TestFalse(TEXT("No audio sample is delivered"), Session.NumAudioSamplesFetched > 0);
	TestEqual(TEXT("No media segment of a stream without init segment is decoded"), Session.HasEvent(EMediaEvent::PlaybackEndReached), false);
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

// -------------------------------------------------------------------------------------------------
// Session seek
// -------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionSeekPausedTest, "Media.Electra.Contract.SessionSeek.SeekWhilePausedMovesPosition", SessionTestFlags)
bool FElectraSessionSeekPausedTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	Session.bConsumeAudio = false;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))) && PlayAndWait(*this, Session))
	{
		Session.Get().GetControls().SetRate(0.0f);
		TestTrue(TEXT("Paused"), Session.WaitForEvent(EMediaEvent::PlaybackSuspended, 2.0));
		Session.ClearEvents();
		TestTrue(TEXT("Seek is accepted"), Session.Seek(2.0));
		TestTrue(TEXT("SeekCompleted is sent"), Session.WaitForEvent(EMediaEvent::SeekCompleted, OpenTimeout));
		TestTrue(FString::Printf(TEXT("Position after the seek is near 2.0 s (%.3f)"), Session.TimeSeconds()), FMath::Abs(Session.TimeSeconds() - 2.0) < 0.05);
		TestEqual(TEXT("A seek while paused stays paused"), (int32)Session.State(), (int32)EMediaState::Paused);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionSeekPlayingTest, "Media.Electra.Contract.SessionSeek.SeekDuringPlaybackDeliversSamplesFromTarget", SessionTestFlags)
bool FElectraSessionSeekPlayingTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	Session.bConsumeAudio = false;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))) && PlayAndWait(*this, Session))
	{
		Session.ClearEvents();
		TestTrue(TEXT("Seek is accepted"), Session.Seek(1.5));
		Session.bConsumeAudio = true;
		Session.ResetSampleStats();
		TestTrue(TEXT("SeekCompleted is sent"), Session.WaitForEvent(EMediaEvent::SeekCompleted, OpenTimeout));
		TestTrue(TEXT("Playback reaches the end after the seek"), Session.WaitForEvent(EMediaEvent::PlaybackEndReached, OpenTimeout));
		TestTrue(FString::Printf(TEXT("First sample after the seek is at the target (%.3f)"), Session.MinSampleTimeSecondsSinceClear), Session.MinSampleTimeSecondsSinceClear > 1.4 && Session.MinSampleTimeSecondsSinceClear < 1.55);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionSeekHLSTest, "Media.Electra.Contract.SessionSeek.SeekInHLSLoadsOnlySegmentsFromTarget", SessionTestFlags)
bool FElectraSessionSeekHLSTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddHLS(Server, 3);
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/hls/multivariant.m3u8"))))
	{
		// Seek before the first play: playback must start in the third segment.
		TestTrue(TEXT("Seek is accepted"), Session.Seek(2.5));
		Session.ResetSampleStats();
		CheckPlaysToEnd(*this, Session, Content::SegmentSeconds() * 3);
		TestEqual(TEXT("The first segment is not loaded"), Server.CountRequests(TEXT("/hls/seg1.m4s")), 0);
		TestTrue(TEXT("The third segment is loaded"), Server.CountRequests(TEXT("/hls/seg3.m4s")) >= 1);
		TestTrue(FString::Printf(TEXT("First sample is in the third segment (%.3f)"), Session.MinSampleTimeSecondsSinceClear), Session.MinSampleTimeSecondsSinceClear >= Content::SegmentSeconds() * 2 - 0.01);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionSeekPastEndTest, "Media.Electra.Contract.SessionSeek.SeekPastEndEndsPlayback", SessionTestFlags)
bool FElectraSessionSeekPastEndTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddMP3(Server);
	FSession Session;
	Session.bConsumeAudio = false;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/audio.mp3"))) && PlayAndWait(*this, Session))
	{
		Session.ClearEvents();
		Session.bConsumeAudio = true;
		TestTrue(TEXT("Seek is accepted"), Session.Seek(100.0));
		TestTrue(TEXT("The seek ends at the end of the media"), Session.WaitForEvent(EMediaEvent::PlaybackEndReached, OpenTimeout));
		TestTrue(FString::Printf(TEXT("Position is not beyond the duration (%.3f)"), Session.TimeSeconds()), Session.TimeSeconds() <= MP3Seconds + 0.05);
		TestFalse(TEXT("The player is not in error"), Session.State() == EMediaState::Error);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionSeekStartOptionTest, "Media.Electra.Contract.SessionSeek.StartTimeOptionStartsAtOffset", SessionTestFlags)
bool FElectraSessionSeekStartOptionTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddDASH(Server, 3, { TEXT("en") });
	FSession Session;
	FMediaPlayerOptions PlayerOptions;
	PlayerOptions.SeekTime = FTimespan::FromSeconds(1.3);
	PlayerOptions.SeekTimeType = EMediaPlayerOptionSeekTimeType::RelativeToStartTime;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/dash/manifest.mpd")), &PlayerOptions))
	{
		Session.ResetSampleStats();
		CheckPlaysToEnd(*this, Session, Content::SegmentSeconds() * 3);
		TestEqual(TEXT("The first segment is not loaded"), Server.CountRequests(TEXT("/dash/en/seg1.m4s")), 0);
		TestTrue(FString::Printf(TEXT("First sample is at the start offset (%.3f)"), Session.MinSampleTimeSecondsSinceClear), Session.MinSampleTimeSecondsSinceClear > 1.25 && Session.MinSampleTimeSecondsSinceClear < 1.35);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

// -------------------------------------------------------------------------------------------------
// Session tracks
// -------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionTracksLanguagesTest, "Media.Electra.Contract.SessionTracks.DASHAudioLanguagesAreListed", SessionTestFlags)
bool FElectraSessionTracksLanguagesTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddDASH(Server, 3, { TEXT("en"), TEXT("de") });
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/dash/manifest.mpd"))))
	{
		IMediaTracks& Tracks = Session.Get().GetTracks();
		Session.PumpUntil([&Tracks]() { return Tracks.GetNumTracks(EMediaTrackType::Audio) >= 2; }, 2.0);
		if (TestEqual(TEXT("Two audio tracks"), Tracks.GetNumTracks(EMediaTrackType::Audio), 2))
		{
			TArray<FString> Languages = { Tracks.GetTrackLanguage(EMediaTrackType::Audio, 0), Tracks.GetTrackLanguage(EMediaTrackType::Audio, 1) };
			TestTrue(FString::Printf(TEXT("English is listed (%s, %s)"), *Languages[0], *Languages[1]), Languages.Contains(TEXT("en")));
			TestTrue(TEXT("German is listed"), Languages.Contains(TEXT("de")));
			TestEqual(TEXT("Each audio track has one format"), Tracks.GetNumTrackFormats(EMediaTrackType::Audio, 0), 1);
		}
		TestEqual(TEXT("Language of a track index out of range is empty"), Tracks.GetTrackLanguage(EMediaTrackType::Audio, 7), FString());
		FMediaAudioTrackFormat Format;
		TestFalse(TEXT("Format of a track index out of range is not available"), Tracks.GetAudioTrackFormat(7, 0, Format));
		TestEqual(TEXT("No video tracks"), Tracks.GetNumTracks(EMediaTrackType::Video), 0);
		TestFalse(TEXT("Selecting a video track that does not exist fails"), Tracks.SelectTrack(EMediaTrackType::Video, 0));
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionTracksInitialLanguageTest, "Media.Electra.Contract.SessionTracks.InitialAudioLanguageOptionSelectsTrack", SessionTestFlags)
bool FElectraSessionTracksInitialLanguageTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddDASH(Server, 3, { TEXT("en"), TEXT("de") });
	FSession Session;
	FMediaPlayerOptions PlayerOptions;
	PlayerOptions.TrackSelection = EMediaPlayerOptionTrackSelectMode::UseLanguageCodes;
	PlayerOptions.TracksByLanguage.Audio = TEXT("de");
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/dash/manifest.mpd")), &PlayerOptions))
	{
		CheckPlaysToEnd(*this, Session, Content::SegmentSeconds() * 3);
		IMediaTracks& Tracks = Session.Get().GetTracks();
		const int32 Selected = Tracks.GetSelectedTrack(EMediaTrackType::Audio);
		TestEqual(TEXT("The selected audio track is German"), Tracks.GetTrackLanguage(EMediaTrackType::Audio, Selected), FString(TEXT("de")));
		TestTrue(TEXT("German segments are loaded"), Server.CountRequests(TEXT("/dash/de/seg")) >= 3);
		TestEqual(TEXT("English segments are not loaded"), Server.CountRequests(TEXT("/dash/en/seg")), 0);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionTracksSelectTest, "Media.Electra.Contract.SessionTracks.SelectTrackSwitchesAudioLanguage", SessionTestFlags)
bool FElectraSessionTracksSelectTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddDASH(Server, 3, { TEXT("en"), TEXT("de") });
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/dash/manifest.mpd"))))
	{
		IMediaTracks& Tracks = Session.Get().GetTracks();
		Session.PumpUntil([&Tracks]() { return Tracks.GetNumTracks(EMediaTrackType::Audio) >= 2; }, 2.0);
		int32 GermanIndex = INDEX_NONE;
		for(int32 i=0; i<Tracks.GetNumTracks(EMediaTrackType::Audio); ++i)
		{
			GermanIndex = Tracks.GetTrackLanguage(EMediaTrackType::Audio, i) == TEXT("de") ? i : GermanIndex;
		}
		if (TestNotEqual(TEXT("A German track exists"), GermanIndex, (int32)INDEX_NONE))
		{
			TestTrue(TEXT("SelectTrack is accepted"), Tracks.SelectTrack(EMediaTrackType::Audio, GermanIndex));
			TestEqual(TEXT("GetSelectedTrack returns the new track"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), GermanIndex);
			CheckPlaysToEnd(*this, Session, Content::SegmentSeconds() * 3);
			TestTrue(TEXT("German segments are loaded after the switch"), Server.CountRequests(TEXT("/dash/de/seg")) >= 1);
			TestEqual(TEXT("The selection is kept"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), GermanIndex);
		}
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSessionTracksClearedOnCloseTest, "Media.Electra.Contract.SessionTracks.CloseClearsTheTrackList", SessionTestFlags)
bool FElectraSessionTracksClearedOnCloseTest::RunTest(const FString& Parameters)
{
	FLoopbackServer Server;
	if (!TestTrue(TEXT("Server starts"), Server.Start())) { return false; }
	AddDASH(Server, 3, { TEXT("en"), TEXT("de") });
	FSession Session;
	if (OpenAndWait(*this, Session, Server.URL(TEXT("/dash/manifest.mpd"))))
	{
		IMediaTracks& Tracks = Session.Get().GetTracks();
		TestTrue(TEXT("Two audio tracks while open"), Session.PumpUntil([&Tracks]() { return Tracks.GetNumTracks(EMediaTrackType::Audio) == 2; }, 2.0));
		Session.ClearEvents();
		TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
		TestTrue(TEXT("TracksChanged is sent on close"), Session.HasEvent(EMediaEvent::TracksChanged));
		// After TracksChanged and MediaClosed there is no media, so there are no tracks to list.
		TestEqual(TEXT("No audio tracks after close"), Tracks.GetNumTracks(EMediaTrackType::Audio), 0);
		TestEqual(TEXT("No audio track formats after close"), Tracks.GetNumTrackFormats(EMediaTrackType::Audio, 0), 0);
	}
	TestTrue(TEXT("Close finishes"), Session.CloseAndWait());
	return true;
}
}

#endif
