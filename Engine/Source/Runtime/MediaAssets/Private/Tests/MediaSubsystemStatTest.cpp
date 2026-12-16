// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CanvasTypes.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "DummyViewport.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "EngineDefines.h"
#include "HAL/PlatformProperties.h"
#include "IMediaCache.h"
#include "IMediaControls.h"
#include "IMediaModule.h"
#include "IMediaPlayer.h"
#include "IMediaPlayerFactory.h"
#include "IMediaPlayerLifecycleManager.h"
#include "IMediaTracks.h"
#include "IMediaView.h"
#include "Math/RangeSet.h"
#include "MediaPlayer.h"
#include "MediaPlayerPlaybackInfo.h"
#include "MediaSamples.h"
#include "Misc/Guid.h"
#include "Misc/Variant.h"
#include "Modules/ModuleManager.h"
#include "StreamMediaSource.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "ViewportClient.h"

#if UE_ENABLE_STATS_HUD

namespace UE::MediaAssets::Tests::StatMediaPlayers
{
	/** The URL scheme only the fake factories of these tests accept. */
	const FString StatUrlScheme(TEXT("mediastattest://"));

	/** A URL with this marker makes the fake player report extra rows, so two players of one plugin report different rows. */
	const FString ExtraRowsMarker(TEXT("extra"));

	/** A media player that opens any URL of StatUrlScheme and reports fixed playback info rows. */
	class FFakeStatPlayer
		: public IMediaPlayer
		, public IMediaCache
		, public IMediaControls
		, public IMediaTracks
		, public IMediaView
	{
	public:

		explicit FFakeStatPlayer(const FGuid& InPluginGuid)
			: PluginGuid(InPluginGuid)
		{
		}

		// IMediaPlayer

		using IMediaPlayer::Open;

		virtual void Close() override { Url.Empty(); }
		virtual IMediaCache& GetCache() override { return *this; }
		virtual IMediaControls& GetControls() override { return *this; }
		virtual FString GetInfo() const override { return FString(); }
		virtual FVariant GetMediaInfo(FName InfoName) const override { return FVariant(); }
		virtual FGuid GetPlayerPluginGUID() const override { return PluginGuid; }
		virtual IMediaSamples& GetSamples() override { return Samples; }
		virtual IMediaTracks& GetTracks() override { return *this; }
		virtual FString GetUrl() const override { return Url; }
		virtual IMediaView& GetView() override { return *this; }

		virtual void GetPlaybackInfo(TArray<FMediaPlaybackInfoSection>& OutSections) const override
		{
			const bool bExtraRows = Url.Contains(ExtraRowsMarker);

			FMediaPlaybackInfoSection& Section = OutSections.Emplace_GetRef(TEXT("FakeStat"));
			Section.AddRow(TEXT("State"), TEXT("Open"), EMediaPlaybackInfoStatus::Normal);
			if (bExtraRows)
			{
				// Between two rows the other player also reports.
				Section.AddRow(TEXT("Extra"), TEXT("1"), EMediaPlaybackInfoStatus::Normal);
			}
			Section.AddRow(TEXT("Warn"), TEXT("2"), EMediaPlaybackInfoStatus::Warning);
			Section.AddRow(TEXT("Broken"), TEXT("A value much longer than one table cell can hold"), EMediaPlaybackInfoStatus::Error);

			if (bExtraRows)
			{
				// A plugin section with the title of a common one.
				OutSections.Emplace_GetRef(TEXT("Playback")).AddRow(TEXT("PluginRate"), TEXT("3"), EMediaPlaybackInfoStatus::Normal);
			}
		}

		virtual bool Open(const FString& InUrl, const IMediaOptions* Options) override
		{
			Url = InUrl;
			return true;
		}

		virtual bool Open(const TSharedRef<FArchive, ESPMode::ThreadSafe>& Archive, const FString& OriginalUrl, const IMediaOptions* Options) override
		{
			return false;
		}

		// IMediaControls

		virtual bool CanControl(EMediaControl Control) const override { return false; }
		virtual FTimespan GetDuration() const override { return FTimespan::FromSeconds(10.0); }
		virtual float GetRate() const override { return 0.0f; }
		virtual EMediaState GetState() const override { return Url.IsEmpty() ? EMediaState::Closed : EMediaState::Stopped; }
		virtual EMediaStatus GetStatus() const override { return EMediaStatus::None; }
		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const override { return TRangeSet<float>(); }
		virtual FTimespan GetTime() const override { return FTimespan::Zero(); }
		virtual bool IsLooping() const override { return false; }
		virtual bool Seek(const FTimespan& Time) override { return false; }
		virtual bool SetLooping(bool Looping) override { return false; }
		virtual bool SetRate(float Rate) override { return false; }

		// IMediaTracks

		virtual bool GetAudioTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaAudioTrackFormat& OutFormat) const override { return false; }
		virtual int32 GetNumTracks(EMediaTrackType TrackType) const override { return 0; }
		virtual int32 GetNumTrackFormats(EMediaTrackType TrackType, int32 TrackIndex) const override { return 0; }
		virtual int32 GetSelectedTrack(EMediaTrackType TrackType) const override { return INDEX_NONE; }
		virtual FText GetTrackDisplayName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FText::GetEmpty(); }
		virtual int32 GetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex) const override { return INDEX_NONE; }
		virtual FString GetTrackLanguage(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }
		virtual FString GetTrackName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }
		virtual bool GetVideoTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaVideoTrackFormat& OutFormat) const override { return false; }
		virtual bool SelectTrack(EMediaTrackType TrackType, int32 TrackIndex) override { return false; }
		virtual bool SetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex, int32 FormatIndex) override { return false; }

	private:

		FGuid PluginGuid;
		FMediaSamples Samples;
		FString Url;
	};

	/** Creates FFakeStatPlayer, under its own player plugin name, for the URLs of StatUrlScheme that contain that name. */
	class FFakeStatPlayerFactory : public IMediaPlayerFactory
	{
	public:

		explicit FFakeStatPlayerFactory(FName InName)
			: Name(InName)
			, Guid(FGuid::NewGuid())
		{
			Platforms.Add(FString(FPlatformProperties::IniPlatformName()));
		}

		virtual bool CanPlayUrl(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Accepts(Url);
		}

		virtual int32 GetPlayabilityConfidenceScore(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Accepts(Url) ? 100 : 0;
		}

		virtual TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> CreatePlayer(IMediaEventSink& EventSink) override
		{
			return MakeShared<FFakeStatPlayer, ESPMode::ThreadSafe>(Guid);
		}

		virtual FText GetDisplayName() const override { return FText::FromName(Name); }
		virtual FName GetPlayerName() const override { return Name; }
		virtual FGuid GetPlayerPluginGUID() const override { return Guid; }
		virtual const TArray<FString>& GetSupportedPlatforms() const override { return Platforms; }
		virtual bool SupportsFeature(EMediaFeature Feature) const override { return false; }

	private:

		bool Accepts(const FString& Url) const
		{
			return Url.StartsWith(StatUrlScheme) && Url.Contains(Name.ToString());
		}

		FName Name;
		FGuid Guid;
		TArray<FString> Platforms;
	};

	/** A viewport client that shows only stat MediaPlayers. */
	class FStatMediaPlayersClient : public FViewportClient
	{
	public:

		virtual bool IsStatEnabled(const FString& InName) const override
		{
			return InName == TEXT("MediaPlayers");
		}
	};

	/** The height of one line of the overlay, as the stat computes it from the engine's small font. */
	int32 GetLineHeight()
	{
		return FMath::TruncToInt(GEngine->GetSmallFont()->GetMaxCharHeight() + 2.0f);
	}

	/** The height of one band of a player plugin's table: title bar, section titles, row labels, one row per player and a half-line gap. */
	int32 GetBandHeight(int32 NumPlayers)
	{
		const int32 LineHeight = GetLineHeight();
		return (3 + NumPlayers) * LineHeight + LineHeight / 2;
	}

	/** Renders the engine stats for a viewport of the given width that shows only stat MediaPlayers, and returns how far down the overlay goes. */
	int32 RenderStatHeight(int32 ViewportWidth)
	{
		TSharedPtr<FViewportClient> Client = MakeShared<FStatMediaPlayersClient>();
		TUniquePtr<FDummyViewport> Viewport = FDummyViewport::Create(TStrongPtrVariant<FViewportClient>(Client));
		Viewport->SetInitialSize(FIntPoint(ViewportWidth, 720));

		const int32 StartY = 10;
		int32 LeftY = StartY;
		int32 RightY = StartY;
		GEngine->RenderEngineStats(nullptr, Viewport.Get(), Viewport->GetDebugCanvas(), 0, LeftY, ViewportWidth, RightY, nullptr, nullptr);
		return LeftY - StartY;
	}

	/** The players with media open that these tests did not create, ex: from assets other tests loaded. */
	int32 CountOtherPlayersWithMediaOpen()
	{
		int32 Count = 0;
		for (TObjectIterator<UMediaPlayer> It; It; ++It)
		{
			if (!It->GetUrl().IsEmpty())
			{
				++Count;
			}
		}
		return Count;
	}

	/** The distinct section and row label pairs the given players report: the columns of their table. */
	int32 CountDistinctColumns(const TArray<UMediaPlayer*>& Players)
	{
		TSet<FString> Columns;
		for (const UMediaPlayer* Player : Players)
		{
			for (const FMediaPlaybackInfoSection& Section : Player->GetPlaybackInfo())
			{
				for (const FMediaPlaybackInfoRow& Row : Section.Rows)
				{
					Columns.Add(Section.Title + TEXT("|") + Row.Label);
				}
			}
		}
		return Columns.Num();
	}

	/** Registers fake factories and opens fake players with them for as long as it lives. */
	class FScopedStatPlayers
	{
	public:

		FScopedStatPlayers()
			: MediaModule(FModuleManager::LoadModulePtr<IMediaModule>("Media"))
		{
		}

		~FScopedStatPlayers()
		{
			// The facade keeps the fake player until garbage collection and finds its name through the factory, so retire it before the factory goes.
			for (UMediaPlayer* Player : Players)
			{
				Player->Close();
				Player->CleanUpBeforeDestroy();
				Player->MarkAsGarbage();
			}
			if (MediaModule)
			{
				for (const TUniquePtr<FFakeStatPlayerFactory>& Factory : Factories)
				{
					MediaModule->UnregisterPlayerFactory(*Factory);
				}
			}
		}

		FScopedStatPlayers(const FScopedStatPlayers&) = delete;
		FScopedStatPlayers& operator=(const FScopedStatPlayers&) = delete;

		bool IsValid() const
		{
			return MediaModule != nullptr;
		}

		void AddFactory(FName Name)
		{
			MediaModule->RegisterPlayerFactory(*Factories.Add_GetRef(MakeUnique<FFakeStatPlayerFactory>(Name)));
		}

		/** Opens Url in a new media player created in Outer, or returns null when the open fails. */
		UMediaPlayer* Open(const FString& Url, UObject* Outer)
		{
			UMediaPlayer* Player = NewObject<UMediaPlayer>(Outer);
			Players.Add(Player);

			UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
			Source->StreamUrl = Url;

			// Opened without a lifecycle manager, so none can defer the open past the factory's lifetime.
			IMediaPlayerLifecycleManagerDelegate* PreviousDelegate = MediaModule->GetPlayerLifecycleManagerDelegate();
			MediaModule->SetPlayerLifecycleManagerDelegate(nullptr);
			const bool bOpened = Player->OpenSource(Source);
			MediaModule->SetPlayerLifecycleManagerDelegate(PreviousDelegate);

			return (bOpened && Player->GetUrl() == Url) ? Player : nullptr;
		}

		/** A media player that never opens anything. */
		UMediaPlayer* AddClosedPlayer()
		{
			return Players.Add_GetRef(NewObject<UMediaPlayer>(GetTransientPackage()));
		}

	private:

		IMediaModule* MediaModule;
		TArray<TUniquePtr<FFakeStatPlayerFactory>> Factories;
		TArray<UMediaPlayer*> Players;
	};

	const FName PluginAName(TEXT("MediaStatTestPluginA"));
	const FName PluginBName(TEXT("MediaStatTestPluginB"));

	/** Two players of plugin A that report different rows (one is created in a non-package outer), one player of plugin B, and a player without media. */
	bool OpenTestPlayers(FAutomationTestBase& Test, FScopedStatPlayers& Scope, TArray<UMediaPlayer*>& OutPluginAPlayers, TArray<UMediaPlayer*>& OutPluginBPlayers)
	{
		Scope.AddFactory(PluginAName);
		UMediaPlayer* PlayerA1 = Scope.Open(StatUrlScheme + PluginAName.ToString() + TEXT("/clips/first.mp4"), GetTransientPackage());
		UMediaPlayer* PlayerA2 = Scope.Open(StatUrlScheme + TEXT("user:secret@") + PluginAName.ToString() + TEXT("/") + ExtraRowsMarker + TEXT("/?token=abc#t=1"), NewObject<UStreamMediaSource>(GetTransientPackage()));

		Scope.AddFactory(PluginBName);
		UMediaPlayer* PlayerB1 = Scope.Open(StatUrlScheme + PluginBName.ToString() + TEXT("/live/#start"), GetTransientPackage());

		Scope.AddClosedPlayer();

		if (!PlayerA1 || !PlayerA2 || !PlayerB1 || PlayerA1->GetPlayerName() != PluginAName || PlayerA2->GetPlayerName() != PluginAName || PlayerB1->GetPlayerName() != PluginBName)
		{
			Test.AddError(TEXT("The fake players did not open their URLs with their own plugin."));
			return false;
		}
		OutPluginAPlayers = { PlayerA1, PlayerA2 };
		OutPluginBPlayers = { PlayerB1 };
		return true;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaStatMediaPlayersEmptyTest, "Media.Assets.Contract.StatMediaPlayers.NoOpenMediaDrawsOneLine", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaStatMediaPlayersEmptyTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::StatMediaPlayers;

	if (!GEngine || !GEngine->GetSmallFont())
	{
		AddError(TEXT("The engine or its small font is not available."));
		return false;
	}

	FScopedStatPlayers Scope;
	if (!Scope.IsValid())
	{
		AddError(TEXT("The Media module is not loaded."));
		return false;
	}
	// A player without media must not count as one with media open.
	Scope.AddClosedPlayer();

	if (CountOtherPlayersWithMediaOpen() != 0)
	{
		AddInfo(TEXT("Another media player has media open, so the empty overlay cannot be checked in this session."));
		return true;
	}

	TestEqual(TEXT("Without open media the stat draws one message line"), RenderStatHeight(1280), GetLineHeight());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaStatMediaPlayersTablesTest, "Media.Assets.Contract.StatMediaPlayers.PluginTablesWrapColumnsIntoBands", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMediaStatMediaPlayersTablesTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::StatMediaPlayers;

	if (!GEngine || !GEngine->GetSmallFont())
	{
		AddError(TEXT("The engine or its small font is not available."));
		return false;
	}

	// Wide enough for every column to fit in one band.
	const int32 WideViewport = 1000000;
	// Too narrow for any column: the first band holds only the player and media columns, each later band one column.
	const int32 NarrowViewport = 1;
	const bool bHasOtherPlayers = CountOtherPlayersWithMediaOpen() != 0;
	const int32 OtherWideHeight = bHasOtherPlayers ? RenderStatHeight(WideViewport) : 0;
	const int32 OtherNarrowHeight = bHasOtherPlayers ? RenderStatHeight(NarrowViewport) : 0;

	FScopedStatPlayers Scope;
	if (!Scope.IsValid())
	{
		AddError(TEXT("The Media module is not loaded."));
		return false;
	}
	TArray<UMediaPlayer*> PluginAPlayers;
	TArray<UMediaPlayer*> PluginBPlayers;
	if (!OpenTestPlayers(*this, Scope, PluginAPlayers, PluginBPlayers))
	{
		return false;
	}

	const int32 PluginAColumns = CountDistinctColumns(PluginAPlayers);
	const int32 PluginBColumns = CountDistinctColumns(PluginBPlayers);
	if (PluginAColumns <= PluginBColumns)
	{
		AddError(TEXT("The fake players of plugin A did not report the extra rows this test needs."));
		return false;
	}

	// One table for plugin A with its 2 players and one for plugin B with its player; the player without media has no row.
	const int32 ExpectedWide = OtherWideHeight + GetBandHeight(PluginAPlayers.Num()) + GetBandHeight(PluginBPlayers.Num());
	TestEqual(TEXT("Each player plugin gets its own table, with a row for each of its players with media open"), RenderStatHeight(WideViewport), ExpectedWide);

	// A table has a column for every row any of its players reports, once, so it wraps into one band per column after the first.
	const int32 ExpectedNarrow = OtherNarrowHeight + (1 + PluginAColumns) * GetBandHeight(PluginAPlayers.Num()) + (1 + PluginBColumns) * GetBandHeight(PluginBPlayers.Num());
	TestEqual(TEXT("Columns that do not fit wrap into bands, one column per band"), RenderStatHeight(NarrowViewport), ExpectedNarrow);
	return true;
}

#endif // UE_ENABLE_STATS_HUD

#endif // WITH_DEV_AUTOMATION_TESTS
