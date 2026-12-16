// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "MediaPlayer.h"
#include "MediaPlayerOptions.h"
#include "MediaPlayerTestFakes.h"
#include "MediaSoundComponent.h"
#include "MediaTexture.h"
#include "Misc/Timespan.h"
#include "Sound/SoundAttenuation.h"
#include "StreamMediaSource.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaFrameworkTests::AssetPlayer
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Opens a fake source with the given options and returns the fake player, or null on failure. */
	TSharedPtr<UE::MediaTestSupport::FFakeMediaPlayer, ESPMode::ThreadSafe> OpenWithOptions(FAutomationTestBase& InTest, UE::MediaTestSupport::FPlayerTestRig& InRig,
		UE::MediaTestSupport::FFakePlayerFactory& InFactory, UMediaPlayer* InPlayer, const FString& InUrl, const FMediaPlayerOptions& InOptions)
	{
		if (!InTest.TestTrue(TEXT("The open starts"), InPlayer->OpenSourceWithOptions(InRig.MakeSource(InUrl), InOptions)))
		{
			return nullptr;
		}
		InRig.Tick(2);
		TSharedPtr<UE::MediaTestSupport::FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = InFactory.LastPlayer.Pin();
		InTest.TestTrue(TEXT("The fake player was created"), FakePlayer.IsValid());
		return FakePlayer;
	}
}

// Track and format queries report what the open player has, and nothing before it opens or for tracks it lacks.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlayerTrackInfoTest, "Media.Assets.Contract.Player.TrackInfoComesFromOpenPlayer", UE::MediaFrameworkTests::AssetPlayer::TestFlags)
bool FMediaAssetsPlayerTrackInfoTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsTrackInfoPlayer"), TEXT("assets-trackinfo://"));
	Factory.PlayerConfig.bHasAudioTrack = true;
	Factory.PlayerConfig.VideoDim = FIntPoint(1920, 1080);
	Factory.PlayerConfig.FrameRate = 25.0f;
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ false);

	TestEqual(TEXT("No video track before open"), MediaPlayer->GetNumTracks(EMediaPlayerTrack::Video), 0);
	TestEqual(TEXT("No video size before open"), MediaPlayer->GetVideoTrackDimensions(0, 0), FIntPoint::ZeroValue);

	TestTrue(TEXT("The open starts"), MediaPlayer->OpenSource(Rig.MakeSource(TEXT("assets-trackinfo://clip"))));
	Rig.Tick(2);

	TestEqual(TEXT("One video track"), MediaPlayer->GetNumTracks(EMediaPlayerTrack::Video), 1);
	TestEqual(TEXT("One audio track"), MediaPlayer->GetNumTracks(EMediaPlayerTrack::Audio), 1);
	TestEqual(TEXT("No caption track"), MediaPlayer->GetNumTracks(EMediaPlayerTrack::Caption), 0);
	TestEqual(TEXT("The video track has one format"), MediaPlayer->GetNumTrackFormats(EMediaPlayerTrack::Video, 0), 1);
	TestEqual(TEXT("A missing track has no format"), MediaPlayer->GetNumTrackFormats(EMediaPlayerTrack::Video, 1), 0);
	TestEqual(TEXT("Video size"), MediaPlayer->GetVideoTrackDimensions(0, 0), FIntPoint(1920, 1080));
	TestEqual(TEXT("Video aspect ratio"), MediaPlayer->GetVideoTrackAspectRatio(0, 0), 1920.0f / 1080.0f, 1.0e-5f);
	TestEqual(TEXT("Video frame rate"), MediaPlayer->GetVideoTrackFrameRate(0, 0), 25.0f);
	TestEqual(TEXT("Video type"), MediaPlayer->GetVideoTrackType(0, 0), FString(TEXT("FakeBGRA")));
	TestEqual(TEXT("Audio channels"), MediaPlayer->GetAudioTrackChannels(0, 0), 2);
	TestEqual(TEXT("Audio sample rate"), MediaPlayer->GetAudioTrackSampleRate(0, 0), 48000);
	TestEqual(TEXT("Audio type"), MediaPlayer->GetAudioTrackType(0, 0), FString(TEXT("FakePCM")));
	TestEqual(TEXT("Track language"), MediaPlayer->GetTrackLanguage(EMediaPlayerTrack::Audio, 0), FString(TEXT("und")));
	TestEqual(TEXT("A missing video track has no size"), MediaPlayer->GetVideoTrackDimensions(1, 0), FIntPoint::ZeroValue);
	TestEqual(TEXT("A missing video track has no aspect ratio"), MediaPlayer->GetVideoTrackAspectRatio(1, 0), 0.0f);
	TestEqual(TEXT("A missing audio format has no channels"), MediaPlayer->GetAudioTrackChannels(0, 1), 0);

	MediaPlayer->Close();
	Rig.Tick();
	TestEqual(TEXT("No video track after close"), MediaPlayer->GetNumTracks(EMediaPlayerTrack::Video), 0);
	return true;
}

// The track indices in the open options pick the first tracks; a track the media lacks leaves that type unselected.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlayerTrackOptionsTest, "Media.Assets.Contract.Player.OptionsSelectInitialTracks", UE::MediaFrameworkTests::AssetPlayer::TestFlags)
bool FMediaAssetsPlayerTrackOptionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;
	using namespace UE::MediaFrameworkTests::AssetPlayer;
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsTrackOptionsPlayer"), TEXT("assets-trackoptions://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ false);
	Rig.AddVideoSink(MediaPlayer);

	FMediaPlayerOptions Options;
	Options.TrackSelection = EMediaPlayerOptionTrackSelectMode::UseTrackOptionIndices;
	TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenWithOptions(*this, Rig, Factory, MediaPlayer, TEXT("assets-trackoptions://default"), Options);
	if (!FakePlayer)
	{
		return false;
	}
	TestEqual(TEXT("Default options select the first video track"), MediaPlayer->GetSelectedTrack(EMediaPlayerTrack::Video), 0);
	TestEqual(TEXT("The player has the first video track selected"), FakePlayer->GetSelectedTrack(EMediaTrackType::Video), 0);

	Options.Tracks.Video = INDEX_NONE;
	FakePlayer = OpenWithOptions(*this, Rig, Factory, MediaPlayer, TEXT("assets-trackoptions://novideo"), Options);
	if (!FakePlayer)
	{
		return false;
	}
	TestEqual(TEXT("A video index of none selects no video track"), MediaPlayer->GetSelectedTrack(EMediaPlayerTrack::Video), (int32)INDEX_NONE);
	TestEqual(TEXT("The player has no video track selected"), FakePlayer->GetSelectedTrack(EMediaTrackType::Video), (int32)INDEX_NONE);

	Options.Tracks.Video = 3;
	AddExpectedMessagePlain(TEXT("Media track selection rejected"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	FakePlayer = OpenWithOptions(*this, Rig, Factory, MediaPlayer, TEXT("assets-trackoptions://missing"), Options);
	if (!FakePlayer)
	{
		return false;
	}
	TestEqual(TEXT("A missing video track leaves video unselected"), MediaPlayer->GetSelectedTrack(EMediaPlayerTrack::Video), (int32)INDEX_NONE);
	TestEqual(TEXT("The player has no video track selected"), FakePlayer->GetSelectedTrack(EMediaTrackType::Video), (int32)INDEX_NONE);
	return true;
}

// Play-on-open and loop in the open options win over the player's own settings; the start time is used on play.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlayerPlayOptionsTest, "Media.Assets.Contract.Player.OptionsOverridePlayerSettings", UE::MediaFrameworkTests::AssetPlayer::TestFlags)
bool FMediaAssetsPlayerPlayOptionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;
	using namespace UE::MediaFrameworkTests::AssetPlayer;
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsPlayOptionsPlayer"), TEXT("assets-playoptions://"));

	UMediaPlayer* PlaysOnOpen = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ true);
	PlaysOnOpen->SetLooping(false);
	FMediaPlayerOptions Options;
	Options.PlayOnOpen = EMediaPlayerOptionBooleanOverride::Disabled;
	Options.Loop = EMediaPlayerOptionBooleanOverride::Enabled;
	if (!OpenWithOptions(*this, Rig, Factory, PlaysOnOpen, TEXT("assets-playoptions://paused"), Options))
	{
		return false;
	}
	TestFalse(TEXT("Play-on-open disabled in the options keeps the media paused"), PlaysOnOpen->IsPlaying());
	TestTrue(TEXT("Loop enabled in the options loops the media"), PlaysOnOpen->IsLooping());

	UMediaPlayer* Paused = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ false);
	Options.PlayOnOpen = EMediaPlayerOptionBooleanOverride::Enabled;
	Options.Loop = EMediaPlayerOptionBooleanOverride::Disabled;
	Options.SeekTime = FTimespan::FromSeconds(3.0);
	Options.SeekTimeType = EMediaPlayerOptionSeekTimeType::RelativeToStartTime;
	TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenWithOptions(*this, Rig, Factory, Paused, TEXT("assets-playoptions://playing"), Options);
	if (!FakePlayer)
	{
		return false;
	}
	TestTrue(TEXT("Play-on-open enabled in the options plays the media"), Paused->IsPlaying());
	TestFalse(TEXT("Loop disabled in the options does not loop"), Paused->IsLooping());
	TestTrue(TEXT("The start time in the options is sought on play"), FakePlayer->SeekRequests.Contains(FTimespan::FromSeconds(3.0)));
	return true;
}

// The start time in the open options must also hold when the media opens paused and is played later.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsPlayerStartTimePausedTest, "Media.Assets.Contract.Player.OptionsStartTimeAppliesWhenOpenedPaused", UE::MediaFrameworkTests::AssetPlayer::TestFlags)
bool FMediaAssetsPlayerStartTimePausedTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaTestSupport;
	using namespace UE::MediaFrameworkTests::AssetPlayer;
	FPlayerTestRig Rig(*this);
	if (!Rig.IsReady())
	{
		return false;
	}
	FFakePlayerFactory& Factory = Rig.AddFactory(FName("AssetsStartTimePlayer"), TEXT("assets-starttime://"));
	UMediaPlayer* MediaPlayer = Rig.CreateMediaPlayer(/*bInPlayOnOpen*/ false);

	FMediaPlayerOptions Options;
	Options.PlayOnOpen = EMediaPlayerOptionBooleanOverride::Disabled;
	Options.SeekTime = FTimespan::FromSeconds(3.0);
	Options.SeekTimeType = EMediaPlayerOptionSeekTimeType::RelativeToStartTime;
	TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer = OpenWithOptions(*this, Rig, Factory, MediaPlayer, TEXT("assets-starttime://clip"), Options);
	if (!FakePlayer)
	{
		return false;
	}
	TestFalse(TEXT("The media opens paused"), MediaPlayer->IsPlaying());
	TestTrue(TEXT("Play is accepted"), MediaPlayer->Play());
	Rig.Tick(2);
	TestTrue(TEXT("The media plays"), MediaPlayer->IsPlaying());
	TestTrue(TEXT("The player was asked to start at the start time"), FakePlayer->SeekRequests.Contains(FTimespan::FromSeconds(3.0)));
	return true;
}

// Before any sample, a media texture reports no size, keeps its clear settings, and follows player swaps.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsTextureCpuStateTest, "Media.Assets.Contract.Texture.CpuStateBeforeFirstSample", UE::MediaFrameworkTests::AssetPlayer::TestFlags)
bool FMediaAssetsTextureCpuStateTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaTexture> Texture(NewObject<UMediaTexture>(GetTransientPackage()));
	TestFalse(TEXT("A new texture does not clear automatically"), Texture->AutoClear);
	TestEqual(TEXT("A new texture clears to black"), Texture->ClearColor, FLinearColor::Black);
	TestTrue(TEXT("A texture made in the editor uses the new output path"), Texture->NewStyleOutput);
	TestEqual(TEXT("No width before a sample"), Texture->GetWidth(), 0);
	TestEqual(TEXT("No height before a sample"), Texture->GetHeight(), 0);
	TestEqual(TEXT("No aspect ratio before a sample"), Texture->GetAspectRatio(), 0.0f);
	TestEqual(TEXT("No current aspect ratio before a sample"), Texture->GetCurrentAspectRatio(), 0.0f);
	TestEqual(TEXT("One mip level"), Texture->GetTextureNumMips(), 1);
	TestNull(TEXT("No player before one is set"), Texture->GetMediaPlayer());

	TStrongObjectPtr<UMediaPlayer> First(NewObject<UMediaPlayer>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlayer> Second(NewObject<UMediaPlayer>(GetTransientPackage()));
	Texture->SetMediaPlayer(First.Get());
	TestTrue(TEXT("The texture follows the first player"), Texture->GetMediaPlayer() == First.Get());
	Texture->SetMediaPlayer(Second.Get());
	TestTrue(TEXT("The texture follows the second player"), Texture->GetMediaPlayer() == Second.Get());
	Texture->SetMediaPlayer(nullptr);
	TestNull(TEXT("The texture can drop its player"), Texture->GetMediaPlayer());
	TestEqual(TEXT("Still no width"), Texture->GetWidth(), 0);

	Texture->SetMipMapBias(2.5f);
	TestEqual(TEXT("The mip bias is stored"), Texture->GetMipMapBias(), 2.5f);
	return true;
}

// Without a running sound generator, a media sound component reports silence and no spectrum, and picks its attenuation.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaAssetsSoundCpuPathsTest, "Media.Assets.Contract.Sound.CpuPathsWithoutAudioDevice", UE::MediaFrameworkTests::AssetPlayer::TestFlags)
bool FMediaAssetsSoundCpuPathsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMediaSoundComponent> Sound(NewObject<UMediaSoundComponent>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlayer> First(NewObject<UMediaPlayer>(GetTransientPackage()));
	TStrongObjectPtr<UMediaPlayer> Second(NewObject<UMediaPlayer>(GetTransientPackage()));

	TestNull(TEXT("No player before one is set"), Sound->GetMediaPlayer());
	Sound->SetMediaPlayer(First.Get());
	TestTrue(TEXT("The component follows the first player"), Sound->GetMediaPlayer() == First.Get());
	Sound->SetMediaPlayer(Second.Get());
	TestTrue(TEXT("The component follows the second player"), Sound->GetMediaPlayer() == Second.Get());
	Sound->SetMediaPlayer(nullptr);
	TestNull(TEXT("The component can drop its player"), Sound->GetMediaPlayer());

	TestEqual(TEXT("No spectrum while analysis is off"), Sound->GetSpectralData().Num(), 0);
	Sound->SetEnableSpectralAnalysis(true);
	Sound->SetSpectralAnalysisSettings({ 100.0f, 1000.0f });
	TestEqual(TEXT("No spectrum without a generator"), Sound->GetSpectralData().Num(), 0);
	TestEqual(TEXT("No normalized spectrum without a generator"), Sound->GetNormalizedSpectralData().Num(), 0);
	Sound->SetEnableEnvelopeFollowing(false);
	TestEqual(TEXT("The envelope is silent without a generator"), Sound->GetEnvelopeValue(), 0.0f);

	FSoundAttenuationSettings Out;
	Sound->bOverrideAttenuation = false;
	Sound->AttenuationSettings = nullptr;
	TestFalse(TEXT("No attenuation without settings or override"), Sound->BP_GetAttenuationSettingsToApply(Out));

	USoundAttenuation* Asset = NewObject<USoundAttenuation>(GetTransientPackage());
	Asset->Attenuation.FalloffDistance = 1234.0f;
	Sound->AttenuationSettings = Asset;
	TestTrue(TEXT("The attenuation asset is used"), Sound->BP_GetAttenuationSettingsToApply(Out));
	TestEqual(TEXT("The asset falloff is applied"), Out.FalloffDistance, 1234.0f);

	Sound->bOverrideAttenuation = true;
	Sound->AttenuationOverrides.FalloffDistance = 55.0f;
	TestTrue(TEXT("The override is used"), Sound->BP_GetAttenuationSettingsToApply(Out));
	TestEqual(TEXT("The override wins over the asset"), Out.FalloffDistance, 55.0f);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
