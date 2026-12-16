// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "IMediaEventSink.h"
#include "IMediaPlayerFactory.h"
#include "IMediaTracks.h"
#include "MediaHelpers.h"
#include "MediaPlayerTestFakes.h"
#include "UObject/NameTypes.h"

// Factories are ranked as an open picks them: highest score first, equal scores by name, negative scores and
// factories for other platforms at 0.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaUtilsRankPlayerFactoriesTest, "Media.Utils.Contract.Helpers.RankPlayerFactoriesOrdersByScoreThenName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaUtilsRankPlayerFactoriesTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;

	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	const FString Scheme = TEXT("utils-rank://");
	FFakePlayerFactory& NameB = Rig.AddFactory(FName("UtilsRankB"), Scheme, 50);
	FFakePlayerFactory& High = Rig.AddFactory(FName("UtilsRankHigh"), Scheme, 80);
	FFakePlayerFactory& NameA = Rig.AddFactory(FName("UtilsRankA"), Scheme, 50);
	FFakePlayerFactory& Negative = Rig.AddFactory(FName("UtilsRankNegative"), Scheme, -5);
	FFakePlayerFactory& OtherPlatform = Rig.AddFactory(FName("UtilsRankOtherPlatform"), Scheme, 90);
	OtherPlatform.Platforms = { TEXT("NoSuchPlatform") };

	const TArray<MediaUtils::FMediaPlayerFactoryPlayability> Ranked = MediaUtils::RankPlayerFactories(Rig.GetMediaModule(), Scheme + TEXT("clip"), nullptr, true);
	auto IndexOf = [&Ranked](const IMediaPlayerFactory& Factory)
	{
		return Ranked.IndexOfByPredicate([&Factory](const MediaUtils::FMediaPlayerFactoryPlayability& Entry) { return Entry.Factory == &Factory; });
	};

	const int32 HighIndex = IndexOf(High);
	const int32 AIndex = IndexOf(NameA);
	const int32 BIndex = IndexOf(NameB);
	const int32 NegativeIndex = IndexOf(Negative);
	const int32 OtherIndex = IndexOf(OtherPlatform);
	if (!TestTrue(TEXT("Every registered factory is ranked"), HighIndex != INDEX_NONE && AIndex != INDEX_NONE && BIndex != INDEX_NONE && NegativeIndex != INDEX_NONE && OtherIndex != INDEX_NONE))
	{
		return false;
	}
	TestEqual(TEXT("The best score is first"), HighIndex, 0);
	TestTrue(TEXT("Equal scores are ordered by player name"), AIndex < BIndex);
	TestTrue(TEXT("A higher score ranks before a lower one"), HighIndex < AIndex);
	TestEqual(TEXT("The best score is reported"), Ranked[HighIndex].ConfidenceScore, 80);
	TestEqual(TEXT("A negative score is reported as 0"), Ranked[NegativeIndex].ConfidenceScore, 0);
	TestTrue(TEXT("A factory with a score of 0 ranks after any that can play"), NegativeIndex > BIndex);
	TestFalse(TEXT("A factory for another platform is marked unsupported"), Ranked[OtherIndex].bSupportsRunningPlatform);
	TestEqual(TEXT("A factory for another platform scores 0 whatever it would answer"), Ranked[OtherIndex].ConfidenceScore, 0);
	TestTrue(TEXT("The running platform is supported by the other factories"), Ranked[HighIndex].bSupportsRunningPlatform);

	const TArray<MediaUtils::FMediaPlayerFactoryPlayability> NoMatch = MediaUtils::RankPlayerFactories(Rig.GetMediaModule(), TEXT("utils-other://clip"), nullptr, false);
	const int32 HighNoMatch = NoMatch.IndexOfByPredicate([&High](const MediaUtils::FMediaPlayerFactoryPlayability& Entry) { return Entry.Factory == &High; });
	if (TestTrue(TEXT("A factory that cannot play the URL is still listed"), HighNoMatch != INDEX_NONE))
	{
		TestEqual(TEXT("A factory that cannot play the URL scores 0"), NoMatch[HighNoMatch].ConfidenceScore, 0);
	}
	return true;
}

// Events, states and track types have distinct names that match the enumerators, as logs and tests rely on.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaUtilsEnumToStringTest, "Media.Utils.Contract.Helpers.EnumNamesMatchEnumerators", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaUtilsEnumToStringTest::RunTest(const FString& Parameters)
{
	const TPair<EMediaEvent, const TCHAR*> Events[] = {
		{ EMediaEvent::MediaBuffering, TEXT("MediaBuffering") },
		{ EMediaEvent::MediaBufferingComplete, TEXT("MediaBufferingComplete") },
		{ EMediaEvent::MediaClosed, TEXT("MediaClosed") },
		{ EMediaEvent::MediaConnecting, TEXT("MediaConnecting") },
		{ EMediaEvent::MediaOpened, TEXT("MediaOpened") },
		{ EMediaEvent::MediaOpenFailed, TEXT("MediaOpenFailed") },
		{ EMediaEvent::PlaybackEndReached, TEXT("PlaybackEndReached") },
		{ EMediaEvent::PlaybackResumed, TEXT("PlaybackResumed") },
		{ EMediaEvent::PlaybackSuspended, TEXT("PlaybackSuspended") },
		{ EMediaEvent::SeekCompleted, TEXT("SeekCompleted") },
		{ EMediaEvent::TracksChanged, TEXT("TracksChanged") },
		{ EMediaEvent::MetadataChanged, TEXT("MetadataChanged") },
		{ EMediaEvent::Internal_PurgeVideoSamplesHint, TEXT("Internal: PurgeVideoSamplesHint") },
		{ EMediaEvent::Internal_VideoSamplesAvailable, TEXT("Internal: VideoSamplesAvailable") },
		{ EMediaEvent::Internal_VideoSamplesUnavailable, TEXT("Internal: VideoSamplesUnavailable") },
		{ EMediaEvent::Internal_AudioSamplesAvailable, TEXT("Internal: AudioSamplesAvailable") },
		{ EMediaEvent::Internal_AudioSamplesUnavailable, TEXT("Internal: AudioSamplesUnavailable") },
		{ EMediaEvent::Internal_RequestVideoSampleRefresh, TEXT("Internal: RequestVideoSampleRefresh") },
	};
	for (const TPair<EMediaEvent, const TCHAR*>& Event : Events)
	{
		TestEqual(*FString::Printf(TEXT("Event name %s"), Event.Value), MediaUtils::EventToString(Event.Key), FString(Event.Value));
	}
	TestEqual(TEXT("An event value outside the enumeration is Unknown"), MediaUtils::EventToString(static_cast<EMediaEvent>(250)), FString(TEXT("Unknown")));

	const TPair<EMediaState, const TCHAR*> States[] = {
		{ EMediaState::Closed, TEXT("Closed") },
		{ EMediaState::Error, TEXT("Error") },
		{ EMediaState::Paused, TEXT("Paused") },
		{ EMediaState::Playing, TEXT("Playing") },
		{ EMediaState::Preparing, TEXT("Preparing") },
		{ EMediaState::Stopped, TEXT("Stopped") },
	};
	for (const TPair<EMediaState, const TCHAR*>& State : States)
	{
		TestEqual(*FString::Printf(TEXT("State name %s"), State.Value), MediaUtils::StateToString(State.Key), FString(State.Value));
	}

	const EMediaTrackType TrackTypes[] = {
		EMediaTrackType::Audio, EMediaTrackType::Caption, EMediaTrackType::Metadata, EMediaTrackType::Script,
		EMediaTrackType::Subtitle, EMediaTrackType::Text, EMediaTrackType::Video,
	};
	TSet<FString> TrackTypeNames;
	for (EMediaTrackType TrackType : TrackTypes)
	{
		const FString Name = MediaUtils::TrackTypeToString(TrackType);
		TestFalse(TEXT("A track type has a name"), Name.IsEmpty());
		TestFalse(*FString::Printf(TEXT("Track type name %s is not Unknown"), *Name), Name.Equals(TEXT("Unknown")));
		TrackTypeNames.Add(Name);
	}
	TestEqual(TEXT("Track type names are distinct"), TrackTypeNames.Num(), static_cast<int32>(UE_ARRAY_COUNT(TrackTypes)));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
