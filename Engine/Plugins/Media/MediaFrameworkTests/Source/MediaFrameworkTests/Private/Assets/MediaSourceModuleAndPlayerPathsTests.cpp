// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "FileMediaSource.h"
#include "HAL/FileManager.h"
#include "IMediaAssetsModule.h"
#include "Math/Interval.h"
#include "Math/Range.h"
#include "MediaPlayer.h"
#include "MediaPlayerTestFakes.h"
#include "MediaPlaylist.h"
#include "MediaSoundComponent.h"
#include "MediaSource.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SelfRegisteringExec.h"
#include "Misc/Timespan.h"
#include "Modules/ModuleManager.h"
#include "StreamMediaSource.h"
#include "TimeSynchronizableMediaSource.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace UE::MediaFrameworkTests::SourceModulePaths
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

using namespace UE::MediaTestSupport;


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSourceTypedOptionsTest, "Media.Assets.Contract.SourceOptions.TypedOptionsOnlyAnswerTheirOwnType", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaSourceTypedOptionsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UStreamMediaSource> Source(NewObject<UStreamMediaSource>(GetTransientPackage()));
	const FName BoolKey(TEXT("SourceOptionBool"));
	const FName DoubleKey(TEXT("SourceOptionDouble"));
	const FName FloatKey(TEXT("SourceOptionFloat"));
	const FName IntKey(TEXT("SourceOptionInt"));
	const FName StringKey(TEXT("SourceOptionString"));
	const FName MissingKey(TEXT("SourceOptionMissing"));

	Source->SetMediaOptionBool(BoolKey, true);
	Source->SetMediaOptionDouble(DoubleKey, 2.25);
	Source->SetMediaOptionFloat(FloatKey, 0.5f);
	Source->SetMediaOptionInt64(IntKey, -9000000000LL);
	Source->SetMediaOptionString(StringKey, TEXT("value"));

	TestTrue(TEXT("A bool option reads back"), Source->GetMediaOption(BoolKey, false));
	TestEqual(TEXT("A double option reads back"), Source->GetMediaOption(DoubleKey, 0.0), 2.25);
	TestEqual(TEXT("A float option is stored as a double"), Source->GetMediaOption(FloatKey, 0.0), 0.5);
	TestEqual(TEXT("A 64-bit option keeps its full value"), Source->GetMediaOption(IntKey, (int64)0), -9000000000LL);
	TestEqual(TEXT("A string option reads back"), Source->GetMediaOption(StringKey, FString()), FString(TEXT("value")));

	// A getter of another type does not convert: it returns the caller's default.
	TestEqual(TEXT("A bool option is not a double"), Source->GetMediaOption(BoolKey, 7.0), 7.0);
	TestEqual(TEXT("A double option is not an integer"), Source->GetMediaOption(DoubleKey, (int64)5), (int64)5);
	TestFalse(TEXT("An integer option is not a bool"), Source->GetMediaOption(IntKey, false));
	TestEqual(TEXT("An integer option is not a string"), Source->GetMediaOption(IntKey, FString(TEXT("default"))), FString(TEXT("default")));
	TestEqual(TEXT("Text options always give the default"), Source->GetMediaOption(StringKey, FText::FromString(TEXT("text"))).ToString(), FString(TEXT("text")));
	TestFalse(TEXT("Data container options always give the default"), Source->GetMediaOption(StringKey, TSharedPtr<IMediaOptions::FDataContainer, ESPMode::ThreadSafe>()).IsValid());
	TestEqual(TEXT("A missing option gives the default"), Source->GetMediaOption(MissingKey, (int64)42), (int64)42);

	TestTrue(TEXT("A set option is present"), Source->HasMediaOption(StringKey));
	TestFalse(TEXT("A missing option is absent"), Source->HasMediaOption(MissingKey));

	// Setting a key again replaces both value and type.
	Source->SetMediaOptionString(BoolKey, TEXT("now a string"));
	TestTrue(TEXT("The replaced option is no longer a bool"), Source->GetMediaOption(BoolKey, true));
	TestFalse(TEXT("The replaced option gives the bool default"), Source->GetMediaOption(BoolKey, false));
	TestEqual(TEXT("The replaced option is a string"), Source->GetMediaOption(BoolKey, FString()), FString(TEXT("now a string")));
	TestTrue(TEXT("The options object is the source"), Source->ToUObject() == Source.Get());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSourceTimeSyncOptionsTest, "Media.Assets.Contract.SourceOptions.TimeSynchronizableOptionsComeFromProperties", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaSourceTimeSyncOptionsTest::RunTest(const FString& Parameters)
{
	// The class is abstract; its option logic is tested on a direct instance.
	TStrongObjectPtr<UTimeSynchronizableMediaSource> Source;
	{
		FScopedAllowAbstractClassAllocation AllowAbstract;
		Source.Reset(NewObject<UTimeSynchronizableMediaSource>(GetTransientPackage()));
	}
	if (!TestNotNull(TEXT("A source is created"), Source.Get()))
	{
		return false;
	}

	TestFalse(TEXT("Time synchronization is off by default"), Source->GetMediaOption(TimeSynchronizableMedia::UseTimeSynchronizatioOption, true));
	TestTrue(TEXT("Input format detection is on by default"), Source->GetMediaOption(TimeSynchronizableMedia::AutoDetect, false));
	TestEqual(TEXT("No frame delay by default"), Source->GetMediaOption(TimeSynchronizableMedia::FrameDelay, (int64)-1), (int64)0);
	TestEqual(TEXT("No time delay by default"), Source->GetMediaOption(TimeSynchronizableMedia::TimeDelay, -1.0), 0.0);

	Source->bUseTimeSynchronization = true;
	Source->bAutoDetectInput = false;
	Source->TimeDelay = 0.25;
	Source->FrameDelay = 3;
	TestTrue(TEXT("Time synchronization follows the property"), Source->GetMediaOption(TimeSynchronizableMedia::UseTimeSynchronizatioOption, false));
	TestFalse(TEXT("Input detection follows the property"), Source->GetMediaOption(TimeSynchronizableMedia::AutoDetect, true));
	TestEqual(TEXT("The time delay follows the property"), Source->GetMediaOption(TimeSynchronizableMedia::TimeDelay, 0.0), 0.25);
	TestEqual(TEXT("The frame delay follows the property"), Source->GetMediaOption(TimeSynchronizableMedia::FrameDelay, (int64)0), (int64)3);

	// The frame delay is limited to the 0..4 range the editor allows.
	Source->FrameDelay = 9;
	TestEqual(TEXT("A large frame delay is clamped to 4"), Source->GetMediaOption(TimeSynchronizableMedia::FrameDelay, (int64)0), (int64)4);
	Source->FrameDelay = -2;
	TestEqual(TEXT("A negative frame delay is clamped to 0"), Source->GetMediaOption(TimeSynchronizableMedia::FrameDelay, (int64)7), (int64)0);

	TestTrue(TEXT("The time synchronization option is always present"), Source->HasMediaOption(TimeSynchronizableMedia::UseTimeSynchronizatioOption));
	TestTrue(TEXT("The frame delay option is always present"), Source->HasMediaOption(TimeSynchronizableMedia::FrameDelay));
	TestTrue(TEXT("The time delay option is always present"), Source->HasMediaOption(TimeSynchronizableMedia::TimeDelay));
	TestTrue(TEXT("The input detection option is always present"), Source->HasMediaOption(TimeSynchronizableMedia::AutoDetect));

	// Other keys fall through to the generic option map.
	const FName Custom(TEXT("TimeSyncCustomOption"));
	TestFalse(TEXT("An unknown key is absent"), Source->HasMediaOption(Custom));
	Source->SetMediaOptionBool(Custom, true);
	Source->SetMediaOptionString(FName(TEXT("TimeSyncCustomString")), TEXT("abc"));
	Source->SetMediaOptionInt64(FName(TEXT("TimeSyncCustomInt")), 11);
	Source->SetMediaOptionDouble(FName(TEXT("TimeSyncCustomDouble")), 1.5);
	TestTrue(TEXT("A custom key is present"), Source->HasMediaOption(Custom));
	TestTrue(TEXT("A custom bool comes from the map"), Source->GetMediaOption(Custom, false));
	TestEqual(TEXT("A custom string comes from the map"), Source->GetMediaOption(FName(TEXT("TimeSyncCustomString")), FString()), FString(TEXT("abc")));
	TestEqual(TEXT("A custom integer comes from the map"), Source->GetMediaOption(FName(TEXT("TimeSyncCustomInt")), (int64)0), (int64)11);
	TestEqual(TEXT("A custom double comes from the map"), Source->GetMediaOption(FName(TEXT("TimeSyncCustomDouble")), 0.0), 1.5);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSourceSpawnForStringTest, "Media.Assets.Contract.SourceOptions.SpawnForStringPicksTheSourceType", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaSourceSpawnForStringTest::RunTest(const FString& Parameters)
{
	UPackage* Outer = GetTransientPackage();

	// Anything with a scheme becomes a stream source.
	UMediaSource* Stream = UMediaSource::SpawnMediaSourceForString(TEXT("spawn-test://host/clip"), Outer);
	TestTrue(TEXT("A URL becomes a stream source"), Cast<UStreamMediaSource>(Stream) != nullptr);
	TestEqual(TEXT("The stream source keeps the URL"), Stream ? Stream->GetUrl() : FString(), FString(TEXT("spawn-test://host/clip")));

	// A path whose extension has no spawner gives nothing.
	TestNull(TEXT("An unknown extension gives nothing"), UMediaSource::SpawnMediaSourceForString(TEXT("clip.spawnunknown"), Outer));

	// A registered extension uses its delegate, until it is unregistered.
	int32 NumSpawned = 0;
	UMediaSource::RegisterSpawnFromFileExtension(TEXT("spawntestext"), FMediaSourceSpawnDelegate::CreateLambda([&NumSpawned](const FString& InPath, UObject* InOuter) -> UMediaSource*
	{
		++NumSpawned;
		UStreamMediaSource* Spawned = NewObject<UStreamMediaSource>(InOuter);
		Spawned->StreamUrl = FString(TEXT("spawned://")) + InPath;
		return Spawned;
	}));
	UMediaSource* Custom = UMediaSource::SpawnMediaSourceForString(TEXT("folder/clip.spawntestext"), Outer);
	TestEqual(TEXT("The registered delegate runs once"), NumSpawned, 1);
	TestEqual(TEXT("The delegate's source is returned"), Custom ? Custom->GetUrl() : FString(), FString(TEXT("spawned://folder/clip.spawntestext")));
	UMediaSource::UnregisterSpawnFromFileExtension(TEXT("spawntestext"));
	TestNull(TEXT("An unregistered extension gives nothing"), UMediaSource::SpawnMediaSourceForString(TEXT("folder/clip.spawntestext"), Outer));
	TestEqual(TEXT("The unregistered delegate does not run"), NumSpawned, 1);

	// The media assets module spawns file sources for movie files; a file that exists is accepted.
	const FString Directory = FPaths::AutomationTransientDir() / TEXT("MediaSourceSpawn");
	const FString FilePath = Directory / TEXT("spawn_clip.mp4");
	TestTrue(TEXT("The fixture file is written"), FFileHelper::SaveStringToFile(TEXT("not a real movie"), *FilePath));
	UMediaSource* File = UMediaSource::SpawnMediaSourceForString(FilePath, Outer);
	TestTrue(TEXT("An existing .mp4 becomes a file source"), Cast<UFileMediaSource>(File) != nullptr);
	TestTrue(TEXT("The file source points at the file"), File != nullptr && File->GetUrl().StartsWith(TEXT("file://")) && File->GetUrl().EndsWith(TEXT("spawn_clip.mp4")));

	// A missing file fails validation and gives nothing.
	AddExpectedError(TEXT("Media source failed validation"), EAutomationExpectedErrorFlags::Contains, 1);
	TestNull(TEXT("A missing .mp4 gives nothing"), UMediaSource::SpawnMediaSourceForString(Directory / TEXT("missing_clip.mp4"), Outer));

	IFileManager::Get().DeleteDirectory(*Directory, false, true);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsModulePlayerFromObjectTest, "Media.Assets.Contract.SubsystemAndModule.PlayerFromObjectAsksDelegatesInOrder", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaAssetsModulePlayerFromObjectTest::RunTest(const FString& Parameters)
{
	IMediaAssetsModule* Module = FModuleManager::LoadModulePtr<IMediaAssetsModule>("MediaAssets");
	if (!TestNotNull(TEXT("The media assets module is loaded"), Module))
	{
		return false;
	}

	TStrongObjectPtr<UMediaPlayer> Player(NewObject<UMediaPlayer>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlaylist> Owner(NewObject<UMediaPlaylist>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlaylist> Proxy(NewObject<UMediaPlaylist>(GetTransientPackage()));
	UObject* const OwnerObject = Owner.Get();
	UObject* const ProxyObject = Proxy.Get();
	UMediaPlayer* const PlayerObject = Player.Get();

	int32 NumFirstCalls = 0;
	const int32 FirstId = Module->RegisterGetPlayerFromObject(IMediaAssetsModule::FOnGetPlayerFromObject::CreateLambda([&NumFirstCalls](UObject* InObject, UObject*& OutProxy) -> UMediaPlayer*
	{
		++NumFirstCalls;
		return nullptr;
	}));
	const int32 SecondId = Module->RegisterGetPlayerFromObject(IMediaAssetsModule::FOnGetPlayerFromObject::CreateLambda([OwnerObject, ProxyObject, PlayerObject](UObject* InObject, UObject*& OutProxy) -> UMediaPlayer*
	{
		if (InObject != OwnerObject)
		{
			return nullptr;
		}
		OutProxy = ProxyObject;
		return PlayerObject;
	}));
	TestEqual(TEXT("Delegate IDs are handed out in order"), SecondId, FirstId + 1);

	UObject* OutProxy = PlayerObject;
	TestTrue(TEXT("The delegate that knows the object answers"), Module->GetPlayerFromObject(OwnerObject, OutProxy) == PlayerObject);
	TestTrue(TEXT("Its proxy is returned"), OutProxy == ProxyObject);
	TestEqual(TEXT("The earlier delegate is asked first"), NumFirstCalls, 1);

	TestNull(TEXT("An unknown object has no player"), Module->GetPlayerFromObject(ProxyObject, OutProxy));
	TestNull(TEXT("And no proxy"), OutProxy);

	Module->UnregisterGetPlayerFromObject(SecondId);
	TestNull(TEXT("An unregistered delegate is not asked"), Module->GetPlayerFromObject(OwnerObject, OutProxy));
	Module->UnregisterGetPlayerFromObject(FirstId);
	const int32 BeforeCalls = NumFirstCalls;
	Module->GetPlayerFromObject(OwnerObject, OutProxy);
	TestEqual(TEXT("A second unregistered delegate is not asked"), NumFirstCalls, BeforeCalls);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsModuleStateEventTest, "Media.Assets.Contract.SubsystemAndModule.StateChangeEventReachesListeners", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaAssetsModuleStateEventTest::RunTest(const FString& Parameters)
{
	IMediaAssetsModule* Module = FModuleManager::LoadModulePtr<IMediaAssetsModule>("MediaAssets");
	if (!TestNotNull(TEXT("The media assets module is loaded"), Module))
	{
		return false;
	}

	TArray<FString> ReceivedPaths;
	uint8 ReceivedState = 0;
	bool bReceivedRemote = false;
	int32 NumCalls = 0;
	const FDelegateHandle Handle = Module->RegisterOnMediaStateChangedEvent(IMediaAssetsModule::FMediaStateChangedDelegate::FDelegate::CreateLambda(
		[&](const TArray<FString>& InPaths, uint8 InState, bool bInRemote)
		{
			ReceivedPaths = InPaths;
			ReceivedState = InState;
			bReceivedRemote = bInRemote;
			++NumCalls;
		}));
	TestTrue(TEXT("Registration gives a valid handle"), Handle.IsValid());

	const TArray<FString> Paths = { TEXT("/Game/Level.Level:PersistentLevel.Plate_1"), TEXT("/Game/Level.Level:PersistentLevel.Plate_2") };
	Module->BroadcastOnMediaStateChangedEvent(Paths, 3, true);
	TestEqual(TEXT("The listener is called once"), NumCalls, 1);
	TestTrue(TEXT("The actor paths arrive"), ReceivedPaths == Paths);
	TestEqual(TEXT("The state arrives"), (int32)ReceivedState, 3);
	TestTrue(TEXT("The remote flag arrives"), bReceivedRemote);

	Module->UnregisterOnMediaStateChangedEvent(Handle);
	Module->BroadcastOnMediaStateChangedEvent(Paths, 1, false);
	TestEqual(TEXT("An unregistered listener is not called"), NumCalls, 1);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsModuleExecTest, "Media.Assets.Contract.SubsystemAndModule.MediaConsoleCommandPausesAndPlays", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaAssetsModuleExecTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.AddFactory(FName("ModuleExecPlayer"), TEXT("module-exec://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(true);
	TestTrue(TEXT("The media opens"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("module-exec://clip"))));
	Rig.Tick(2);
	TestTrue(TEXT("The media plays on open"), MediaPlayer->IsPlaying());

	// "MEDIA PAUSE" and "MEDIA PLAY" act on every media player.
	TestTrue(TEXT("MEDIA PAUSE is handled"), FSelfRegisteringExec::StaticExec(nullptr, TEXT("MEDIA PAUSE"), *GLog));
	Rig.Tick(2);
	TestTrue(TEXT("The player is paused"), MediaPlayer->IsPaused());
	TestTrue(TEXT("MEDIA PLAY is handled"), FSelfRegisteringExec::StaticExec(nullptr, TEXT("MEDIA PLAY"), *GLog));
	Rig.Tick(2);
	TestTrue(TEXT("The player plays again"), MediaPlayer->IsPlaying());

	// An unknown sub-command is still consumed by the media command and changes nothing.
	TestTrue(TEXT("MEDIA with another word is handled"), FSelfRegisteringExec::StaticExec(nullptr, TEXT("MEDIA REWINDTEST"), *GLog));
	Rig.Tick(1);
	TestTrue(TEXT("The player keeps playing"), MediaPlayer->IsPlaying());
	MediaPlayer->Close();
	Rig.Tick(1);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerOpenUrlFileTest, "Media.Assets.Contract.PlayerPaths2.OpenUrlBuildsAPlaylistAndNamesTheMedia", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaPlayerOpenUrlFileTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("PathsOpenUrlPlayer"), TEXT("paths-openurl://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(false);
	TestEqual(TEXT("The description names the class"), MediaPlayer->GetDesc(), FString(TEXT("UMediaPlayer")));
	TestTrue(TEXT("No media name before an open"), MediaPlayer->GetMediaName().IsEmpty());

	TestTrue(TEXT("OpenUrl opens a playable URL"), MediaPlayer->OpenUrl(TEXT("paths-openurl://media/intro_clip.mp4")));
	Rig.Tick(2);
	TestNotNull(TEXT("OpenUrl creates a play list"), MediaPlayer->GetPlaylist());
	TestEqual(TEXT("The play list holds the URL"), MediaPlayer->GetPlaylist() ? MediaPlayer->GetPlaylist()->Num() : 0, 1);
	TestEqual(TEXT("The URL is open"), MediaPlayer->GetUrl(), FString(TEXT("paths-openurl://media/intro_clip.mp4")));
	TestEqual(TEXT("The media name is the base file name"), MediaPlayer->GetMediaName().ToString(), FString(TEXT("intro_clip")));
	TestFalse(TEXT("Not closed once open"), MediaPlayer->IsClosed());
	TestFalse(TEXT("Not preparing once open"), MediaPlayer->IsPreparing());
	TestFalse(TEXT("Not connecting"), MediaPlayer->IsConnecting());
	TestFalse(TEXT("Not buffering"), MediaPlayer->IsBuffering());

	// OpenUrl and OpenFile close the current media first, and fail on an empty location.
	TestFalse(TEXT("OpenUrl rejects an empty URL"), MediaPlayer->OpenUrl(FString()));
	Rig.Tick(1);
	TestTrue(TEXT("The previous media was closed"), MediaPlayer->GetUrl().IsEmpty());
	TestFalse(TEXT("OpenFile rejects an empty path"), MediaPlayer->OpenFile(FString()));
	TestEqual(TEXT("Only the first open created a native player"), Factory.NumCreatePlayerCalls, 1);

	// CanPlaySource asks the factories, after the source validates.
	TestFalse(TEXT("No source cannot play"), MediaPlayer->CanPlaySource(nullptr));
	TestFalse(TEXT("An invalid source cannot play"), MediaPlayer->CanPlaySource(Rig.MakeSource(FString())));
	TestTrue(TEXT("A source a factory accepts can play"), MediaPlayer->CanPlaySource(Rig.MakeSource(TEXT("paths-openurl://other"))));
	TestFalse(TEXT("A source no factory accepts cannot play"), MediaPlayer->CanPlaySource(Rig.MakeSource(TEXT("paths-nobody://other"))));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerControlsDefaultsTest, "Media.Assets.Contract.PlayerPaths2.ControlQueriesReflectTheNativePlayer", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaPlayerControlsDefaultsTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("PathsControlsPlayer"), TEXT("paths-controls://"));
	Factory.PlayerConfig.Duration = FTimespan::FromSeconds(8.0);
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(true);

	// Before an open every query is neutral.
	TestFalse(TEXT("Cannot pause without media"), MediaPlayer->CanPause());
	TestFalse(TEXT("Cannot seek without media"), MediaPlayer->SupportsSeeking());
	TestFalse(TEXT("Cannot scrub without media"), MediaPlayer->SupportsScrubbing());
	TestFalse(TEXT("No sync playback without media"), MediaPlayer->SupportsSyncPlayback());
	TestFalse(TEXT("No range control without media"), MediaPlayer->SupportsPlaybackTimeRange());
	TestFalse(TEXT("No native volume without media"), MediaPlayer->SetNativeVolume(0.5f));
	TestFalse(TEXT("No sync time without media"), MediaPlayer->SetSyncTime(FTimespan::Zero(), FTimespan::Zero(), EMediaSyncTimeBPOp::Start, FMediaSyncBPParams()));
	TestTrue(TEXT("Sync state is inactive without media"), MediaPlayer->GetSyncPlaybackState() == EMediaSyncPlaybackBPState::Inactive);
	TestTrue(TEXT("No view rotation without media"), MediaPlayer->GetViewRotation().Equals(FRotator::ZeroRotator));

	TestTrue(TEXT("The media opens"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("paths-controls://clip"))));
	Rig.Tick(2);
	TestTrue(TEXT("Playing"), MediaPlayer->IsPlaying());
	TestTrue(TEXT("A playing player can pause"), MediaPlayer->CanPause());
	TestTrue(TEXT("An open player can seek"), MediaPlayer->SupportsSeeking());
	TestTrue(TEXT("An open player can scrub"), MediaPlayer->SupportsScrubbing());

	// The native player has no range, sync or volume support, so the interface defaults answer.
	TestFalse(TEXT("The player does not control its range"), MediaPlayer->SupportsPlaybackTimeRange());
	const TRange<FTimespan> Total = MediaPlayer->GetPlaybackTimeRange(EMediaTimeRangeType::Absolute);
	TestTrue(TEXT("The absolute range is zero to the duration"), Total == TRange<FTimespan>(FTimespan::Zero(), FTimespan::FromSeconds(8.0)));
	const FFloatInterval Interval = MediaPlayer->GetPlaybackTimeRange(EMediaTimeRangeBPType::Absolute);
	TestEqual(TEXT("The blueprint range starts at zero"), Interval.Min, 0.0f);
	TestEqual(TEXT("The blueprint range ends at the duration"), Interval.Max, 8.0f);
	TestFalse(TEXT("Setting a range is refused"), MediaPlayer->SetPlaybackTimeRange(FFloatInterval(1.0f, 2.0f)));
	TestFalse(TEXT("Sync playback is not supported"), MediaPlayer->SupportsSyncPlayback());
	TestFalse(TEXT("A sync time is refused"), MediaPlayer->SetSyncTime(FTimespan::FromSeconds(1.0), FTimespan::FromSeconds(1.0), EMediaSyncTimeBPOp::Start, FMediaSyncBPParams()));
	TestTrue(TEXT("Sync state stays inactive"), MediaPlayer->GetSyncPlaybackState() == EMediaSyncPlaybackBPState::Inactive);
	TestFalse(TEXT("Native volume is not supported"), MediaPlayer->SetNativeVolume(0.5f));
	TestTrue(TEXT("No view rotation"), MediaPlayer->GetViewRotation().Equals(FRotator::ZeroRotator));
	TestFalse(TEXT("No video time code"), MediaPlayer->GetVideoTimecode().IsSet());
	TestFalse(TEXT("No track duration"), MediaPlayer->GetTrackDuration(EMediaPlayerTrack::Video, 0).IsSet());
	const FFloatRange Rates = MediaPlayer->GetVideoTrackFrameRates(0, 0);
	TestTrue(TEXT("The video frame rate comes from the track format"), Rates.HasLowerBound() && FMath::IsNearlyEqual(Rates.GetLowerBoundValue(), 30.0f));
	MediaPlayer->SetMediaOptions(Rig.MakeSource(TEXT("paths-controls://options")));
	MediaPlayer->Close();
	Rig.Tick(1);
	return true;
}


#if WITH_EDITOR // PausePIE and ResumePIE exist only in editor builds
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerPieTest, "Media.Assets.Contract.PlayerPaths2.PieSuspendResumesOnlyWhatWasPlaying", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaPlayerPieTest::RunTest(const FString& Parameters)
{
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	Rig.AddFactory(FName("PathsPiePlayer"), TEXT("paths-pie://"));
	UMediaPlayer* Playing = Rig.CreateMediaPlayer(true);
	UMediaPlayer* Paused = Rig.CreateMediaPlayer(false);
	TestTrue(TEXT("The first media opens"), Playing->OpenSource(Rig.MakeSource(TEXT("paths-pie://a"))));
	TestTrue(TEXT("The second media opens"), Paused->OpenSource(Rig.MakeSource(TEXT("paths-pie://b"))));
	Rig.Tick(2);
	TestTrue(TEXT("The first player plays"), Playing->IsPlaying());
	TestFalse(TEXT("The second player does not"), Paused->IsPlaying());

	// Ending play in the editor pauses players that were playing; resuming restarts only those.
	Playing->PausePIE();
	Paused->PausePIE();
	Rig.Tick(2);
	TestFalse(TEXT("The playing player is paused"), Playing->IsPlaying());
	TestFalse(TEXT("The paused player stays paused"), Paused->IsPlaying());

	Playing->ResumePIE();
	Paused->ResumePIE();
	Rig.Tick(2);
	TestTrue(TEXT("The player that was playing plays again"), Playing->IsPlaying());
	TestFalse(TEXT("The player that was paused is not started"), Paused->IsPlaying());
	Playing->Close();
	Paused->Close();
	Rig.Tick(1);
	return true;
}
#endif // WITH_EDITOR


// Disabled: the blueprint playback range of a media player with no media hits a check on an unbounded range. Remove this flag when fixed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerRangeWithoutMediaTest, "Media.Assets.Contract.PlayerPaths2.BlueprintRangeWithoutMediaIsMinusOne", UE::MediaFrameworkTests::SourceModulePaths::TestFlags | EAutomationTestFlags::Disabled)
bool FMediaPlayerRangeWithoutMediaTest::RunTest(const FString& Parameters)
{
	// The facade promises "an empty range if there is no open player", and the blueprint version turns an empty range into -1.
	TStrongObjectPtr<UMediaPlayer> MediaPlayer(NewObject<UMediaPlayer>(GetTransientPackage()));
	const FFloatInterval Interval = MediaPlayer->GetPlaybackTimeRange(EMediaTimeRangeBPType::Absolute);
	TestEqual(TEXT("No start without media"), Interval.Min, -1.0f);
	TestEqual(TEXT("No end without media"), Interval.Max, -1.0f);
	return true;
}


#if WITH_EDITOR // SetDefaultMediaPlayer exists only in editor builds
// Media.Assets.Contract.Sound.CpuPathsWithoutAudioDevice covers the player, spectrum and envelope queries without a generator.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSoundDefaultPlayerTest, "Media.Assets.Contract.SoundComponent2.DefaultPlayerBecomesTheCurrentPlayer", UE::MediaFrameworkTests::SourceModulePaths::TestFlags)
bool FMediaSoundDefaultPlayerTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaSoundComponent> Sound(NewObject<UMediaSoundComponent>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlayer> Player(NewObject<UMediaPlayer>(GetTransientPackage()));

	// The editor's default player becomes both the stored and the current player.
	Sound->SetDefaultMediaPlayer(Player.Get());
	TestTrue(TEXT("The default player is the current player"), Sound->GetMediaPlayer() == Player.Get());
	Sound->SetDefaultMediaPlayer(nullptr);
	TestNull(TEXT("The default player can be cleared"), Sound->GetMediaPlayer());
	return true;
}
#endif // WITH_EDITOR

#endif // WITH_DEV_AUTOMATION_TESTS
