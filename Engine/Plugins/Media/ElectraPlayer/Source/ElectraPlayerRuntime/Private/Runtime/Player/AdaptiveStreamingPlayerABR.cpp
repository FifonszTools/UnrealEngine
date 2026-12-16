// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Player/AdaptiveStreamingPlayerABR.h"

#include "Player/Manifest.h"
#include "Player/PlaybackTimeline.h"
#include "Player/AdaptivePlayerOptionKeynames.h"
#include "Player/ABRRules/ABRInternal.h"
#include "Player/ABRRules/ABRVoDPlus.h"
#include "Player/ABRRules/ABRVoD.h"
#include "Player/ABRRules/ABRLiveStream.h"
#include "Player/ABRRules/ABRFixedStream.h"
#include "Player/CMCDHandler.h"

#include "StreamAccessUnitBuffer.h"
#include "Utilities/Utilities.h"
#include "Utilities/URLParser.h"

#include "ElectraPlayerMisc.h"
#include <atomic>

#ifndef ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR
#define ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR 0
#endif
#if ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR
#include "DownlinkBandwidthAllocatorSubsystem.h"
#include "DownlinkBandwidthAllocatorInterface.h"
#include "HTTP/HTTPManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"
#endif

// --------------------------------------------------------------------------------------------------------------------
#include "HAL/IConsoleManager.h"
static TAutoConsoleVariable<bool> CVarElectraABRVODMethod(
	TEXT("Electra.ABR.VoD.bUseOldMethod"),
	false,
	TEXT("true to use old VoD ABR, false (default) to use new one."),
	ECVF_Default);


#if ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR
// This cvar is intended to be changed during startup only, not during playback.
static TAutoConsoleVariable<bool> CVarElectraABREnableBA(
	TEXT("Electra.ABR.bEnableBA"),
	false,
	TEXT("true to enable bandwidth allocator, false to ignore it."),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarElectraABRIgnoreBA(
	TEXT("Electra.ABR.bIgnoreBA"),
	true,
	TEXT("true to ignore bandwidth allocator allotment, false to apply it."),
	ECVF_Default);
#endif
// --------------------------------------------------------------------------------------------------------------------


namespace Electra
{

	class FAdaptiveStreamSelector : public IAdaptiveStreamSelector, public IABRInfoInterface
	{
	public:
		FAdaptiveStreamSelector(IPlayerSessionServices* PlayerSessionServices, IPlayerABRLiveControl* InPlayerLiveControl);
		virtual ~FAdaptiveStreamSelector();
		void SetFormatType(EMediaFormatType FormatType) override;
		void ReselectABRMethod() override;
		void SetMaxVideoResolution(int32 MaxWidth, int32 MaxHeight) override;
		void SetCurrentPlaybackPeriod(EStreamType InStreamType, TSharedPtrTS<IManifest::IPlayPeriod> InCurrentPlayPeriod) override;
		void SetBandwidth(int64 bitsPerSecond) override;
		void SetForcedNextBandwidth(int64 bitsPerSecond, double minBufferTimeBeforePlayback) override;
		FTimeValue GetMinBufferTimeForPlayback(EMinBufferType InBufferingType, FTimeValue InDefaultMBT) override;
		FRebufferAction GetRebufferAction() override;
		EHandlingAction PeriodicHandle() override;
		void MarkStreamAsUnavailable(const FDenylistedStream& DenylistedStream) override;
		void MarkStreamAsAvailable(const FDenylistedStream& NoLongerDenylistedStream) override;
		void PathwayChanged(const FString& InNewPathway) override;
		int64 GetLastBandwidth() override;
		int64 GetAverageBandwidth() override;
		int64 GetAverageThroughput() override;
		double GetAverageLatency() override;

		void DebugPrint(void* pThat, void (*pPrintFN)(void* pThat, const char *pFmt, ...)) override;

		ESegmentAction SelectSuitableStreams(FTimeValue& OutDelay, TSharedPtrTS<const IStreamSegment> CurrentSegment) override;

		FABRDownloadProgressDecision ReportDownloadProgress(const Metrics::FSegmentDownloadStats& SegmentDownloadStats) override;
		void ReportDownloadEnd(const Metrics::FSegmentDownloadStats& SegmentDownloadStats) override;
		void ReportBufferingStart(Metrics::EBufferingReason BufferingReason) override;
		void ReportBufferingEnd(Metrics::EBufferingReason BufferingReason) override;
		void ReportOpenSource(const FString& URL) override {}
		void ReportReceivedMainPlaylist(const FString& EffectiveURL) override {}
		void ReportReceivedPlaylists() override {}
		void ReportTracksChanged() override {}
		void ReportPlaylistDownload(const Metrics::FPlaylistDownloadStats& PlaylistDownloadStats) override {}
		void ReportBandwidth(int64 EffectiveBps, int64 ThroughputBps, double LatencyInSeconds) override {}
		void ReportBufferUtilization(const Metrics::FBufferStats& BufferStats) override {}
		void ReportSegmentDownload(const Metrics::FSegmentDownloadStats& SegmentDownloadStats) override {}
		void ReportLicenseKey(const Metrics::FLicenseKeyStats& LicenseKeyStats) override {}
		void ReportDataAvailabilityChange(const Metrics::FDataAvailabilityChange& DataAvailability) override {}
		void ReportVideoQualityChange(int32 NewBitrate, int32 PreviousBitrate, bool bIsDrasticDownswitch) override {}
		void ReportAudioQualityChange(int32 NewBitrate, int32 PreviousBitrate, bool bIsDrasticDownswitch) override {}
		void ReportDecodingFormatChange(const FCodecTypeFormat& NewDecodingFormat) override {}
		void ReportPrerollStart() override {}
		void ReportPrerollEnd() override {}
		void ReportPlaybackStart() override {}
		void ReportPlaybackPaused() override;
		void ReportPlaybackResumed() override;
		void ReportPlaybackEnded() override;
		void ReportJumpInPlayPosition(const FTimeValue& ToNewTime, const FTimeValue& FromTime, Metrics::ETimeJumpReason TimejumpReason) override
		{ bBAPlaybackEnded = false; }
		void ReportPlaybackStopped() override {}
		void ReportSeekCompleted() override
		{ bBAPlaybackEnded = false; }
		void ReportMediaMetadataChanged(TSharedPtrTS<FMetadataParser> Metadata) override {}
		void ReportError(const FString& ErrorReason) override {}
		void ReportLogMessage(IInfoLog::ELevel InLogLevel, const FString& LogMessage, int64 PlayerWallclockMilliseconds) override {}
		void ReportVideoFrameStats(const Metrics::FFrameStats& InFrameStats) override {}
		void ReportAudioFrameStats(const Metrics::FFrameStats& InFrameStats) override {}

	private:
		bool HaveOptionValue(const FName& InOption) override
		{ return PlayerSessionServices->HaveOptionValue(InOption); }
		const FVariantValue GetOptionValue(const FName& InOption) override
		{ return PlayerSessionServices->GetOptionValue(InOption); }
		void LogMessage(IInfoLog::ELevel Level, const FString& Message) override
		{ PlayerSessionServices->PostLog(Facility::EFacility::ABR, Level, Message); }
		TSharedPtrTS<FABRStreamInformation> GetStreamInformation(const Metrics::FSegmentDownloadStats& FromDownloadStats) override;
		const TArray<TSharedPtrTS<FABRStreamInformation>>& GetStreamInformations(EStreamType InForStreamType) override;
		FIntPoint GetMaxStreamResolution() override
		{ return MaxStreamResolution; }
		int32 GetBandwidthCeiling() override
		{
			int32 ba = AllotedBABandwidth;
			return Utils::Min(BandwidthCeiling, ba);
		}
		void SetBAAllotment(int32 InAllotment)
		{
			// A negative value indicates that there is no restriction, so set a large value.
			UpdatedAllotedBABandwidth = InAllotment >= 0 ? InAllotment : 0x7fffffff;
		}

		void UpdateCurrentPlaybackPeriods();
		void UpdateCMCDLimits();
		void UpdateBA();
		ESegmentAction SelectSuitableStreamByType(FTimeValue& OutDelay, TSharedPtrTS<const IStreamSegment> CurrentSegment, TSharedPtrTS<IManifest::IPlayPeriod> CurrentPlayPeriod, EStreamType StreamType);

		FTimeValue ABRGetPlayPosition() const override
		{ return PlayerLiveControl->ABRGetPlayPosition(); }
		FTimeRange ABRGetTimeline() const override
		{ return PlayerLiveControl->ABRGetTimeline(); }
		FTimeValue ABRGetWallclockTime() const override
		{ return PlayerLiveControl->ABRGetWallclockTime(); }
		bool ABRIsLive() const override
		{ return PlayerLiveControl->ABRIsLive(); }
		bool ABRShouldPlayOnLiveEdge() const override
		{ return PlayerLiveControl->ABRShouldPlayOnLiveEdge(); }
		TSharedPtrTS<const FLowLatencyDescriptor> ABRGetLowLatencyDescriptor() const override
		{ return PlayerLiveControl->ABRGetLowLatencyDescriptor(); }
		FTimeValue ABRGetDesiredLiveEdgeLatency() const override
		{ return PlayerLiveControl->ABRGetDesiredLiveEdgeLatency(); }
		FTimeValue ABRGetLatency() const override
		{ return PlayerLiveControl->ABRGetLatency(); }
		FTimeValue ABRGetPlaySpeed() const override
		{ return PlayerLiveControl->ABRGetPlaySpeed(); }
		void ABRGetStreamBufferStats(IPlayerABRLiveControl::FABRBufferStats& OutBufferStats, EStreamType ForStream) override
		{ PlayerLiveControl->ABRGetStreamBufferStats(OutBufferStats, ForStream); }
		FTimeRange ABRGetSupportedRenderRateScale() override
		{ return PlayerLiveControl->ABRGetSupportedRenderRateScale(); }
		void ABRSetRenderRateScale(double InRenderRateScale) override
		{ PlayerLiveControl->ABRSetRenderRateScale(InRenderRateScale); }
		double ABRGetRenderRateScale() const override
		{ return PlayerLiveControl->ABRGetRenderRateScale(); }
		void ABRTriggerClockSync(IPlayerABRLiveControl::EClockSyncType InClockSyncType) override
		{ PlayerLiveControl->ABRTriggerClockSync(InClockSyncType); }
		void ABRTriggerPlaylistRefresh() override
		{ PlayerLiveControl->ABRTriggerPlaylistRefresh(); }


		IPlayerSessionServices* PlayerSessionServices;
		IPlayerABRLiveControl* PlayerLiveControl;
		TOptional<EMediaFormatType> FormatType;

		FCriticalSection AccessMutex;
		TSharedPtrTS<IManifest::IPlayPeriod> CurrentPlayPeriodVideo;
		TSharedPtrTS<IManifest::IPlayPeriod> CurrentPlayPeriodAudio;

		TArray<TSharedPtrTS<FABRStreamInformation>> StreamInformationVideo;
		TArray<TSharedPtrTS<FABRStreamInformation>> StreamInformationAudio;
		FString CurrentVideoAdaptationSetID;
		FString CurrentAudioAdaptationSetID;

		TArray<FDenylistedStream> DenylistedExternally;

		FIntPoint MaxStreamResolution;
		// Currently a const until we allow it to be set externally.
		const int32 BandwidthCeiling = 0x7fffffff;
		std::atomic<int32> AllotedBABandwidth { 0x7fffffff };
		std::atomic<int32> UpdatedAllotedBABandwidth { 0x7fffffff };

		TUniquePtr<IABRRule> ABRMethod;

		struct FBAInstanceConfig : public IABRRule::FABRSwitchParams
		{
			// Top usable video bitrate scaled up by the ABR switching factors, or the top audio bitrate when audio only.
			int64 MaxStreamBandwidth = 0;
			// Top audio bitrate that plays alongside the video.
			int64 AdditionalStreamBandwidth = 0;
			// Lowest video bitrate plus lowest audio bitrate, which is the least this instance needs to play.
			int64 FloorBandwidth = 0;
			// Part of the service allotment that this instance's streams should fit under, in bits per second, or -1 for no limit.
			int64 AllocatedBandwidth = -1;
		};
		FBAInstanceConfig BAInstanceConfig;
		std::atomic<bool> bBAPlaybackEnded { false };

#if ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR
		static FCriticalSection BALock;
		static TMap<FAdaptiveStreamSelector*, FBAInstanceConfig*> BAInstanceConfigs;
		static FString BAServiceName;
		// Latest enforced allotment in bits per second, or -1 when there is no allotment to apply.
		static std::atomic<int64> BAUpdatedAllocatedBW;
		static std::atomic<int64> BAPreviousAllocatedBW;
		// Last floor and peak sent to the allocator, guarded by BALock. A peak of 0 means the service is inactive.
		static int64 BARequestedBW;
		static inline int64 BARequestedFloorBW = 0;
		// Held by the one player thread that syncs the service. Guards the sync time and the usage baseline.
		static inline FCriticalSection BASyncLock;
		static inline double BANextServiceSyncTime = 0.0;
		static inline int64 BAUsageLastBytes = 0;
		static inline double BAUsageLastTime = 0.0;

		// Rounds up, so that an allotment equal to the request covers the full bits per second value.
		static int32 BitsPerSecondToKbpsRoundedUp(int64 InBitsPerSecond)
		{
			return static_cast<int32>(FMath::Min<int64>(FMath::DivideAndRoundUp<int64>(InBitsPerSecond, 1000), MAX_int32));
		}

		static void AddBAInstance(FAdaptiveStreamSelector* InThis)
		{
			FScopeLock lock(&BALock);
			BAInstanceConfigs.Add(InThis, &InThis->BAInstanceConfig);
			// Number of instances has changed, so we invalidate the previous distributions to force a recalculation.
			BAPreviousAllocatedBW = -1;
		}
		static void RemoveBAInstance(FAdaptiveStreamSelector* InThis)
		{
			// BASyncLock is taken first, so that a sync on another player thread cannot sign the service up again after the unregister.
			FScopeLock SyncLock(&BASyncLock);
			FScopeLock lock(&BALock);
			BAInstanceConfigs.Remove(InThis);
			// Number of instances has changed, so we invalidate the previous distributions to force a recalculation.
			BAPreviousAllocatedBW = -1;

			if (!BAInstanceConfigs.IsEmpty())
			{
				return;
			}

			BARequestedBW = 0;
			BARequestedFloorBW = 0;
			BAUpdatedAllocatedBW = -1;

			// This also drops a signup that is still queued while the allocator is inactive.
			if (IDownlinkBandwidthAllocatorInterface* BAInterface = IDownlinkBandwidthAllocatorInterface::GetInterface())
			{
				BAInterface->UnregisterFromBandwidthAllocator(BAServiceName);
			}
		}

		/**
		 * Runs at most once per second across all players, which is how often the allocator redistributes.
		 * Reports network usage, signs the service up when the allocator does not know it (late readiness, PIE restarts), and sends request changes.
		 */
		static void UpdateBAInstances()
		{
			if (!CVarElectraABREnableBA.GetValueOnAnyThread() || !BASyncLock.TryLock())
			{
				return;
			}
			ON_SCOPE_EXIT { BASyncLock.Unlock(); };

			const double Now = FPlatformTime::Seconds();
			if (Now < BANextServiceSyncTime)
			{
				return;
			}
			BANextServiceSyncTime = Now + 1.0;

			IDownlinkBandwidthAllocatorInterface* BAInterface = IDownlinkBandwidthAllocatorInterface::GetInterface();
			if (!BAInterface)
			{
				BAUpdatedAllocatedBW = -1;
				BAUsageLastTime = 0.0;
				return;
			}

			const bool bRegistered = BAInterface->IsServiceCurrentlyRegistered(BAServiceName);
			const int64 Bytes = IElectraHttpManager::GetTotalNetworkBytesReceived();
			if (bRegistered && BAUsageLastTime > 0.0 && Now > BAUsageLastTime)
			{
				const int32 UsedKbps = FMath::RoundToInt32(static_cast<double>(Bytes - BAUsageLastBytes) * 8.0 / 1000.0 / (Now - BAUsageLastTime));
				BAInterface->ReportBandwidthUtilizationKbps(BAServiceName, UsedKbps);
			}
			// The baseline restarts after every gap in registration, so the first report after one is not inflated.
			BAUsageLastBytes = Bytes;
			BAUsageLastTime = bRegistered ? Now : 0.0;

			BALock.Lock();
			int64 BandwidthSum = 0;
			int64 FloorSum = 0;
			for(auto &It : BAInstanceConfigs)
			{
				if (!It.Key->bBAPlaybackEnded)
				{
					BandwidthSum += It.Value->MaxStreamBandwidth + It.Value->AdditionalStreamBandwidth;
					FloorSum += It.Value->FloorBandwidth;
				}
			}
			bool bActiveInstances = BandwidthSum > 0;
			// A cumulated bandwidth sum can be zero only when an external limit (ie resolution limit)
			// is applied before the player has loaded the playlist, or when all players have ended. We do not sign up until a player is ready to go.
			if (BandwidthSum <= 0 && !bRegistered)
			{
				BALock.Unlock();
				return;
			}
			const int32 GuaranteedKbps = BitsPerSecondToKbpsRoundedUp(FloorSum);
			// A throttle limit of 0 means unlimited to the allocator.
			const int32 ThrottleLimitKbps = FMath::Max(BitsPerSecondToKbpsRoundedUp(BandwidthSum), 1);
			bool bChanged = false;
			if (!bRegistered)
			{
				BAPreviousAllocatedBW = -1;
				BAUpdatedAllocatedBW = -1;
				BARequestedBW = BandwidthSum;
				BARequestedFloorBW = FloorSum;

				UE_LOGF(LogElectraPlayer, Log, "FAdaptiveStreamSelector: Signing up with the bandwidth allocator, floor %d Kbps, peak %d Kbps", GuaranteedKbps, ThrottleLimitKbps);
				UE::BandwidthAllocatorInterface::FBandwidthServiceInitialData TestConfig;
				TestConfig.ServiceName = BAServiceName;
				TestConfig.bActiveConnection = bActiveInstances;
				TestConfig.Config.GuaranteedBandwidthInKbps = GuaranteedKbps;
				TestConfig.Config.BandwidthThrottleLimitInKbps = ThrottleLimitKbps;
				TestConfig.Config.InGameplayPriority = UE::BandwidthAllocatorInterface::EBandwidthPriority::HighPriority;
				TestConfig.Config.IdleGameplayPriority = UE::BandwidthAllocatorInterface::EBandwidthPriority::HighPriority;

				BAInterface->InitiateAllocatorSignup(MoveTemp(TestConfig));

				BAInterface->SetServiceCallback(BAServiceName,
					[](int32 AllottedBandwidthKbps, bool bIsEnforcing)
					{
						UE_LOGF(LogElectraPlayer, Log, "FAdaptiveStreamSelector: Bandwidth allocator assigned %d Kbps (enforcing %d)", AllottedBandwidthKbps, bIsEnforcing ? 1 : 0);
						BAUpdatedAllocatedBW = bIsEnforcing ? static_cast<int64>(AllottedBandwidthKbps) * 1000 : -1;
					});
			}
			bChanged |= BandwidthSum != BARequestedBW || FloorSum != BARequestedFloorBW;
			if (bChanged)
			{
				BARequestedBW = BandwidthSum;
				BARequestedFloorBW = FloorSum;
				BAPreviousAllocatedBW = -1;
			}
			BALock.Unlock();
			if (bChanged)
			{
				UE_LOGF(LogElectraPlayer, Log, "FAdaptiveStreamSelector: Changing bandwidth allocator request to floor %d Kbps, peak %d Kbps (active %d)", GuaranteedKbps, ThrottleLimitKbps, bActiveInstances ? 1 : 0);
				BAInterface->ChangeServiceBandwidthThrottleLimit(BAServiceName, ThrottleLimitKbps);
				BAInterface->ChangeServiceGuaranteedBandwidth(BAServiceName, GuaranteedKbps);
				BAInterface->ChangeServiceActiveState(BAServiceName, bActiveInstances);
			}
		}
		/**
		 * When the service allotment changes, splits it into AllocatedBandwidth for every instance.
		 * Every instance first receives its floor, and the rest is split in proportion to each instance's headroom between its floor and its peak.
		 * Then converts this instance's AllocatedBandwidth into the highest bitrate its ABR may select, by inverting the scaling that UpdateBA applies.
		 */
		void RefreshBAAllotments()
		{
			const bool bIgnoreBA = CVarElectraABRIgnoreBA.GetValueOnAnyThread() || !CVarElectraABREnableBA.GetValueOnAnyThread();
			// AccessMutex guards this instance's switching factors, which GetSwitchParams writes.
			FScopeLock AccessLock(&AccessMutex);
			FScopeLock lock(&BALock);
			const int64 Allotment = BAUpdatedAllocatedBW.load();
			// An inactive service is not limited, so a player that resumes after the end of playback does not start at the lowest bitrate.
			if (bIgnoreBA || Allotment < 0 || BARequestedBW == 0)
			{
				for(auto &It : BAInstanceConfigs)
				{
					It.Value->AllocatedBandwidth = -1;
				}
				BAPreviousAllocatedBW = -1;
			}
			else if (Allotment != BAPreviousAllocatedBW)
			{
				BAPreviousAllocatedBW = Allotment;

				int64 FloorSum = 0;
				int64 PeakSum = 0;
				for(auto &It : BAInstanceConfigs)
				{
					if (!It.Key->bBAPlaybackEnded)
					{
						FloorSum += It.Value->FloorBandwidth;
						PeakSum += It.Value->MaxStreamBandwidth + It.Value->AdditionalStreamBandwidth;
					}
				}
				const int64 HeadroomSum = FMath::Max<int64>(PeakSum - FloorSum, 0);
				const int64 Remainder = FMath::Max<int64>(Allotment - FloorSum, 0);
				for(auto &It : BAInstanceConfigs)
				{
					FBAInstanceConfig& Config = *It.Value;
					if (Config.MaxStreamBandwidth <= 0 || It.Key->bBAPlaybackEnded)
					{
						Config.AllocatedBandwidth = -1;
						continue;
					}
					const int64 Headroom = FMath::Max<int64>(Config.MaxStreamBandwidth + Config.AdditionalStreamBandwidth - Config.FloorBandwidth, 0);
					const int64 RemainderShare = HeadroomSum > 0 ? static_cast<int64>(static_cast<double>(Remainder) * static_cast<double>(Headroom) / static_cast<double>(HeadroomSum)) : 0;
					Config.AllocatedBandwidth = Config.FloorBandwidth + RemainderShare;
				}
			}

			if (BAInstanceConfig.AllocatedBandwidth < 0)
			{
				SetBAAllotment(-1);
				return;
			}
			const double UsableScale = BAInstanceConfig.UsableBandwidthScaleFactor > 0.0 ? BAInstanceConfig.UsableBandwidthScaleFactor : 1.0;
			const double UpswitchScale = BAInstanceConfig.MinimumUpswitchScaleFactor > 0.0 ? BAInstanceConfig.MinimumUpswitchScaleFactor : 1.0;
			const double Ceiling = static_cast<double>(BAInstanceConfig.AllocatedBandwidth - BAInstanceConfig.AdditionalStreamBandwidth - BAInstanceConfig.MinimumUpswitchAddConstBps) / UpswitchScale * UsableScale;
			SetBAAllotment(static_cast<int32>(FMath::Clamp<int64>(FMath::RoundToInt64(Ceiling), 0, MAX_int32)));
		}
#else
		static void AddBAInstance(FAdaptiveStreamSelector* /*InThis*/) {}
		static void RemoveBAInstance(FAdaptiveStreamSelector* /*InThis*/) {}
		static void UpdateBAInstances() {}
		void RefreshBAAllotments() {}
#endif
	};
#if ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR
	FCriticalSection FAdaptiveStreamSelector::BALock;
	TMap<FAdaptiveStreamSelector*, FAdaptiveStreamSelector::FBAInstanceConfig*> FAdaptiveStreamSelector::BAInstanceConfigs;
	FString FAdaptiveStreamSelector::BAServiceName = TEXT("ElectraPlayer");
	std::atomic<int64> FAdaptiveStreamSelector::BAUpdatedAllocatedBW {-1};
	std::atomic<int64> FAdaptiveStreamSelector::BAPreviousAllocatedBW {-1};
	int64 FAdaptiveStreamSelector::BARequestedBW = 0;
#endif




	//-----------------------------------------------------------------------------
	/**
	 * Create an instance of this class
	 *
	 * @param InPlayerSessionServices
	 *
	 * @return
	 */
	TSharedPtrTS<IAdaptiveStreamSelector> IAdaptiveStreamSelector::Create(IPlayerSessionServices* InPlayerSessionServices)
	{
		return TSharedPtrTS<IAdaptiveStreamSelector>(new FAdaptiveStreamSelector(InPlayerSessionServices, InPlayerSessionServices->GetPlayerARBControl()));
	}

	//-----------------------------------------------------------------------------
	/**
	 * CTOR
	 *
	 * @param InPlayerSessionServices
	 * @param InPlayerLiveControl
	 */
	FAdaptiveStreamSelector::FAdaptiveStreamSelector(IPlayerSessionServices* InPlayerSessionServices, IPlayerABRLiveControl* InPlayerLiveControl)
		: PlayerSessionServices(InPlayerSessionServices)
		, PlayerLiveControl(InPlayerLiveControl)
	{
		MaxStreamResolution.X = MaxStreamResolution.Y = 32768;
		AddBAInstance(this);
	}

	//-----------------------------------------------------------------------------
	/**
	 * DTOR
	 */
	FAdaptiveStreamSelector::~FAdaptiveStreamSelector()
	{
		RemoveBAInstance(this);
	}

	//-----------------------------------------------------------------------------
	/**
	 * Sets the presentation format (HLS, DASH, mp4, etc...)
	 *
	 * This must be the first call that will determine the type of ABR algorithm to use.
	 *
	 * @param InFormatType
	 */
	void FAdaptiveStreamSelector::SetFormatType(EMediaFormatType InFormatType)
	{
		FormatType = InFormatType;
		// Multiplexed stream with no bitrate switching alternatives?
		if (InFormatType == EMediaFormatType::ISOBMFF || InFormatType == EMediaFormatType::MKV)
		{
			ABRMethod.Reset(IABRFixedStream::Create(this, InFormatType, EABRPresentationType::OnDemand));
		}
		else
		{
			EABRPresentationType PresentationType;
			// On-demand presentation?
			if (!PlayerLiveControl->ABRIsLive())
			{
				PresentationType = EABRPresentationType::OnDemand;
				if (CVarElectraABRVODMethod.GetValueOnAnyThread())
				{
					ABRMethod.Reset(IABROnDemandPlus::Create(this, InFormatType, PresentationType));
				}
				else
				{
					ABRMethod.Reset(IABROnDemand::Create(this, InFormatType, PresentationType));
				}
			}
			// Live / low-latency Live
			else
			{
				PresentationType = PlayerLiveControl->ABRGetLowLatencyDescriptor().IsValid() ? EABRPresentationType::LowLatency : EABRPresentationType::Live;
				ABRMethod.Reset(IABRLiveStream::Create(this, InFormatType, PresentationType));
			}
		}
		// Get the default switching configuration. This may change during playback.
		if (ABRMethod)
		{
			ABRMethod->GetSwitchParams(BAInstanceConfig);
		}
	}

	//-----------------------------------------------------------------------------
	/**
	 * Selects the ABR algorithm again with the format set by SetFormatType().
	 */
	void FAdaptiveStreamSelector::ReselectABRMethod()
	{
		FScopeLock lock(&AccessMutex);
		if (!FormatType.IsSet())
		{
			return;
		}
		// Carry the bandwidth estimate over to the new algorithm so it does not start from scratch.
		const int64 AverageBandwidth = ABRMethod.IsValid() ? ABRMethod->GetAverageBandwidth() : 0;
		SetFormatType(FormatType.GetValue());
		if (ABRMethod.IsValid())
		{
			if (AverageBandwidth > 0)
			{
				ABRMethod->SetBandwidth(AverageBandwidth);
			}
			ABRMethod->RepresentationsChanged(EStreamType::Video, CurrentPlayPeriodVideo);
			ABRMethod->RepresentationsChanged(EStreamType::Audio, CurrentPlayPeriodAudio);
			ABRMethod->GetSwitchParams(BAInstanceConfig);
		}
		UpdateBA();
	}

	void FAdaptiveStreamSelector::UpdateCurrentPlaybackPeriods()
	{
		FScopeLock lock(&AccessMutex);
		if (CurrentPlayPeriodVideo.IsValid())
		{
			TSharedPtrTS<ITimelineMediaAsset> Asset = CurrentPlayPeriodVideo->GetMediaAsset();
			if (Asset.IsValid())
			{
				CurrentVideoAdaptationSetID = CurrentPlayPeriodVideo->GetSelectedAdaptationSetID(EStreamType::Video);
				StreamInformationVideo.Empty();
				// Get video stream information
				if (!CurrentVideoAdaptationSetID.IsEmpty())
				{
					for(int32 nA=0, maxA=Asset->GetNumberOfAdaptationSets(EStreamType::Video); nA<maxA; ++nA)
					{
						TSharedPtrTS<IPlaybackAssetAdaptationSet> Adapt = Asset->GetAdaptationSetByTypeAndIndex(EStreamType::Video, nA);
						if (CurrentVideoAdaptationSetID.Equals(Adapt->GetUniqueIdentifier()))
						{
							bool bLowLatency = Adapt->IsLowLatencyEnabled();
							for(int32 i=0, iMax=Adapt->GetNumberOfRepresentations(); i<iMax; ++i)
							{
								TSharedPtrTS<IPlaybackAssetRepresentation> Repr = Adapt->GetRepresentationByIndex(i);
								TSharedPtrTS<FABRStreamInformation> si = MakeSharedTS<FABRStreamInformation>();
								si->AdaptationSetUniqueID = Adapt->GetUniqueIdentifier();
								si->RepresentationUniqueID = Repr->GetUniqueIdentifier();
								si->Bitrate = Repr->GetBitrate();
								si->QualityIndex = Repr->GetQualityIndex();
								si->bLowLatencyEnabled = bLowLatency;
								if (Repr->GetCodecTypeFormat().Properties.IsType<FCodecTypeFormat::FVideo>())
								{
									const FCodecTypeFormat::FVideo& cvid(Repr->GetCodecTypeFormat().Properties.Get<FCodecTypeFormat::FVideo>());
									si->Resolution.X = static_cast<int32>(cvid.Width);
									si->Resolution.Y = static_cast<int32>(cvid.Height);
								}
								StreamInformationVideo.Push(si);
							}
							// Sort the representations by ascending bitrate
							StreamInformationVideo.StableSort([](const TSharedPtrTS<FABRStreamInformation>& a, const TSharedPtrTS<FABRStreamInformation>& b)
							{
								return a->Bitrate < b->Bitrate;
							});

							// Set the lowest and highest bitrate with the CMCD handler
							PlayerSessionServices->GetCMCDHandler()->SetPlayableBitrateRange(EStreamType::Video, StreamInformationVideo.Num() ? StreamInformationVideo[0]->Bitrate : 0, StreamInformationVideo.Num() ? StreamInformationVideo.Last()->Bitrate : 0);
							break;
						}
					}
				}
			}
		}
		else
		{
			CurrentVideoAdaptationSetID.Empty();
			StreamInformationVideo.Empty();
		}

		if (CurrentPlayPeriodAudio.IsValid())
		{
			TSharedPtrTS<ITimelineMediaAsset> Asset = CurrentPlayPeriodAudio->GetMediaAsset();
			if (Asset.IsValid())
			{
				CurrentAudioAdaptationSetID = CurrentPlayPeriodAudio->GetSelectedAdaptationSetID(EStreamType::Audio);
				StreamInformationAudio.Empty();
				// Get audio stream information
				if (!CurrentAudioAdaptationSetID.IsEmpty())
				{
					for(int32 nA=0, maxA=Asset->GetNumberOfAdaptationSets(EStreamType::Audio); nA<maxA; ++nA)
					{
						TSharedPtrTS<IPlaybackAssetAdaptationSet> Adapt = Asset->GetAdaptationSetByTypeAndIndex(EStreamType::Audio, nA);
						if (CurrentAudioAdaptationSetID.Equals(Adapt->GetUniqueIdentifier()))
						{
							bool bLowLatency = Adapt->IsLowLatencyEnabled();
							for(int32 i=0, iMax=Adapt->GetNumberOfRepresentations(); i<iMax; ++i)
							{
								TSharedPtrTS<IPlaybackAssetRepresentation> Repr = Adapt->GetRepresentationByIndex(i);
								TSharedPtrTS<FABRStreamInformation> si = MakeSharedTS<FABRStreamInformation>();
								si->AdaptationSetUniqueID = Adapt->GetUniqueIdentifier();
								si->RepresentationUniqueID = Repr->GetUniqueIdentifier();
								si->Bitrate = Repr->GetBitrate();
								si->QualityIndex = Repr->GetQualityIndex();
								si->bLowLatencyEnabled = bLowLatency;
								StreamInformationAudio.Push(si);
							}
							// Sort the representations by ascending bitrate
							StreamInformationAudio.StableSort([](const TSharedPtrTS<FABRStreamInformation>& a, const TSharedPtrTS<FABRStreamInformation>& b)
							{
								return a->Bitrate < b->Bitrate;
							});

							// Set the lowest and highest bitrate with the CMCD handler
							PlayerSessionServices->GetCMCDHandler()->SetPlayableBitrateRange(EStreamType::Audio, StreamInformationAudio.Num() ? StreamInformationAudio[0]->Bitrate : 0, StreamInformationAudio.Num() ? StreamInformationAudio.Last()->Bitrate : 0);
							break;
						}
					}
				}
			}
		}
		else
		{
			CurrentAudioAdaptationSetID.Empty();
			StreamInformationAudio.Empty();
		}

		// Notify the ABR method that there is a different set of representations now.
		if (ABRMethod.IsValid())
		{
			ABRMethod->RepresentationsChanged(EStreamType::Video, CurrentPlayPeriodVideo);
			ABRMethod->RepresentationsChanged(EStreamType::Audio, CurrentPlayPeriodAudio);

			// Get an updated set of switching parameters.
			ABRMethod->GetSwitchParams(BAInstanceConfig);
		}

		// Update bandwidth allocator
		UpdateBA();

		// Update CMCD as well.
		UpdateCMCDLimits();
	}

	//-----------------------------------------------------------------------------
	/**
	 * Sets the playback period from which to select streams now.
	 *
	 * @param InStreamType
	 * @param InCurrentPlayPeriod
	 */
	void FAdaptiveStreamSelector::SetCurrentPlaybackPeriod(EStreamType InStreamType, TSharedPtrTS<IManifest::IPlayPeriod> InCurrentPlayPeriod)
	{
		AccessMutex.Lock();
		if (InStreamType == EStreamType::Video)
		{
			CurrentPlayPeriodVideo = InCurrentPlayPeriod;
		}
		else if (InStreamType == EStreamType::Audio)
		{
			CurrentPlayPeriodAudio = InCurrentPlayPeriod;
		}
		AccessMutex.Unlock();
		UpdateCurrentPlaybackPeriods();
	}

	//-----------------------------------------------------------------------------
	/**
	 * Sets the initial bandwidth, either from guessing, past history or a current measurement.
	 *
	 * @param InBitsPerSecond
	 */
	void FAdaptiveStreamSelector::SetBandwidth(int64 InBitsPerSecond)
	{
		check(ABRMethod.IsValid());
		ABRMethod->SetBandwidth(InBitsPerSecond);
	}

	//-----------------------------------------------------------------------------
	/**
	 * Sets a forced bitrate for the next segment fetches until the given duration of playable content has been received.
	 * The ABR algorithm may or may not use this.
	 *
	 * @param InBitsPerSecond
	 * @param InMinBufferTimeBeforePlayback
	 */
	void FAdaptiveStreamSelector::SetForcedNextBandwidth(int64 InBitsPerSecond, double InMinBufferTimeBeforePlayback)
	{
		check(ABRMethod.IsValid());
		ABRMethod->SetForcedNextBandwidth(InBitsPerSecond, InMinBufferTimeBeforePlayback);
	}

	//-----------------------------------------------------------------------------
	/**
	 * Updates the CMCD handler with current limits.
	 */
	void FAdaptiveStreamSelector::UpdateCMCDLimits()
	{
		if (auto cmcdHdlr = PlayerSessionServices->GetCMCDHandler())
		{
			auto GetLowestByBW = [&](const TArray<TSharedPtrTS<FABRStreamInformation>>& InSI) -> int32
			{
				const int32 Ceil = GetBandwidthCeiling();
				for(int32 i=InSI.Num()-1; i>=0; --i)
				{
					if (i==0 || InSI[i]->Bitrate <= Ceil)
					{
						// If the best candidate is also the highest bitrate return 0 to indicate no limit,
						// otherwise return the bitrate.
						return i == InSI.Num()-1 ? 0 : InSI[i]->Bitrate;
					}
				}
				return 0;
			};
			auto GetLowestByReso = [&](const TArray<TSharedPtrTS<FABRStreamInformation>>& InSI, int32 MaxW, int32 MaxH) -> int32
			{
				TArray<int32> Candidates;
				for(int32 i=0; i<InSI.Num(); ++i)
				{
					if (!InSI[i]->ExceedsLimit(FIntPoint(MaxW, MaxH)))
					{
						Candidates.Emplace(i);
					}
				}
				if (Candidates.IsEmpty())
				{
					return InSI.IsEmpty() ? 0 : InSI[0]->Bitrate;
				}
				// If the best candidate is also the highest bitrate return 0 to indicate no limit.
				return Candidates.Last() == InSI.Num()-1 ? 0 : InSI[Candidates.Last()]->Bitrate;
			};
			cmcdHdlr->SetBandwidthLimit(EStreamType::Video, 0, FString());
			cmcdHdlr->SetBandwidthLimit(EStreamType::Audio, 0, FString());
			cmcdHdlr->SetBandwidthLimit(EStreamType::Subtitle, 0, FString());
			if (StreamInformationVideo.Num())
			{
				const int32 LimitBW = GetLowestByBW(StreamInformationVideo);
				const int32 LimitReso = GetLowestByReso(StreamInformationVideo, MaxStreamResolution.X, MaxStreamResolution.Y);
				int32 Limit = 0;
				FString Reason;
				if (LimitBW && LimitReso)
				{
					Reason = LimitBW < LimitReso ? TEXT("ba") : TEXT("dim");
					Limit = Utils::Min(LimitBW, LimitReso);
				}
				else if (LimitBW)
				{
					Reason = TEXT("ba");
					Limit = LimitBW;
				}
				else if (LimitReso)
				{
					Reason = TEXT("dim");
					Limit = LimitReso;
				}
				cmcdHdlr->SetBandwidthLimit(EStreamType::Video, Limit, Reason);
			}
			else if (StreamInformationAudio.Num())
			{
				const int32 LimitBW = GetLowestByBW(StreamInformationAudio);
				cmcdHdlr->SetBandwidthLimit(EStreamType::Audio, LimitBW, LimitBW ? TEXT("ba") : TEXT(""));
			}
		}
	}

	void FAdaptiveStreamSelector::UpdateBA()
	{
		double HighestBitrate = 0.0;
		int64 AddSecondaryBitrate = 0;
		int64 FloorBitrate = 0;
		if (StreamInformationVideo.Num())
		{
			HighestBitrate = StreamInformationVideo[0]->Bitrate;
			FloorBitrate = StreamInformationVideo[0]->Bitrate;
			for(int32 i=StreamInformationVideo.Num()-1; i>=0; --i)
			{
				if (!StreamInformationVideo[i]->ExceedsLimit(FIntPoint(MaxStreamResolution.X, MaxStreamResolution.Y)))
				{
					HighestBitrate = StreamInformationVideo[i]->Bitrate;
					break;
				}
			}
			if (StreamInformationAudio.Num())
			{
				AddSecondaryBitrate = StreamInformationAudio.Last()->Bitrate;
				FloorBitrate += StreamInformationAudio[0]->Bitrate;
			}
		}
		else if (StreamInformationAudio.Num())
		{
			HighestBitrate = StreamInformationAudio.Last()->Bitrate;
			FloorBitrate = StreamInformationAudio[0]->Bitrate;
		}
		if (HighestBitrate)
		{
			// The ABR method uses only a fraction of the available bandwidth in its consideration. We apply the inverse to increase what we
			// need to ensure we have headroom for quality upswitching.
			HighestBitrate = HighestBitrate / (BAInstanceConfig.UsableBandwidthScaleFactor > 0.0 ? BAInstanceConfig.UsableBandwidthScaleFactor : 1.0);
			// The ABR may want to have a little boost factor for its decision making.
			HighestBitrate = HighestBitrate * (BAInstanceConfig.MinimumUpswitchScaleFactor > 0.0 ? BAInstanceConfig.MinimumUpswitchScaleFactor : 1.0) + BAInstanceConfig.MinimumUpswitchAddConstBps;

#if ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR
			// Other instances read these values under BALock when summing the request and splitting the allotment.
			FScopeLock lock(&BALock);
#endif
			// Any change from the previous settings.
			if (static_cast<int64>(HighestBitrate) != BAInstanceConfig.MaxStreamBandwidth ||
				BAInstanceConfig.AdditionalStreamBandwidth != AddSecondaryBitrate ||
				BAInstanceConfig.FloorBandwidth != FloorBitrate)
			{
				BAInstanceConfig.MaxStreamBandwidth = static_cast<int64>(HighestBitrate);
				BAInstanceConfig.AdditionalStreamBandwidth = AddSecondaryBitrate;
				BAInstanceConfig.FloorBandwidth = FloorBitrate;
#if ELECTRA_ENABLE_BANDWIDTH_ALLOCATOR
				BAPreviousAllocatedBW = -1;
#endif
			}
		}
	}

	//-----------------------------------------------------------------------------
	/**
	 * Limits video resolution.
	 *
	 * @param InMaxWidth
	 * @param InMaxHeight
	 */
	void FAdaptiveStreamSelector::SetMaxVideoResolution(int32 InMaxWidth, int32 InMaxHeight)
	{
		FScopeLock lock(&AccessMutex);
		MaxStreamResolution.X = InMaxWidth;
		MaxStreamResolution.Y = InMaxHeight;
		UpdateBA();
		UpdateCMCDLimits();
	}

	//-----------------------------------------------------------------------------
	/**
	 * Called to (temporarily) mark a stream as unavailable.
	 * This is used in formats like HLS when a dedicated stream playlist is in error
	 * and thus segment information for this stream is not available.
	 *
	 * @param InDenylistedStream
	 */
	void FAdaptiveStreamSelector::MarkStreamAsUnavailable(const FDenylistedStream& InDenylistedStream)
	{
		FScopeLock lock(&AccessMutex);
		DenylistedExternally.Push(InDenylistedStream);
	}

	//-----------------------------------------------------------------------------
	/**
	 * Marks a previously set to unavailable stream as being available again.
	 * Usually when the stream specific playlist (in HLS) has become available again.
	 *
	 * @param InNoLongerDenylistedStream
	 */
	void FAdaptiveStreamSelector::MarkStreamAsAvailable(const FDenylistedStream& InNoLongerDenylistedStream)
	{
		FScopeLock lock(&AccessMutex);
		DenylistedExternally.Remove(InNoLongerDenylistedStream);
	}


	//-----------------------------------------------------------------------------
	/**
	 * Called when content steering has changed to a different pathway (HLS)
	 * This _could_ mean that a whole different set of streams is suddenly available
	 * to select from, including their IDs, so we need to update our internal
	 * knowledge about what is available.
	 */
	void FAdaptiveStreamSelector::PathwayChanged(const FString& InNewPathway)
	{
		UpdateCurrentPlaybackPeriods();
	}

	//-----------------------------------------------------------------------------
	/**
	 * Returns the last measured bandwidth sample in bits per second.
	 */
	int64 FAdaptiveStreamSelector::GetLastBandwidth()
	{
		return ABRMethod.IsValid() ? ABRMethod->GetLastBandwidth() : 0;
	}

	//-----------------------------------------------------------------------------
	/**
	 * Returns the average measured bandwidth sample in bits per second.
	 */
	int64 FAdaptiveStreamSelector::GetAverageBandwidth()
	{
		return ABRMethod.IsValid() ? ABRMethod->GetAverageBandwidth() : 0;
	}

	//-----------------------------------------------------------------------------
	/**
	 * Returns the average measured throughput in bits per second.
	 */
	int64 FAdaptiveStreamSelector::GetAverageThroughput()
	{
		return ABRMethod.IsValid() ? ABRMethod->GetAverageThroughput() : 0;
	}

	//-----------------------------------------------------------------------------
	/**
	 * Returns the average measured download latency in seconds.
	 */
	double FAdaptiveStreamSelector::GetAverageLatency()
	{
		return ABRMethod.IsValid() ? ABRMethod->GetAverageLatency() : 0.0;
	}


	IAdaptiveStreamSelector::EHandlingAction FAdaptiveStreamSelector::PeriodicHandle()
	{
		UpdateBAInstances();
		return ABRMethod.IsValid() ? ABRMethod->PeriodicHandle() : IAdaptiveStreamSelector::EHandlingAction::None;
	}

	IAdaptiveStreamSelector::FRebufferAction FAdaptiveStreamSelector::GetRebufferAction()
	{
		return ABRMethod.IsValid() ? ABRMethod->GetRebufferAction() : IAdaptiveStreamSelector::FRebufferAction();
	}

	FTimeValue FAdaptiveStreamSelector::GetMinBufferTimeForPlayback(IAdaptiveStreamSelector::EMinBufferType InBufferingType, FTimeValue InDefaultMBT)
	{
		return ABRMethod.IsValid() ? ABRMethod->GetMinBufferTimeForPlayback(InBufferingType, InDefaultMBT) : FTimeValue();
	}

	void FAdaptiveStreamSelector::DebugPrint(void* pThat, void (*pPrintFN)(void* pThat, const char *pFmt, ...))
	{
		if (ABRMethod.IsValid())
		{
			ABRMethod->DebugPrint(pThat, pPrintFN);
		}
	}


	void FAdaptiveStreamSelector::ReportPlaybackPaused()
	{
		if (ABRMethod.IsValid())
		{
			ABRMethod->ReportPlaybackPaused();
		}
	}

	void FAdaptiveStreamSelector::ReportPlaybackResumed()
	{
		bBAPlaybackEnded = false;
		if (ABRMethod.IsValid())
		{
			ABRMethod->ReportPlaybackResumed();
		}
	}

	void FAdaptiveStreamSelector::ReportPlaybackEnded()
	{
		bBAPlaybackEnded = true;
		if (ABRMethod.IsValid())
		{
			ABRMethod->ReportPlaybackEnded();
		}
	}

	FABRDownloadProgressDecision FAdaptiveStreamSelector::ReportDownloadProgress(const Metrics::FSegmentDownloadStats& SegmentDownloadStats)
	{
		check(ABRMethod.IsValid());
		return ABRMethod->ReportDownloadProgress(SegmentDownloadStats);
	}

	void FAdaptiveStreamSelector::ReportDownloadEnd(const Metrics::FSegmentDownloadStats& SegmentDownloadStats)
	{
		check(ABRMethod.IsValid());
		ABRMethod->ReportDownloadEnd(SegmentDownloadStats);
	}

	void FAdaptiveStreamSelector::ReportBufferingStart(Metrics::EBufferingReason BufferingReason)
	{
		check(ABRMethod.IsValid());
		ABRMethod->ReportBufferingStart(BufferingReason);
	}

	void FAdaptiveStreamSelector::ReportBufferingEnd(Metrics::EBufferingReason BufferingReason)
	{
		check(ABRMethod.IsValid());
		ABRMethod->ReportBufferingEnd(BufferingReason);
	}

	const TArray<TSharedPtrTS<FABRStreamInformation>>& FAdaptiveStreamSelector::GetStreamInformations(EStreamType InForStreamType)
	{
		return InForStreamType == EStreamType::Video ? StreamInformationVideo : StreamInformationAudio;
	}

	TSharedPtrTS<FABRStreamInformation> FAdaptiveStreamSelector::GetStreamInformation(const Metrics::FSegmentDownloadStats& FromDownloadStats)
	{
		FScopeLock lock(&AccessMutex);
		const TArray<TSharedPtrTS<FABRStreamInformation>>* StreamInfos = nullptr;
		if (FromDownloadStats.StreamType == EStreamType::Video)
		{
			StreamInfos = &StreamInformationVideo;
		}
		else if (FromDownloadStats.StreamType == EStreamType::Audio)
		{
			StreamInfos = &StreamInformationAudio;
		}
		if (StreamInfos)
		{
			for(int32 i=0, iMax=StreamInfos->Num(); i<iMax; ++i)
			{
				if (FromDownloadStats.AdaptationSetID == (*StreamInfos)[i]->AdaptationSetUniqueID &&
					FromDownloadStats.RepresentationID == (*StreamInfos)[i]->RepresentationUniqueID &&
					//FromDownloadStats.CDN              == (*StreamInfos)[i]->CDN &&
					1)
				{
					return (*StreamInfos)[i];
				}
			}
		}
		return nullptr;
	}

	//-----------------------------------------------------------------------------
	/**
	 * Chooses a stream suitable for streaming the next segment from based on network conditions.
	 *
	 * @param OutDelay
	 * @param CurrentSegment
	 *
	 * @return Action to take for the next segment, which is to load it, retry due to a failure or skip it.
	 */
	IAdaptiveStreamSelector::ESegmentAction FAdaptiveStreamSelector::SelectSuitableStreams(FTimeValue& OutDelay, TSharedPtrTS<const IStreamSegment> CurrentSegment)
	{
		FTimeValue TimeNow = PlayerSessionServices->GetSynchronizedUTCTime()->GetTime();

		// No delay to fetch this segment with.
		OutDelay.SetToZero();

		// Check if streams that were temporarily marked as bad can now be used again.
		AccessMutex.Lock();
		for(int32 i=0, iMax=StreamInformationVideo.Num(); i<iMax; ++i)
		{
			if (StreamInformationVideo[i]->Health.BecomesAvailableAgainAtUTC <= TimeNow)
			{
				StreamInformationVideo[i]->Health.BecomesAvailableAgainAtUTC.SetToZero();
			}
		}
		for(int32 i=0, iMax=StreamInformationAudio.Num(); i<iMax; ++i)
		{
			if (StreamInformationAudio[i]->Health.BecomesAvailableAgainAtUTC <= TimeNow)
			{
				StreamInformationAudio[i]->Health.BecomesAvailableAgainAtUTC.SetToZero();
			}
		}
		AccessMutex.Unlock();

		// Get the currently active play period of the finished segment, or if it is the first segment the most appropriate one.
		TSharedPtrTS<IManifest::IPlayPeriod> CurrentPlayPeriod;
		EStreamType StreamType = CurrentSegment.IsValid() ? CurrentSegment->GetType() : StreamInformationVideo.Num() ? EStreamType::Video : EStreamType::Audio;
		if (StreamType == EStreamType::Video)
		{
			CurrentPlayPeriod = CurrentPlayPeriodVideo;
		}
		else if (StreamType == EStreamType::Audio)
		{
			CurrentPlayPeriod = CurrentPlayPeriodAudio;
		}
		// No play period, nothing to do. Assume there is something coming up, so continue.
		if (!CurrentPlayPeriod.IsValid())
		{
			return ESegmentAction::FetchNext;
		}

		// Specific request?
		if (CurrentSegment.IsValid())
		{
			return SelectSuitableStreamByType(OutDelay, CurrentSegment, CurrentPlayPeriod, StreamType);
		}
		else
		{
			// Initial request. If there are no streams at all we fail.
			if (StreamInformationVideo.IsEmpty() && StreamInformationAudio.IsEmpty())
			{
				return IAdaptiveStreamSelector::ESegmentAction::Fail;
			}
			ESegmentAction ActionV = ESegmentAction::FetchNext;
			ESegmentAction ActionA = ESegmentAction::FetchNext;
			if (StreamInformationVideo.Num())
			{
				ActionV = SelectSuitableStreamByType(OutDelay, CurrentSegment, CurrentPlayPeriodVideo, EStreamType::Video);
			}
			if (StreamInformationAudio.Num())
			{
				ActionA = SelectSuitableStreamByType(OutDelay, CurrentSegment, CurrentPlayPeriodAudio, EStreamType::Audio);
			}
			if (ActionV == IAdaptiveStreamSelector::ESegmentAction::Fail || ActionA == IAdaptiveStreamSelector::ESegmentAction::Fail)
			{
				return IAdaptiveStreamSelector::ESegmentAction::Fail;
			}
			return StreamInformationVideo.Num() ? ActionV : ActionA;
		}
	}

	IAdaptiveStreamSelector::ESegmentAction FAdaptiveStreamSelector::SelectSuitableStreamByType(FTimeValue& OutDelay, TSharedPtrTS<const IStreamSegment> CurrentSegment, TSharedPtrTS<IManifest::IPlayPeriod> CurrentPlayPeriod, EStreamType StreamType)
	{
		FTimeValue TimeNow = PlayerSessionServices->GetSynchronizedUTCTime()->GetTime();

		// Update all instance BA allotments.
		RefreshBAAllotments();
		// If the limit has changed we update CMCD with the new value.
		if (UpdatedAllotedBABandwidth != AllotedBABandwidth)
		{
			AllotedBABandwidth = UpdatedAllotedBABandwidth.load();
			UpdateCMCDLimits();
		}

		// Get the initial list of representations that are currently possible to choose from.
		TArray<TSharedPtrTS<FABRStreamInformation>> CandidateRepresentations;
		ABRMethod->PrepareStreamCandidateList(CandidateRepresentations, StreamType, CurrentPlayPeriod, TimeNow);
		// No streams, nothing to do. Assume there is something coming up, so continue.
		if (CandidateRepresentations.Num() == 0)
		{
			return ESegmentAction::FetchNext;
		}

		// First have the ABR method evaluate this download for possible errors and decide on an action.
		IAdaptiveStreamSelector::ESegmentAction NextSegmentAction = ABRMethod->EvaluateForError(CandidateRepresentations, StreamType, OutDelay, CurrentPlayPeriod, CurrentSegment, TimeNow);
		// If there is an error action like retry, fill or fail return it right away.
		if (NextSegmentAction != IAdaptiveStreamSelector::ESegmentAction::FetchNext)
		{
			return NextSegmentAction;
		}

		// Check if the state of a stream has become unusable.
		TSharedPtrTS<ITimelineMediaAsset> Asset = CurrentPlayPeriod->GetMediaAsset();
		if (Asset.IsValid())
		{
			FString AdaptationSetId = CurrentPlayPeriod->GetSelectedAdaptationSetID(StreamType);
			if (!AdaptationSetId.IsEmpty())
			{
				for(int32 nA=0, maxA=Asset->GetNumberOfAdaptationSets(StreamType); nA<maxA; ++nA)
				{
					TSharedPtrTS<IPlaybackAssetAdaptationSet> Adapt = Asset->GetAdaptationSetByTypeAndIndex(StreamType, nA);
					if (!AdaptationSetId.Equals(Adapt->GetUniqueIdentifier()))
					{
						continue;
					}
					for(int32 i=0; i<CandidateRepresentations.Num(); ++i)
					{
						TSharedPtrTS<IPlaybackAssetRepresentation> Repr = Adapt->GetRepresentationByUniqueIdentifier(CandidateRepresentations[i]->RepresentationUniqueID);
						if (Repr.IsValid() && !Repr->CanBePlayed())
						{
							CandidateRepresentations.RemoveAt(i);
							--i;
						}
					}
					break;
				}
			}
		}

		// Evaluate which stream qualities could potentially be used and select one.
		NextSegmentAction = ABRMethod->EvaluateForQuality(CandidateRepresentations, StreamType, OutDelay, CurrentPlayPeriod, CurrentSegment, TimeNow);
		if (NextSegmentAction != IAdaptiveStreamSelector::ESegmentAction::FetchNext)
		{
			return NextSegmentAction;
		}

		// Filter out streams that are currently not healthy.
		for(int32 i=0; i<CandidateRepresentations.Num(); ++i)
		{
			if (!CandidateRepresentations[i]->Health.BecomesAvailableAgainAtUTC.IsValid() ||
				(CandidateRepresentations[i]->Health.BecomesAvailableAgainAtUTC.IsValid() && CandidateRepresentations[i]->Health.BecomesAvailableAgainAtUTC > TimeNow))
			{
				CandidateRepresentations.RemoveAt(i);
				--i;
			}
		}

		// Remove those that have been externally denylisted. This may include all of them.
		AccessMutex.Lock();
		if (DenylistedExternally.Num())
		{
			for(int32 j=0; j<CandidateRepresentations.Num(); ++j)
			{
				for(int32 i=0, iMax=DenylistedExternally.Num(); i<iMax; ++i)
				{
					if (CandidateRepresentations[j]->AdaptationSetUniqueID == DenylistedExternally[i].AdaptationSetUniqueID &&
						CandidateRepresentations[j]->RepresentationUniqueID == DenylistedExternally[i].RepresentationUniqueID)
					{
						CandidateRepresentations.RemoveAt(j);
						--j;
						break;
					}
				}
			}
		}
		AccessMutex.Unlock();

		// From whatever is left, select what is deemed the best stream.
		return ABRMethod->PerformSelection(CandidateRepresentations, StreamType, OutDelay, CurrentPlayPeriod, CurrentSegment, TimeNow);
	}


} // namespace Electra

