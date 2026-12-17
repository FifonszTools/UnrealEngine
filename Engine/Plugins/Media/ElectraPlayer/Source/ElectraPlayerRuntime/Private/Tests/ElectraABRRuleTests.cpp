// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "PlayerTime.h"
#include "Player/Manifest.h"
#include "Player/AdaptiveStreamingPlayerABR.h"
#include "Player/AdaptiveStreamingPlayerMetrics.h"
#include "Player/AdaptivePlayerOptionKeynames.h"
#include "Player/ABRRules/ABRInternal.h"
#include "Player/ABRRules/ABRVoD.h"
#include "Player/ABRRules/ABRFixedStream.h"

namespace UE::ElectraPlayerRuntimeTests::ABRRule
{
	using namespace Electra;

	/** Fake host of an ABR rule: a stream list, buffer levels and options the test sets by hand. */
	class FABRRuleTestInfo : public IABRInfoInterface
	{
	public:
		TArray<TSharedPtrTS<FABRStreamInformation>> Video;
		TArray<TSharedPtrTS<FABRStreamInformation>> Audio;
		TArray<TSharedPtrTS<FABRStreamInformation>> None;
		double PlayableSeconds = 25.0;
		double MaxBufferSeconds = 30.0;
		double PlaySpeed = 1.0;
		TMap<FName, FVariantValue> Options;

		void AddStream(TArray<TSharedPtrTS<FABRStreamInformation>>& InList, const TCHAR* InAdaptationSet, int32 InBitrate, int32 InHeight)
		{
			TSharedPtrTS<FABRStreamInformation> Info = MakeSharedTS<FABRStreamInformation>();
			Info->AdaptationSetUniqueID = InAdaptationSet;
			Info->RepresentationUniqueID = FString::Printf(TEXT("%s-%d"), InAdaptationSet, InBitrate);
			Info->Bitrate = InBitrate;
			Info->Resolution = FIntPoint(InHeight * 16 / 9, InHeight);
			Info->QualityIndex = InList.Num();
			InList.Emplace(MoveTemp(Info));
		}

		// IABRInfoInterface
		bool HaveOptionValue(const FName& InOption) override { return Options.Contains(InOption); }
		const FVariantValue GetOptionValue(const FName& InOption) override { const FVariantValue* V = Options.Find(InOption); return V ? *V : FVariantValue(); }
		TSharedPtrTS<FABRStreamInformation> GetStreamInformation(const Metrics::FSegmentDownloadStats& FromDownloadStats) override
		{
			for (const TSharedPtrTS<FABRStreamInformation>& It : GetStreamInformations(FromDownloadStats.StreamType))
			{
				if (It->RepresentationUniqueID == FromDownloadStats.RepresentationID)
				{
					return It;
				}
			}
			return nullptr;
		}
		const TArray<TSharedPtrTS<FABRStreamInformation>>& GetStreamInformations(EStreamType InForStreamType) override
		{
			return InForStreamType == EStreamType::Video ? Video : InForStreamType == EStreamType::Audio ? Audio : None;
		}
		FIntPoint GetMaxStreamResolution() override { return FIntPoint(0, 0); }
		int32 GetBandwidthCeiling() override { return 0; }
		void LogMessage(IInfoLog::ELevel Level, const FString& Message) override {}

		// IPlayerABRLiveControl
		FTimeValue ABRGetPlayPosition() const override { return FTimeValue(10.0); }
		FTimeRange ABRGetTimeline() const override { return FTimeRange(); }
		FTimeValue ABRGetWallclockTime() const override { return FTimeValue(5000.0); }
		bool ABRIsLive() const override { return false; }
		bool ABRShouldPlayOnLiveEdge() const override { return false; }
		TSharedPtrTS<const FLowLatencyDescriptor> ABRGetLowLatencyDescriptor() const override { return nullptr; }
		FTimeValue ABRGetDesiredLiveEdgeLatency() const override { return FTimeValue(); }
		FTimeValue ABRGetLatency() const override { return FTimeValue(); }
		FTimeValue ABRGetPlaySpeed() const override { return FTimeValue(PlaySpeed); }
		void ABRGetStreamBufferStats(FABRBufferStats& OutBufferStats, EStreamType ForStream) override
		{
			OutBufferStats.PlayableContentDuration.SetFromSeconds(PlayableSeconds);
			OutBufferStats.MaxBufferContentDuration.SetFromSeconds(MaxBufferSeconds);
		}
		FTimeRange ABRGetSupportedRenderRateScale() override { return FTimeRange(); }
		void ABRSetRenderRateScale(double InRenderRateScale) override {}
		double ABRGetRenderRateScale() const override { return 1.0; }
		void ABRTriggerClockSync(EClockSyncType InClockSyncType) override {}
		void ABRTriggerPlaylistRefresh() override {}
	};

	/** Fake play period. It only records which stream the rule selected and reports a fixed segment duration. */
	class FABRRuleTestPlayPeriod : public IManifest::IPlayPeriod
	{
	public:
		FString SelectedRepresentation;
		int32 SelectedQuality = -1;
		int32 SelectedMaxQuality = -1;
		int32 NumSelects = 0;
		double SegmentSeconds = 2.0;

		void SetStreamPreferences(EStreamType ForStreamType, const FStreamSelectionAttributes& StreamAttributes) override {}
		EReadyState GetReadyState() override { return EReadyState::IsReady; }
		void Load() override {}
		void PrepareForPlay() override {}
		int64 GetDefaultStartingBitrate() const override { return 0; }
		TSharedPtrTS<FBufferSourceInfo> GetSelectedStreamBufferSourceInfo(EStreamType StreamType) override { return nullptr; }
		FString GetSelectedAdaptationSetID(EStreamType StreamType) override { return FString(); }
		ETrackChangeResult ChangeTrackStreamPreference(EStreamType ForStreamType, const FStreamSelectionAttributes& StreamAttributes) override { return ETrackChangeResult::NotChanged; }
		TSharedPtrTS<ITimelineMediaAsset> GetMediaAsset() const override { return nullptr; }
		void SelectStream(const FString& AdaptationSetID, const FString& RepresentationID, int32 QualityIndex, int32 MaxQualityIndex) override
		{
			SelectedRepresentation = RepresentationID;
			SelectedQuality = QualityIndex;
			SelectedMaxQuality = MaxQualityIndex;
			++NumSelects;
		}
		void TriggerInitSegmentPreload(const TArray<FInitSegmentPreload>& InitSegmentsToPreload) override {}
		IManifest::FResult GetStartingSegment(TSharedPtrTS<IStreamSegment>& OutSegment, const FPlayerSequenceState& InSequenceState, const FPlayStartPosition& StartPosition, IManifest::ESearchType SearchType) override { return IManifest::FResult(); }
		IManifest::FResult GetContinuationSegment(TSharedPtrTS<IStreamSegment>& OutSegment, EStreamType StreamType, const FPlayerSequenceState& SequenceState, const FPlayStartPosition& StartPosition, IManifest::ESearchType SearchType) override { return IManifest::FResult(); }
		IManifest::FResult GetLoopingSegment(TSharedPtrTS<IStreamSegment>& OutSegment, const FPlayerSequenceState& InSequenceState, const FPlayStartPosition& StartPosition, IManifest::ESearchType SearchType) override { return IManifest::FResult(); }
		IManifest::FResult GetNextSegment(TSharedPtrTS<IStreamSegment>& OutSegment, TSharedPtrTS<const IStreamSegment> CurrentSegment, const FPlayStartOptions& Options) override { return IManifest::FResult(); }
		IManifest::FResult GetRetrySegment(TSharedPtrTS<IStreamSegment>& OutSegment, TSharedPtrTS<const IStreamSegment> CurrentSegment, const FPlayStartOptions& Options, bool bReplaceWithFillerData) override { return IManifest::FResult(); }
		void IncreaseSegmentFetchDelay(const FTimeValue& IncreaseAmount) override {}
		void GetAverageSegmentDuration(FTimeValue& OutAverageSegmentDuration, const FString& AdaptationSetID, const FString& RepresentationID) override { OutAverageSegmentDuration.SetFromSeconds(SegmentSeconds); }
	};

	/** A VoD rule with three video qualities (1, 2 and 4 Mbps) and two audio qualities. */
	struct FABRRuleVoDFixture
	{
		FABRRuleTestInfo Info;
		TSharedPtrTS<FABRRuleTestPlayPeriod> Period = MakeSharedTS<FABRRuleTestPlayPeriod>();
		TUniquePtr<IABRRule> Rule;

		FABRRuleVoDFixture()
		{
			Info.AddStream(Info.Video, TEXT("v"), 1000000, 360);
			Info.AddStream(Info.Video, TEXT("v"), 2000000, 720);
			Info.AddStream(Info.Video, TEXT("v"), 4000000, 1080);
			Info.AddStream(Info.Audio, TEXT("a"), 64000, 0);
			Info.AddStream(Info.Audio, TEXT("a"), 128000, 0);
			Rule.Reset(IABROnDemand::Create(&Info, EMediaFormatType::ISOBMFF, EABRPresentationType::OnDemand));
			Rule->RepresentationsChanged(EStreamType::Video, Period);
			Rule->RepresentationsChanged(EStreamType::Audio, Period);
		}

		/** Runs one quality selection and returns the selected quality index (-1 if the rule did not select). */
		int32 Select(EStreamType InType = EStreamType::Video, IAdaptiveStreamSelector::ESegmentAction* OutAction = nullptr)
		{
			Period->SelectedQuality = -1;
			FTimeValue Delay;
			IAdaptiveStreamSelector::ESegmentAction Action = Rule->PerformSelection(Info.GetStreamInformations(InType), InType, Delay, Period, nullptr, FTimeValue(5000.0));
			if (OutAction)
			{
				*OutAction = Action;
			}
			return Period->SelectedQuality;
		}

		static Metrics::FSegmentDownloadStats Stats(int32 InBitrate, int64 InBytes, double InTimeToDownload, double InTimeToFirstByte)
		{
			Metrics::FSegmentDownloadStats S;
			S.StreamType = EStreamType::Video;
			S.SegmentType = Metrics::ESegmentType::Media;
			S.Bitrate = InBitrate;
			S.RepresentationID = FString::Printf(TEXT("v-%d"), InBitrate);
			S.Duration = 2.0;
			S.DurationDownloaded = 2.0;
			S.DurationDelivered = 2.0;
			S.NumBytesDownloaded = InBytes;
			S.ByteSize = InBytes;
			S.TimeToDownload = InTimeToDownload;
			S.TimeToFirstByte = InTimeToFirstByte;
			S.bWasSuccessful = true;
			return S;
		}

		/** Reports a finished 2 second segment: 1 MB in 1 s with 0.1 s latency (about 8.9 Mbps). */
		void FastDownload(int32 InBitrate)
		{
			Rule->ReportDownloadEnd(Stats(InBitrate, 1000000, 1.0, 0.1));
		}
	};

	/** A segment that has been loading for 3 s with only a quarter of its bytes (it will need about 12 s in total). */
	static Metrics::FSegmentDownloadStats ABRRuleSlowProgress(int32 InBitrate)
	{
		Metrics::FSegmentDownloadStats S = FABRRuleVoDFixture::Stats(InBitrate, 250000, 3.0, 0.1);
		S.ByteSize = 1000000;
		S.DurationDownloaded = 0.5;
		S.DurationDelivered = 0.0;
		S.bWasSuccessful = false;
		return S;
	}
}

using namespace UE::ElectraPlayerRuntimeTests::ABRRule;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRRuleVoDStartQuality, "Media.Electra.Contract.ABRRule.VoDStartQualityFromBandwidthHint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRRuleVoDStartQuality::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// No bandwidth known: start on the lowest quality.
	{
		FABRRuleVoDFixture F;
		IAdaptiveStreamSelector::ESegmentAction Action;
		TestEqual(TEXT("No hint: lowest quality"), F.Select(EStreamType::Video, &Action), 0);
		TestTrue(TEXT("No hint: fetch next"), Action == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
		TestEqual(TEXT("Max quality index passed to the period"), F.Period->SelectedMaxQuality, 2);
	}
	// A start bandwidth hint picks the best stream whose bitrate fits the hint.
	{
		FABRRuleVoDFixture F;
		F.Rule->SetBandwidth(2500000);
		TestEqual(TEXT("2.5 Mbps hint: 2 Mbps stream"), F.Select(), 1);
		TestEqual(TEXT("Selected representation"), F.Period->SelectedRepresentation, FString(TEXT("v-2000000")));
		TestEqual(TEXT("Hint is reported as average bandwidth before any download"), F.Rule->GetAverageBandwidth(), (int64)2500000);
	}
	{
		FABRRuleVoDFixture F;
		F.Rule->SetBandwidth(4000000);
		TestEqual(TEXT("Hint equal to the top bitrate: top stream"), F.Select(), 2);
	}
	{
		FABRRuleVoDFixture F;
		F.Rule->SetBandwidth(TNumericLimits<int64>::Max());
		TestEqual(TEXT("Huge hint: top stream"), F.Select(), 2);
	}
	{
		FABRRuleVoDFixture F;
		F.Rule->SetBandwidth(-5);
		TestEqual(TEXT("Negative hint is treated as no hint"), F.Rule->GetAverageBandwidth(), (int64)0);
		TestEqual(TEXT("Negative hint: lowest quality"), F.Select(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRRuleVoDUpswitchHeadroom, "Media.Electra.Contract.ABRRule.VoDUpswitchNeedsBufferHeadroom",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRRuleVoDUpswitchHeadroom::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// Same network (about 8 Mbps measured) in both runs. Only the buffer differs.
	// Healthy, full buffer: the rule may climb to the top quality.
	{
		FABRRuleVoDFixture F;
		F.Info.PlayableSeconds = 25.0;
		TestEqual(TEXT("Healthy: start low"), F.Select(), 0);
		F.FastDownload(1000000);
		TestEqual(TEXT("Measured bandwidth is clamped to twice the top bitrate"), F.Rule->GetLastBandwidth(), (int64)8000000);
		TestEqual(TEXT("Healthy: one step up while history is short"), F.Select(), 1);
		F.FastDownload(2000000);
		TestEqual(TEXT("Healthy: up to the top once the buffer is stable"), F.Select(), 2);
	}
	// Buffer drops by 60% during the last download: no up-switch even though bandwidth is plenty.
	{
		FABRRuleVoDFixture F;
		F.Info.PlayableSeconds = 10.0;
		TestEqual(TEXT("Draining: start low"), F.Select(), 0);
		F.FastDownload(1000000);
		TestEqual(TEXT("Draining: one step up while history is short"), F.Select(), 1);
		F.Info.PlayableSeconds = 4.0;
		F.FastDownload(2000000);
		TestEqual(TEXT("Draining: stays, no up-switch"), F.Select(), 1);
	}
	// Up-switch is limited to two levels even with unlimited bandwidth.
	{
		FABRRuleVoDFixture F;
		F.Info.Video.Reset();
		for (int32 i = 0; i < 6; ++i)
		{
			F.Info.AddStream(F.Info.Video, TEXT("v"), 100000 * (i + 1), 144 * (i + 1));
		}
		F.Rule->RepresentationsChanged(EStreamType::Video, F.Period);
		TestEqual(TEXT("Many levels: start low"), F.Select(), 0);
		F.FastDownload(100000);
		F.Select();
		F.FastDownload(F.Info.Video[F.Period->SelectedQuality]->Bitrate);
		const int32 Before = F.Period->SelectedQuality;
		const int32 After = F.Select();
		TestTrue(FString::Printf(TEXT("At most two levels up per decision (%d -> %d)"), Before, After), After > Before && After - Before <= 2);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRRuleVoDEmergencyAbort, "Media.Electra.Contract.ABRRule.VoDSlowDownloadAbortsAndSwitchesDown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRRuleVoDEmergencyAbort::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// Top quality, 3 s in the buffer, the segment will take about 12 s: abort and go down.
	{
		FABRRuleVoDFixture F;
		F.Rule->SetBandwidth(5000000);
		TestEqual(TEXT("Starts on the top quality"), F.Select(), 2);
		F.Info.PlayableSeconds = 3.0;
		FABRDownloadProgressDecision Decision = F.Rule->ReportDownloadProgress(ABRRuleSlowProgress(4000000));
		TestTrue(TEXT("Slow download is aborted"), (Decision.Flags & FABRDownloadProgressDecision::eABR_AbortDownload) != 0);
		TestFalse(TEXT("Abort reason is given"), Decision.Reason.IsEmpty());

		Metrics::FSegmentDownloadStats End = ABRRuleSlowProgress(4000000);
		End.bWasAborted = true;
		F.Rule->ReportDownloadEnd(End);
		const int32 Next = F.Select();
		TestTrue(FString::Printf(TEXT("Next segment uses a lower quality (got %d)"), Next), Next >= 0 && Next < 2);
	}
	// Same slow download on the lowest quality: nothing lower exists, keep loading.
	{
		FABRRuleVoDFixture F;
		TestEqual(TEXT("Starts on the lowest quality"), F.Select(), 0);
		F.Info.PlayableSeconds = 3.0;
		FABRDownloadProgressDecision Decision = F.Rule->ReportDownloadProgress(ABRRuleSlowProgress(1000000));
		TestTrue(TEXT("Lowest quality is never aborted"), (Decision.Flags & FABRDownloadProgressDecision::eABR_AbortDownload) == 0);
	}
	// Paused playback does not drain the buffer: no abort.
	{
		FABRRuleVoDFixture F;
		F.Rule->SetBandwidth(5000000);
		F.Select();
		F.Rule->ReportPlaybackPaused();
		F.Info.PlayableSeconds = 3.0;
		FABRDownloadProgressDecision Decision = F.Rule->ReportDownloadProgress(ABRRuleSlowProgress(4000000));
		TestTrue(TEXT("No abort while paused"), (Decision.Flags & FABRDownloadProgressDecision::eABR_AbortDownload) == 0);
	}
	// Enough buffer for the slow segment: no abort.
	{
		FABRRuleVoDFixture F;
		F.Rule->SetBandwidth(5000000);
		F.Select();
		F.Info.PlayableSeconds = 25.0;
		FABRDownloadProgressDecision Decision = F.Rule->ReportDownloadProgress(ABRRuleSlowProgress(4000000));
		TestTrue(TEXT("No abort with a full buffer"), (Decision.Flags & FABRDownloadProgressDecision::eABR_AbortDownload) == 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRRuleVoDEdgeLists, "Media.Electra.Contract.ABRRule.VoDSecondaryStreamAndEmptyList",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRRuleVoDEdgeLists::RunTest(const FString& Parameters)
{
	using namespace Electra;
	{
		FABRRuleVoDFixture F;
		TestEqual(TEXT("Audio next to video takes the best audio"), F.Select(EStreamType::Audio), 1);
	}
	{
		FABRRuleVoDFixture F;
		IAdaptiveStreamSelector::ESegmentAction Action;
		FTimeValue Delay;
		Action = F.Rule->PerformSelection(TArray<TSharedPtrTS<FABRStreamInformation>>(), EStreamType::Video, Delay, F.Period, nullptr, FTimeValue(5000.0));
		TestTrue(TEXT("Empty candidate list fails"), Action == IAdaptiveStreamSelector::ESegmentAction::Fail);
		TestEqual(TEXT("Empty candidate list selects nothing"), F.Period->NumSelects, 0);
	}
	{
		FABRRuleVoDFixture F;
		F.Info.Video.SetNum(1);
		F.Rule->RepresentationsChanged(EStreamType::Video, F.Period);
		F.Rule->SetBandwidth(100);
		TestEqual(TEXT("One stream only: it is used even with too little bandwidth"), F.Select(), 0);
	}
	{
		FABRRuleVoDFixture F;
		IAdaptiveStreamSelector::ESegmentAction Action;
		F.Rule->SetBandwidth(5000000);
		F.Select(EStreamType::Subtitle, &Action);
		TestTrue(TEXT("Unsupported stream type fails"), Action == IAdaptiveStreamSelector::ESegmentAction::Fail);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRRuleVoDBandwidthTracking, "Media.Electra.Contract.ABRRule.VoDBandwidthIgnoresSkippedAndInitSegments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRRuleVoDBandwidthTracking::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FABRRuleVoDFixture F;
	// 500 kB in 2.1 s with 0.1 s latency: 2 Mbps.
	F.Rule->ReportDownloadEnd(FABRRuleVoDFixture::Stats(1000000, 500000, 2.1, 0.1));
	TestEqual(TEXT("Bandwidth excludes the time to first byte"), F.Rule->GetLastBandwidth(), (int64)2000000);

	Metrics::FSegmentDownloadStats Init = FABRRuleVoDFixture::Stats(1000000, 500000, 0.2, 0.1);
	Init.SegmentType = Metrics::ESegmentType::Init;
	F.Rule->ReportDownloadEnd(Init);
	Metrics::FSegmentDownloadStats Skipped = FABRRuleVoDFixture::Stats(1000000, 500000, 0.2, 0.1);
	Skipped.bWasSkipped = true;
	F.Rule->ReportDownloadEnd(Skipped);
	Metrics::FSegmentDownloadStats Falloff = FABRRuleVoDFixture::Stats(1000000, 500000, 0.2, 0.1);
	Falloff.bWasFalloffSegment = true;
	F.Rule->ReportDownloadEnd(Falloff);
	Metrics::FSegmentDownloadStats Zero = FABRRuleVoDFixture::Stats(1000000, 500000, 0.1, 0.1);
	F.Rule->ReportDownloadEnd(Zero);
	TestEqual(TEXT("Init, skipped, fall-off and zero-time downloads do not change the bandwidth"), F.Rule->GetLastBandwidth(), (int64)2000000);
	TestEqual(TEXT("Average equals the only sample"), F.Rule->GetAverageBandwidth(), (int64)2000000);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRRuleFixedStream, "Media.Electra.Contract.ABRRule.FixedStreamKeepsStreamAndMeasuresVideo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRRuleFixedStream::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FABRRuleTestInfo Info;
	Info.AddStream(Info.Video, TEXT("v"), 1000000, 360);
	Info.AddStream(Info.Video, TEXT("v"), 4000000, 1080);
	TSharedPtrTS<FABRRuleTestPlayPeriod> Period = MakeSharedTS<FABRRuleTestPlayPeriod>();
	TUniquePtr<IABRRule> Rule(IABRFixedStream::Create(&Info, EMediaFormatType::ISOBMFF, EABRPresentationType::OnDemand));

	// The candidate list is the full stream list and selection never switches streams.
	TArray<TSharedPtrTS<FABRStreamInformation>> Cands;
	Rule->PrepareStreamCandidateList(Cands, EStreamType::Video, Period, FTimeValue(5000.0));
	TestEqual(TEXT("All streams are candidates"), Cands.Num(), 2);
	FTimeValue Delay;
	TestTrue(TEXT("Selection fetches next"), Rule->PerformSelection(Cands, EStreamType::Video, Delay, Period, nullptr, FTimeValue(5000.0)) == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
	TestTrue(TEXT("Quality evaluation fetches next"), Rule->EvaluateForQuality(Cands, EStreamType::Video, Delay, Period, nullptr, FTimeValue(5000.0)) == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
	TestEqual(TEXT("Fixed rule never selects a stream"), Period->NumSelects, 0);
	TestEqual(TEXT("Candidate list is not changed"), Cands.Num(), 2);
	FABRDownloadProgressDecision Progress = Rule->ReportDownloadProgress(ABRRuleSlowProgress(4000000));
	TestTrue(TEXT("Slow download is never aborted"), (Progress.Flags & FABRDownloadProgressDecision::eABR_AbortDownload) == 0);

	// Only uncached video media downloads with data count; a failed download that received bytes counts too.
	Rule->ReportDownloadEnd(FABRRuleVoDFixture::Stats(4000000, 1000000, 2.0, 0.2));
	TestEqual(TEXT("1 MB in 2 s is 4 Mbps"), Rule->GetLastBandwidth(), (int64)4000000);
	Metrics::FSegmentDownloadStats Audio = FABRRuleVoDFixture::Stats(4000000, 1000000, 0.1, 0.0);
	Audio.StreamType = EStreamType::Audio;
	Rule->ReportDownloadEnd(Audio);
	Metrics::FSegmentDownloadStats Init = FABRRuleVoDFixture::Stats(4000000, 1000000, 0.1, 0.0);
	Init.SegmentType = Metrics::ESegmentType::Init;
	Rule->ReportDownloadEnd(Init);
	Metrics::FSegmentDownloadStats Cached = FABRRuleVoDFixture::Stats(4000000, 1000000, 0.1, 0.0);
	Cached.bIsCachedResponse = true;
	Rule->ReportDownloadEnd(Cached);
	Metrics::FSegmentDownloadStats Empty = FABRRuleVoDFixture::Stats(4000000, 0, 1.0, 0.0);
	Empty.bWasSuccessful = false;
	Rule->ReportDownloadEnd(Empty);
	TestEqual(TEXT("Audio, init, cached and empty downloads are ignored"), Rule->GetLastBandwidth(), (int64)4000000);
	Metrics::FSegmentDownloadStats Partial = FABRRuleVoDFixture::Stats(4000000, 1000000, 1.0, 0.4);
	Partial.bWasSuccessful = false;
	Rule->ReportDownloadEnd(Partial);
	TestEqual(TEXT("Partial download counts"), Rule->GetLastBandwidth(), (int64)8000000);
	TestEqual(TEXT("Average of 4 and 8 Mbps"), Rule->GetAverageBandwidth(), (int64)6000000);
	TestTrue(TEXT("Average latency of 0.2 s and 0.4 s"), FMath::IsNearlyEqual(Rule->GetAverageLatency(), 0.3, 1e-9));

	// Rebuffering restarts unless the option asks for an error.
	TestTrue(TEXT("Default rebuffer action restarts"), Rule->GetRebufferAction().Action == IAdaptiveStreamSelector::FRebufferAction::EAction::Restart);
	Info.Options.Add(OptionThrowErrorWhenRebuffering, FVariantValue(true));
	TestTrue(TEXT("Option makes rebuffering an error"), Rule->GetRebufferAction().Action == IAdaptiveStreamSelector::FRebufferAction::EAction::ThrowError);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
