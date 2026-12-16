// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "IMediaEventSink.h"
#include "IMediaPlayer.h"
#include "Internationalization/Text.h"
#include "MediaPlayerTestFakes.h"
#include "Misc/Guid.h"

namespace UE::Media::PlayerInterfaceDefaultsTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Event sink that only keeps the events, so the player can be driven without a facade. */
	class FRecordingEventSink : public IMediaEventSink
	{
	public:
		virtual void ReceiveMediaEvent(EMediaEvent Event) override
		{
			Events.Add(Event);
		}

		TArray<EMediaEvent> Events;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlayerInterfaceDefaultsMediaNameTest, "Media.Player.Contract.InterfaceDefaults.MediaNameFollowsTheOpenUrl", UE::Media::PlayerInterfaceDefaultsTests::TestFlags)
bool FMediaPlayerInterfaceDefaultsMediaNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::PlayerInterfaceDefaultsTests;
	using namespace UE::MediaTestSupport;

	// IMediaPlayer.h, GetMediaName: "If the player does not provide a specialized implementation for this method, the media
	// name will be derived from the current media URL. @return Media source name, or empty text if no media is opened".
	// The fake player keeps the IMediaPlayer default for GetMediaName and reports the URL it has open (empty when closed).
	// The player is called directly here: the facade answers an empty name itself while it has no player.
	FRecordingEventSink EventSink;
	FFakePlayerConfig Config;
	FFakeMediaPlayer Player(EventSink, FGuid(0x5e1a2b3c, 0x4d5e6f70, 0x81920a1b, 0x2c3d4e5f), Config);
	const IMediaPlayer& AsInterface = Player;

	TestTrue(TEXT("A new player has an empty media name"), AsInterface.GetMediaName().IsEmpty());

	if (!Player.Open(TEXT("file:///C:/Movies/intro_clip.mp4"), nullptr))
	{
		AddError(TEXT("The file URL opens"));
		return false;
	}
	TestEqual(TEXT("A file URL gives the file name without folders and extension"), AsInterface.GetMediaName().ToString(), FString(TEXT("intro_clip")));

	Player.Close();
	TestTrue(TEXT("A closed player has an empty media name again"), AsInterface.GetMediaName().IsEmpty());

	// The name follows the URL that is open now, not the first one the player saw.
	if (!Player.Open(TEXT("https://cdn.example.com/live/event/Trailer.v2.m3u8"), nullptr))
	{
		AddError(TEXT("The streaming URL opens"));
		return false;
	}
	TestEqual(TEXT("A reopen gives the new name, and only the last extension is removed"), AsInterface.GetMediaName().ToString(), FString(TEXT("Trailer.v2")));

	Player.Close();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
