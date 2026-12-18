// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "AudioInsightsQuerySubsystem.h"

#include "AsyncFunctionResult/AsyncFunctionResultVoid.h"
#include "AudioDeviceManager.h"
#include "AudioInsightsEditorDashboardFactory.h"
#include "AudioInsightsEditorModule.h"
#include "AudioInsightsEditorSettings.h"
#include "AudioInsightsTimingViewExtender.h"
#include "AudioInsightsTraceModule.h"
#include "Cache/AudioInsightsCacheManager.h"
#include "CoreGlobals.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/PlatformTime.h"
#include "IAudioInsightsEditorModule.h"
#include "IAudioInsightsModule.h"
#include "Insights/IUnrealInsightsModule.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Math/UnrealMathUtility.h"
#include "Messages/BookmarkTraceMessages.h"
#include "Misc/NamePermissionList.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "Queries/AudioInsightsQueries.h"
#include "Queries/AudioInsightsQueryUtils.h"
#include "Templates/ValueOrError.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AudioInsightsQuerySubsystem)

namespace UE::Audio::Insights::QuerySubsystemPrivate
{
	constexpr double StartTimeoutSeconds = 15.0;
	constexpr const TCHAR* UnavailableReason = TEXT("Audio Insights isn't available in this editor.");
	constexpr const TCHAR* NotRunningReason  = TEXT("Audio Insights trace analysis is not running. Call StartAnalysis first.");

	FTraceModule& GetTraceModule()
	{
		return static_cast<FTraceModule&>(IAudioInsightsModule::GetChecked().GetTraceModule());
	}

	// The Insights session is set when FTraceModule broadcasts OnAnalysisStarting
	bool HasAnalysisSession()
	{
		const IUnrealInsightsModule& UnrealInsightsModule = FModuleManager::LoadModuleChecked<IUnrealInsightsModule>("TraceInsights");

		return UnrealInsightsModule.GetAnalysisSession().IsValid();
	}

	FString MakeQueryError(const TCHAR* InFunctionName, const FString& InReason)
	{
		return FString::Printf(TEXT("%s: %s"), InFunctionName, *InReason);
	}

	// Names the errors StartAnalysis reports through its async result
	const TCHAR* GetStartAnalysisName()
	{
		const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, StartAnalysis);

		return FunctionName;
	}

	void RaiseUnknownDeviceError(const TCHAR* InFunctionName, const int64 InDeviceId)
	{
		UAudioInsightsQuerySubsystem::RaiseQueryError(InFunctionName, FString::Printf(TEXT("No audio device has id %lld."), InDeviceId));
	}

	// A script can't use Audio Insights where the editor hides its tab (UEFN)
	bool IsAudioInsightsAvailable()
	{
		return FGlobalTabmanager::Get()->GetTabPermissionList()->PassesFilter(IAudioInsightsEditorModule::AudioInsightsTabId);
	}

	// An empty cache has no valid end time to hold the playhead at
	bool RequireCachedData(const TCHAR* InFunctionName)
	{
		if (IAudioInsightsModule::GetChecked().GetCacheManager().GetNumUsedChunks() == 0u)
		{
			UAudioInsightsQuerySubsystem::RaiseQueryError(InFunctionName, TEXT("The Audio Insights cache has no data yet. Play audio while analysis is running, then try again."));

			return false;
		}

		return true;
	}

	// Call after RequireCachedData, so the cache bounds are valid
	bool RequireTimeInCache(const TCHAR* InFunctionName, const double InTime)
	{
		const FAudioInsightsCacheManager& CacheManager = IAudioInsightsModule::GetChecked().GetCacheManager();
		if (!CacheManager.IsTimestampWithinCache(InTime))
		{
			// The bounds round inward to whole microseconds, so a printed bound passed back as Time is in the cache
			const double StartTime = FMath::CeilToDouble(CacheManager.GetCacheStartTimeStamp() * 1.0e6) / 1.0e6;
			const double EndTime = FMath::FloorToDouble(CacheManager.GetCacheEndTimeStamp() * 1.0e6) / 1.0e6;
			UAudioInsightsQuerySubsystem::RaiseQueryError(InFunctionName, FString::Printf(TEXT("Time (%.6f) is outside the cached range (%.6f to %.6f)."), InTime, StartTime, EndTime));

			return false;
		}

		return true;
	}

	void PauseAtCacheEnd(FAudioInsightsTimingViewExtender& InTimingViewExtender)
	{
		const double PauseTime = IAudioInsightsModule::GetChecked().GetCacheManager().GetCacheEndTimeStamp();
		InTimingViewExtender.PauseTimeMarker(PauseTime, ESystemControllingTimeMarker::External);
	}
} // namespace UE::Audio::Insights::QuerySubsystemPrivate

void UAudioInsightsQuerySubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	Super::Initialize(Collection);

	OnAnalysisStartingHandle = GetTraceModule().OnAnalysisStarting.AddUObject(this, &UAudioInsightsQuerySubsystem::OnAnalysisStarting);
}

void UAudioInsightsQuerySubsystem::Deinitialize()
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	if (IAudioInsightsModule::IsModuleLoaded())
	{
		GetTraceModule().OnAnalysisStarting.Remove(OnAnalysisStartingHandle);
	}
	
	OnAnalysisStartingHandle.Reset();

	if (PendingStart)
	{
		FTSTicker::RemoveTicker(PendingStartTickerHandle);
		PendingStartTickerHandle.Reset();

		PendingStart->SetError(MakeQueryError(GetStartAnalysisName(), TEXT("The editor shut down before trace analysis began.")));
		PendingStart = nullptr;
	}

	Super::Deinitialize();
}

bool UAudioInsightsQuerySubsystem::IsAnalysisActive() const
{
	return IAudioInsightsModule::IsModuleLoaded() && IAudioInsightsModule::GetChecked().GetTraceModule().IsTraceAnalysisActive();
}

UAsyncFunctionResultVoid* UAudioInsightsQuerySubsystem::StartAnalysis()
{
	using namespace UE::Audio::Insights;
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	check(IsInGameThread());

	if (!IsAudioInsightsAvailable())
	{
		UAsyncFunctionResultVoid* const UnavailableResult = NewObject<UAsyncFunctionResultVoid>();
		UnavailableResult->SetError(MakeQueryError(GetStartAnalysisName(), UnavailableReason));

		return UnavailableResult;
	}

	if (PendingStart)
	{
		return PendingStart;
	}

	if (const TSharedPtr<FEditorDashboardFactory> DashboardFactory = FAudioInsightsEditorModule::GetChecked().GetDashboardFactory(); DashboardFactory.IsValid())
	{
		DashboardFactory->InitDefaultDevice();
	}

	UAsyncFunctionResultVoid* const Result = NewObject<UAsyncFunctionResultVoid>();

	// The session can begin before StartTraceAnalysis returns
	const uint32 Generation = AnalysisGeneration.load();

	FTraceModule& TraceModule = GetTraceModule();
	if (TraceModule.IsTraceAnalysisActive())
	{
		// Analysis is active before its session begins, e.g. while the direct trace connection is still pending
		if (HasAnalysisSession())
		{
			Result->SetCompleted();

			return Result;
		}
	}
	else
	{
		// A trace that is already connected was started elsewhere (e.g. the Insights record button); latch onto it instead of monitoring directly
		const ETraceMode TraceMode = FTraceAuxiliary::IsConnected() ? ETraceMode::Recording : ETraceMode::Monitoring;
		
		TraceModule.StartTraceAnalysis(GetDefault<UAudioInsightsEditorSettings>()->bOnlyTraceAudioChannels, TraceMode);

		if (!TraceModule.IsTraceAnalysisActive())
		{
			Result->SetError(MakeQueryError(GetStartAnalysisName(), TEXT("Trace failed to start. The Unreal Trace Server may not be running.")));

			return Result;
		}

		if (AnalysisGeneration.load() != Generation)
		{
			Result->SetCompleted();

			return Result;
		}
	}

	PendingStart = Result;
	PendingStartGeneration = Generation;
	PendingStartRequestTime = FPlatformTime::Seconds();
	PendingStartTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UAudioInsightsQuerySubsystem::TickPendingStart));

	return Result;
}

void UAudioInsightsQuerySubsystem::StopAnalysis()
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, StopAnalysis);

	// Ungated, so a running trace can always be stopped
	if (!IsAnalysisActive())
	{
		RaiseQueryError(FunctionName, NotRunningReason);

		return;
	}

	IAudioInsightsTraceModule& TraceModule = IAudioInsightsModule::GetChecked().GetTraceModule();

	if (!TraceModule.IsAudioInsightsTrace())
	{
		RaiseQueryError(FunctionName, TEXT("The trace was started outside Audio Insights; stop it from where it was started."));

		return;
	}

	TraceModule.StopTraceAnalysis();
}

TArray<FAudioInsightsAudioDevice> UAudioInsightsQuerySubsystem::GetAudioDevices() const
{
	using namespace UE::Audio::Insights;

	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, GetAudioDevices);

	TArray<FAudioInsightsAudioDevice> Devices;

	if (!RequireAudioInsightsAvailable(FunctionName))
	{
		return Devices;
	}

	const FAudioDeviceManager* const DeviceManager = FAudioDeviceManager::Get();

	if (DeviceManager == nullptr)
	{
		RaiseQueryError(FunctionName, TEXT("Audio is disabled."));

		return Devices;
	}

	const ::Audio::FDeviceId SelectedDeviceId = FAudioInsightsEditorModule::GetChecked().GetDeviceId();
	
	DeviceManager->IterateOverAllDevices([&Devices, SelectedDeviceId](::Audio::FDeviceId InDeviceId, const FAudioDevice*)
	{
		Devices.Add(FAudioInsightsAudioDevice{
			.DeviceId    = static_cast<int64>(InDeviceId),
			.DisplayName = FEditorDashboardFactory::GetDeviceDisplayName(InDeviceId).ToString(),
			.bIsSelected = InDeviceId == SelectedDeviceId });
	});

	return Devices;
}

FAudioInsightsTimeInfo UAudioInsightsQuerySubsystem::GetTimeInfo() const
{
	if (!RequireAnalysisActive(GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, GetTimeInfo)))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::GetTimeInfo();
}

FAudioInsightsTimeInfo UAudioInsightsQuerySubsystem::PauseCache()
{
	using namespace UE::Audio::Insights;
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, PauseCache);

	if (!RequireAnalysisActive(FunctionName) || !RequireCachedData(FunctionName))
	{
		return {};
	}

	FAudioInsightsTimingViewExtender& TimingViewExtender = IAudioInsightsModule::GetChecked().GetTimingViewExtender();

	// Already paused, by script or by the UI (e.g. an Event Log selection); pausing again would move the held playhead to the current cache end
	if (TimingViewExtender.GetMessageCacheAndProcessingStatus() != ECacheAndProcess::Latest)
	{
		return Queries::GetTimeInfo();
	}

	PauseAtCacheEnd(TimingViewExtender);

	return Queries::GetTimeInfo();
}

FAudioInsightsTimeInfo UAudioInsightsQuerySubsystem::StopCache()
{
	using namespace UE::Audio::Insights;
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, StopCache);

	if (!RequireAnalysisActive(FunctionName) || !RequireCachedData(FunctionName))
	{
		return {};
	}

	FAudioInsightsTimingViewExtender& TimingViewExtender = IAudioInsightsModule::GetChecked().GetTimingViewExtender();

	PauseAtCacheEnd(TimingViewExtender);
	TimingViewExtender.StopCachingAndProcessingNewMessages();

	return Queries::GetTimeInfo();
}

FAudioInsightsTimeInfo UAudioInsightsQuerySubsystem::ResumeCache()
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	// Ungated, so a pause a script set can always be ended
	if (!IsAnalysisActive())
	{
		RaiseQueryError(GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, ResumeCache), NotRunningReason);

		return {};
	}

	IAudioInsightsModule::GetChecked().GetTimingViewExtender().ResumeTimeMarker();

	return UE::Audio::Insights::Queries::GetTimeInfo();
}

FString UAudioInsightsQuerySubsystem::SaveCacheSnapshot()
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, SaveCacheSnapshot);

	if (!RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	TValueOrError<FString, FString> Result = GetTraceModule().TrySaveCacheSnapshot();

	if (Result.HasError())
	{
		RaiseQueryError(FunctionName, Result.GetError());

		return {};
	}

	return Result.StealValue();
}

double UAudioInsightsQuerySubsystem::AddBookmark(const FString& Label)
{
	if (!RequireAnalysisActive(GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, AddBookmark)))
	{
		return 0.0;
	}

	UE::Audio::Insights::TraceAudioInsightsBookmark(Label);

	// Trace timestamps count from engine start, the same approximation the dashboards use for the current trace time
	return FPlatformTime::Seconds() - GStartTime;
}

TArray<FAudioInsightsBookmark> UAudioInsightsQuerySubsystem::FindBookmarks(double StartTime, double EndTime) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindBookmarks);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireTimeRange(FunctionName, StartTime, EndTime) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindBookmarks(StartTime, EndTime);
}

TArray<FAudioInsightsSound> UAudioInsightsQuerySubsystem::FindSounds(const FAudioInsightsSoundFilter& Filter) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindSounds);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireKnownDevice(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindSounds(Filter);
}

TArray<FAudioInsightsHistorySeries> UAudioInsightsQuerySubsystem::GetSoundHistory(const FAudioInsightsSoundFilter& Filter, const TArray<EAudioInsightsSoundParameter>& Parameters, double StartTime, double EndTime) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, GetSoundHistory);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireTimeRange(FunctionName, StartTime, EndTime) || !RequireDeviceIdInRange(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::GetSoundHistory(Filter, Parameters, StartTime, EndTime);
}

TArray<FAudioInsightsVirtualLoop> UAudioInsightsQuerySubsystem::FindVirtualLoops(const FAudioInsightsVirtualLoopFilter& Filter) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindVirtualLoops);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireKnownDevice(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindVirtualLoops(Filter);
}

TArray<FAudioInsightsHistorySeries> UAudioInsightsQuerySubsystem::GetVirtualLoopHistory(const FAudioInsightsVirtualLoopFilter& Filter, const TArray<EAudioInsightsVirtualLoopParameter>& Parameters, double StartTime, double EndTime) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, GetVirtualLoopHistory);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireTimeRange(FunctionName, StartTime, EndTime) || !RequireDeviceIdInRange(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::GetVirtualLoopHistory(Filter, Parameters, StartTime, EndTime);
}

TArray<FAudioInsightsSubmix> UAudioInsightsQuerySubsystem::FindSubmixes(const FAudioInsightsSubmixFilter& Filter) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindSubmixes);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireKnownDevice(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindSubmixes(Filter);
}

TArray<FAudioInsightsHistorySeries> UAudioInsightsQuerySubsystem::GetSubmixHistory(const FAudioInsightsSubmixFilter& Filter, const TArray<EAudioInsightsSubmixParameter>& Parameters, double StartTime, double EndTime) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, GetSubmixHistory);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireTimeRange(FunctionName, StartTime, EndTime) || !RequireDeviceIdInRange(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::GetSubmixHistory(Filter, Parameters, StartTime, EndTime);
}

TArray<FAudioInsightsAudioBus> UAudioInsightsQuerySubsystem::FindAudioBuses(const FAudioInsightsAudioBusFilter& Filter) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindAudioBuses);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireKnownDevice(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindAudioBuses(Filter);
}

TArray<FAudioInsightsHistorySeries> UAudioInsightsQuerySubsystem::GetAudioBusHistory(const FAudioInsightsAudioBusFilter& Filter, const TArray<EAudioInsightsAudioBusParameter>& Parameters, double StartTime, double EndTime) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, GetAudioBusHistory);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireTimeRange(FunctionName, StartTime, EndTime) || !RequireDeviceIdInRange(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::GetAudioBusHistory(Filter, Parameters, StartTime, EndTime);
}

TArray<FAudioInsightsOutputLoudness> UAudioInsightsQuerySubsystem::FindOutputLoudness(const FAudioInsightsOutputLoudnessFilter& Filter) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindOutputLoudness);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireKnownDevice(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindOutputLoudness(Filter);
}

TArray<FAudioInsightsHistorySeries> UAudioInsightsQuerySubsystem::GetOutputLoudnessHistory(const FAudioInsightsOutputLoudnessFilter& Filter, const TArray<EAudioInsightsOutputLoudnessParameter>& Parameters, double StartTime, double EndTime) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, GetOutputLoudnessHistory);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireTimeRange(FunctionName, StartTime, EndTime) || !RequireDeviceIdInRange(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::GetOutputLoudnessHistory(Filter, Parameters, StartTime, EndTime);
}

TArray<FAudioInsightsAudioEvent> UAudioInsightsQuerySubsystem::FindAudioEvents(const FAudioInsightsAudioEventFilter& Filter, double StartTime, double EndTime) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindAudioEvents);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireTimeRange(FunctionName, StartTime, EndTime) || !RequireDeviceIdInRange(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindAudioEvents(Filter, StartTime, EndTime);
}

FAudioInsightsSignalFlowGraph UAudioInsightsQuerySubsystem::FindSignalFlow(const FAudioInsightsSignalFlowFilter& Filter) const
{
	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlow);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireKnownDevice(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindSignalFlow(Filter);
}

FAudioInsightsSignalFlowGraph UAudioInsightsQuerySubsystem::FindSignalFlowAtTime(const FAudioInsightsSignalFlowFilter& Filter, double Time) const
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	const TCHAR* const FunctionName = GET_FUNCTION_NAME_STRING_CHECKED(UAudioInsightsQuerySubsystem, FindSignalFlowAtTime);

	if (!RequireAudioInsightsAvailable(FunctionName) || !RequireDeviceIdInRange(FunctionName, Filter.DeviceId) || !RequireAnalysisActive(FunctionName) || !RequireCachedData(FunctionName) || !RequireTimeInCache(FunctionName, Time))
	{
		return {};
	}

	return UE::Audio::Insights::Queries::FindSignalFlowAtTime(Filter, Time);
}

void UAudioInsightsQuerySubsystem::RaiseQueryError(const TCHAR* InFunctionName, const FString& InReason)
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	UKismetSystemLibrary::RaiseScriptError(MakeQueryError(InFunctionName, InReason));
}

bool UAudioInsightsQuerySubsystem::RequireAudioInsightsAvailable(const TCHAR* InFunctionName) const
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	if (!IsAudioInsightsAvailable())
	{
		RaiseQueryError(InFunctionName, UnavailableReason);

		return false;
	}

	return true;
}

bool UAudioInsightsQuerySubsystem::RequireAnalysisActive(const TCHAR* InFunctionName) const
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	if (!RequireAudioInsightsAvailable(InFunctionName))
	{
		return false;
	}

	if (!IsAnalysisActive())
	{
		RaiseQueryError(InFunctionName, NotRunningReason);

		return false;
	}

	return true;
}

bool UAudioInsightsQuerySubsystem::RequireKnownDevice(const TCHAR* InFunctionName, const int64 InDeviceId) const
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	if (!UE::Audio::Insights::Queries::IsKnownAudioDevice(InDeviceId))
	{
		RaiseUnknownDeviceError(InFunctionName, InDeviceId);

		return false;
	}

	return true;
}

bool UAudioInsightsQuerySubsystem::RequireDeviceIdInRange(const TCHAR* InFunctionName, const int64 InDeviceId) const
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	if (!UE::Audio::Insights::Queries::IsAudioDeviceIdInRange(InDeviceId))
	{
		RaiseUnknownDeviceError(InFunctionName, InDeviceId);

		return false;
	}

	return true;
}

bool UAudioInsightsQuerySubsystem::RequireTimeRange(const TCHAR* InFunctionName, const double InStartTime, const double InEndTime) const
{
	if (InStartTime > InEndTime)
	{
		RaiseQueryError(InFunctionName, FString::Printf(TEXT("StartTime (%g) must not be later than EndTime (%g)."), InStartTime, InEndTime));

		return false;
	}

	return true;
}

void UAudioInsightsQuerySubsystem::OnAnalysisStarting(const double InTimestamp)
{
	++AnalysisGeneration;
}

bool UAudioInsightsQuerySubsystem::TickPendingStart(float InDeltaTime)
{
	using namespace UE::Audio::Insights::QuerySubsystemPrivate;

	check(PendingStart);

	FString Error;
	
	if (AnalysisGeneration.load() == PendingStartGeneration)
	{
		if (!IsAnalysisActive())
		{
			Error = TEXT("Trace analysis stopped before it began.");
		}
		else if (PendingStart->IsCanceled())
		{
			Error = TEXT("Canceled.");
		}
		else if (FPlatformTime::Seconds() - PendingStartRequestTime > StartTimeoutSeconds)
		{
			Error = FString::Printf(TEXT("Trace analysis did not begin within %.0f seconds."), StartTimeoutSeconds);
		}
		else
		{
			return true;
		}
	}

	UAsyncFunctionResultVoid* const Result = PendingStart;
	
	PendingStart = nullptr;
	PendingStartTickerHandle.Reset();

	if (Error.IsEmpty())
	{
		Result->SetCompleted();
	}
	else
	{
		Result->SetError(MakeQueryError(GetStartAnalysisName(), Error));
	}

	return false;
}
