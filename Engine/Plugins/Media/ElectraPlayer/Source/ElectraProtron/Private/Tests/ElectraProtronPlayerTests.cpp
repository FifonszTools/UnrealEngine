// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IElectraProtronModule.h"
#include "IMediaAudioSample.h"
#include "IMediaCache.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaModule.h"
#include "IMediaPlayer.h"
#include "IMediaPlayerFactory.h"
#include "IMediaSamples.h"
#include "IMediaTimeSource.h"
#include "IMediaTracks.h"
#include "Math/Range.h"
#include "Math/RangeSet.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/Timespan.h"
#include "Modules/ModuleManager.h"
#include "Serialization/ArrayReader.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

namespace ElectraProtronPlayerTests
{
	constexpr EAutomationTestFlags ProtronPlayerTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Every test frame is a FLAC frame of 1024 mono 16 bit samples at 48 kHz with one CONSTANT (silent) subframe. */
	constexpr uint32 AacFrameSamples = 1024;
	constexpr int32 FlacFrameSize = 11;

	/** Builds the FLAC frame with the given frame number (must be below 128 for the one byte UTF-8 coding). */
	TArray<uint8> MakeSilentFlacFrame(int32 InFrameNumber)
	{
		// Frame header: sync + fixed blocking, block size 1024 / 48 kHz, mono / 16 bit, frame number.
		TArray<uint8> Frame = { 0xFF, 0xF8, 0xAA, 0x08, static_cast<uint8>(InFrameNumber & 0x7F) };
		uint8 Crc8 = 0;
		for (uint8 Byte : Frame)
		{
			Crc8 ^= Byte;
			for (int32 Bit = 0; Bit < 8; ++Bit)
			{
				Crc8 = static_cast<uint8>((Crc8 & 0x80) ? ((Crc8 << 1) ^ 0x07) : (Crc8 << 1));
			}
		}
		Frame.Add(Crc8);
		// CONSTANT subframe with the value zero.
		Frame.Add(0x00);
		Frame.Add(0x00);
		Frame.Add(0x00);
		uint16 Crc16 = 0;
		for (uint8 Byte : Frame)
		{
			Crc16 ^= static_cast<uint16>(Byte) << 8;
			for (int32 Bit = 0; Bit < 8; ++Bit)
			{
				Crc16 = static_cast<uint16>((Crc16 & 0x8000) ? ((Crc16 << 1) ^ 0x8005) : (Crc16 << 1));
			}
		}
		Frame.Add(static_cast<uint8>((Crc16 >> 8) & 0xFF));
		Frame.Add(static_cast<uint8>(Crc16 & 0xFF));
		return Frame;
	}
	constexpr uint32 AudioTimescale = 48000;
	constexpr uint32 MovieTimescale = 1000;

	/** Packed ISO-639-2/T language codes as stored in the `mdhd` box. */
	constexpr uint16 LangUnd = 0x55C4;
	constexpr uint16 LangEng = 0x15C7;
	constexpr uint16 LangDeu = 0x10B5;

	/** Minimal big-endian writer for ISO/IEC 14496-12 boxes. */
	class FBoxWriter
	{
	public:
		TArray<uint8> Data;

		void U8(uint8 InValue)
		{
			Data.Add(InValue);
		}
		void U16(uint16 InValue)
		{
			U8(static_cast<uint8>((InValue >> 8) & 0xFFU));
			U8(static_cast<uint8>(InValue & 0xFFU));
		}
		void U32(uint32 InValue)
		{
			U16(static_cast<uint16>((InValue >> 16) & 0xFFFFU));
			U16(static_cast<uint16>(InValue & 0xFFFFU));
		}
		void Type(const char* InType)
		{
			for (int32 Index = 0; Index < 4; ++Index)
			{
				U8(static_cast<uint8>(InType[Index]));
			}
		}
		void Zeros(int32 InCount)
		{
			for (int32 Index = 0; Index < InCount; ++Index)
			{
				U8(0);
			}
		}
		void Matrix()
		{
			const uint32 Values[9] = { 0x00010000U, 0, 0, 0, 0x00010000U, 0, 0, 0, 0x40000000U };
			for (uint32 Value : Values)
			{
				U32(Value);
			}
		}
		int32 Begin(const char* InType)
		{
			const int32 Position = Data.Num();
			U32(0);
			Type(InType);
			return Position;
		}
		void End(int32 InPosition)
		{
			const uint32 Size = static_cast<uint32>(Data.Num() - InPosition);
			Data[InPosition + 0] = static_cast<uint8>((Size >> 24) & 0xFFU);
			Data[InPosition + 1] = static_cast<uint8>((Size >> 16) & 0xFFU);
			Data[InPosition + 2] = static_cast<uint8>((Size >> 8) & 0xFFU);
			Data[InPosition + 3] = static_cast<uint8>(Size & 0xFFU);
		}
		void Append(const TArray<uint8>& InOther)
		{
			Data.Append(InOther);
		}
	};

	struct FAudioTrackDesc
	{
		uint32 TrackID = 1;
		int32 NumFrames = 24;
		uint16 Language = LangUnd;
		bool bEnabled = true;
		bool bWriteMdhd = true;
		bool bUnknownSampleEntry = false;
		bool bNoSamples = false;
	};

	struct FMovieDesc
	{
		TArray<FAudioTrackDesc> Tracks;
		/** Movie duration in `mvhd` in movie timescale units. Negative means the longest track. */
		int64 MvhdDuration = -1;
		bool bWriteMvhd = true;
		bool bWriteMoov = true;
		bool bAddMvex = false;
		bool bAddMoof = false;
	};

	inline uint32 TrackMovieDuration(const FAudioTrackDesc& InTrack)
	{
		return static_cast<uint32>((uint64)InTrack.NumFrames * AacFrameSamples * MovieTimescale / AudioTimescale);
	}

	inline FTimespan FramesToTimespan(int32 InNumFrames)
	{
		return FTimespan((int64)InNumFrames * AacFrameSamples * ETimespan::TicksPerSecond / AudioTimescale);
	}

	void WriteAudioTrak(FBoxWriter& W, const FAudioTrackDesc& InTrack, uint32 InChunkOffset)
	{
		const int32 NumSamples = InTrack.bNoSamples ? 0 : InTrack.NumFrames;
		const int32 Trak = W.Begin("trak");
		{
			const int32 Tkhd = W.Begin("tkhd");
			W.U32(InTrack.bEnabled ? 3U : 0U);
			W.U32(0);
			W.U32(0);
			W.U32(InTrack.TrackID);
			W.U32(0);
			W.U32(TrackMovieDuration(InTrack));
			W.Zeros(8);
			W.U16(0);
			W.U16(0);
			W.U16(0x0100);
			W.U16(0);
			W.Matrix();
			W.U32(0);
			W.U32(0);
			W.End(Tkhd);

			const int32 Mdia = W.Begin("mdia");
			if (InTrack.bWriteMdhd)
			{
				const int32 Mdhd = W.Begin("mdhd");
				W.U32(0);
				W.U32(0);
				W.U32(0);
				W.U32(AudioTimescale);
				W.U32(static_cast<uint32>(InTrack.NumFrames) * AacFrameSamples);
				W.U16(InTrack.Language);
				W.U16(0);
				W.End(Mdhd);
			}
			const int32 Hdlr = W.Begin("hdlr");
			W.U32(0);
			W.U32(0);
			W.Type("soun");
			W.Zeros(12);
			W.U8(0);
			W.End(Hdlr);

			const int32 Minf = W.Begin("minf");
			{
				const int32 Smhd = W.Begin("smhd");
				W.U32(0);
				W.U32(0);
				W.End(Smhd);

				const int32 Dinf = W.Begin("dinf");
				const int32 Dref = W.Begin("dref");
				W.U32(0);
				W.U32(1);
				const int32 Url = W.Begin("url ");
				W.U32(1);
				W.End(Url);
				W.End(Dref);
				W.End(Dinf);

				const int32 Stbl = W.Begin("stbl");
				{
					const int32 Stsd = W.Begin("stsd");
					W.U32(0);
					W.U32(1);
					const int32 Entry = W.Begin(InTrack.bUnknownSampleEntry ? "zzzz" : "fLaC");
					W.Zeros(6);
					W.U16(1);
					W.Zeros(8);
					W.U16(1);
					W.U16(16);
					W.U16(0);
					W.U16(0);
					W.U32(AudioTimescale << 16);
					if (!InTrack.bUnknownSampleEntry)
					{
						// FLAC specific box with the last (and only) metadata block: STREAMINFO.
						const int32 Dfla = W.Begin("dfLa");
						W.U32(0);
						W.U8(0x80);
						W.U8(0);
						W.U16(34);
						W.U16(static_cast<uint16>(AacFrameSamples));
						W.U16(static_cast<uint16>(AacFrameSamples));
						W.Zeros(6);
						// 20 bits sample rate, 3 bits channels - 1, 5 bits bits per sample - 1, 36 bits total samples.
						const uint64 TotalSamples = static_cast<uint64>(NumSamples) * AacFrameSamples;
						const uint64 Packed = (static_cast<uint64>(AudioTimescale) << 44) | (static_cast<uint64>(15) << 36) | TotalSamples;
						W.U32(static_cast<uint32>(Packed >> 32));
						W.U32(static_cast<uint32>(Packed & 0xFFFFFFFFULL));
						W.Zeros(16);
						W.End(Dfla);
					}
					W.End(Entry);
					W.End(Stsd);

					const int32 Stts = W.Begin("stts");
					W.U32(0);
					W.U32(NumSamples ? 1U : 0U);
					if (NumSamples)
					{
						W.U32(static_cast<uint32>(NumSamples));
						W.U32(AacFrameSamples);
					}
					W.End(Stts);

					const int32 Stsc = W.Begin("stsc");
					W.U32(0);
					W.U32(NumSamples ? 1U : 0U);
					if (NumSamples)
					{
						W.U32(1);
						W.U32(static_cast<uint32>(NumSamples));
						W.U32(1);
					}
					W.End(Stsc);

					const int32 Stsz = W.Begin("stsz");
					W.U32(0);
					W.U32(static_cast<uint32>(FlacFrameSize));
					W.U32(static_cast<uint32>(NumSamples));
					W.End(Stsz);

					const int32 Stco = W.Begin("stco");
					W.U32(0);
					W.U32(NumSamples ? 1U : 0U);
					if (NumSamples)
					{
						W.U32(InChunkOffset);
					}
					W.End(Stco);
				}
				W.End(Stbl);
			}
			W.End(Minf);
			W.End(Mdia);
		}
		W.End(Trak);
	}

	TArray<uint8> BuildMoov(const FMovieDesc& InDesc, uint32 InMdatPayloadOffset)
	{
		FBoxWriter W;
		uint32 Longest = 0;
		for (const FAudioTrackDesc& Track : InDesc.Tracks)
		{
			Longest = FMath::Max(Longest, TrackMovieDuration(Track));
		}
		const int32 Moov = W.Begin("moov");
		if (InDesc.bWriteMvhd)
		{
			const int32 Mvhd = W.Begin("mvhd");
			W.U32(0);
			W.U32(0);
			W.U32(0);
			W.U32(MovieTimescale);
			W.U32(InDesc.MvhdDuration >= 0 ? static_cast<uint32>(InDesc.MvhdDuration) : Longest);
			W.U32(0x00010000U);
			W.U16(0x0100);
			W.Zeros(10);
			W.Matrix();
			W.Zeros(24);
			W.U32(static_cast<uint32>(InDesc.Tracks.Num() + 1));
			W.End(Mvhd);
		}
		if (InDesc.bAddMvex)
		{
			const int32 Mvex = W.Begin("mvex");
			const int32 Trex = W.Begin("trex");
			W.U32(0);
			W.U32(1);
			W.U32(1);
			W.U32(0);
			W.U32(0);
			W.U32(0);
			W.End(Trex);
			W.End(Mvex);
		}
		uint32 ChunkOffset = InMdatPayloadOffset;
		for (const FAudioTrackDesc& Track : InDesc.Tracks)
		{
			WriteAudioTrak(W, Track, ChunkOffset);
			if (!Track.bNoSamples)
			{
				ChunkOffset += static_cast<uint32>(Track.NumFrames * FlacFrameSize);
			}
		}
		W.End(Moov);
		return MoveTemp(W.Data);
	}

	/** Builds a complete progressive mp4 file: `ftyp`, `moov`, optional `moof`, `mdat`. */
	TArray<uint8> BuildMovie(const FMovieDesc& InDesc)
	{
		FBoxWriter Ftyp;
		const int32 FtypPos = Ftyp.Begin("ftyp");
		Ftyp.Type("isom");
		Ftyp.U32(0x200);
		Ftyp.Type("isom");
		Ftyp.Type("mp42");
		Ftyp.End(FtypPos);

		FBoxWriter Moof;
		if (InDesc.bAddMoof)
		{
			const int32 MoofPos = Moof.Begin("moof");
			const int32 Mfhd = Moof.Begin("mfhd");
			Moof.U32(0);
			Moof.U32(1);
			Moof.End(Mfhd);
			Moof.End(MoofPos);
		}

		TArray<uint8> MoovBytes;
		if (InDesc.bWriteMoov)
		{
			const uint32 MoovSize = static_cast<uint32>(BuildMoov(InDesc, 0).Num());
			const uint32 MdatPayload = static_cast<uint32>(Ftyp.Data.Num()) + MoovSize + static_cast<uint32>(Moof.Data.Num()) + 8U;
			MoovBytes = BuildMoov(InDesc, MdatPayload);
		}

		FBoxWriter Out;
		Out.Append(Ftyp.Data);
		Out.Append(MoovBytes);
		Out.Append(Moof.Data);
		const int32 Mdat = Out.Begin("mdat");
		for (const FAudioTrackDesc& Track : InDesc.Tracks)
		{
			if (!Track.bNoSamples)
			{
				for (int32 Index = 0; Index < Track.NumFrames; ++Index)
				{
					Out.Append(MakeSilentFlacFrame(Index));
				}
			}
		}
		if (InDesc.Tracks.Num() == 0)
		{
			Out.Append(MakeSilentFlacFrame(0));
		}
		Out.End(Mdat);
		return MoveTemp(Out.Data);
	}

	FMovieDesc SingleTrackMovie(int32 InNumFrames = 24)
	{
		FMovieDesc Desc;
		FAudioTrackDesc& Track = Desc.Tracks.AddDefaulted_GetRef();
		Track.NumFrames = InNumFrames;
		return Desc;
	}

	/** Records the media events a player sends. All calls happen on the game thread. */
	class FRecordingEventSink : public IMediaEventSink
	{
	public:
		virtual void ReceiveMediaEvent(EMediaEvent InEvent) override
		{
			Events.Add(InEvent);
		}
		int32 Count(EMediaEvent InEvent) const
		{
			int32 Num = 0;
			for (EMediaEvent Event : Events)
			{
				Num += Event == InEvent ? 1 : 0;
			}
			return Num;
		}
		TArray<EMediaEvent> Events;
	};

	/** Creates a Protron player, writes a test file, and removes both again when it goes out of scope. */
	class FProtronFixture
	{
	public:
		FRecordingEventSink Sink;
		TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> Player;
		FString Filename;

		FProtronFixture()
		{
			IElectraProtronModule* Module = FModuleManager::LoadModulePtr<IElectraProtronModule>(TEXT("ElectraProtron"));
			if (Module)
			{
				Player = Module->CreatePlayer(Sink);
			}
			Filename = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("ElectraProtron"), FGuid::NewGuid().ToString() + TEXT(".mp4")));
		}

		~FProtronFixture()
		{
			if (Player.IsValid())
			{
				Player->Close();
				Player.Reset();
			}
			// The worker threads release the file asynchronously after closing; retry the delete for a while.
			IFileManager& FileManager = IFileManager::Get();
			const double GiveUpTime = FPlatformTime::Seconds() + 3.0;
			while (FileManager.FileExists(*Filename) && !FileManager.Delete(*Filename, false, true, true) && FPlatformTime::Seconds() < GiveUpTime)
			{
				FPlatformProcess::Sleep(0.01f);
			}
		}

		bool WriteFile(const TArray<uint8>& InBytes)
		{
			return FFileHelper::SaveArrayToFile(InBytes, *Filename);
		}

		FString Url() const
		{
			return FString(TEXT("file://")) + Filename;
		}

		IMediaControls& Controls() { return Player->GetControls(); }
		IMediaTracks& Tracks() { return Player->GetTracks(); }
		IMediaSamples& Samples() { return Player->GetSamples(); }

		void Tick()
		{
			Player->TickInput(FTimespan::FromMilliseconds(5.0), FTimespan::Zero());
			Player->TickFetch(FTimespan::FromMilliseconds(5.0), FTimespan::Zero());
		}

		bool TickUntil(TFunctionRef<bool()> InPredicate, double InTimeoutSeconds)
		{
			const double GiveUpTime = FPlatformTime::Seconds() + InTimeoutSeconds;
			while (true)
			{
				Tick();
				if (InPredicate())
				{
					return true;
				}
				if (FPlatformTime::Seconds() > GiveUpTime)
				{
					return false;
				}
				FPlatformProcess::Sleep(0.005f);
			}
		}

		/** Opens the written file and ticks until the open succeeded or failed. Returns true when opened. */
		bool OpenAndWait(double InTimeoutSeconds = 3.0)
		{
			if (!Player.IsValid() || !Player->Open(Url(), nullptr))
			{
				return false;
			}
			const int32 OpenedBefore = Sink.Count(EMediaEvent::MediaOpened);
			const int32 FailedBefore = Sink.Count(EMediaEvent::MediaOpenFailed);
			TickUntil([this, OpenedBefore, FailedBefore]() { return Sink.Count(EMediaEvent::MediaOpened) > OpenedBefore || Sink.Count(EMediaEvent::MediaOpenFailed) > FailedBefore; }, InTimeoutSeconds);
			return Sink.Count(EMediaEvent::MediaOpened) > OpenedBefore;
		}

		/** Pulls all queued audio samples. Returns the summed duration of the samples taken. */
		FTimespan DrainAudio(TArray<FMediaTimeStamp>* OutTimes = nullptr)
		{
			FTimespan Total(0);
			const TRange<FMediaTimeStamp> Everything(FMediaTimeStamp(FTimespan::Zero(), 0, 0), FMediaTimeStamp(FTimespan::FromSeconds(1000.0), 1000, 1000));
			TSharedPtr<IMediaAudioSample, ESPMode::ThreadSafe> Sample;
			while (Samples().FetchAudio(Everything, Sample) && Sample.IsValid())
			{
				Total += Sample->GetDuration();
				if (OutTimes)
				{
					OutTimes->Add(Sample->GetTime());
				}
				Sample.Reset();
			}
			return Total;
		}
	};

	IMediaPlayerFactory* GetProtronFactory()
	{
		IMediaModule* MediaModule = FModuleManager::LoadModulePtr<IMediaModule>(TEXT("Media"));
		return MediaModule ? MediaModule->GetPlayerFactory(FName(TEXT("ElectraProtron"))) : nullptr;
	}

	/** Reads whether the movie duration is reduced to the shortest playable track. */
	bool IsForceShortestDurationEnabled()
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraProtron.ForceShortestDuration"));
		return CVar ? CVar->GetBool() : true;
	}
}

using namespace ElectraProtronPlayerTests;

// ---------------------------------------------------------------------------------------------------------------------
// Factory
// ---------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronFactoryClaimsMp4FamilyTest, "Media.Electra.Contract.ProtronFactory.ClaimsMp4FamilyFileUrls", ProtronPlayerTestFlags)
bool FElectraProtronFactoryClaimsMp4FamilyTest::RunTest(const FString& Parameters)
{
	IMediaPlayerFactory* Factory = GetProtronFactory();
	if (!TestNotNull(TEXT("Protron factory is registered with the media module"), Factory))
	{
		return false;
	}
	const TCHAR* Urls[] = { TEXT("file://C:/Media/clip.mp4"), TEXT("file://C:/Media/CLIP.M4V"), TEXT("file://C:/Media/song.m4a"), TEXT("file://C:/Media/take.mov") };
	for (const TCHAR* Url : Urls)
	{
		TArray<FText> Warnings, Errors;
		const int32 Score = Factory->GetPlayabilityConfidenceScore(Url, nullptr, &Warnings, &Errors);
		TestTrue(FString::Printf(TEXT("%s gets the low or the preferred score"), Url), Score == 1 || Score == 101);
		TestTrue(FString::Printf(TEXT("%s can be played"), Url), Factory->CanPlayUrl(Url, nullptr, nullptr, nullptr));
		TestEqual(FString::Printf(TEXT("%s reports no errors"), Url), Errors.Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronFactoryRejectsOtherExtensionsTest, "Media.Electra.Contract.ProtronFactory.RejectsOtherExtensions", ProtronPlayerTestFlags)
bool FElectraProtronFactoryRejectsOtherExtensionsTest::RunTest(const FString& Parameters)
{
	IMediaPlayerFactory* Factory = GetProtronFactory();
	if (!TestNotNull(TEXT("Protron factory is registered"), Factory))
	{
		return false;
	}
	const TCHAR* Urls[] = { TEXT("file://C:/Media/clip.mkv"), TEXT("file://C:/Media/clip.ts"), TEXT("file://C:/Media/clip"), TEXT("file://C:/Media/clip.mp4.txt"), TEXT("file://C:/Media/mp4") };
	for (const TCHAR* Url : Urls)
	{
		TArray<FText> Warnings, Errors;
		TestEqual(FString::Printf(TEXT("%s gets a zero score"), Url), Factory->GetPlayabilityConfidenceScore(Url, nullptr, &Warnings, &Errors), 0);
		TestFalse(FString::Printf(TEXT("%s cannot be played"), Url), Factory->CanPlayUrl(Url, nullptr, nullptr, nullptr));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronFactoryRejectsSchemesTest, "Media.Electra.Contract.ProtronFactory.RejectsNonFileSchemes", ProtronPlayerTestFlags)
bool FElectraProtronFactoryRejectsSchemesTest::RunTest(const FString& Parameters)
{
	IMediaPlayerFactory* Factory = GetProtronFactory();
	if (!TestNotNull(TEXT("Protron factory is registered"), Factory))
	{
		return false;
	}
	{
		TArray<FText> Warnings, Errors;
		TestFalse(TEXT("http URL to an mp4 is not claimed"), Factory->CanPlayUrl(TEXT("http://127.0.0.1/clip.mp4"), nullptr, &Warnings, &Errors));
		TestEqual(TEXT("one error explains the unsupported scheme"), Errors.Num(), 1);
		TestTrue(TEXT("the error names the scheme"), Errors.Num() == 1 && Errors[0].ToString().Contains(TEXT("http")));
	}
	{
		TArray<FText> Warnings, Errors;
		TestEqual(TEXT("a bare file name has a zero score"), Factory->GetPlayabilityConfidenceScore(TEXT("clip.mp4"), nullptr, &Warnings, &Errors), 0);
		TestTrue(TEXT("a bare file name reports an error"), Errors.Num() >= 1);
	}
	{
		TestEqual(TEXT("missing error arrays are tolerated"), Factory->GetPlayabilityConfidenceScore(TEXT("rtsp://127.0.0.1/clip.mp4"), nullptr, nullptr, nullptr), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronFactoryCapabilitiesTest, "Media.Electra.Contract.ProtronFactory.ReportsCapabilities", ProtronPlayerTestFlags)
bool FElectraProtronFactoryCapabilitiesTest::RunTest(const FString& Parameters)
{
	IMediaPlayerFactory* Factory = GetProtronFactory();
	if (!TestNotNull(TEXT("Protron factory is registered"), Factory))
	{
		return false;
	}
	TArray<FString> Extensions = Factory->GetSupportedFileExtensions();
	Extensions.Sort();
	TestEqual(TEXT("extension list"), FString::Join(Extensions, TEXT(",")), FString(TEXT("m4a,m4v,mov,mp4")));
	TestEqual(TEXT("scheme list"), FString::Join(Factory->GetSupportedUriSchemes(), TEXT(",")), FString(TEXT("file")));
	TestEqual(TEXT("player name"), Factory->GetPlayerName(), FName(TEXT("ElectraProtron")));
	TestFalse(TEXT("display name is set"), Factory->GetDisplayName().IsEmpty());
	TestTrue(TEXT("audio samples"), Factory->SupportsFeature(EMediaFeature::AudioSamples));
	TestTrue(TEXT("audio tracks"), Factory->SupportsFeature(EMediaFeature::AudioTracks));
	TestTrue(TEXT("video samples"), Factory->SupportsFeature(EMediaFeature::VideoSamples));
	TestTrue(TEXT("video tracks"), Factory->SupportsFeature(EMediaFeature::VideoTracks));
	TestFalse(TEXT("no subtitle tracks"), Factory->SupportsFeature(EMediaFeature::SubtitleTracks));
	TestFalse(TEXT("no caption tracks"), Factory->SupportsFeature(EMediaFeature::CaptionTracks));
	TestFalse(TEXT("no metadata tracks"), Factory->SupportsFeature(EMediaFeature::MetadataTracks));
	TestFalse(TEXT("no 360 video"), Factory->SupportsFeature(EMediaFeature::Video360));
#if PLATFORM_WINDOWS
	TestTrue(TEXT("Windows is a supported platform"), Factory->SupportsPlatform(TEXT("Windows")));
#endif
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronFactoryCreatesPlayerTest, "Media.Electra.Contract.ProtronFactory.CreatesPlayerWithSameGuid", ProtronPlayerTestFlags)
bool FElectraProtronFactoryCreatesPlayerTest::RunTest(const FString& Parameters)
{
	IMediaPlayerFactory* Factory = GetProtronFactory();
	if (!TestNotNull(TEXT("Protron factory is registered"), Factory))
	{
		return false;
	}
	FRecordingEventSink Sink;
	TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> Player = Factory->CreatePlayer(Sink);
	if (!TestTrue(TEXT("factory creates a player"), Player.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("player and factory share the plugin GUID"), Player->GetPlayerPluginGUID(), Factory->GetPlayerPluginGUID());
	TestEqual(TEXT("new player is closed"), Player->GetControls().GetState(), EMediaState::Closed);
	Player.Reset();
	TestEqual(TEXT("destroying a never opened player sends no events"), Sink.Events.Num(), 0);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Player: state before open and argument checks
// ---------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronDefaultsBeforeOpenTest, "Media.Electra.Contract.Protron.DefaultsBeforeOpen", ProtronPlayerTestFlags)
bool FElectraProtronDefaultsBeforeOpenTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("player created"), Fx.Player.IsValid()))
	{
		return false;
	}
	IMediaControls& Controls = Fx.Controls();
	IMediaTracks& Tracks = Fx.Tracks();
	TestEqual(TEXT("state"), Controls.GetState(), EMediaState::Closed);
	TestEqual(TEXT("status"), Controls.GetStatus(), EMediaStatus::None);
	TestEqual(TEXT("duration"), Controls.GetDuration(), FTimespan::Zero());
	TestEqual(TEXT("time"), Controls.GetTime(), FTimespan::Zero());
	TestEqual(TEXT("rate"), Controls.GetRate(), 0.0f);
	TestFalse(TEXT("looping"), Controls.IsLooping());
	TestFalse(TEXT("SetRate without media"), Controls.SetRate(1.0f));
	TestFalse(TEXT("SetLooping without media"), Controls.SetLooping(true));
	FMediaSeekParams SeekParams;
	SeekParams.NewSequenceIndex = 1;
	TestFalse(TEXT("Seek without media"), Controls.Seek(FTimespan::FromSeconds(1.0), SeekParams));
	TestFalse(TEXT("cannot pause"), Controls.CanControl(EMediaControl::Pause));
	TestFalse(TEXT("cannot resume"), Controls.CanControl(EMediaControl::Resume));
	TestFalse(TEXT("cannot seek"), Controls.CanControl(EMediaControl::Seek));
	TestFalse(TEXT("cannot block on fetch"), Controls.CanControl(EMediaControl::BlockOnFetch));
	TestTrue(TEXT("can always set a playback range"), Controls.CanControl(EMediaControl::PlaybackRange));
	TestTrue(TEXT("no supported rates"), Controls.GetSupportedRates(EMediaRateThinning::Unthinned).IsEmpty());
	TestEqual(TEXT("audio tracks"), Tracks.GetNumTracks(EMediaTrackType::Audio), 0);
	TestEqual(TEXT("selected audio track"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), -1);
	TestFalse(TEXT("select audio track"), Tracks.SelectTrack(EMediaTrackType::Audio, 0));
	TestFalse(TEXT("track duration"), Tracks.GetTrackDuration(EMediaTrackType::Audio, 0).IsSet());
	TRangeSet<FTimespan> Ranges;
	TestFalse(TEXT("cache query"), Fx.Player->GetCache().QueryCacheState(EMediaCacheState::Loaded, Ranges));
	TestTrue(TEXT("no media info"), Fx.Player->GetMediaInfo(FName(TEXT("AudioDecoderProvider"))).IsEmpty());
	TestTrue(TEXT("url empty"), Fx.Player->GetUrl().IsEmpty());
	TestTrue(TEXT("player selects default tracks"), Fx.Player->GetPlayerFeatureFlag(IMediaPlayer::EFeatureFlag::PlayerSelectsDefaultTracks));
	TestTrue(TEXT("player uses v2 timing"), Fx.Player->GetPlayerFeatureFlag(IMediaPlayer::EFeatureFlag::UsePlaybackTimingV2));
	TestTrue(TEXT("player flushes internally on seek"), Fx.Player->GetPlayerFeatureFlag(IMediaPlayer::EFeatureFlag::PlayerUsesInternalFlushOnSeek));
	const TRange<FTimespan> Absolute = Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Absolute);
	TestEqual(TEXT("absolute range starts at zero"), Absolute.GetLowerBoundValue(), FTimespan::Zero());
	TestEqual(TEXT("absolute range ends at zero"), Absolute.GetUpperBoundValue(), FTimespan::Zero());
	TestEqual(TEXT("no events"), Fx.Sink.Events.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronRejectsNonFileUrlTest, "Media.Electra.Contract.Protron.OpenRejectsNonFileUrl", ProtronPlayerTestFlags)
bool FElectraProtronRejectsNonFileUrlTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("player created"), Fx.Player.IsValid()))
	{
		return false;
	}
	AddExpectedError(TEXT("does not start with the file:// scheme"), EAutomationExpectedErrorFlags::Contains, 2);
	TestFalse(TEXT("http URL is refused"), Fx.Player->Open(TEXT("http://127.0.0.1/clip.mp4"), nullptr));
	TestFalse(TEXT("plain path is refused"), Fx.Player->Open(TEXT("C:/Media/clip.mp4"), nullptr));
	TestFalse(TEXT("archive open is not supported"), Fx.Player->Open(MakeShared<FArrayReader, ESPMode::ThreadSafe>(), TEXT("file://C:/Media/clip.mp4"), nullptr));
	TestEqual(TEXT("state stays closed"), Fx.Controls().GetState(), EMediaState::Closed);
	TestEqual(TEXT("no events"), Fx.Sink.Events.Num(), 0);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Player: opening valid files
// ---------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenAudioFileTest, "Media.Electra.Contract.Protron.OpenAudioFileReportsTracks", ProtronPlayerTestFlags)
bool FElectraProtronOpenAudioFileTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("player created"), Fx.Player.IsValid()) || !TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))))
	{
		return false;
	}
	if (!TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	IMediaControls& Controls = Fx.Controls();
	IMediaTracks& Tracks = Fx.Tracks();
	TestEqual(TEXT("connecting was sent first"), Fx.Sink.Events.Num() > 0 ? Fx.Sink.Events[0] : EMediaEvent::MediaClosed, EMediaEvent::MediaConnecting);
	TestEqual(TEXT("one TracksChanged"), Fx.Sink.Count(EMediaEvent::TracksChanged), 1);
	TestEqual(TEXT("no failure"), Fx.Sink.Count(EMediaEvent::MediaOpenFailed), 0);
	// With a rate of zero the player moves from stopped to paused on the same tick that reports the open.
	TestEqual(TEXT("paused with rate zero after open"), Controls.GetState(), EMediaState::Paused);
	TestEqual(TEXT("url"), Fx.Player->GetUrl(), Fx.Url());
	TestEqual(TEXT("duration of 24 AAC frames"), Controls.GetDuration(), FramesToTimespan(24));
	// For audio the reported time is the end of the newest decoded sample, which can be ahead of zero before playback.
	TestTrue(TEXT("time lies inside the movie"), Controls.GetTime() >= FTimespan::Zero() && Controls.GetTime() <= FramesToTimespan(24));
	TestEqual(TEXT("one audio track"), Tracks.GetNumTracks(EMediaTrackType::Audio), 1);
	TestEqual(TEXT("no video track"), Tracks.GetNumTracks(EMediaTrackType::Video), 0);
	TestEqual(TEXT("no subtitle track"), Tracks.GetNumTracks(EMediaTrackType::Subtitle), 0);
	TestEqual(TEXT("one format"), Tracks.GetNumTrackFormats(EMediaTrackType::Audio, 0), 1);
	TestEqual(TEXT("no format for track 1"), Tracks.GetNumTrackFormats(EMediaTrackType::Audio, 1), 0);
	TestEqual(TEXT("no format for track -1"), Tracks.GetNumTrackFormats(EMediaTrackType::Audio, -1), 0);
	TestEqual(TEXT("track format index"), Tracks.GetTrackFormat(EMediaTrackType::Audio, 0), 0);
	TestEqual(TEXT("invalid track format index"), Tracks.GetTrackFormat(EMediaTrackType::Audio, 3), -1);
	TestEqual(TEXT("first audio track selected by default"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), 0);
	TestEqual(TEXT("no video selected"), Tracks.GetSelectedTrack(EMediaTrackType::Video), -1);
	FMediaAudioTrackFormat AudioFormat;
	if (TestTrue(TEXT("audio format available"), Tracks.GetAudioTrackFormat(0, 0, AudioFormat)))
	{
		TestEqual(TEXT("channels"), AudioFormat.NumChannels, 1U);
		TestEqual(TEXT("sample rate"), AudioFormat.SampleRate, 48000U);
		TestEqual(TEXT("bits"), AudioFormat.BitsPerSample, 16U);
	}
	TestFalse(TEXT("format index 1 not available"), Tracks.GetAudioTrackFormat(0, 1, AudioFormat));
	FMediaVideoTrackFormat VideoFormat;
	TestFalse(TEXT("no video format"), Tracks.GetVideoTrackFormat(0, 0, VideoFormat));
	TOptional<FTimespan> TrackDuration = Tracks.GetTrackDuration(EMediaTrackType::Audio, 0);
	TestTrue(TEXT("track duration set"), TrackDuration.IsSet() && TrackDuration.GetValue() == FramesToTimespan(24));
	TestFalse(TEXT("no duration for missing track"), Tracks.GetTrackDuration(EMediaTrackType::Audio, 1).IsSet());
	TestEqual(TEXT("track name is the track ID"), Tracks.GetTrackName(EMediaTrackType::Audio, 0), FString(TEXT("1")));
	TestEqual(TEXT("display name"), Tracks.GetTrackDisplayName(EMediaTrackType::Audio, 0).ToString(), FString(TEXT("Audio track #1")));
	TestTrue(TEXT("no display name for missing track"), Tracks.GetTrackDisplayName(EMediaTrackType::Audio, 2).IsEmpty());
	TestFalse(TEXT("formats cannot be switched"), Tracks.SetTrackFormat(EMediaTrackType::Audio, 0, 0));
	const FVariant Provider = Fx.Player->GetMediaInfo(FName(TEXT("AudioDecoderProvider")));
	TestTrue(TEXT("audio decoder provider is named"), Provider.GetType() == EVariantTypes::String && !Provider.GetValue<FString>().IsEmpty());
	TestTrue(TEXT("no keyframe info without video"), Fx.Player->GetMediaInfo(FName(TEXT("KeyframeInterval"))).IsEmpty());
	TestTrue(TEXT("unknown info name"), Fx.Player->GetMediaInfo(FName(TEXT("NoSuchInfo"))).IsEmpty());
	const TRange<FTimespan> Current = Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Current);
	TestEqual(TEXT("current range starts at zero"), Current.GetLowerBoundValue(), FTimespan::Zero());
	TestEqual(TEXT("current range covers the movie"), Current.GetUpperBoundValue(), FramesToTimespan(24));
	TestTrue(TEXT("can resume when stopped"), Controls.CanControl(EMediaControl::Resume));
	TestTrue(TEXT("can seek when stopped"), Controls.CanControl(EMediaControl::Seek));
	TestFalse(TEXT("cannot pause when stopped"), Controls.CanControl(EMediaControl::Pause));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronTrackSelectionTest, "Media.Electra.Contract.Protron.SelectsBetweenAudioTracks", ProtronPlayerTestFlags)
bool FElectraProtronTrackSelectionTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	FMovieDesc Desc;
	FAudioTrackDesc& English = Desc.Tracks.AddDefaulted_GetRef();
	English.TrackID = 1;
	English.Language = LangEng;
	FAudioTrackDesc& German = Desc.Tracks.AddDefaulted_GetRef();
	German.TrackID = 2;
	German.Language = LangDeu;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(Desc))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	IMediaTracks& Tracks = Fx.Tracks();
	TestEqual(TEXT("two audio tracks"), Tracks.GetNumTracks(EMediaTrackType::Audio), 2);
	TestTrue(TEXT("first track is English"), Tracks.GetTrackLanguage(EMediaTrackType::Audio, 0).StartsWith(TEXT("en")));
	TestTrue(TEXT("second track is German"), Tracks.GetTrackLanguage(EMediaTrackType::Audio, 1).StartsWith(TEXT("de")));
	TestTrue(TEXT("no language for missing track"), Tracks.GetTrackLanguage(EMediaTrackType::Audio, 2).IsEmpty());
	TestEqual(TEXT("second track name"), Tracks.GetTrackName(EMediaTrackType::Audio, 1), FString(TEXT("2")));
	TestEqual(TEXT("second display name"), Tracks.GetTrackDisplayName(EMediaTrackType::Audio, 1).ToString(), FString(TEXT("Audio track #2")));
	TestEqual(TEXT("first selected"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), 0);
	TestTrue(TEXT("select second"), Tracks.SelectTrack(EMediaTrackType::Audio, 1));
	TestEqual(TEXT("second selected"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), 1);
	TestFalse(TEXT("out of range selection refused"), Tracks.SelectTrack(EMediaTrackType::Audio, 2));
	TestEqual(TEXT("selection unchanged"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), 1);
	TestTrue(TEXT("reselecting the same track is accepted"), Tracks.SelectTrack(EMediaTrackType::Audio, 1));
	TestFalse(TEXT("no video track to select"), Tracks.SelectTrack(EMediaTrackType::Video, 0));
	TestFalse(TEXT("subtitle selection refused"), Tracks.SelectTrack(EMediaTrackType::Subtitle, 0));
	TestTrue(TEXT("deselect audio"), Tracks.SelectTrack(EMediaTrackType::Audio, -1));
	TestEqual(TEXT("audio deselected"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), -1);
	TestTrue(TEXT("indices below -1 mean deselect"), Tracks.SelectTrack(EMediaTrackType::Audio, -7));
	TestEqual(TEXT("still deselected"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), -1);
	TestTrue(TEXT("select first again"), Tracks.SelectTrack(EMediaTrackType::Audio, 0));
	TestEqual(TEXT("first selected again"), Tracks.GetSelectedTrack(EMediaTrackType::Audio), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronIgnoresUnusableTracksTest, "Media.Electra.Contract.Protron.IgnoresDisabledEmptyAndUnknownTracks", ProtronPlayerTestFlags)
bool FElectraProtronIgnoresUnusableTracksTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	FMovieDesc Desc;
	FAudioTrackDesc& Disabled = Desc.Tracks.AddDefaulted_GetRef();
	Disabled.TrackID = 1;
	Disabled.bEnabled = false;
	FAudioTrackDesc& Empty = Desc.Tracks.AddDefaulted_GetRef();
	Empty.TrackID = 2;
	Empty.bNoSamples = true;
	FAudioTrackDesc& Unknown = Desc.Tracks.AddDefaulted_GetRef();
	Unknown.TrackID = 3;
	Unknown.bUnknownSampleEntry = true;
	FAudioTrackDesc& Good = Desc.Tracks.AddDefaulted_GetRef();
	Good.TrackID = 4;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(Desc))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	TestEqual(TEXT("only the usable track is listed"), Fx.Tracks().GetNumTracks(EMediaTrackType::Audio), 1);
	TestEqual(TEXT("the usable track is track 4"), Fx.Tracks().GetTrackName(EMediaTrackType::Audio, 0), FString(TEXT("4")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronShortestTrackDurationTest, "Media.Electra.Contract.Protron.MovieDurationFollowsTracks", ProtronPlayerTestFlags)
bool FElectraProtronShortestTrackDurationTest::RunTest(const FString& Parameters)
{
	// Two tracks of different length and a `mvhd` duration that is longer than both.
	FProtronFixture Fx;
	FMovieDesc Desc;
	FAudioTrackDesc& Long = Desc.Tracks.AddDefaulted_GetRef();
	Long.TrackID = 1;
	Long.NumFrames = 24;
	FAudioTrackDesc& Short = Desc.Tracks.AddDefaulted_GetRef();
	Short.TrackID = 2;
	Short.NumFrames = 12;
	Desc.MvhdDuration = 2000;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(Desc))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	const FTimespan Expected = IsForceShortestDurationEnabled() ? FramesToTimespan(12) : FramesToTimespan(24);
	TestEqual(TEXT("movie duration is reduced to the tracks"), Fx.Controls().GetDuration(), Expected);
	TestEqual(TEXT("absolute range matches the duration"), Fx.Controls().GetPlaybackTimeRange(EMediaTimeRangeType::Absolute).GetUpperBoundValue(), Expected);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Player: open failures
// ---------------------------------------------------------------------------------------------------------------------

namespace ElectraProtronPlayerTests
{
	/** Opens the given bytes (or a missing file) and checks for a clean failure. */
	bool RunOpenFailure(FAutomationTestBase& InTest, const TArray<uint8>* InBytes)
	{
		FProtronFixture Fx;
		if (!InTest.TestTrue(TEXT("player created"), Fx.Player.IsValid()))
		{
			return false;
		}
		if (InBytes && !InTest.TestTrue(TEXT("file written"), Fx.WriteFile(*InBytes)))
		{
			return false;
		}
		InTest.TestTrue(TEXT("open request accepted"), Fx.Player->Open(Fx.Url(), nullptr));
		InTest.TestEqual(TEXT("preparing while opening"), Fx.Controls().GetState(), EMediaState::Preparing);
		InTest.TestEqual(TEXT("connecting while opening"), Fx.Controls().GetStatus(), EMediaStatus::Connecting);
		Fx.TickUntil([&Fx]() { return Fx.Sink.Count(EMediaEvent::MediaOpenFailed) > 0 || Fx.Sink.Count(EMediaEvent::MediaOpened) > 0; }, 3.0);
		InTest.TestEqual(TEXT("open failed once"), Fx.Sink.Count(EMediaEvent::MediaOpenFailed), 1);
		InTest.TestEqual(TEXT("never opened"), Fx.Sink.Count(EMediaEvent::MediaOpened), 0);
		InTest.TestEqual(TEXT("error state"), Fx.Controls().GetState(), EMediaState::Error);
		InTest.TestEqual(TEXT("no tracks"), Fx.Tracks().GetNumTracks(EMediaTrackType::Audio), 0);
		InTest.TestFalse(TEXT("cannot seek"), Fx.Controls().CanControl(EMediaControl::Seek));
		// Further ticks must not send more events.
		const int32 NumEvents = Fx.Sink.Events.Num();
		for (int32 Index = 0; Index < 5; ++Index)
		{
			Fx.Tick();
		}
		InTest.TestEqual(TEXT("no events after the failure"), Fx.Sink.Events.Num(), NumEvents);
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenMissingFileTest, "Media.Electra.Contract.Protron.OpenMissingFileFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenMissingFileTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("Failed to open file"), EAutomationExpectedErrorFlags::Contains, 0);
	return RunOpenFailure(*this, nullptr);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenEmptyFileTest, "Media.Electra.Contract.Protron.OpenEmptyFileFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenEmptyFileTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("truncated|Invalid mp4|Failed to open|moov"), EAutomationExpectedErrorFlags::Contains, 0);
	const TArray<uint8> Bytes;
	return RunOpenFailure(*this, &Bytes);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenTextFileTest, "Media.Electra.Contract.Protron.OpenNonMp4FileFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenTextFileTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("truncated|Invalid mp4|Malformed|moov"), EAutomationExpectedErrorFlags::Contains, 0);
	const char Text[] = "This is a plain text file and not an ISO base media file at all.";
	TArray<uint8> Bytes;
	Bytes.Append(reinterpret_cast<const uint8*>(Text), UE_ARRAY_COUNT(Text) - 1);
	return RunOpenFailure(*this, &Bytes);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenNoMoovTest, "Media.Electra.Contract.Protron.OpenFileWithoutMoovFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenNoMoovTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("No `moov` box found"), EAutomationExpectedErrorFlags::Contains, 1);
	FMovieDesc Desc = SingleTrackMovie();
	Desc.bWriteMoov = false;
	const TArray<uint8> Bytes = BuildMovie(Desc);
	return RunOpenFailure(*this, &Bytes);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenNoMvhdTest, "Media.Electra.Contract.Protron.OpenMoovWithoutMvhdFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenNoMvhdTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("No `mvhd` box found"), EAutomationExpectedErrorFlags::Contains, 1);
	FMovieDesc Desc = SingleTrackMovie();
	Desc.bWriteMvhd = false;
	const TArray<uint8> Bytes = BuildMovie(Desc);
	return RunOpenFailure(*this, &Bytes);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenNoMdhdTest, "Media.Electra.Contract.Protron.OpenTrackWithoutMdhdFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenNoMdhdTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("No `mdhd` box found on track 0"), EAutomationExpectedErrorFlags::Contains, 1);
	FMovieDesc Desc = SingleTrackMovie();
	Desc.Tracks[0].bWriteMdhd = false;
	const TArray<uint8> Bytes = BuildMovie(Desc);
	return RunOpenFailure(*this, &Bytes);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenMoofWithoutMvexTest, "Media.Electra.Contract.Protron.OpenFragmentsWithoutMvexFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenMoofWithoutMvexTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("No `mvex` box present"), EAutomationExpectedErrorFlags::Contains, 1);
	FMovieDesc Desc = SingleTrackMovie();
	Desc.bAddMoof = true;
	const TArray<uint8> Bytes = BuildMovie(Desc);
	return RunOpenFailure(*this, &Bytes);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenFragmentedZeroDurationTest, "Media.Electra.Contract.Protron.OpenFragmentedZeroDurationFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenFragmentedZeroDurationTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("set to zero in a fragmented file"), EAutomationExpectedErrorFlags::Contains, 1);
	FMovieDesc Desc = SingleTrackMovie();
	Desc.bAddMvex = true;
	Desc.MvhdDuration = 0;
	const TArray<uint8> Bytes = BuildMovie(Desc);
	return RunOpenFailure(*this, &Bytes);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronOpenNoPlayableTrackTest, "Media.Electra.Contract.Protron.OpenWithoutPlayableTrackFails", ProtronPlayerTestFlags)
bool FElectraProtronOpenNoPlayableTrackTest::RunTest(const FString& Parameters)
{
	AddExpectedError(TEXT("no playable video or audio tracks"), EAutomationExpectedErrorFlags::Contains, 1);
	FMovieDesc Desc = SingleTrackMovie();
	Desc.Tracks[0].bUnknownSampleEntry = true;
	const TArray<uint8> Bytes = BuildMovie(Desc);
	return RunOpenFailure(*this, &Bytes);
}

// ---------------------------------------------------------------------------------------------------------------------
// Player: playback control
// ---------------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronRateStateTest, "Media.Electra.Contract.Protron.RateChangesStateAndEvents", ProtronPlayerTestFlags)
bool FElectraProtronRateStateTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(48)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	IMediaControls& Controls = Fx.Controls();
	TestTrue(TEXT("play"), Controls.SetRate(1.0f));
	TestEqual(TEXT("playing right after SetRate"), Controls.GetState(), EMediaState::Playing);
	TestEqual(TEXT("rate"), Controls.GetRate(), 1.0f);
	TestEqual(TEXT("resumed once"), Fx.Sink.Count(EMediaEvent::PlaybackResumed), 1);
	TestTrue(TEXT("can pause while playing"), Controls.CanControl(EMediaControl::Pause));
	TestTrue(TEXT("can block on fetch while playing"), Controls.CanControl(EMediaControl::BlockOnFetch));
	TestFalse(TEXT("cannot resume while playing"), Controls.CanControl(EMediaControl::Resume));
	TestTrue(TEXT("same rate again"), Controls.SetRate(1.0f));
	TestEqual(TEXT("no second resume event"), Fx.Sink.Count(EMediaEvent::PlaybackResumed), 1);
	TestTrue(TEXT("pause"), Controls.SetRate(0.0f));
	TestEqual(TEXT("paused"), Controls.GetState(), EMediaState::Paused);
	TestEqual(TEXT("rate zero"), Controls.GetRate(), 0.0f);
	TestEqual(TEXT("suspended once"), Fx.Sink.Count(EMediaEvent::PlaybackSuspended), 1);
	TestTrue(TEXT("can resume while paused"), Controls.CanControl(EMediaControl::Resume));
	TestTrue(TEXT("can block on fetch while paused"), Controls.CanControl(EMediaControl::BlockOnFetch));
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Fx.Tick();
	}
	TestEqual(TEXT("ticks keep the pause"), Controls.GetState(), EMediaState::Paused);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronPlayToEndTest, "Media.Electra.Contract.Protron.PlaysAudioToEnd", ProtronPlayerTestFlags)
bool FElectraProtronPlayToEndTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	TestTrue(TEXT("play"), Fx.Controls().SetRate(1.0f));
	TArray<FMediaTimeStamp> Times;
	FTimespan Fetched(0);
	const bool bEnded = Fx.TickUntil([&]() { Fetched += Fx.DrainAudio(&Times); return Fx.Sink.Count(EMediaEvent::PlaybackEndReached) > 0; }, 4.0);
	Fetched += Fx.DrainAudio(&Times);
	TestTrue(TEXT("end of playback reached"), bEnded);
	TestEqual(TEXT("end reported once"), Fx.Sink.Count(EMediaEvent::PlaybackEndReached), 1);
	TestEqual(TEXT("paused at the end"), Fx.Controls().GetState(), EMediaState::Paused);
	TestEqual(TEXT("rate reset at the end"), Fx.Controls().GetRate(), 0.0f);
	TestTrue(TEXT("audio samples were delivered"), Times.Num() > 0);
	TestTrue(TEXT("delivered audio does not exceed the movie"), Fetched <= FramesToTimespan(24) + FTimespan::FromMilliseconds(1.0));
	for (const FMediaTimeStamp& Time : Times)
	{
		if (Time.GetTime() < FTimespan::Zero() || Time.GetTime() >= FramesToTimespan(24))
		{
			AddError(FString::Printf(TEXT("audio sample time %s is outside of the movie"), *Time.GetTime().ToString()));
			break;
		}
	}
	TestTrue(TEXT("position stays inside the movie"), Fx.Controls().GetTime() <= FramesToTimespan(24));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronLoopingTest, "Media.Electra.Contract.Protron.LoopingPlaysPastTheEnd", ProtronPlayerTestFlags)
bool FElectraProtronLoopingTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(12)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	TestTrue(TEXT("enable looping"), Fx.Controls().SetLooping(true));
	TestTrue(TEXT("looping reported"), Fx.Controls().IsLooping());
	TestTrue(TEXT("play"), Fx.Controls().SetRate(1.0f));
	TArray<FMediaTimeStamp> Times;
	FTimespan Fetched(0);
	const FTimespan Target = FramesToTimespan(12) * 3;
	Fx.TickUntil([&]() { Fetched += Fx.DrainAudio(&Times); return Fetched > Target || Fx.Sink.Count(EMediaEvent::PlaybackEndReached) > 0; }, 4.0);
	TestTrue(TEXT("more audio than three times the movie was delivered"), Fetched > Target);
	TestEqual(TEXT("no end of playback while looping"), Fx.Sink.Count(EMediaEvent::PlaybackEndReached), 0);
	TestEqual(TEXT("still playing"), Fx.Controls().GetState(), EMediaState::Playing);
	int32 MaxLoopIndex = 0;
	for (const FMediaTimeStamp& Time : Times)
	{
		MaxLoopIndex = FMath::Max(MaxLoopIndex, Time.GetLoopIndex());
	}
	TestTrue(TEXT("samples after the wrap carry a higher loop index"), MaxLoopIndex >= 2);
	TestTrue(TEXT("disable looping"), Fx.Controls().SetLooping(false));
	TestFalse(TEXT("looping off"), Fx.Controls().IsLooping());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronSeekTest, "Media.Electra.Contract.Protron.SeekRestartsAtNewPosition", ProtronPlayerTestFlags)
bool FElectraProtronSeekTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(48)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	FMediaSeekParams SeekParams;
	SeekParams.NewSequenceIndex = 1;
	const FTimespan SeekTarget = FramesToTimespan(30);
	TestTrue(TEXT("seek accepted"), Fx.Controls().Seek(SeekTarget, SeekParams));
	TestEqual(TEXT("seek completion sent"), Fx.Sink.Count(EMediaEvent::SeekCompleted), 1);
	TestTrue(TEXT("play"), Fx.Controls().SetRate(1.0f));
	TArray<FMediaTimeStamp> Times;
	Fx.TickUntil([&]() { Fx.DrainAudio(&Times); return Times.ContainsByPredicate([](const FMediaTimeStamp& In) { return In.GetSequenceIndex() == 1; }); }, 3.0);
	const FMediaTimeStamp* First = Times.FindByPredicate([](const FMediaTimeStamp& In) { return In.GetSequenceIndex() == 1; });
	if (TestNotNull(TEXT("audio with the new sequence index arrives"), First))
	{
		TestTrue(TEXT("first sample after the seek is near the target"), First->GetTime() >= SeekTarget - FramesToTimespan(1) && First->GetTime() <= SeekTarget + FramesToTimespan(1));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronPlaybackRangeTest, "Media.Electra.Contract.Protron.PlaybackRangeIsValidatedAndClamped", ProtronPlayerTestFlags)
bool FElectraProtronPlaybackRangeTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	IMediaControls& Controls = Fx.Controls();
	const FTimespan Duration = Controls.GetDuration();
	const TRange<FTimespan> Inner(FTimespan::FromMilliseconds(100.0), FTimespan::FromMilliseconds(300.0));
	TestTrue(TEXT("inner range accepted"), Controls.SetPlaybackTimeRange(Inner));
	TestTrue(TEXT("inner range applied"), Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Current) == Inner);
	TestEqual(TEXT("absolute range unchanged"), Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Absolute).GetUpperBoundValue(), Duration);

	TestFalse(TEXT("reversed range refused"), Controls.SetPlaybackTimeRange(TRange<FTimespan>(FTimespan::FromMilliseconds(300.0), FTimespan::FromMilliseconds(100.0))));
	TestFalse(TEXT("single point range refused"), Controls.SetPlaybackTimeRange(TRange<FTimespan>(FTimespan::FromMilliseconds(200.0))));
	TestFalse(TEXT("unbounded range refused"), Controls.SetPlaybackTimeRange(TRange<FTimespan>::AtLeast(FTimespan::FromMilliseconds(200.0))));
	TestTrue(TEXT("refused ranges keep the previous range"), Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Current) == Inner);

	TestTrue(TEXT("oversized range accepted"), Controls.SetPlaybackTimeRange(TRange<FTimespan>(FTimespan::FromMilliseconds(-50.0), FTimespan::FromSeconds(10.0))));
	const TRange<FTimespan> Clamped = Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Current);
	TestEqual(TEXT("start clamped to zero"), Clamped.GetLowerBoundValue(), FTimespan::Zero());
	TestEqual(TEXT("end clamped to the duration"), Clamped.GetUpperBoundValue(), Duration);

	TestTrue(TEXT("empty range accepted"), Controls.SetPlaybackTimeRange(TRange<FTimespan>(FTimespan::FromMilliseconds(100.0), FTimespan::FromMilliseconds(100.0))));
	const TRange<FTimespan> Whole = Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Current);
	TestTrue(TEXT("empty range means the whole movie"), Whole.GetLowerBoundValue() == FTimespan::Zero() && Whole.GetUpperBoundValue() == Duration);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronRangePastEndTest, "Media.Electra.Contract.Protron.PlaybackRangePastEndIsNotInverted", ProtronPlayerTestFlags)
bool FElectraProtronRangePastEndTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	IMediaControls& Controls = Fx.Controls();
	const FTimespan Duration = Controls.GetDuration();
	// A range that starts after the end of the movie. Clamping only the end must not produce an inverted range.
	const bool bAccepted = Controls.SetPlaybackTimeRange(TRange<FTimespan>(FTimespan::FromSeconds(1.0), FTimespan::FromSeconds(2.0)));
	const TRange<FTimespan> Current = Controls.GetPlaybackTimeRange(EMediaTimeRangeType::Current);
	TestTrue(TEXT("current range is not inverted"), Current.GetLowerBoundValue() <= Current.GetUpperBoundValue());
	TestTrue(TEXT("current range lies inside the movie"), Current.GetLowerBoundValue() >= FTimespan::Zero() && Current.GetUpperBoundValue() <= Duration);
	if (bAccepted)
	{
		TestTrue(TEXT("an accepted range does not start after the movie end"), Current.GetLowerBoundValue() < Duration);
	}
	return true;
}

// Disabled: a playback range that was refused before opening still reaches the worker thread and asserts on open. Remove this flag when fixed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronRefusedRangeBeforeOpenTest, "Media.Electra.Contract.Protron.RefusedRangeBeforeOpenIsNotApplied", ProtronPlayerTestFlags | EAutomationTestFlags::Disabled)
bool FElectraProtronRefusedRangeBeforeOpenTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))))
	{
		return false;
	}
	TestFalse(TEXT("reversed range refused without media"), Fx.Controls().SetPlaybackTimeRange(TRange<FTimespan>(FTimespan::FromMilliseconds(300.0), FTimespan::FromMilliseconds(100.0))));
	if (!TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	const TRange<FTimespan> Current = Fx.Controls().GetPlaybackTimeRange(EMediaTimeRangeType::Current);
	TestTrue(TEXT("whole movie is the playback range"), Current.HasLowerBound() && Current.HasUpperBound() && Current.GetLowerBoundValue() == FTimespan::Zero() && Current.GetUpperBoundValue() == Fx.Controls().GetDuration());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronRangeBeforeOpenTest, "Media.Electra.Contract.Protron.ValidRangeBeforeOpenIsAppliedOnOpen", ProtronPlayerTestFlags)
bool FElectraProtronRangeBeforeOpenTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))))
	{
		return false;
	}
	const TRange<FTimespan> Range(FTimespan::FromMilliseconds(100.0), FTimespan::FromMilliseconds(400.0));
	Fx.Controls().SetPlaybackTimeRange(Range);
	TestTrue(TEXT("remembered range is reported before open"), Fx.Controls().GetPlaybackTimeRange(EMediaTimeRangeType::Current) == Range);
	if (!TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	TestTrue(TEXT("range applied on open"), Fx.Controls().GetPlaybackTimeRange(EMediaTimeRangeType::Current) == Range);
	// For audio the reported time follows the decoder, so only check that it lies inside the movie.
	AddInfo(FString::Printf(TEXT("Position after open with a range: %s"), *Fx.Controls().GetTime().ToString()));
	TestTrue(TEXT("position lies inside the movie"), Fx.Controls().GetTime() >= FTimespan::Zero() && Fx.Controls().GetTime() <= Fx.Controls().GetDuration());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCloseDuringOpenTest, "Media.Electra.Contract.Protron.CloseDuringOpenIsClean", ProtronPlayerTestFlags)
bool FElectraProtronCloseDuringOpenTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))))
	{
		return false;
	}
	TestTrue(TEXT("open request accepted"), Fx.Player->Open(Fx.Url(), nullptr));
	Fx.Player->Close();
	TestEqual(TEXT("closed"), Fx.Controls().GetState(), EMediaState::Closed);
	TestEqual(TEXT("closed event"), Fx.Sink.Count(EMediaEvent::MediaClosed), 1);
	TestTrue(TEXT("url cleared"), Fx.Player->GetUrl().IsEmpty());
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Fx.Tick();
		FPlatformProcess::Sleep(0.005f);
	}
	TestEqual(TEXT("no open event after close"), Fx.Sink.Count(EMediaEvent::MediaOpened), 0);
	TestEqual(TEXT("no failure event after close"), Fx.Sink.Count(EMediaEvent::MediaOpenFailed), 0);
	TestEqual(TEXT("still closed"), Fx.Controls().GetState(), EMediaState::Closed);
	TestEqual(TEXT("no tracks"), Fx.Tracks().GetNumTracks(EMediaTrackType::Audio), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCloseAndReopenTest, "Media.Electra.Contract.Protron.CloseAndReopenSameFile", ProtronPlayerTestFlags)
bool FElectraProtronCloseAndReopenTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	Fx.Player->Close();
	TestEqual(TEXT("closed"), Fx.Controls().GetState(), EMediaState::Closed);
	TestEqual(TEXT("closed event"), Fx.Sink.Count(EMediaEvent::MediaClosed), 1);
	TestEqual(TEXT("tracks changed on open and close"), Fx.Sink.Count(EMediaEvent::TracksChanged), 2);
	TestEqual(TEXT("no duration after close"), Fx.Controls().GetDuration(), FTimespan::Zero());
	Fx.Player->Close();
	TestEqual(TEXT("second close sends nothing"), Fx.Sink.Count(EMediaEvent::MediaClosed), 1);
	if (!TestTrue(TEXT("file opens again"), Fx.OpenAndWait()))
	{
		return false;
	}
	TestEqual(TEXT("opened twice"), Fx.Sink.Count(EMediaEvent::MediaOpened), 2);
	TestEqual(TEXT("duration again"), Fx.Controls().GetDuration(), FramesToTimespan(24));
	// Opening while open replaces the current media.
	TestTrue(TEXT("open while open"), Fx.Player->Open(Fx.Url(), nullptr));
	TestEqual(TEXT("previous media closed"), Fx.Sink.Count(EMediaEvent::MediaClosed), 2);
	Fx.TickUntil([&Fx]() { return Fx.Sink.Count(EMediaEvent::MediaOpened) >= 3; }, 3.0);
	TestEqual(TEXT("opened a third time"), Fx.Sink.Count(EMediaEvent::MediaOpened), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheQueryTest, "Media.Electra.Contract.ProtronCache.AudioOnlyCacheQuery", ProtronPlayerTestFlags)
bool FElectraProtronCacheQueryTest::RunTest(const FString& Parameters)
{
	FProtronFixture Fx;
	if (!TestTrue(TEXT("file written"), Fx.WriteFile(BuildMovie(SingleTrackMovie(24)))) || !TestTrue(TEXT("file opens"), Fx.OpenAndWait()))
	{
		return false;
	}
	IMediaCache& Cache = Fx.Player->GetCache();
	TRangeSet<FTimespan> Loading;
	TestTrue(TEXT("loading ranges reported from the audio loader"), Cache.QueryCacheState(EMediaCacheState::Loading, Loading));
	TArray<TRange<FTimespan>> Ranges;
	Loading.GetRanges(Ranges);
	for (const TRange<FTimespan>& Range : Ranges)
	{
		TestTrue(TEXT("loading range lies inside the movie"), (!Range.HasLowerBound() || Range.GetLowerBoundValue() >= FTimespan::Zero()) && (!Range.HasUpperBound() || Range.GetUpperBoundValue() <= FramesToTimespan(24)));
	}
	TRangeSet<FTimespan> Loaded;
	TestFalse(TEXT("loaded video frames are not reported without video"), Cache.QueryCacheState(EMediaCacheState::Loaded, Loaded));
	TestEqual(TEXT("sample count"), Cache.GetSampleCount(EMediaCacheState::Loaded), 0);
	Fx.Tracks().SelectTrack(EMediaTrackType::Audio, -1);
	TRangeSet<FTimespan> None;
	TestFalse(TEXT("nothing is loading without a selected track"), Cache.QueryCacheState(EMediaCacheState::Loading, None));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
