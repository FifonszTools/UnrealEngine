// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "PlayerTime.h"
#include "StreamTypes.h"
#include "Player/Manifest.h"
#include "Player/AdaptiveStreamingPlayerABR.h"
#include "Player/AdaptiveStreamingPlayerMetrics.h"
#include "Player/AdaptivePlayerOptionKeynames.h"
#include "Player/ABRRules/ABRInternal.h"
#include "Player/ABRRules/ABROptionKeynames.h"
#include "Player/ABRRules/ABRLiveStream.h"
#include "Player/ABRRules/ABRVoDPlus.h"
#include "Player/ABRRules/ABRVoD.h"

namespace UE::ElectraPlayerRuntimeTests::ABRLive
{
	using namespace Electra;

	/** Host of an ABR rule with streams, buffer levels, limits and live state set by the test. */
	class FABRLiveTestInfo : public IABRInfoInterface
	{
	public:
		TArray<TSharedPtrTS<FABRStreamInformation>> Video;
		TArray<TSharedPtrTS<FABRStreamInformation>> Audio;
		TArray<TSharedPtrTS<FABRStreamInformation>> None;
		double VideoBufferSeconds = 10.0;
		double LatencySeconds = 3.0;
		bool bPlayOnLiveEdge = true;
		int32 BandwidthCeiling = 0x7fffffff;
		FIntPoint MaxResolution { 0, 0 };
		TMap<FName, FVariantValue> Options;
		int32 NumPlaylistRefreshes = 0;
		int32 NumClockSyncs = 0;
		int32 NumErrorLogs = 0;

		void AddStream(TArray<TSharedPtrTS<FABRStreamInformation>>& InList, const TCHAR* InSet, int32 InBitrate, int32 InHeight)
		{
			TSharedPtrTS<FABRStreamInformation> Info = MakeSharedTS<FABRStreamInformation>();
			Info->AdaptationSetUniqueID = InSet;
			Info->RepresentationUniqueID = FString::Printf(TEXT("%s-%d"), InSet, InBitrate);
			Info->Bitrate = InBitrate;
			Info->Resolution = FIntPoint(InHeight * 16 / 9, InHeight);
			Info->QualityIndex = InList.Num();
			InList.Emplace(MoveTemp(Info));
		}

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
		const TArray<TSharedPtrTS<FABRStreamInformation>>& GetStreamInformations(EStreamType InType) override
		{
			return InType == EStreamType::Video ? Video : InType == EStreamType::Audio ? Audio : None;
		}
		FIntPoint GetMaxStreamResolution() override { return MaxResolution; }
		int32 GetBandwidthCeiling() override { return BandwidthCeiling; }
		void LogMessage(IInfoLog::ELevel InLevel, const FString& Message) override { NumErrorLogs += InLevel == IInfoLog::ELevel::Error ? 1 : 0; }

		FTimeValue ABRGetPlayPosition() const override { return FTimeValue(100.0); }
		FTimeRange ABRGetTimeline() const override { return FTimeRange(); }
		FTimeValue ABRGetWallclockTime() const override { return FTimeValue(5000.0); }
		bool ABRIsLive() const override { return true; }
		bool ABRShouldPlayOnLiveEdge() const override { return bPlayOnLiveEdge; }
		TSharedPtrTS<const FLowLatencyDescriptor> ABRGetLowLatencyDescriptor() const override { return nullptr; }
		FTimeValue ABRGetDesiredLiveEdgeLatency() const override { return FTimeValue(3.0); }
		FTimeValue ABRGetLatency() const override { return FTimeValue(LatencySeconds); }
		FTimeValue ABRGetPlaySpeed() const override { return FTimeValue(1.0); }
		void ABRGetStreamBufferStats(FABRBufferStats& OutBufferStats, EStreamType ForStream) override
		{
			OutBufferStats.PlayableContentDuration.SetFromSeconds(ForStream == EStreamType::Video ? VideoBufferSeconds : 10.0);
			OutBufferStats.MaxBufferContentDuration.SetFromSeconds(30.0);
		}
		FTimeRange ABRGetSupportedRenderRateScale() override { return FTimeRange(); }
		void ABRSetRenderRateScale(double InRenderRateScale) override {}
		double ABRGetRenderRateScale() const override { return 1.0; }
		void ABRTriggerClockSync(EClockSyncType InClockSyncType) override { ++NumClockSyncs; }
		void ABRTriggerPlaylistRefresh() override { ++NumPlaylistRefreshes; }
	};

	/** Play period that records the selected stream and the fetch delay increases. */
	class FABRLiveTestPeriod : public IManifest::IPlayPeriod
	{
	public:
		int32 SelectedQuality = -1;
		int32 NumFetchDelayIncreases = 0;

		void SetStreamPreferences(EStreamType ForStreamType, const FStreamSelectionAttributes& StreamAttributes) override {}
		EReadyState GetReadyState() override { return EReadyState::IsReady; }
		void Load() override {}
		void PrepareForPlay() override {}
		int64 GetDefaultStartingBitrate() const override { return 0; }
		TSharedPtrTS<FBufferSourceInfo> GetSelectedStreamBufferSourceInfo(EStreamType StreamType) override { return nullptr; }
		FString GetSelectedAdaptationSetID(EStreamType StreamType) override { return FString(); }
		ETrackChangeResult ChangeTrackStreamPreference(EStreamType ForStreamType, const FStreamSelectionAttributes& StreamAttributes) override { return ETrackChangeResult::NotChanged; }
		TSharedPtrTS<ITimelineMediaAsset> GetMediaAsset() const override { return nullptr; }
		void SelectStream(const FString& AdaptationSetID, const FString& RepresentationID, int32 QualityIndex, int32 MaxQualityIndex) override { SelectedQuality = QualityIndex; }
		void TriggerInitSegmentPreload(const TArray<FInitSegmentPreload>& InitSegmentsToPreload) override {}
		IManifest::FResult GetStartingSegment(TSharedPtrTS<IStreamSegment>& OutSegment, const FPlayerSequenceState& InSequenceState, const FPlayStartPosition& StartPosition, IManifest::ESearchType SearchType) override { return IManifest::FResult(); }
		IManifest::FResult GetContinuationSegment(TSharedPtrTS<IStreamSegment>& OutSegment, EStreamType StreamType, const FPlayerSequenceState& SequenceState, const FPlayStartPosition& StartPosition, IManifest::ESearchType SearchType) override { return IManifest::FResult(); }
		IManifest::FResult GetLoopingSegment(TSharedPtrTS<IStreamSegment>& OutSegment, const FPlayerSequenceState& InSequenceState, const FPlayStartPosition& StartPosition, IManifest::ESearchType SearchType) override { return IManifest::FResult(); }
		IManifest::FResult GetNextSegment(TSharedPtrTS<IStreamSegment>& OutSegment, TSharedPtrTS<const IStreamSegment> CurrentSegment, const FPlayStartOptions& Options) override { return IManifest::FResult(); }
		IManifest::FResult GetRetrySegment(TSharedPtrTS<IStreamSegment>& OutSegment, TSharedPtrTS<const IStreamSegment> CurrentSegment, const FPlayStartOptions& Options, bool bReplaceWithFillerData) override { return IManifest::FResult(); }
		void IncreaseSegmentFetchDelay(const FTimeValue& IncreaseAmount) override { ++NumFetchDelayIncreases; }
		void GetAverageSegmentDuration(FTimeValue& OutAverageSegmentDuration, const FString& AdaptationSetID, const FString& RepresentationID) override { OutAverageSegmentDuration.SetFromSeconds(2.0); }
	};

	/** A finished or failed segment whose download statistics the rule reads in its error evaluation. */
	class FABRLiveTestSegment : public IStreamSegment
	{
	public:
		Metrics::FSegmentDownloadStats Stats;
		void SetPlaybackSequenceID(uint32 PlaybackSequenceID) override {}
		uint32 GetPlaybackSequenceID() const override { return 0; }
		void SetExecutionDelay(const FTimeValue& UTCNow, const FTimeValue& ExecutionDelay) override {}
		FTimeValue GetExecuteAtUTCTime() const override { return FTimeValue(); }
		EStreamType GetType() const override { return Stats.StreamType; }
		void GetDependentStreams(TArray<TSharedPtrTS<IStreamSegment>>& OutDependentStreams) const override {}
		void GetRequestedStreams(TArray<TSharedPtrTS<IStreamSegment>>& OutRequestedStreams) override {}
		void GetEndedStreams(TArray<TSharedPtrTS<IStreamSegment>>& OutAlreadyEndedStreams) override {}
		FTimeValue GetFirstPTS() const override { return FTimeValue(); }
		FTimeRange GetTimeRange() const override { return FTimeRange(); }
		int32 GetQualityIndex() const override { return 0; }
		int32 GetBitrate() const override { return Stats.Bitrate; }
		void GetDownloadStats(Metrics::FSegmentDownloadStats& OutStats) const override { OutStats = Stats; }
		bool GetStartupDelay(FTimeValue& OutStartTime, FTimeValue& OutTimeIntoSegment, FTimeValue& OutSegmentDuration) const override { return false; }
	};

	enum class ERuleKind { Live, VoDPlus, VoD };

	/** A rule with three video qualities (1, 2 and 4 Mbps; 360p, 720p, 1080p) and two audio qualities. */
	struct FABRLiveFixture
	{
		FABRLiveTestInfo Info;
		TSharedPtrTS<FABRLiveTestPeriod> Period = MakeSharedTS<FABRLiveTestPeriod>();
		TUniquePtr<IABRRule> Rule;
		ERuleKind Kind;

		explicit FABRLiveFixture(ERuleKind InKind, bool bInWithVideo = true) : Kind(InKind)
		{
			if (bInWithVideo)
			{
				Info.AddStream(Info.Video, TEXT("v"), 1000000, 360);
				Info.AddStream(Info.Video, TEXT("v"), 2000000, 720);
				Info.AddStream(Info.Video, TEXT("v"), 4000000, 1080);
			}
			Info.AddStream(Info.Audio, TEXT("a"), 64000, 0);
			Info.AddStream(Info.Audio, TEXT("a"), 128000, 0);
			Recreate();
		}
		void Recreate()
		{
			switch (Kind)
			{
				case ERuleKind::Live: Rule.Reset(IABRLiveStream::Create(&Info, EMediaFormatType::DASH, EABRPresentationType::Live)); break;
				case ERuleKind::VoDPlus: Rule.Reset(IABROnDemandPlus::Create(&Info, EMediaFormatType::DASH, EABRPresentationType::OnDemand)); break;
				default: Rule.Reset(IABROnDemand::Create(&Info, EMediaFormatType::DASH, EABRPresentationType::OnDemand)); break;
			}
			Rule->RepresentationsChanged(EStreamType::Video, Period);
			Rule->RepresentationsChanged(EStreamType::Audio, Period);
		}
		/** Runs candidate preparation, error and quality evaluation and selection like the stream selector does. */
		IAdaptiveStreamSelector::ESegmentAction Select(EStreamType InType = EStreamType::Video, TSharedPtrTS<const IStreamSegment> InSegment = nullptr, FTimeValue* OutDelay = nullptr)
		{
			Period->SelectedQuality = -1;
			FTimeValue Delay(FTimeValue::GetZero());
			const FTimeValue Now(5000.0);
			TArray<TSharedPtrTS<FABRStreamInformation>> Cands;
			Rule->PrepareStreamCandidateList(Cands, InType, Period, Now);
			IAdaptiveStreamSelector::ESegmentAction Action = Rule->EvaluateForError(Cands, InType, Delay, Period, InSegment, Now);
			if (Action == IAdaptiveStreamSelector::ESegmentAction::FetchNext)
			{
				Rule->EvaluateForQuality(Cands, InType, Delay, Period, InSegment, Now);
				Action = Rule->PerformSelection(Cands, InType, Delay, Period, InSegment, Now);
			}
			if (OutDelay)
			{
				*OutDelay = Delay;
			}
			return Action;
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
		static TSharedPtrTS<FABRLiveTestSegment> Failed(int32 InBitrate, int32 InRetry, int32 InHTTPStatus = 404)
		{
			TSharedPtrTS<FABRLiveTestSegment> Seg = MakeSharedTS<FABRLiveTestSegment>();
			Seg->Stats = Stats(InBitrate, 0, 0.5, 0.1);
			Seg->Stats.bWasSuccessful = false;
			Seg->Stats.DurationDelivered = 0.0;
			Seg->Stats.RetryNumber = InRetry;
			Seg->Stats.HTTPStatusCode = InHTTPStatus;
			return Seg;
		}
	};
}

using namespace UE::ElectraPlayerRuntimeTests::ABRLive;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRLiveStartQuality, "Media.Electra.Contract.ABRLive.StartQualityFitsBandwidthWithLatency",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRLiveStartQuality::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// A stream is usable when 85% of the bandwidth loads a 2 s segment plus 0.4 s latency within 2 s.
	struct FCase { int64 Hint; int32 Expected; };
	const FCase Cases[] = { { 0, 0 }, { 5000000, 1 }, { 20000000, 2 }, { -5, 0 } };
	for (const FCase& Case : Cases)
	{
		FABRLiveFixture F(ERuleKind::Live);
		F.Rule->SetBandwidth(Case.Hint);
		TestTrue(FString::Printf(TEXT("Hint %lld: fetch next"), (long long)Case.Hint), F.Select() == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
		TestEqual(FString::Printf(TEXT("Hint %lld: start quality"), (long long)Case.Hint), F.Period->SelectedQuality, Case.Expected);
		TestEqual(FString::Printf(TEXT("Hint %lld: average bandwidth before downloads"), (long long)Case.Hint), F.Rule->GetAverageBandwidth(), FMath::Max((int64)0, Case.Hint));
	}
	{
		FABRLiveFixture F(ERuleKind::Live);
		TestTrue(TEXT("Audio: fetch next"), F.Select(EStreamType::Audio) == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
		TestEqual(TEXT("Audio takes the best audio quality"), F.Period->SelectedQuality, 1);
		FTimeValue Delay;
		TestTrue(TEXT("Empty candidate list fails"), F.Rule->PerformSelection(TArray<TSharedPtrTS<FABRStreamInformation>>(), EStreamType::Video, Delay, F.Period, nullptr, FTimeValue(5000.0)) == IAdaptiveStreamSelector::ESegmentAction::Fail);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRLiveHoldback, "Media.Electra.Contract.ABRLive.LowQualityHoldbackOnlyAwayFromLiveEdge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRLiveHoldback::RunTest(const FString& Parameters)
{
	using namespace Electra;
	{
		// Far behind the live edge with 10 s buffered on the lowest quality: wait until only 4 s remain.
		FABRLiveFixture F(ERuleKind::Live);
		F.Info.bPlayOnLiveEdge = false;
		F.Info.LatencySeconds = 6.0;
		FTimeValue Delay;
		F.Select(EStreamType::Video, nullptr, &Delay);
		TestEqual(TEXT("Lowest quality selected"), F.Period->SelectedQuality, 0);
		TestTrue(FString::Printf(TEXT("Delay of 6 s (got %.3f)"), Delay.GetAsSeconds()), FMath::IsNearlyEqual(Delay.GetAsSeconds(), 6.0, 0.001));
	}
	{
		FABRLiveFixture F(ERuleKind::Live);
		F.Info.bPlayOnLiveEdge = true;
		F.Info.LatencySeconds = 6.0;
		FTimeValue Delay;
		F.Select(EStreamType::Video, nullptr, &Delay);
		TestTrue(TEXT("On the live edge: no delay"), !Delay.IsValid() || Delay.GetAsSeconds() == 0.0);
	}
	{
		FABRLiveFixture F(ERuleKind::Live);
		F.Info.bPlayOnLiveEdge = false;
		F.Info.LatencySeconds = 2.0;
		FTimeValue Delay;
		F.Select(EStreamType::Video, nullptr, &Delay);
		TestTrue(TEXT("Small latency: no delay"), !Delay.IsValid() || Delay.GetAsSeconds() == 0.0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRLiveQualityLimits, "Media.Electra.Contract.ABRLive.QualityLimitsRemoveStreamsButKeepLowest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRLiveQualityLimits::RunTest(const FString& Parameters)
{
	using namespace Electra;
	const ERuleKind Kinds[] = { ERuleKind::Live, ERuleKind::VoDPlus, ERuleKind::VoD };
	for (ERuleKind Kind : Kinds)
	{
		FABRLiveFixture F(Kind);
		const int32 K = (int32)Kind;
		FTimeValue Delay;
		TArray<TSharedPtrTS<FABRStreamInformation>> Cands = F.Info.Video;
		F.Info.BandwidthCeiling = 2500000;
		F.Rule->EvaluateForQuality(Cands, EStreamType::Video, Delay, F.Period, nullptr, FTimeValue(5000.0));
		TestEqual(FString::Printf(TEXT("Rule %d: bitrate cap removes the 4 Mbps stream"), K), Cands.Num(), 2);

		F.Info.BandwidthCeiling = 0x7fffffff;
		F.Info.MaxResolution = FIntPoint(0, 720);
		Cands = F.Info.Video;
		F.Rule->EvaluateForQuality(Cands, EStreamType::Video, Delay, F.Period, nullptr, FTimeValue(5000.0));
		TestTrue(FString::Printf(TEXT("Rule %d: 720p limit removes 1080p"), K), Cands.Num() == 2 && Cands.Last()->Resolution.Y == 720);

		F.Info.BandwidthCeiling = 100;
		F.Info.MaxResolution = FIntPoint(100, 100);
		Cands = F.Info.Video;
		F.Rule->EvaluateForQuality(Cands, EStreamType::Video, Delay, F.Period, nullptr, FTimeValue(5000.0));
		TestTrue(FString::Printf(TEXT("Rule %d: the lowest stream always stays"), K), Cands.Num() == 1 && Cands[0]->QualityIndex == 0);

		F.Info.BandwidthCeiling = 0x7fffffff;
		F.Info.MaxResolution = FIntPoint(0, 0);
		F.Rule->SetBandwidth(20000000);
		F.Info.BandwidthCeiling = 2500000;
		F.Select();
		TestEqual(FString::Printf(TEXT("Rule %d: selection respects the cap"), K), F.Period->SelectedQuality, 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRLiveSegmentErrors, "Media.Electra.Contract.ABRLive.SegmentFailuresRetryFillOrFail",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRLiveSegmentErrors::RunTest(const FString& Parameters)
{
	using namespace Electra;
	{
		// A failed upper-quality video segment: that stream rests for 1 s and the segment is retried on another one.
		FABRLiveFixture F(ERuleKind::Live);
		F.Rule->SetBandwidth(20000000);
		TSharedPtrTS<FABRLiveTestSegment> Seg = FABRLiveFixture::Failed(4000000, 0);
		TestTrue(TEXT("Upper quality failure: retry"), F.Select(EStreamType::Video, Seg) == IAdaptiveStreamSelector::ESegmentAction::Retry);
		TestTrue(TEXT("Failed stream rests for one second"), F.Info.Video[2]->Health.BecomesAvailableAgainAtUTC == FTimeValue(5001.0));
		TestEqual(TEXT("Failed stats are kept with the stream"), F.Info.Video[2]->Health.LastDownloadStats.HTTPStatusCode, 404);
	}
	{
		// The lowest quality fails: nothing lower exists, the segment is filled instead.
		FABRLiveFixture F(ERuleKind::Live);
		TestTrue(TEXT("Lowest quality failure: fill"), F.Select(EStreamType::Video, FABRLiveFixture::Failed(1000000, 0)) == IAdaptiveStreamSelector::ESegmentAction::Fill);
		// Partial data was delivered: neither retry nor fill.
		TSharedPtrTS<FABRLiveTestSegment> Partial = FABRLiveFixture::Failed(2000000, 0);
		Partial->Stats.DurationDelivered = 1.0;
		TestTrue(TEXT("Partial delivery: continue with the next segment"), F.Select(EStreamType::Video, Partial) == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
	}
	{
		// The CDN deny status takes the stream offline for good.
		FABRLiveFixture F(ERuleKind::Live);
		F.Info.Options.Add(ABR::OptionKeyABR_CDNSegmentDenyHTTPStatus, FVariantValue((int64)410));
		F.Recreate();
		TestTrue(TEXT("Deny status: retry"), F.Select(EStreamType::Video, FABRLiveFixture::Failed(2000000, 0, 410)) == IAdaptiveStreamSelector::ESegmentAction::Retry);
		TestFalse(TEXT("Deny status: stream is unavailable for good"), F.Info.Video[1]->Health.BecomesAvailableAgainAtUTC.IsValid());
	}
	{
		// A broken init segment is retried, and a parse failure takes the stream offline.
		FABRLiveFixture F(ERuleKind::Live);
		TSharedPtrTS<FABRLiveTestSegment> Init = FABRLiveFixture::Failed(2000000, 0);
		Init->Stats.SegmentType = Metrics::ESegmentType::Init;
		Init->Stats.bParseFailure = true;
		TestTrue(TEXT("Init failure: retry"), F.Select(EStreamType::Video, Init) == IAdaptiveStreamSelector::ESegmentAction::Retry);
		TestFalse(TEXT("Init parse failure: stream is unavailable for good"), F.Info.Video[1]->Health.BecomesAvailableAgainAtUTC.IsValid());
	}
	{
		// Too many retries or too many consecutive failures end playback; a success resets the failure count.
		FABRLiveFixture F(ERuleKind::Live);
		TestTrue(TEXT("Third retry fails"), F.Select(EStreamType::Video, FABRLiveFixture::Failed(2000000, 3)) == IAdaptiveStreamSelector::ESegmentAction::Fail);
		TestEqual(TEXT("Failure is logged as an error"), F.Info.NumErrorLogs, 1);
		FABRLiveFixture G(ERuleKind::Live);
		for (int32 i = 0; i < 4; ++i)
		{
			G.Select(EStreamType::Video, FABRLiveFixture::Failed(2000000, 0));
		}
		TSharedPtrTS<FABRLiveTestSegment> Ok = MakeSharedTS<FABRLiveTestSegment>();
		Ok->Stats = FABRLiveFixture::Stats(2000000, 500000, 1.0, 0.1);
		G.Select(EStreamType::Video, Ok);
		TestTrue(TEXT("After a success the count restarts"), G.Select(EStreamType::Video, FABRLiveFixture::Failed(2000000, 0)) != IAdaptiveStreamSelector::ESegmentAction::Fail);
		for (int32 i = 0; i < 3; ++i)
		{
			G.Select(EStreamType::Video, FABRLiveFixture::Failed(2000000, 0));
		}
		TestTrue(TEXT("Fifth consecutive failure fails"), G.Select(EStreamType::Video, FABRLiveFixture::Failed(2000000, 0)) == IAdaptiveStreamSelector::ESegmentAction::Fail);
	}
	{
		// A remote retry element is always retried.
		FABRLiveFixture F(ERuleKind::Live);
		TSharedPtrTS<FABRLiveTestSegment> Seg = FABRLiveFixture::Failed(2000000, 7);
		Seg->Stats.bWaitingForRemoteRetryElement = true;
		TestTrue(TEXT("Waiting for remote retry: retry"), F.Select(EStreamType::Video, Seg) == IAdaptiveStreamSelector::ESegmentAction::Retry);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRLiveLateSegments, "Media.Electra.Contract.ABRLive.LateSegmentsDelayRefreshAndGiveUp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRLiveLateSegments::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FABRLiveFixture F(ERuleKind::Live);
	TSharedPtrTS<FABRLiveTestSegment> Seg = FABRLiveFixture::Failed(2000000, 0);
	Seg->Stats.AvailibilityDelay = 0.2;
	FTimeValue Delay;
	TestTrue(TEXT("Segment not yet available: retry"), F.Select(EStreamType::Video, Seg, &Delay) == IAdaptiveStreamSelector::ESegmentAction::Retry);
	TestTrue(TEXT("Retry after 150 ms"), FMath::IsNearlyEqual(Delay.GetAsSeconds(), 0.15, 0.0001));
	TestEqual(TEXT("Fetch delay of the period is increased"), F.Period->NumFetchDelayIncreases, 1);
	TestEqual(TEXT("No playlist refresh yet"), F.Info.NumPlaylistRefreshes, 0);
	Seg->Stats.RetryNumber = 4;
	F.Select(EStreamType::Video, Seg);
	Seg->Stats.RetryNumber = 5;
	F.Select(EStreamType::Video, Seg);
	TestEqual(TEXT("Playlist refresh once after more than three late retries"), F.Info.NumPlaylistRefreshes, 1);
	Seg->Stats.RetryNumber = 10;
	TestTrue(TEXT("Tenth late retry fails"), F.Select(EStreamType::Video, Seg) == IAdaptiveStreamSelector::ESegmentAction::Fail);
	TestEqual(TEXT("No clock sync without low latency"), F.Info.NumClockSyncs, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRLiveBandwidth, "Media.Electra.Contract.ABRLive.DownloadsDriveBandwidthAndUpswitch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRLiveBandwidth::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FABRLiveFixture F(ERuleKind::Live);
	F.Select();
	TestEqual(TEXT("Starts on the lowest quality"), F.Period->SelectedQuality, 0);
	// 1 MB in 1 s after 0.1 s latency is 8.9 Mbps, clamped to twice the top bitrate.
	F.Rule->ReportDownloadEnd(FABRLiveFixture::Stats(1000000, 1000000, 1.1, 0.1));
	TestEqual(TEXT("Bandwidth clamped to 8 Mbps"), F.Rule->GetLastBandwidth(), (int64)8000000);
	TestTrue(TEXT("Latency is tracked"), FMath::IsNearlyEqual(F.Rule->GetAverageLatency(), 0.1, 1e-6));
	Metrics::FSegmentDownloadStats Skipped = FABRLiveFixture::Stats(1000000, 1000, 1.1, 0.1);
	Skipped.bWasSkipped = true;
	F.Rule->ReportDownloadEnd(Skipped);
	Metrics::FSegmentDownloadStats Falloff = Skipped;
	Falloff.bWasSkipped = false;
	Falloff.bWasFalloffSegment = true;
	F.Rule->ReportDownloadEnd(Falloff);
	TestEqual(TEXT("Skipped and fall-off segments do not count"), F.Rule->GetLastBandwidth(), (int64)8000000);
	F.Select();
	TestTrue(FString::Printf(TEXT("Plenty of bandwidth moves up (got %d)"), F.Period->SelectedQuality), F.Period->SelectedQuality > 0);

	// A cached response cannot be measured; the averages move toward the next quality instead.
	FABRLiveFixture G(ERuleKind::Live);
	G.Select();
	Metrics::FSegmentDownloadStats Cached = FABRLiveFixture::Stats(1000000, 500000, 0.01, 0.0);
	Cached.bIsCachedResponse = true;
	G.Rule->ReportDownloadEnd(Cached);
	TestEqual(TEXT("Cached: 20% current plus 80% next bitrate"), G.Rule->GetLastBandwidth(), (int64)1800000);

	// Rebuffering: the next choice must not stay on or above the quality that rebuffered.
	FABRLiveFixture H(ERuleKind::Live);
	H.Rule->SetBandwidth(5000000);
	H.Select();
	const int32 Before = H.Period->SelectedQuality;
	H.Rule->ReportBufferingStart(Metrics::EBufferingReason::Rebuffering);
	H.Rule->ReportDownloadEnd(FABRLiveFixture::Stats(2000000, 500000, 1.1, 0.1));
	H.Rule->ReportBufferingEnd(Metrics::EBufferingReason::Rebuffering);
	H.Select();
	TestTrue(FString::Printf(TEXT("After rebuffering the quality drops (%d -> %d)"), Before, H.Period->SelectedQuality), H.Period->SelectedQuality < Before);
	TestTrue(TEXT("Live DASH rebuffer on the live edge goes to live"), H.Rule->GetRebufferAction().Action == IAdaptiveStreamSelector::FRebufferAction::EAction::GoToLive);
	H.Info.bPlayOnLiveEdge = false;
	TestTrue(TEXT("Live DASH rebuffer behind the edge restarts"), H.Rule->GetRebufferAction().Action == IAdaptiveStreamSelector::FRebufferAction::EAction::Restart);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRVoDPlusBufferSimulation, "Media.Electra.Contract.ABRVoDPlus.BufferSimulationPicksFeasibleQuality",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRVoDPlusBufferSimulation::RunTest(const FString& Parameters)
{
	using namespace Electra;
	struct FCase { int64 Hint; double Buffer; int32 Expected; double ExpectedDelay; };
	const FCase Cases[] =
	{
		{ 5000000, 25.0, 2, 0.0 },	// full buffer: the top stream is feasible even if slightly slower than real time
		{ 5000000, 2.0, 1, 0.0 },	// low buffer: only a stream that grows the buffer is feasible
		{ 0, 10.0, 0, 6.0 },		// no bandwidth known: lowest stream, wait until 4 s remain
		{ 0, 3.0, 0, 0.0 },			// lowest stream with little buffer: load now
	};
	for (const FCase& Case : Cases)
	{
		FABRLiveFixture F(ERuleKind::VoDPlus);
		F.Info.VideoBufferSeconds = Case.Buffer;
		F.Rule->SetBandwidth(Case.Hint);
		FTimeValue Delay;
		TestTrue(TEXT("Fetch next"), F.Select(EStreamType::Video, nullptr, &Delay) == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
		TestEqual(FString::Printf(TEXT("Hint %lld, buffer %.1f s: quality"), (long long)Case.Hint, Case.Buffer), F.Period->SelectedQuality, Case.Expected);
		const double GotDelay = Delay.IsValid() ? Delay.GetAsSeconds() : 0.0;
		TestTrue(FString::Printf(TEXT("Hint %lld, buffer %.1f s: delay %.3f"), (long long)Case.Hint, Case.Buffer, GotDelay), FMath::IsNearlyEqual(GotDelay, Case.ExpectedDelay, 0.001));
	}
	{
		// A forced bandwidth caps the quality until enough is buffered, regardless of the buffer simulation.
		FABRLiveFixture F(ERuleKind::VoDPlus);
		F.Info.VideoBufferSeconds = 25.0;
		F.Rule->SetForcedNextBandwidth(2500000, 5.0);
		F.Select();
		TestEqual(TEXT("Forced 2.5 Mbps: 2 Mbps stream"), F.Period->SelectedQuality, 1);
	}
	{
		// Audio next to video takes the best audio. Audio only uses the simulation.
		FABRLiveFixture F(ERuleKind::VoDPlus);
		F.Select(EStreamType::Audio);
		TestEqual(TEXT("Audio next to video: best audio"), F.Period->SelectedQuality, 1);
		FABRLiveFixture A(ERuleKind::VoDPlus, false);
		A.Info.VideoBufferSeconds = 0.0;
		A.Rule->SetBandwidth(1000000);
		A.Select(EStreamType::Audio);
		TestEqual(TEXT("Audio only with plenty of bandwidth: best audio"), A.Period->SelectedQuality, 1);
		FTimeValue Delay;
		TestTrue(TEXT("Empty list fails"), F.Rule->PerformSelection(TArray<TSharedPtrTS<FABRStreamInformation>>(), EStreamType::Video, Delay, F.Period, nullptr, FTimeValue(5000.0)) == IAdaptiveStreamSelector::ESegmentAction::Fail);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRVoDPlusBandwidth, "Media.Electra.Contract.ABRVoDPlus.DownloadsUpdateBandwidthHistory",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRVoDPlusBandwidth::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FABRLiveFixture F(ERuleKind::VoDPlus);
	F.Select();
	// 500 kB in 1 s after 0.1 s latency is 4 Mbps.
	F.Rule->ReportDownloadEnd(FABRLiveFixture::Stats(1000000, 500000, 1.1, 0.1));
	TestEqual(TEXT("4 Mbps measured"), F.Rule->GetLastBandwidth(), (int64)4000000);
	// No time after the first byte: the rule assumes 0.1 s, then clamps to max(2 x top bitrate, 20 Mbps).
	F.Rule->ReportDownloadEnd(FABRLiveFixture::Stats(1000000, 5000000, 0.2, 0.2));
	TestEqual(TEXT("Clamped to 20 Mbps"), F.Rule->GetLastBandwidth(), (int64)20000000);
	Metrics::FSegmentDownloadStats Skipped = FABRLiveFixture::Stats(1000000, 1000, 1.0, 0.1);
	Skipped.bWasSkipped = true;
	F.Rule->ReportDownloadEnd(Skipped);
	Metrics::FSegmentDownloadStats Init = FABRLiveFixture::Stats(1000000, 1000, 1.0, 0.1);
	Init.SegmentType = Metrics::ESegmentType::Init;
	F.Rule->ReportDownloadEnd(Init);
	TestEqual(TEXT("Skipped and init segments do not count"), F.Rule->GetLastBandwidth(), (int64)20000000);
	TestTrue(TEXT("Average of the history lies between the samples"), F.Rule->GetAverageBandwidth() > 4000000 && F.Rule->GetAverageBandwidth() < 20000000);
	TestTrue(TEXT("Latency tracked"), F.Rule->GetAverageLatency() > 0.0);
	F.Info.VideoBufferSeconds = 25.0;
	F.Select();
	TestEqual(TEXT("Measured history allows the top stream"), F.Period->SelectedQuality, 2);
	TestTrue(TEXT("On-demand rebuffer restarts"), F.Rule->GetRebufferAction().Action == IAdaptiveStreamSelector::FRebufferAction::EAction::Restart);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRVoDPlusHugeHint, "Media.Electra.Contract.ABRVoDPlus.BandwidthHintAbove2GbpsIsKept",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRVoDPlusHugeHint::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// The hint is an int64 in bits per second. Like the other rules, negative values mean no hint and large values are kept.
	{
		FABRLiveFixture F(ERuleKind::VoDPlus);
		F.Info.VideoBufferSeconds = 25.0;
		F.Rule->SetBandwidth(3000000000LL);
		TestEqual(TEXT("3 Gbps hint is reported as average bandwidth"), F.Rule->GetAverageBandwidth(), (int64)3000000000LL);
		F.Select();
		TestEqual(TEXT("3 Gbps hint: top stream"), F.Period->SelectedQuality, 2);
	}
	{
		FABRLiveFixture F(ERuleKind::VoDPlus);
		F.Rule->SetBandwidth(-5);
		TestEqual(TEXT("Negative hint is treated as no hint"), F.Rule->GetAverageBandwidth(), (int64)0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRVoDPathsErrors, "Media.Electra.Contract.ABRVoDPaths.SegmentFailuresOnDemand",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRVoDPathsErrors::RunTest(const FString& Parameters)
{
	using namespace Electra;
	const ERuleKind Kinds[] = { ERuleKind::VoD, ERuleKind::VoDPlus };
	for (ERuleKind Kind : Kinds)
	{
		const int32 K = (int32)Kind;
		{
			FABRLiveFixture F(Kind);
			F.Rule->SetBandwidth(20000000);
			F.Info.VideoBufferSeconds = 25.0;
			TSharedPtrTS<FABRLiveTestSegment> Seg = FABRLiveFixture::Failed(4000000, 0);
			const IAdaptiveStreamSelector::ESegmentAction Action = F.Select(EStreamType::Video, Seg);
			TestTrue(FString::Printf(TEXT("Rule %d: upper quality failure is retried"), K), Action == IAdaptiveStreamSelector::ESegmentAction::Retry);
			TestTrue(FString::Printf(TEXT("Rule %d: failed stream is not available right now"), K), F.Info.Video[2]->Health.BecomesAvailableAgainAtUTC != FTimeValue::GetZero());
		}
		{
			FABRLiveFixture F(Kind);
			TSharedPtrTS<FABRLiveTestSegment> Seg = FABRLiveFixture::Failed(2000000, 3);
			TestTrue(FString::Printf(TEXT("Rule %d: too many retries fail"), K), F.Select(EStreamType::Video, Seg) == IAdaptiveStreamSelector::ESegmentAction::Fail);
		}
		{
			FABRLiveFixture F(Kind);
			TSharedPtrTS<FABRLiveTestSegment> Ok = MakeSharedTS<FABRLiveTestSegment>();
			Ok->Stats = FABRLiveFixture::Stats(1000000, 500000, 1.0, 0.1);
			TestTrue(FString::Printf(TEXT("Rule %d: a good segment continues"), K), F.Select(EStreamType::Video, Ok) == IAdaptiveStreamSelector::ESegmentAction::FetchNext);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRVoDPathsBuffering, "Media.Electra.Contract.ABRVoDPaths.BufferingAndPlaybackReports",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRVoDPathsBuffering::RunTest(const FString& Parameters)
{
	using namespace Electra;
	const ERuleKind Kinds[] = { ERuleKind::VoD, ERuleKind::VoDPlus, ERuleKind::Live };
	for (ERuleKind Kind : Kinds)
	{
		const int32 K = (int32)Kind;
		FABRLiveFixture F(Kind);
		F.Rule->SetBandwidth(5000000);
		F.Info.VideoBufferSeconds = 25.0;
		F.Select();
		const int32 Start = F.Period->SelectedQuality;
		F.Rule->ReportBufferingStart(Metrics::EBufferingReason::Initial);
		F.Rule->ReportBufferingEnd(Metrics::EBufferingReason::Initial);
		F.Rule->ReportPlaybackPaused();
		F.Rule->ReportPlaybackResumed();
		F.Rule->ReportBufferingStart(Metrics::EBufferingReason::Seeking);
		F.Rule->ReportBufferingEnd(Metrics::EBufferingReason::Seeking);
		F.Rule->PeriodicHandle();
		const FTimeValue MBT = F.Rule->GetMinBufferTimeForPlayback(IAdaptiveStreamSelector::EMinBufferType::Initial, FTimeValue(2.0));
		TestTrue(FString::Printf(TEXT("Rule %d: min buffer time is invalid (use default) or not negative"), K), !MBT.IsValid() || MBT.GetAsSeconds() >= 0.0);
		IABRRule::FABRSwitchParams SwitchParams;
		F.Rule->GetSwitchParams(SwitchParams);
		TestTrue(FString::Printf(TEXT("Rule %d: usable bandwidth scale is in (0, 1]"), K), SwitchParams.UsableBandwidthScaleFactor > 0.0 && SwitchParams.UsableBandwidthScaleFactor <= 1.0);
		F.Rule->ReportDownloadEnd(FABRLiveFixture::Stats(F.Info.Video[Start]->Bitrate, 1500000, 1.1, 0.1));
		F.Select();
		TestTrue(FString::Printf(TEXT("Rule %d: no drop without rebuffering (%d -> %d)"), K, Start, F.Period->SelectedQuality), F.Period->SelectedQuality >= Start);
		F.Rule->ReportPlaybackEnded();
		F.Info.Options.Add(OptionThrowErrorWhenRebuffering, FVariantValue(true));
		if (Kind != ERuleKind::Live)
		{
			// The on-demand rules always restart; only the fixed-stream rule reads the error option.
			TestTrue(FString::Printf(TEXT("Rule %d: on-demand rebuffering restarts"), K), F.Rule->GetRebufferAction().Action == IAdaptiveStreamSelector::FRebufferAction::EAction::Restart);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraStreamTypesCodecPriorities, "Media.Electra.Contract.StreamTypes.CodecPrioritiesParseAndMatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraStreamTypesCodecPriorities::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FCodecSelectionPriorities P;
	TestTrue(TEXT("Empty configuration is valid"), P.Initialize(FString()));
	TestEqual(TEXT("No priorities: every codec has priority 0"), P.GetClassPriority(TEXT("avc1.640028")), 0);
	TestEqual(TEXT("No priorities: no stream priority"), P.GetStreamPriority(TEXT("avc1.640028")), -1);

	TestTrue(TEXT("Class and stream priorities parse"), P.Initialize(TEXT(" hvc=10, avc=5{avc1.64=3,avc1.4d=2}, mp4a{mp4a.40.2=7, mp4a.40.5=1}")));
	TestEqual(TEXT("hvc class"), P.GetClassPriority(TEXT("hvc1.1.6.L93")), 10);
	TestEqual(TEXT("Class match ignores case"), P.GetClassPriority(TEXT("AVC1.640028")), 5);
	TestEqual(TEXT("Unlisted class is -1"), P.GetClassPriority(TEXT("vp09.00.10.08")), -1);
	TestEqual(TEXT("avc High stream"), P.GetStreamPriority(TEXT("avc1.640028")), 3);
	TestEqual(TEXT("avc Main stream"), P.GetStreamPriority(TEXT("avc1.4d401f")), 2);
	TestEqual(TEXT("avc Baseline has no stream priority"), P.GetStreamPriority(TEXT("avc1.42e01e")), -1);
	TestEqual(TEXT("AAC LC stream with whitespace"), P.GetStreamPriority(TEXT("mp4a.40.2")), 7);
	TestEqual(TEXT("Class listed only for its streams has no class priority (-1)"), P.GetClassPriority(TEXT("mp4a.40.5")), -1);
	TestEqual(TEXT("Class without streams has no stream priority"), P.GetStreamPriority(TEXT("hvc1.1.6.L93")), -1);

	const TCHAR* const Bad[] =
	{
		TEXT("avc"),			// neither priority nor group
		TEXT("=5"),				// no prefix
		TEXT("avc=x"),			// not a number
		TEXT("avc="),			// empty number
		TEXT("avc=5 6"),		// garbage after the number
		TEXT("avc{}"),			// empty group
		TEXT("avc{avc1}"),		// stream without priority
		TEXT("avc{avc1=2"),		// unterminated group
		TEXT("avc{=2}"),		// stream without prefix
		TEXT("avc=5{avc1=2} x"),// garbage after the group
	};
	for (const TCHAR* B : Bad)
	{
		FCodecSelectionPriorities Q;
		Q.Initialize(TEXT("hvc=1"));
		TestFalse(FString::Printf(TEXT("'%s' is rejected"), B), Q.Initialize(B));
		TestEqual(FString::Printf(TEXT("'%s': priorities are cleared"), B), Q.GetClassPriority(TEXT("hvc1")), 0);
	}

	FCodecSelectionPriorities A, B2;
	A.Initialize(TEXT("hvc=1"));
	B2.Initialize(TEXT("avc=2"));
	A.Append(B2);
	TestEqual(TEXT("Append keeps the first list"), A.GetClassPriority(TEXT("hvc1")), 1);
	TestEqual(TEXT("Append adds the second list"), A.GetClassPriority(TEXT("avc1")), 2);
	TestEqual(TEXT("Stream type names"), FString(GetStreamTypeName(EStreamType::Video)) + GetStreamTypeName(EStreamType::Audio) + GetStreamTypeName(EStreamType::Subtitle), FString(TEXT("VideoAudioSubtitle")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
