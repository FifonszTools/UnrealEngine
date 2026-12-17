// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "HTTP/HTTPManager.h"
#include "Player/Manifest.h"
#include "Player/PlaylistReader.h"
#include "Player/PlayerSessionServices.h"
#include "Player/mkv/PlaylistReaderMKV.h"

namespace ElectraMKVPlaylistReaderTests
{
	using namespace Electra;

	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * Session services for the mkv playlist reader. The reader runs on its own thread, so everything it reports
	 * (errors, player messages, the custom property check) is recorded under a lock.
	 * The HTTP manager is the real Electra one; the tests only use data: and file:// URLs, which need no network.
	 */
	class FReaderSessionServices : public IPlayerSessionServices
	{
	public:
		FReaderSessionServices()
		{
			HTTPManager = IElectraHttpManager::Create();
		}

		void PostError(const FErrorDetail& Error) override
		{
			FScopeLock ScopeLock(&Lock);
			Errors.Add(Error);
		}
		void PostLog(Facility::EFacility, IInfoLog::ELevel, const FString&) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override
		{
			FScopeLock ScopeLock(&Lock);
			Messages.Add(PlayerMessage);
		}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return nullptr; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return HTTPManager; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return nullptr; }
		IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<FCodecSelectionPriorities>(); }
		TSharedPtrTS<IPlayerEntityCache> GetEntityCache() override { return nullptr; }
		TSharedPtrTS<IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		TSharedPtrTS<IPlaylistReader> GetManifestReader() override { return nullptr; }
		TSharedPtrTS<FContentSteeringHandler> GetContentSteeringHandler() override { return nullptr; }
		TSharedPtrTS<FCMCDHandler> GetCMCDHandler() override { return nullptr; }
		IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return nullptr; }
		FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return false; }
		const FVariantValue GetOptionValue(const FName& InOption) override { return FVariantValue(); }
		TSharedPtrTS<FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const FTimeValue& InEndAtTime, EPlayEndReason InEndingReason, TSharedPtrTS<IPlayEndReason> InCustomManifestObject) override {}
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override
		{
			FScopeLock ScopeLock(&Lock);
			ValidatedProtocols.Add(InProtocol);
			return ECustomPropertyResult::Default;
		}
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, FStreamSelectionAttributes& OutAttributes, EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }

		/** Waits until at least the given number of messages or one error has been reported, or the timeout passes. */
		bool WaitFor(int32 InNumMessages, bool bInStopAtError, double InTimeoutSeconds = 3.0)
		{
			const double EndTime = FPlatformTime::Seconds() + InTimeoutSeconds;
			while(FPlatformTime::Seconds() < EndTime)
			{
				{
					FScopeLock ScopeLock(&Lock);
					if (Messages.Num() >= InNumMessages || (bInStopAtError && Errors.Num() > 0))
					{
						return true;
					}
				}
				FPlatformProcess::Sleep(0.005f);
			}
			return false;
		}

		/** Returns a copy of the PlaylistLoaded messages in the order received. */
		TArray<TSharedPtrTS<IPlaylistReader::PlaylistLoadedMessage>> GetLoadedMessages()
		{
			FScopeLock ScopeLock(&Lock);
			TArray<TSharedPtrTS<IPlaylistReader::PlaylistLoadedMessage>> Out;
			for(const TSharedPtrTS<IPlayerMessage>& Msg : Messages)
			{
				if (Msg.IsValid() && Msg->GetType() == IPlaylistReader::PlaylistLoadedMessage::Type())
				{
					Out.Add(StaticCastSharedPtr<IPlaylistReader::PlaylistLoadedMessage>(Msg));
				}
			}
			return Out;
		}

		FCriticalSection Lock;
		TArray<FErrorDetail> Errors;
		TArray<TSharedPtrTS<IPlayerMessage>> Messages;
		TArray<FString> ValidatedProtocols;
		TSharedPtrTS<IElectraHttpManager> HTTPManager;
		FParamDictTS Options;
		FParamDictTS MediaInfo;
	};

	/** EBML element builders (RFC 8794, element IDs from RFC 9559). */
	static TArray<uint8> El(uint32 InID, const TArray<uint8>& InPayload)
	{
		TArray<uint8> E;
		for(int32 Shift = InID > 0xffffff ? 24 : InID > 0xffff ? 16 : InID > 0xff ? 8 : 0; Shift >= 0; Shift -= 8)
		{
			E.Add(uint8(InID >> Shift));
		}
		const uint64 Size = (uint64)InPayload.Num();
		if (Size < 127)
		{
			E.Add(uint8(0x80 | Size));
		}
		else
		{
			E.Add(0x01);
			for(int32 Shift=48; Shift>=0; Shift-=8)
			{
				E.Add(uint8(Size >> Shift));
			}
		}
		E.Append(InPayload);
		return E;
	}
	static TArray<uint8> UInt(uint32 InID, uint64 InValue)
	{
		TArray<uint8> P;
		int32 NumBytes = 1;
		while(NumBytes < 8 && (InValue >> (8 * NumBytes)) != 0)
		{
			++NumBytes;
		}
		for(int32 i=NumBytes-1; i>=0; --i)
		{
			P.Add(uint8(InValue >> (8 * i)));
		}
		return El(InID, P);
	}
	static TArray<uint8> Float4(uint32 InID, float InValue)
	{
		uint32 U;
		FMemory::Memcpy(&U, &InValue, 4);
		return El(InID, { uint8(U >> 24), uint8(U >> 16), uint8(U >> 8), uint8(U) });
	}
	static TArray<uint8> Float8(uint32 InID, double InValue)
	{
		uint64 U;
		FMemory::Memcpy(&U, &InValue, 8);
		TArray<uint8> P;
		for(int32 Shift=56; Shift>=0; Shift-=8)
		{
			P.Add(uint8(U >> Shift));
		}
		return El(InID, P);
	}
	static TArray<uint8> Str(uint32 InID, const char* InText)
	{
		return El(InID, TArray<uint8>(reinterpret_cast<const uint8*>(InText), FCStringAnsi::Strlen(InText)));
	}
	static TArray<uint8> Cat(const TArray<TArray<uint8>>& InParts)
	{
		TArray<uint8> Out;
		for(const TArray<uint8>& P : InParts)
		{
			Out.Append(P);
		}
		return Out;
	}

	static const uint32 kSegment = 0x18538067;
	static const uint32 kInfo = 0x1549a966;
	static const uint32 kTracks = 0x1654ae6b;
	static const uint32 kCues = 0x1c53bb6b;

	static TArray<uint8> EBMLHeader()
	{
		return El(0x1a45dfa3, Cat({ UInt(0x4286, 1), UInt(0x42f7, 1), UInt(0x42f2, 4), UInt(0x42f3, 8), Str(0x4282, "webm"), UInt(0x4287, 4), UInt(0x4285, 2) }));
	}
	static TArray<uint8> Info(double InDurationTicks)
	{
		return El(kInfo, Float8(0x4489, InDurationTicks));
	}
	static TArray<uint8> Track(uint64 InNumber, uint64 InType, const char* InCodecID, const TArray<uint8>& InExtra)
	{
		return El(0xae, Cat({ UInt(0xd7, InNumber), UInt(0x73c5, 0x1000 + InNumber), UInt(0x83, InType), Str(0x86, InCodecID), InExtra }));
	}
	/** VP8 video track; VP8 needs no codec private data. */
	static TArray<uint8> VP8Track(uint64 InNumber)
	{
		return Track(InNumber, 1, "V_VP8", Cat({ UInt(0x23e383, 40000000), El(0xe0, Cat({ UInt(0xb0, 640), UInt(0xba, 360) })) }));
	}
	/** MPEG audio layer 3 track. */
	static TArray<uint8> MP3Track(uint64 InNumber)
	{
		return Track(InNumber, 2, "A_MPEG/L3", Cat({ UInt(0x23e383, 24000000), El(0xe1, Cat({ Float4(0xb5, 48000.0f), UInt(0x9f, 2) })) }));
	}
	static TArray<uint8> CuePoint(uint64 InTime, uint64 InTrack, uint64 InClusterPos)
	{
		return El(0xbb, Cat({ UInt(0xb3, InTime), El(0xb7, Cat({ UInt(0xf7, InTrack), UInt(0xf1, InClusterPos) })) }));
	}
	static TArray<uint8> MakeFile(const TArray<uint8>& InSegmentPayload)
	{
		return Cat({ EBMLHeader(), El(kSegment, InSegmentPayload) });
	}
	/** An 8 second webm file with a VP8 and an MP3 track and two cue points. */
	static TArray<uint8> PlayableFile()
	{
		return MakeFile(Cat({ Info(8000.0), El(kTracks, Cat({ VP8Track(1), MP3Track(2) })), El(kCues, Cat({ CuePoint(0, 1, 100), CuePoint(4000, 1, 900) })) }));
	}
	static FString DataURL(const TArray<uint8>& InFile)
	{
		return FString(TEXT("data:video/webm;base64,")) + FBase64::Encode(InFile);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVPlaylistReaderLoadsFileTest, "Media.Electra.Contract.MKVPlaylistReader.LoadsFileAndBuildsManifest", ElectraMKVPlaylistReaderTests::TestFlags)
bool FElectraMKVPlaylistReaderLoadsFileTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVPlaylistReaderTests;
	const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("ElectraMKVPlaylistReader"));
	const FString File = Dir / TEXT("playable.webm");
	if (!FFileHelper::SaveArrayToFile(PlayableFile(), *File))
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	const FString URL = FString(TEXT("file://")) + File;

	FReaderSessionServices Session;
	TSharedPtrTS<IPlaylistReader> Reader = IPlaylistReaderMKV::Create(&Session);
	if (!Reader.IsValid())
	{
		AddError(TEXT("The MKV playlist reader could not be created"));
		return false;
	}

	// The URL fragment (W3C media fragments) asks to start playback at 2 s. It is not part of the request URL.
	Reader->LoadAndParse(URL + TEXT("#t=2"), Playlist::FReplayEventParams());
	// Download message, main playlist loaded, variant playlist loaded.
	const bool bGotAll = Session.WaitFor(3, true);
	Reader->HandleOnce();
	TestTrue(TEXT("Reader reported within 3 s"), bGotAll);
	TestEqual(TEXT("No error posted"), Session.Errors.Num(), 0);
	TestEqual(TEXT("Three player messages"), Session.Messages.Num(), 3);
	TestTrue(TEXT("First message is the download notification"), Session.Messages.Num() > 0 && Session.Messages[0]->GetType() == IPlaylistReader::PlaylistDownloadMessage::Type());
	TArray<TSharedPtrTS<IPlaylistReader::PlaylistLoadedMessage>> Loaded = Session.GetLoadedMessages();
	if (TestEqual(TEXT("Two playlist loaded messages"), Loaded.Num(), 2))
	{
		TestEqual(TEXT("First is the main playlist"), (int32)Loaded[0]->GetListType(), (int32)Playlist::EListType::Main);
		TestTrue(TEXT("Main playlist result is OK"), Loaded[0]->GetResult().IsOK());
		TestEqual(TEXT("Second is the variant playlist"), (int32)Loaded[1]->GetListType(), (int32)Playlist::EListType::Variant);
		TestTrue(TEXT("Variant playlist result is OK"), Loaded[1]->GetResult().IsOK());
		TestEqual(TEXT("Initial load"), (int32)Loaded[1]->GetLoadType(), (int32)Playlist::ELoadType::Initial);
		TestEqual(TEXT("First attempt"), Loaded[1]->GetAttempts(), 1);
	}
	TestTrue(TEXT("Custom property check was called for mkv"), Session.ValidatedProtocols.Num() == 1 && Session.ValidatedProtocols[0] == TEXT("mkv"));
	TestEqual(TEXT("URL is the effective URL without the fragment"), Reader->GetURL(), URL);

	TSharedPtrTS<IManifest> Manifest = Reader->GetManifest();
	if (TestTrue(TEXT("Manifest built"), Manifest.IsValid()))
	{
		TestEqual(TEXT("Duration from the segment info"), Manifest->GetTotalTimeRange().End.GetAsMilliseconds(), (int64)8000);
		TestEqual(TEXT("Fragment start is applied"), Manifest->GetPlaybackRange(IManifest::EPlaybackRangeType::TemporaryPlaystartRange).Start.GetAsMilliseconds(), (int64)2000);
		TArray<FTrackMetadata> Video, Audio;
		Manifest->GetTrackMetadata(Video, EStreamType::Video);
		Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
		TestEqual(TEXT("One video stream"), Video.Num(), 1);
		TestEqual(TEXT("One audio stream"), Audio.Num(), 1);
	}

	Reader->Close();
	Manifest.Reset();
	Reader.Reset();
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVPlaylistReaderInvalidFileTest, "Media.Electra.Contract.MKVPlaylistReader.NonMatroskaDataPostsParserError", ElectraMKVPlaylistReaderTests::TestFlags)
bool FElectraMKVPlaylistReaderInvalidFileTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVPlaylistReaderTests;
	// Downloads fine but is not an EBML document: the parser error is posted as is, without a manifest.
	const TArray<uint8> NotMKV = { 'n', 'o', 't', ' ', 'a', ' ', 'm', 'a', 't', 'r', 'o', 's', 'k', 'a', ' ', 'f', 'i', 'l', 'e' };
	FReaderSessionServices Session;
	TSharedPtrTS<IPlaylistReader> Reader = IPlaylistReaderMKV::Create(&Session);
	Reader->LoadAndParse(DataURL(NotMKV), Playlist::FReplayEventParams());
	TestTrue(TEXT("Reader reported within 3 s"), Session.WaitFor(2, false) && Session.WaitFor(100, true));
	if (TestEqual(TEXT("One error posted"), Session.Errors.Num(), 1))
	{
		TestTrue(TEXT("Parser error names the bad header"), Session.Errors[0].GetMessage().Contains(TEXT("Invalid EBML header")));
	}
	TArray<TSharedPtrTS<IPlaylistReader::PlaylistLoadedMessage>> Loaded = Session.GetLoadedMessages();
	if (TestEqual(TEXT("Only the main playlist loaded message"), Loaded.Num(), 1))
	{
		TestTrue(TEXT("Main playlist result carries the error"), Loaded[0]->GetResult().IsError());
	}
	TestFalse(TEXT("No manifest"), Reader->GetManifest().IsValid());
	TestEqual(TEXT("No custom property check"), Session.ValidatedProtocols.Num(), 0);
	Reader->Close();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVPlaylistReaderUnpreparableTracksTest, "Media.Electra.Contract.MKVPlaylistReader.UnpreparableTracksPostFormatError", ElectraMKVPlaylistReaderTests::TestFlags)
bool FElectraMKVPlaylistReaderUnpreparableTracksTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVPlaylistReaderTests;
	// The header parses, but the track uses a content encoding scope other than "all frames" (RFC 9559 5.1.4.1.31.3),
	// which the player does not support: preparing the tracks fails and the reader reports an invalid file.
	const TArray<uint8> ScopeTwo = El(0x6d80, El(0x6240, Cat({ UInt(0x5031, 0), UInt(0x5032, 2), UInt(0x5033, 0) })));
	const TArray<uint8> NoTracks = MakeFile(Cat({ Info(1000.0), El(kTracks, Track(1, 2, "A_MPEG/L3", Cat({ El(0xe1, Cat({ Float4(0xb5, 48000.0f), UInt(0x9f, 2) })), ScopeTwo }))), El(kCues, CuePoint(0, 1, 100)) }));
	FReaderSessionServices Session;
	TSharedPtrTS<IPlaylistReader> Reader = IPlaylistReaderMKV::Create(&Session);
	Reader->LoadAndParse(DataURL(NoTracks), Playlist::FReplayEventParams());
	TestTrue(TEXT("Reader reported within 3 s"), Session.WaitFor(2, false) && Session.WaitFor(100, true));
	if (TestEqual(TEXT("One error posted"), Session.Errors.Num(), 1))
	{
		const FErrorDetail& Err = Session.Errors[0];
		TestTrue(TEXT("Message says the tracks failed to parse"), Err.GetMessage().Contains(TEXT("Failed to parse tracks in mkv")));
		TestTrue(TEXT("Message carries the parser reason"), Err.GetMessage().Contains(TEXT("Unsupported content encoding scope")));
		TestEqual(TEXT("Format error"), (int32)Err.GetError(), (int32)UEMEDIA_ERROR_FORMAT_ERROR);
		TestEqual(TEXT("Facility is the mkv playlist reader"), (int32)Err.GetFacility(), (int32)Facility::EFacility::MKVPlaylistReader);
		TestEqual(TEXT("Invalid file code"), (int32)Err.GetCode(), 1);
	}
	TestFalse(TEXT("No manifest"), Reader->GetManifest().IsValid());
	Reader->Close();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVPlaylistReaderMissingFileTest, "Media.Electra.Contract.MKVPlaylistReader.DownloadFailurePostsReadError", ElectraMKVPlaylistReaderTests::TestFlags)
bool FElectraMKVPlaylistReaderMissingFileTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVPlaylistReaderTests;
	const FString File = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("ElectraMKVPlaylistReader/does_not_exist.mkv"));
	FReaderSessionServices Session;
	TSharedPtrTS<IPlaylistReader> Reader = IPlaylistReaderMKV::Create(&Session);
	Reader->LoadAndParse(FString(TEXT("file://")) + File, Playlist::FReplayEventParams());
	TestTrue(TEXT("Reader reported within 3 s"), Session.WaitFor(2, false) && Session.WaitFor(100, true));
	if (TestEqual(TEXT("One error posted"), Session.Errors.Num(), 1))
	{
		const FErrorDetail& Err = Session.Errors[0];
		TestTrue(TEXT("Message says the download failed"), Err.GetMessage().Contains(TEXT("while downloading")));
		TestEqual(TEXT("Read error"), (int32)Err.GetError(), (int32)UEMEDIA_ERROR_READ_ERROR);
		TestEqual(TEXT("Download error code"), (int32)Err.GetCode(), 2);
	}
	TestFalse(TEXT("No manifest"), Reader->GetManifest().IsValid());
	Reader->Close();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVPlaylistReaderClosedTest, "Media.Electra.Contract.MKVPlaylistReader.ClosedReaderReportsNothing", ElectraMKVPlaylistReaderTests::TestFlags)
bool FElectraMKVPlaylistReaderClosedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVPlaylistReaderTests;
	// Once closed, every read is aborted: the reader posts no error, sends no message and builds no manifest.
	FReaderSessionServices Session;
	TSharedPtrTS<IPlaylistReader> Reader = IPlaylistReaderMKV::Create(&Session);
	Reader->Close();
	Reader->LoadAndParse(DataURL(PlayableFile()), Playlist::FReplayEventParams());
	TestFalse(TEXT("Nothing reported within 1 s"), Session.WaitFor(1, true, 1.0));
	TestEqual(TEXT("No error"), Session.Errors.Num(), 0);
	TestEqual(TEXT("No message"), Session.Messages.Num(), 0);
	TestFalse(TEXT("No manifest"), Reader->GetManifest().IsValid());
	// Destroying the reader stops its worker thread.
	Reader.Reset();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
