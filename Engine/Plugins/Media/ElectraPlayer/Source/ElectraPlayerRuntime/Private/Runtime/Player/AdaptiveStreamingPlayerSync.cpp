// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PlayerCore.h"
#include "Player/AdaptiveStreamingPlayerInternal.h"
#include "Player/AdaptivePlayerOptionKeynames.h"
#include "Utilities/Utilities.h"
#include "Utilities/TimeUtilities.h"
#include "Utilities/URLParser.h"
#include "TimeFraction.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"

/*
	Synchronized playback

	Plays an on-demand presentation while trying to gradually match a specified time. The time is
	given as a start and a current time of which only the difference matters. That difference,
	advanced by the local clock while playback is intended to be playing, is the target position
	into the media, measured from the start of the playback range. With looping enabled the target
	wraps around the playback range. This is not frame accurate.

	All positions, ranges and timestamps stay in media time.

	The difference between the target and the play position is closed by changing the playback rate,
	or by a seek when it is too large to be closed that way. A seek targets a fixed lead ahead to
	make up for the time it takes, except near the start or the end of the playback range.
	While the target is before the start, from a start or an update, playback is held paused at the
	start of the playback range until the event begins.

	The mode and the control parameters are given with the start operation.
	In `dynamic` mode the rate is controlled continuously by the Live ABR, which is given the
	sync error as its live latency and the playback rate limits through its low latency descriptor.
	The ABR is switched over to the Live ABR during the seek to the target, which is when no
	downloads are active. It is kept after leaving synchronized playback.
	Formats that use the fixed stream ABR have no rate control of their own, so the rate is
	controlled here instead and the ABR is not switched.
	In `static` mode the rate is controlled here only once after a start, a seek or an update,
	until the difference is within the dead band. After that playback runs freely.
*/

namespace Electra
{

static TAutoConsoleVariable<bool> CVarElectraSyncPlaybackMapURLFragment(
	TEXT("Electra.SyncPlayback.MapURLFragment"),
	false,
	TEXT("Synchronized playback: when enabled, the replay event URL fragment parameters (EpicStaticStart, EpicDynamicStart, EpicUTCNow) engage synchronized playback instead of the replay event handling of the playlist."),
	ECVF_Default);

namespace SyncPlaybackInternal
{
	// Difference in seconds at which the rate changes by 1.0 when controlled here.
	// Larger differences are clamped by the minimum and maximum rates.
	static constexpr double kRateGainSeconds = 2.0;

	static const TCHAR* GetOpName(IAdaptiveStreamingPlayer::ESyncTimeOp InOp)
	{
		switch(InOp)
		{
			case IAdaptiveStreamingPlayer::ESyncTimeOp::Start:
			{
				return TEXT("Start");
			}
			case IAdaptiveStreamingPlayer::ESyncTimeOp::Update:
			{
				return TEXT("Update");
			}
			case IAdaptiveStreamingPlayer::ESyncTimeOp::Stop:
			{
				return TEXT("Stop");
			}
			default:
			{
				return TEXT("?");
			}
		}
	}

	// Removes a `t=posix...` play start from the URL fragment. Synchronized playback determines the start position itself.
	static FString RemovePosixPlaystart(const FString& InURL)
	{
		FURL_RFC3986 UrlParser;
		if (!UrlParser.Parse(InURL))
		{
			return InURL;
		}
		TArray<FURL_RFC3986::FQueryParam> UrlFragments;
		FURL_RFC3986::GetQueryParams(UrlFragments, UrlParser.GetFragment(), false);
		bool bRemoved = false;
		FString NewFragment;
		for(int32 i=0; i<UrlFragments.Num(); ++i)
		{
			if (UrlFragments[i].Name.Equals(TEXT("t")) && UrlFragments[i].Value.StartsWith(TEXT("posix")))
			{
				bRemoved = true;
				continue;
			}
			if (!NewFragment.IsEmpty())
			{
				NewFragment.Append(TEXT("&"));
			}
			NewFragment.Append(UrlFragments[i].Name);
			if (!UrlFragments[i].Value.IsEmpty())
			{
				NewFragment.Append(TEXT("="));
				NewFragment.Append(UrlFragments[i].Value);
			}
		}
		if (!bRemoved)
		{
			return InURL;
		}
		FString NewURL = UrlParser.Get(true, false);
		if (NewFragment.Len())
		{
			NewURL.Append(TEXT("#"));
			NewURL.Append(NewFragment);
		}
		return NewURL;
	}
}


void FAdaptiveStreamingPlayer::SyncPlaybackMapURLFragment(FString& InOutURL)
{
	if (!CVarElectraSyncPlaybackMapURLFragment.GetValueOnAnyThread())
	{
		return;
	}

	FString Arg;
	FString UTCNowValue;
	bool bStaticStart = false;
	bool bDynamicStart = false;
	for(const FURL_RFC3986::FQueryParam& Param : EventReplayParams.GetUrlFragmentParams())
	{
		if (Param.Name.Equals(CustomOptions::Custom_EpicStaticStart) || Param.Name.Equals(CustomOptions::Custom_EpicDynamicStart))
		{
			bStaticStart = Param.Name.Equals(CustomOptions::Custom_EpicStaticStart);
			bDynamicStart = !bStaticStart;
			Arg = Param.Value;
		}
		else if (Param.Name.Equals(CustomOptions::Custom_EpicUTCNow))
		{
			UTCNowValue = Param.Value;
		}
		else if (Param.Name.Equals(CustomOptions::Custom_EpicUTCUrl))
		{
			PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Warning, TEXT("Fetching UTC time from a custom URL is not supported with synchronized playback"));
		}
	}
	if (!bStaticStart && !bDynamicStart)
	{
		return;
	}

	// Remove the replay event parameters so the playlist does not turn into a replay event.
	EventReplayParams.RemoveUrlFragmentParams({ CustomOptions::Custom_EpicStaticStart, CustomOptions::Custom_EpicDynamicStart, CustomOptions::Custom_EpicUTCUrl, CustomOptions::Custom_EpicUTCNow });
	InOutURL = SyncPlaybackInternal::RemovePosixPlaystart(InOutURL);

	// The current time is either given or the current UTC time.
	FTimeValue Now;
	if (!UTCNowValue.IsEmpty())
	{
		if (!UnixEpoch::ParseFloatString(Now, UTCNowValue) || !Now.IsValid())
		{
			PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Warning, TEXT("Could not parse the custom UTC now value, not engaging synchronized playback"));
			return;
		}
	}
	else
	{
		Now = SynchronizedUTCTime->GetTime();
	}

	// The argument is the start time, optionally followed by a presentation delay.
	// The start time is either a Posix time in seconds or 'now', optionally followed by a value to add or subtract.
	TArray<FString> Params;
	Arg.ParseIntoArray(Params, TEXT(","), true);
	if (Params.IsEmpty())
	{
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Warning, TEXT("No start time given, not engaging synchronized playback"));
		return;
	}
	FTimeValue Start;
	FString Time = Params[0];
	if (Time.StartsWith(TEXT("now")))
	{
		Time.RightChopInline(3);
		Start = Now;
	}
	if (!Time.IsEmpty())
	{
		const FTimeValue Offset = FTimeValue().SetFromTimeFraction(FTimeFraction().SetFromFloatString(Time));
		if (!Offset.IsValid())
		{
			PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Warning, TEXT("Could not parse the start time, not engaging synchronized playback"));
			return;
		}
		Start = Start.IsValid() ? Start + Offset : Offset;
	}
	FTimeValue Current = Now;
	if (Params.Num() > 1)
	{
		FTimeValue PresentationDelay;
		if (UnixEpoch::ParseFloatString(PresentationDelay, Params[1]) && PresentationDelay.IsValid())
		{
			Current -= PresentationDelay;
		}
	}

	// An explicit request made through the API takes precedence.
	{
		FScopeLock lock(&SyncVars.Lock);
		if (SyncVars.bIsEngagedForAPI)
		{
			PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Info, TEXT("Synchronized playback is already engaged, ignoring the URL fragment parameters"));
			return;
		}
	}
	PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Info, FString::Printf(TEXT("Engaging %s synchronized playback from URL fragment parameters, elapsed %.3f"), bStaticStart ? TEXT("static") : TEXT("dynamic"), (Current - Start).GetAsSeconds()));
	FSyncParams SyncParams;
	SyncParams.bAsStatic = bStaticStart;
	SetSyncTime(Start, Current, ESyncTimeOp::Start, &SyncParams);
}


bool FAdaptiveStreamingPlayer::SetSyncTime(const FTimeValue& InStart, const FTimeValue& InCurrent, ESyncTimeOp InOp, const FSyncParams* InParams)
{
	FSyncPlaybackVars::FRequest Request;
	Request.Op = InOp;
	if (InOp == ESyncTimeOp::Start)
	{
		if (InParams)
		{
			Request.Params = *InParams;
		}
		// The lead of a seek must not exceed the re-seek limit, or the seek triggers the next one.
		Request.Params.ReseekLimit = Utils::Max(Request.Params.ReseekLimit, FSyncPlaybackVars::kMinReseekLimit);
		Request.Params.SeekLead = Utils::Min(Request.Params.SeekLead, Request.Params.ReseekLimit * 0.5);
	}
	if (InOp != ESyncTimeOp::Stop)
	{
		if (!InStart.IsValid() || !InCurrent.IsValid() || InStart.IsInfinity() || InCurrent.IsInfinity())
		{
			return false;
		}
		Request.Elapsed.SetFromHNS(InCurrent.GetAsHNS() - InStart.GetAsHNS());
	}

	{
		FScopeLock lock(&SyncVars.Lock);
		switch(InOp)
		{
			case ESyncTimeOp::Start:
			{
				// A new start replaces anything that has not been handled yet.
				SyncVars.PendingRequests.Empty();
				SyncVars.bLeaveRequested = false;
				SyncVars.bIsEngagedForAPI = true;
				SyncVars.ABRParams = Request.Params;
				// Until the worker thread handles the request synchronized playback is waiting to start.
				if (SyncVars.State.load() == ESyncPlaybackState::Inactive)
				{
					SyncVars.State = ESyncPlaybackState::WaitingForStart;
				}
				break;
			}
			case ESyncTimeOp::Update:
			{
				if (!SyncVars.bIsEngagedForAPI)
				{
					return false;
				}
				break;
			}
			case ESyncTimeOp::Stop:
			{
				if (!SyncVars.bIsEngagedForAPI)
				{
					return true;
				}
				SyncVars.bIsEngagedForAPI = false;
				SyncVars.PendingRequests.Empty();
				break;
			}
			default:
			{
				return false;
			}
		}
		SyncVars.PendingRequests.Emplace(MoveTemp(Request));
	}
	WorkerThread.TriggerSharedWorkerThread();
	return true;
}


IAdaptiveStreamingPlayer::ESyncPlaybackState FAdaptiveStreamingPlayer::GetSyncPlaybackState() const
{
	return SyncVars.State.load();
}


bool FAdaptiveStreamingPlayer::SyncPlaybackSelfControlsRate() const
{
	if (SyncVars.Mode == FSyncPlaybackVars::EMode::Static)
	{
		return true;
	}
	// Formats without bitrate switching alternatives use the fixed stream ABR, which does not control the rate.
	TSharedPtrTS<IManifest> CurrentManifest = Manifest;
	if (SyncVars.Mode == FSyncPlaybackVars::EMode::Dynamic && CurrentManifest.IsValid())
	{
		const EMediaFormatType FormatType = CurrentManifest->GetMediaFormatType();
		return FormatType == EMediaFormatType::ISOBMFF || FormatType == EMediaFormatType::MKV;
	}
	return false;
}


FTimeValue FAdaptiveStreamingPlayer::SyncPlaybackGetElapsed(double InNow) const
{
	FTimeValue Elapsed(SyncVars.Elapsed0);
	if (SyncVars.bClockIsRunning)
	{
		Elapsed += FTimeValue(InNow - SyncVars.LocalT0);
	}
	return Elapsed;
}


bool FAdaptiveStreamingPlayer::SyncPlaybackGetRange(FTimeRange& OutRange)
{
	FTimeRange Range;
	PlaybackState.GetTimelineRange(Range);
	if (!Range.Start.IsValid() || !Range.End.IsValid() || Range.Start.IsInfinity() || Range.End.IsInfinity())
	{
		return false;
	}
	// Limit to the playback range that applies to the next seek.
	const FTimeRange PlayRange = PlaybackState.GetPlayRange();
	if (PlayRange.Start.IsValid() && PlayRange.Start > Range.Start)
	{
		Range.Start = PlayRange.Start;
	}
	if (PlayRange.End.IsValid() && PlayRange.End < Range.End)
	{
		Range.End = PlayRange.End;
	}
	OutRange = Range;
	return Range.End > Range.Start;
}


FTimeValue FAdaptiveStreamingPlayer::SyncPlaybackGetTarget(double InNow, bool& bOutIsPastEnd)
{
	bOutIsPastEnd = false;
	FTimeRange Range;
	if (!SyncPlaybackGetRange(Range))
	{
		return FTimeValue();
	}
	const int64 RangeStart = Range.Start.GetAsHNS();
	const int64 RangeEnd = Range.End.GetAsHNS();
	const int64 Duration = RangeEnd - RangeStart;
	const int64 Elapsed = Utils::Max((int64)0, SyncPlaybackGetElapsed(InNow).GetAsHNS());
	if (CurrentLoopParam.bEnableLooping)
	{
		return FTimeValue(RangeStart + Elapsed % Duration);
	}
	if (Elapsed >= Duration)
	{
		bOutIsPastEnd = true;
		return FTimeValue(RangeEnd);
	}
	return FTimeValue(RangeStart + Elapsed);
}


FTimeValue FAdaptiveStreamingPlayer::SyncPlaybackAddSeekLead(const FTimeValue& InTarget)
{
	FTimeRange Range;
	const int64 LeadHNS = FTimeValue(SyncVars.Params.SeekLead).GetAsHNS();
	if (!InTarget.IsValid() || LeadHNS <= 0 || !SyncPlaybackGetRange(Range))
	{
		return InTarget;
	}
	// A seek near the start of the range starts playback, which should show the beginning.
	const int64 ThresholdHNS = FTimeValue(SyncVars.Params.LateJoinThreshold).GetAsHNS();
	if (InTarget.GetAsHNS() - Range.Start.GetAsHNS() < ThresholdHNS)
	{
		return InTarget;
	}
	// A lead that would go past the end of the range is dropped instead of being clamped or wrapped around.
	const int64 LeadTargetHNS = InTarget.GetAsHNS() + LeadHNS;
	return LeadTargetHNS < Range.End.GetAsHNS() ? FTimeValue(LeadTargetHNS) : InTarget;
}


void FAdaptiveStreamingPlayer::SyncPlaybackIssueSeek(const FTimeValue& InTarget)
{
	FSeekParam Seek;
	Seek.Time = InTarget;
	const FTimeRange PlayRange = PlaybackState.GetPlayRange();
	FScopeLock lock(&SeekVars.Lock);
	// A pending user seek takes precedence. It leaves synchronized playback.
	if (SeekVars.PendingRequest.IsSet())
	{
		return;
	}
	SeekVars.PendingSyncRequest = Seek;
	SeekVars.PlayrangeOnSyncRequest = PlayRange;
}


bool FAdaptiveStreamingPlayer::SyncPlaybackRedirectStart(FTimeValue& OutStartTime)
{
	if (!SyncVars.bIsEngaged || SyncVars.bStartPending || SyncVars.bIsWaitingForStart || SyncVars.bHasEnded)
	{
		return false;
	}
	bool bIsPastEnd = false;
	FTimeValue Target = SyncPlaybackGetTarget(FPlatformTime::Seconds(), bIsPastEnd);
	if (!Target.IsValid())
	{
		return false;
	}
	OutStartTime = SyncPlaybackAddSeekLead(Target);
	SyncVars.bCatchUpActive = true;
	return true;
}


void FAdaptiveStreamingPlayer::SyncPlaybackLeave()
{
	if (SyncVars.bIsEngaged)
	{
		// The Live ABR, if switched to, remains.
		SyncVars.Mode = FSyncPlaybackVars::EMode::None;
		SyncVars.bLiveABRSwitchPending = false;
		SyncVars.bIsEngaged = false;
		SyncVars.bStartPending = false;
		SyncVars.bIsWaitingForStart = false;
		SyncVars.bHoldForStart = false;
		SyncVars.bHasEnded = false;
		SyncVars.bCatchUpActive = false;
		SyncVars.bDynamicControlActive = false;
		SyncVars.bRateInterceptActive = false;
		SyncVars.ErrorHNS = 0;
		{
			FScopeLock lock(&SeekVars.Lock);
			SeekVars.PendingSyncRequest.Reset();
		}
		// Return to the normal rate. The Live ABR would also do so once it no longer controls the latency.
		SyncVars.ABRRequestedRate = 1.0;
		InternalSetRenderRateScale(1.0);
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Info, TEXT("Synchronized playback stopped"));
	}
	SyncVars.State = ESyncPlaybackState::Inactive;
	// A start replaces the initial seek of the application. Left before starting, playback starts normally.
	FScopeLock lock(&SeekVars.Lock);
	if (SeekVars.bIsPlayStart && !SeekVars.ActiveRequest.IsSet() && !SeekVars.PendingRequest.IsSet() && !SeekVars.PendingSyncRequest.IsSet())
	{
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Info, TEXT("Synchronized playback was left before starting, starting normally"));
		SeekVars.PendingRequest = FSeekParam();
		SeekVars.PlayrangeOnRequest = PlaybackState.GetPlayRange();
	}
}


void FAdaptiveStreamingPlayer::SyncPlaybackSwitchToLiveABR()
{
	if (!SyncVars.bLiveABRSwitchPending)
	{
		return;
	}
	SyncVars.bLiveABRSwitchPending = false;
	if (!SyncVars.bIsEngaged || SyncVars.Mode != FSyncPlaybackVars::EMode::Dynamic || SyncVars.bLiveABRActive || !StreamSelector.IsValid())
	{
		return;
	}
	PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Verbose, TEXT("Synchronized playback switches to the Live ABR"));
	// The ABR selects the Live ABR once the player reports the presentation as being Live.
	SyncVars.bLiveABRActive = true;
	// Metrics are delivered to the ABR on the event dispatcher thread while holding the receiver lock.
	LockMetricsReceivers();
	StreamSelector->ReselectABRMethod();
	UnlockMetricsReceivers();
}


void FAdaptiveStreamingPlayer::SyncPlaybackPrepareABRSelection(EMediaFormatType InFormatType)
{
	// Multiplexed formats use the fixed stream ABR. Synchronized playback controls the rate itself there.
	if (InFormatType == EMediaFormatType::ISOBMFF || InFormatType == EMediaFormatType::MKV || SyncVars.bLiveABRActive)
	{
		return;
	}
	bool bIsDynamic = SyncVars.bIsEngaged && SyncVars.Mode == FSyncPlaybackVars::EMode::Dynamic;
	{
		FScopeLock lock(&SyncVars.Lock);
		if (!SyncVars.bIsEngagedForAPI)
		{
			return;
		}
		// A start request clears all earlier requests, so the last start in the queue determines the mode.
		for(int32 i=SyncVars.PendingRequests.Num()-1; i>=0; --i)
		{
			if (SyncVars.PendingRequests[i].Op == ESyncTimeOp::Start)
			{
				bIsDynamic = !SyncVars.PendingRequests[i].Params.bAsStatic;
				break;
			}
		}
	}
	if (bIsDynamic)
	{
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Verbose, TEXT("Synchronized playback selects the Live ABR"));
		// The ABR selects the Live ABR when the player reports the presentation as being Live.
		SyncVars.bLiveABRActive = true;
	}
}


TSharedPtrTS<const FLowLatencyDescriptor> FAdaptiveStreamingPlayer::SyncPlaybackGetLowLatencyDescriptor() const
{
	// On-demand playlists have no low latency descriptor, so all values are provided here.
	TSharedPtrTS<FLowLatencyDescriptor> Descriptor = MakeSharedTS<FLowLatencyDescriptor>();
	Descriptor->Latency.Target = FTimeValue(FSyncPlaybackVars::kControlLatency);
	FScopeLock lock(&SyncVars.Lock);
	Descriptor->PlayRate.Min = FTimeValue(SyncVars.ABRParams.MinRate);
	Descriptor->PlayRate.Max = FTimeValue(SyncVars.ABRParams.MaxRate);
	return Descriptor;
}


void FAdaptiveStreamingPlayer::HandleSyncPlayback()
{
	// Get the requests made through the API.
	TArray<FSyncPlaybackVars::FRequest> Requests;
	bool bLeave = false;
	{
		FScopeLock lock(&SyncVars.Lock);
		Swap(Requests, SyncVars.PendingRequests);
		bLeave = SyncVars.bLeaveRequested;
		SyncVars.bLeaveRequested = false;
	}

	const double Now = FPlatformTime::Seconds();
	// A leave request was made after any of the requests still pending, which would have been removed.
	if (bLeave)
	{
		SyncPlaybackLeave();
	}
	for(int32 i=0; i<Requests.Num(); ++i)
	{
		const FSyncPlaybackVars::FRequest& Request = Requests[i];
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Verbose, FString::Printf(TEXT("Synchronized playback request: %s, elapsed %.3f"), SyncPlaybackInternal::GetOpName(Request.Op), Request.Elapsed.GetAsSeconds(-1.0)));
		switch(Request.Op)
		{
			case ESyncTimeOp::Start:
			{
				SyncVars.Params = Request.Params;
				SyncVars.Mode = Request.Params.bAsStatic ? FSyncPlaybackVars::EMode::Static : FSyncPlaybackVars::EMode::Dynamic;
				SyncVars.bLiveABRSwitchPending = false;
				SyncVars.bDynamicControlActive = false;
				SyncVars.bIsEngaged = true;
				SyncVars.bStartPending = true;
				SyncVars.bIsWaitingForStart = false;
				SyncVars.bHasEnded = false;
				SyncVars.bCatchUpActive = true;
				SyncVars.Elapsed0 = Request.Elapsed;
				SyncVars.LocalT0 = Now;
				SyncVars.ErrorHNS = 0;
				break;
			}
			case ESyncTimeOp::Update:
			{
				if (SyncVars.bIsEngaged)
				{
					SyncVars.Elapsed0 = Request.Elapsed;
					SyncVars.LocalT0 = Now;
					SyncVars.bCatchUpActive = true;
					// An update that moves the start into the future waits for it again.
					if (Request.Elapsed < FTimeValue::GetZero())
					{
						SyncVars.bStartPending = true;
					}
					// After the end an update to a target within the presentation starts over.
					else if (SyncVars.bHasEnded && !SyncVars.bStartPending)
					{
						bool bIsPastEnd = false;
						if (SyncPlaybackGetTarget(Now, bIsPastEnd).IsValid() && !bIsPastEnd)
						{
							SyncVars.bStartPending = true;
						}
					}
				}
				break;
			}
			case ESyncTimeOp::Stop:
			{
				SyncPlaybackLeave();
				break;
			}
			default:
			{
				break;
			}
		}
	}

	if (!SyncVars.bIsEngaged)
	{
		return;
	}

	// The sync clock runs while playback is intended to be playing. Pausing freezes it.
	if (bShouldBePlaying != SyncVars.bClockIsRunning)
	{
		if (bShouldBePlaying)
		{
			SyncVars.LocalT0 = Now;
		}
		else
		{
			SyncVars.Elapsed0 = SyncPlaybackGetElapsed(Now);
		}
		SyncVars.bClockIsRunning = bShouldBePlaying;
	}

	// Need to have a presentation to work with.
	if (!Manifest.IsValid() || CurrentState == EPlayerState::eState_Idle || CurrentState == EPlayerState::eState_ParsingManifest ||
		CurrentState == EPlayerState::eState_PreparingStreams || CurrentState == EPlayerState::eState_Error)
	{
		SyncVars.State = SyncPlaybackGetElapsed(Now) < FTimeValue::GetZero() ? ESyncPlaybackState::WaitingForStart : ESyncPlaybackState::Synchronizing;
		return;
	}

	// Starting?
	if (SyncVars.bStartPending)
	{
		// Audio is required to be able to change the playback rate.
		TArray<FTrackMetadata> AudioTracks;
		Manifest->GetTrackMetadata(AudioTracks, EStreamType::Audio);
		if (AudioTracks.IsEmpty())
		{
			PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Warning, TEXT("Synchronized playback requires audio, but the presentation has none"));
			SyncPlaybackLeave();
			FScopeLock lock(&SyncVars.Lock);
			SyncVars.bIsEngagedForAPI = false;
			return;
		}

		const bool bSelfControlsRate = SyncPlaybackSelfControlsRate();
		SyncVars.bRateInterceptActive = bSelfControlsRate;

		// Has the event not started yet?
		if (SyncPlaybackGetElapsed(Now) < FTimeValue::GetZero())
		{
			SyncVars.bIsWaitingForStart = true;
			SyncVars.bDynamicControlActive = false;
			SyncVars.State = ESyncPlaybackState::WaitingForStart;
			if (bSelfControlsRate && RenderRateScale != 1.0)
			{
				InternalSetRenderRateScale(1.0);
			}
			// Stop what is playing and wait at the start of the range.
			FTimeRange Range;
			if (!SyncVars.bHoldForStart && SyncPlaybackGetRange(Range))
			{
				SyncVars.bHoldForStart = true;
				PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Verbose, FString::Printf(TEXT("Synchronized playback waits for the start at %.3f"), Range.Start.GetAsSeconds()));
				SyncPlaybackIssueSeek(Range.Start);
			}
			return;
		}

		// A user seek that was issued before the start is executed first.
		{
			FScopeLock lock(&SeekVars.Lock);
			if (SeekVars.PendingRequest.IsSet())
			{
				SyncVars.State = ESyncPlaybackState::Synchronizing;
				return;
			}
		}

		bool bIsPastEnd = false;
		FTimeValue Target = SyncPlaybackGetTarget(Now, bIsPastEnd);
		// The timeline may not be known yet.
		if (!Target.IsValid())
		{
			SyncVars.State = ESyncPlaybackState::Synchronizing;
			return;
		}
		Target = SyncPlaybackAddSeekLead(Target);

		SyncVars.bStartPending = false;
		SyncVars.bIsWaitingForStart = false;
		SyncVars.bHoldForStart = false;
		SyncVars.bHasEnded = bIsPastEnd;
		SyncVars.bCatchUpActive = true;
		SyncVars.bDynamicControlActive = SyncVars.Mode == FSyncPlaybackVars::EMode::Dynamic && !bSelfControlsRate && !bIsPastEnd;
		// The switch to the Live ABR happens during the seek.
		SyncVars.bLiveABRSwitchPending = SyncVars.Mode == FSyncPlaybackVars::EMode::Dynamic && !bSelfControlsRate && !SyncVars.bLiveABRActive;
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Info, FString::Printf(TEXT("Synchronized playback starts at %.3f%s"), Target.GetAsSeconds(), bIsPastEnd ? TEXT(", which is past the end") : TEXT("")));
		// Seek to the target. If it is past the end this ends playback.
		SyncPlaybackIssueSeek(Target);
		SyncVars.State = bIsPastEnd ? ESyncPlaybackState::Ended : ESyncPlaybackState::Synchronizing;
		return;
	}

	// While a seek is pending there is nothing to do.
	if (SeekVars.HasPendingSeek())
	{
		SyncVars.State = SyncVars.bHasEnded ? ESyncPlaybackState::Ended : ESyncPlaybackState::Synchronizing;
		return;
	}

	// Has playback ended?
	if (SyncVars.bHasEnded || PlaybackState.GetHasEnded())
	{
		if (!SyncVars.bHasEnded)
		{
			SyncVars.bHasEnded = true;
			SyncVars.bDynamicControlActive = false;
			if (SyncVars.bRateInterceptActive)
			{
				InternalSetRenderRateScale(1.0);
			}
		}
		SyncVars.State = ESyncPlaybackState::Ended;
		return;
	}

	// Has the event ended before the media? End playback like a start past the end does.
	bool bIsPastEnd = false;
	const FTimeValue Target = SyncPlaybackGetTarget(Now, bIsPastEnd);
	if (bIsPastEnd)
	{
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Info, FString::Printf(TEXT("Synchronized playback has passed the end, ending at %.3f"), Target.GetAsSeconds()));
		SyncVars.bHasEnded = true;
		SyncVars.bDynamicControlActive = false;
		if (SyncVars.bRateInterceptActive)
		{
			InternalSetRenderRateScale(1.0);
		}
		SyncPlaybackIssueSeek(Target);
		SyncVars.State = ESyncPlaybackState::Ended;
		return;
	}

	// Only evaluate the difference while actually playing.
	if (CurrentState != EPlayerState::eState_Playing)
	{
		if (CurrentState != EPlayerState::eState_Paused)
		{
			SyncVars.State = ESyncPlaybackState::Synchronizing;
		}
		return;
	}

	const FTimeValue PlayPos = PlaybackState.GetPlayPosition();
	if (!Target.IsValid() || !PlayPos.IsValid())
	{
		return;
	}
	int64 ErrorHNS = Target.GetAsHNS() - PlayPos.GetAsHNS();
	// When looping the shorter way around the playback range is the difference.
	FTimeRange Range;
	if (CurrentLoopParam.bEnableLooping && SyncPlaybackGetRange(Range))
	{
		const int64 Duration = Range.End.GetAsHNS() - Range.Start.GetAsHNS();
		ErrorHNS %= Duration;
		if (ErrorHNS > Duration / 2)
		{
			ErrorHNS -= Duration;
		}
		else if (ErrorHNS < -Duration / 2)
		{
			ErrorHNS += Duration;
		}
	}
	SyncVars.ErrorHNS = ErrorHNS;
	const double Error = FTimeValue(ErrorHNS).GetAsSeconds();

	// Too large to close by changing the rate? Not checked once static mode runs freely.
	if (SyncVars.bCatchUpActive && Utils::AbsoluteValue(Error) > SyncVars.Params.ReseekLimit)
	{
		const FTimeValue SeekTarget = SyncPlaybackAddSeekLead(Target);
		PostLog(Facility::EFacility::Player, IInfoLog::ELevel::Info, FString::Printf(TEXT("Synchronized playback is off by %.3fs, seeking to %.3f"), Error, SeekTarget.GetAsSeconds()));
		SyncVars.bCatchUpActive = true;
		SyncPlaybackIssueSeek(SeekTarget);
		SyncVars.State = ESyncPlaybackState::Synchronizing;
		return;
	}

	if (SyncVars.bRateInterceptActive)
	{
		// In dynamic mode the rate is controlled continuously, in static mode only until in sync once.
		if (SyncVars.Mode == FSyncPlaybackVars::EMode::Dynamic)
		{
			SyncVars.bCatchUpActive = true;
		}
		double SyncRate = 1.0;
		if (SyncVars.bCatchUpActive)
		{
			if (Utils::AbsoluteValue(Error) <= SyncVars.Params.Deadband)
			{
				if (SyncVars.Mode == FSyncPlaybackVars::EMode::Static)
				{
					SyncVars.bCatchUpActive = false;
				}
			}
			else
			{
				SyncRate = Utils::Min(Utils::Max(1.0 + Error / SyncPlaybackInternal::kRateGainSeconds, SyncVars.Params.MinRate), SyncVars.Params.MaxRate);
			}
		}
		// A slowdown requested by the ABR because of a low buffer takes precedence.
		const double ABRRate = SyncVars.ABRRequestedRate;
		const double NewRate = ABRRate < 1.0 ? Utils::Min(ABRRate, SyncRate) : SyncRate;
		if (NewRate != RenderRateScale)
		{
			InternalSetRenderRateScale(NewRate);
		}
	}

	// In sync when within the dead band, or once static mode runs freely.
	// The Live ABR does not correct errors within its own dead band.
	const double Deadband = SyncVars.bDynamicControlActive ? Utils::Max(SyncVars.Params.Deadband, FSyncPlaybackVars::kLiveABRDeadband) : SyncVars.Params.Deadband;
	const double InSyncLimit = SyncVars.State == ESyncPlaybackState::InSync ? Deadband * FSyncPlaybackVars::kInSyncHysteresis : Deadband;
	const bool bInSync = !SyncVars.bCatchUpActive || Utils::AbsoluteValue(Error) <= InSyncLimit;
	SyncVars.State = bInSync ? ESyncPlaybackState::InSync : ESyncPlaybackState::Synchronizing;
}

} // namespace Electra
