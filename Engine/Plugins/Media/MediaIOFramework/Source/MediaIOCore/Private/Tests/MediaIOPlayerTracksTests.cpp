// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IMediaEventSink.h"
#include "MediaIOCoreBinarySampleBase.h"
#include "MediaIOCorePlayerBase.h"
#include "MediaIOCoreSamples.h"
#include "MediaPlayerPlaybackInfo.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::MediaIOTests
{
	class FNullMediaEventSink : public IMediaEventSink
	{
	public:
		virtual void ReceiveMediaEvent(EMediaEvent Event) override
		{
		}
	};

	/** A player without hardware, capturing the sample types a test chooses. */
	class FTestTracksPlayer : public FMediaIOCorePlayerBase
	{
	public:
		explicit FTestTracksPlayer(IMediaEventSink& InEventSink)
			: FMediaIOCorePlayerBase(InEventSink)
		{
		}

		virtual ~FTestTracksPlayer() override
		{
			// Enabled channels are registered with the global timed data collection.
			Samples->EnableTimedDataChannels(this, EMediaIOSampleType::None);
		}

		void Capture(EMediaIOSampleType SampleTypes)
		{
			Samples->EnableTimedDataChannels(this, SampleTypes);
		}

		void ReceiveMetadata()
		{
			const uint8 Payload = 1;
			const TSharedRef<FMediaIOCoreBinarySampleBase> Sample = MakeShared<FMediaIOCoreBinarySampleBase>();
			Sample->Initialize(&Payload, sizeof(Payload), FTimespan::Zero(), FFrameRate(30, 1), TOptional<FTimecode>());
			AddMetadataSample(Sample);
		}

		virtual FGuid GetPlayerPluginGUID() const override
		{
			return FGuid();
		}

		virtual bool IsHardwareReady() const override
		{
			return bHardwareReady;
		}

		virtual void SetupSampleChannels() override
		{
		}

		virtual TSharedPtr<FMediaIOCoreTextureSampleBase> AcquireTextureSample_AnyThread() const override
		{
			return nullptr;
		}

		virtual bool IsJustInTimeRenderingEnabled() const override
		{
			return bJustInTimeRendering;
		}

		/** Just-in-time rendering queues samples separately, so tests cover both modes. */
		bool bJustInTimeRendering = false;

		/** What IsHardwareReady reports. */
		bool bHardwareReady = true;

#if WITH_EDITOR
		virtual const FSlateBrush* GetDisplayIcon() const override
		{
			return nullptr;
		}
#endif
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOPlayerReportsCapturedTracksTest, "Plugins.MediaIO.PlayerTracks.ReportsCapturedTracks",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOPlayerReportsCapturedTracksTest::RunTest(const FString&)
{
	UE::MediaIOTests::FNullMediaEventSink EventSink;
	UE::MediaIOTests::FTestTracksPlayer Player(EventSink);
	IMediaTracks& Tracks = Player.GetTracks();

	TestEqual(TEXT("audio track before capture"), Tracks.GetNumTracks(EMediaTrackType::Audio), 1);
	TestEqual(TEXT("video track before capture"), Tracks.GetNumTracks(EMediaTrackType::Video), 1);
	TestEqual(TEXT("caption tracks before capture"), Tracks.GetNumTracks(EMediaTrackType::Caption), 0);
	TestEqual(TEXT("metadata tracks before capture"), Tracks.GetNumTracks(EMediaTrackType::Metadata), 0);
	TestEqual(TEXT("subtitle tracks before capture"), Tracks.GetNumTracks(EMediaTrackType::Subtitle), 0);
	TestEqual(TEXT("text tracks"), Tracks.GetNumTracks(EMediaTrackType::Text), 0);
	TestEqual(TEXT("selected metadata track before capture"), Tracks.GetSelectedTrack(EMediaTrackType::Metadata), static_cast<int32>(INDEX_NONE));
	TestTrue(TEXT("no metadata track name before capture"), Tracks.GetTrackDisplayName(EMediaTrackType::Metadata, 0).IsEmpty());
	TestEqual(TEXT("metadata formats before capture"), Tracks.GetNumTrackFormats(EMediaTrackType::Metadata, 0), 0);

	Player.Capture(EMediaIOSampleType::Video | EMediaIOSampleType::Metadata);

	TestEqual(TEXT("metadata track while capturing metadata"), Tracks.GetNumTracks(EMediaTrackType::Metadata), 1);
	TestEqual(TEXT("metadata track selected by default"), Tracks.GetSelectedTrack(EMediaTrackType::Metadata), 0);
	TestFalse(TEXT("metadata track named"), Tracks.GetTrackDisplayName(EMediaTrackType::Metadata, 0).IsEmpty());
	TestEqual(TEXT("caption tracks while capturing metadata only"), Tracks.GetNumTracks(EMediaTrackType::Caption), 0);
	TestTrue(TEXT("player selects its default tracks"), Player.GetPlayerFeatureFlag(IMediaPlayer::EFeatureFlag::PlayerSelectsDefaultTracks));

	// Otherwise the facade flushes the video and audio samples whenever a metadata, caption or subtitle track changes.
	TestTrue(TEXT("track switches are seamless"), Player.GetPlayerFeatureFlag(IMediaPlayer::EFeatureFlag::IsTrackSwitchSeamless));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOPlayerReportsAudioFormatWhileCapturingTest, "Plugins.MediaIO.PlayerTracks.ReportsAudioFormatWhileCapturing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOPlayerReportsAudioFormatWhileCapturingTest::RunTest(const FString&)
{
	UE::MediaIOTests::FNullMediaEventSink EventSink;
	UE::MediaIOTests::FTestTracksPlayer Player(EventSink);
	IMediaTracks& Tracks = Player.GetTracks();

	TestEqual(TEXT("video format before capture"), Tracks.GetTrackFormat(EMediaTrackType::Video, 0), 0);
	TestEqual(TEXT("audio format before capture"), Tracks.GetTrackFormat(EMediaTrackType::Audio, 0), static_cast<int32>(INDEX_NONE));

	Player.Capture(EMediaIOSampleType::Video);
	TestEqual(TEXT("audio format while capturing video only"), Tracks.GetTrackFormat(EMediaTrackType::Audio, 0), static_cast<int32>(INDEX_NONE));

	// The media player facade resolves the audio format through GetTrackFormat for its playback info's Audio section.
	Player.Capture(EMediaIOSampleType::Video | EMediaIOSampleType::Audio);
	const int32 AudioFormatIndex = Tracks.GetTrackFormat(EMediaTrackType::Audio, 0);
	TestEqual(TEXT("audio format while capturing audio"), AudioFormatIndex, 0);
	FMediaAudioTrackFormat AudioFormat;
	TestTrue(TEXT("audio format readable at the reported index"), Tracks.GetAudioTrackFormat(0, AudioFormatIndex, AudioFormat));

	// A player can leave its channels enabled after it closes.
	Player.bHardwareReady = false;
	TestEqual(TEXT("audio format once the hardware is gone"), Tracks.GetTrackFormat(EMediaTrackType::Audio, 0), static_cast<int32>(INDEX_NONE));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOPlayerDisabledTrackDropsSamplesTest, "Plugins.MediaIO.PlayerTracks.DisabledTrackDropsSamples",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOPlayerDisabledTrackDropsSamplesTest::RunTest(const FString&)
{
	for (const bool bJustInTimeRendering : { false, true })
	{
		UE::MediaIOTests::FNullMediaEventSink EventSink;
		UE::MediaIOTests::FTestTracksPlayer Player(EventSink);
		Player.bJustInTimeRendering = bJustInTimeRendering;
		IMediaTracks& Tracks = Player.GetTracks();
		IMediaSamples& Samples = Player.GetSamples();
		Player.Capture(EMediaIOSampleType::Metadata);
		const FString Mode = bJustInTimeRendering ? TEXT(" (just-in-time rendering)") : TEXT("");

		// The media player facade only calls SelectTrack for tracks it selects, so a track it leaves off is never selected.
		Player.ReceiveMetadata();
		TestEqual(TEXT("metadata dropped until the track is selected") + Mode, Samples.NumMetadataSamples(), 0);

		TestTrue(TEXT("metadata track can be selected") + Mode, Tracks.SelectTrack(EMediaTrackType::Metadata, 0));
		Player.ReceiveMetadata();
		TestEqual(TEXT("metadata queued while selected") + Mode, Samples.NumMetadataSamples(), 1);

		TestTrue(TEXT("metadata track can be turned off") + Mode, Tracks.SelectTrack(EMediaTrackType::Metadata, INDEX_NONE));
		TestEqual(TEXT("metadata track still reported as the default") + Mode, Tracks.GetSelectedTrack(EMediaTrackType::Metadata), 0);
		TestEqual(TEXT("queued metadata dropped when turned off") + Mode, Samples.NumMetadataSamples(), 0);
		Player.ReceiveMetadata();
		TestEqual(TEXT("metadata dropped while off") + Mode, Samples.NumMetadataSamples(), 0);

		TestTrue(TEXT("metadata track can be turned back on") + Mode, Tracks.SelectTrack(EMediaTrackType::Metadata, 0));
		Player.ReceiveMetadata();
		TestEqual(TEXT("metadata queued again") + Mode, Samples.NumMetadataSamples(), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOPlayerRejectsUnsupportedSelectionsTest, "Plugins.MediaIO.PlayerTracks.RejectsUnsupportedSelections",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOPlayerRejectsUnsupportedSelectionsTest::RunTest(const FString&)
{
	UE::MediaIOTests::FNullMediaEventSink EventSink;
	UE::MediaIOTests::FTestTracksPlayer Player(EventSink);
	IMediaTracks& Tracks = Player.GetTracks();

	TestFalse(TEXT("metadata track selected while not captured"), Tracks.SelectTrack(EMediaTrackType::Metadata, 0));

	Player.Capture(EMediaIOSampleType::Video | EMediaIOSampleType::Audio | EMediaIOSampleType::Metadata);

	TestFalse(TEXT("audio turned off"), Tracks.SelectTrack(EMediaTrackType::Audio, INDEX_NONE));
	TestFalse(TEXT("video turned off"), Tracks.SelectTrack(EMediaTrackType::Video, INDEX_NONE));
	TestTrue(TEXT("video track selected"), Tracks.SelectTrack(EMediaTrackType::Video, 0));
	TestFalse(TEXT("second metadata track selected"), Tracks.SelectTrack(EMediaTrackType::Metadata, 1));
	TestFalse(TEXT("caption track selected while not captured"), Tracks.SelectTrack(EMediaTrackType::Caption, 0));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOPlayerSelectsOptionalTracksWithoutHardwareTest, "Plugins.MediaIO.PlayerTracks.SelectsOptionalTracksWithoutHardware",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOPlayerSelectsOptionalTracksWithoutHardwareTest::RunTest(const FString&)
{
	UE::MediaIOTests::FNullMediaEventSink EventSink;
	UE::MediaIOTests::FTestTracksPlayer Player(EventSink);
	IMediaTracks& Tracks = Player.GetTracks();
	IMediaSamples& Samples = Player.GetSamples();
	Player.Capture(EMediaIOSampleType::Video | EMediaIOSampleType::Metadata);
	Player.bHardwareReady = false;

	// The media player facade does not retry a selection that fails.
	TestFalse(TEXT("video track not selected before the hardware is ready"), Tracks.SelectTrack(EMediaTrackType::Video, 0));
	TestTrue(TEXT("metadata track selected before the hardware is ready"), Tracks.SelectTrack(EMediaTrackType::Metadata, 0));

	Player.bHardwareReady = true;
	Player.ReceiveMetadata();
	TestEqual(TEXT("metadata queued once the hardware is ready"), Samples.NumMetadataSamples(), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOPlayerCloseClearsSelectionTest, "Plugins.MediaIO.PlayerTracks.CloseClearsSelection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOPlayerCloseClearsSelectionTest::RunTest(const FString&)
{
	for (const bool bJustInTimeRendering : { false, true })
	{
		UE::MediaIOTests::FNullMediaEventSink EventSink;
		UE::MediaIOTests::FTestTracksPlayer Player(EventSink);
		Player.bJustInTimeRendering = bJustInTimeRendering;
		IMediaTracks& Tracks = Player.GetTracks();
		IMediaSamples& Samples = Player.GetSamples();
		Player.Capture(EMediaIOSampleType::Metadata);
		const FString Mode = bJustInTimeRendering ? TEXT(" (just-in-time rendering)") : TEXT("");

		TestTrue(TEXT("metadata track selected") + Mode, Tracks.SelectTrack(EMediaTrackType::Metadata, 0));
		Player.ReceiveMetadata();
		TestEqual(TEXT("metadata queued") + Mode, Samples.NumMetadataSamples(), 1);

		// Some players reopen without going through Open, for example on a format change, so Close forgets the selection.
		Player.Close();
		TestEqual(TEXT("queued metadata dropped on close") + Mode, Samples.NumMetadataSamples(), 0);
		Player.Capture(EMediaIOSampleType::Metadata);
		Player.ReceiveMetadata();
		TestEqual(TEXT("metadata dropped after closing until the track is selected again") + Mode, Samples.NumMetadataSamples(), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOPlayerPlaybackInfoTest, "Plugins.MediaIO.PlayerTracks.PlaybackInfo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOPlayerPlaybackInfoTest::RunTest(const FString&)
{
	UE::MediaIOTests::FNullMediaEventSink EventSink;
	UE::MediaIOTests::FTestTracksPlayer Player(EventSink);

	const auto CountBufferRows = [](const FMediaPlaybackInfoSection& InSection)
	{
		int32 NumBufferRows = 0;
		for (const FMediaPlaybackInfoRow& Row : InSection.Rows)
		{
			NumBufferRows += Row.Label.EndsWith(TEXT(" buffer")) ? 1 : 0;
		}
		return NumBufferRows;
	};
	const auto HasRow = [](const FMediaPlaybackInfoSection& InSection, const TCHAR* InLabel, EMediaPlaybackInfoStatus InStatus)
	{
		return InSection.Rows.ContainsByPredicate([InLabel, InStatus](const FMediaPlaybackInfoRow& Row)
		{
			return Row.Label == InLabel && Row.Status == InStatus && !Row.Value.IsEmpty();
		});
	};

	TArray<FMediaPlaybackInfoSection> Sections;
	Player.GetPlaybackInfo(Sections);
	TestEqual(TEXT("sections before capture"), Sections.Num(), 1);
	if (Sections.Num() != 1)
	{
		return false;
	}
	TestEqual(TEXT("section title"), Sections[0].Title, FString(TEXT("Media IO")));
	TestTrue(TEXT("evaluation row"), HasRow(Sections[0], TEXT("Evaluation"), EMediaPlaybackInfoStatus::Normal));
	TestTrue(TEXT("just-in-time rendering row"), HasRow(Sections[0], TEXT("Just-in-time rendering"), EMediaPlaybackInfoStatus::Normal));
	TestTrue(TEXT("no synchronization problem on a new player"), HasRow(Sections[0], TEXT("Synchronization"), EMediaPlaybackInfoStatus::Normal));
	TestEqual(TEXT("buffer rows before capture"), CountBufferRows(Sections[0]), 0);

	Player.Capture(EMediaIOSampleType::Video | EMediaIOSampleType::Metadata);
	Sections.Reset();
	Player.GetPlaybackInfo(Sections);
	TestEqual(TEXT("sections while capturing"), Sections.Num(), 1);
	if (Sections.Num() == 1)
	{
		TestEqual(TEXT("one buffer row per captured channel"), CountBufferRows(Sections[0]), 2);
	}

	// The channels do not describe the queues just-in-time rendering uses.
	Player.bJustInTimeRendering = true;
	Sections.Reset();
	Player.GetPlaybackInfo(Sections);
	TestEqual(TEXT("sections with just-in-time rendering"), Sections.Num(), 1);
	if (Sections.Num() == 1)
	{
		TestEqual(TEXT("no buffer rows with just-in-time rendering"), CountBufferRows(Sections[0]), 0);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
