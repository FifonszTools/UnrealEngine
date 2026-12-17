// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/Base64.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "StreamTypes.h"
#include "SynchronizedClock.h"
#include "StreamAccessUnitBuffer.h"
#include "Player/PlaybackTimeline.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerStreamFilter.h"
#include "Player/PlayerStreamReader.h"
#include "Player/PlayerEntityCache.h"
#include "Player/AdaptiveStreamingPlayerABR.h"
#include "Player/ContentSteeringHandler.h"
#include "Player/CMCDHandler.h"
#include "Player/StreamSegmentReaderCommon.h"
#include "HTTP/HTTPManager.h"
#include "Utilities/Utilities.h"

/*
	Tests for the common HLS/DASH media segment reader (FStreamSegmentReaderCommon). The real reader runs on its worker
	threads and loads segments through the real Electra HTTP manager from data: URLs that hold hand-made bytes:
	MPEG-2 transport streams (ISO/IEC 13818-1) with ADTS AAC, HLS packed audio with an ID3 timestamp (RFC 8216 3.4),
	raw WebVTT, side-loaded files and filler data. Nothing is decoded and no network is used.
*/
namespace ElectraStreamSegmentReaderTests
{
	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
	static constexpr int64 HNS = 10000000;

	class FSRClock : public Electra::ISynchronizedUTCTime
	{
	public:
		Electra::FTimeValue Now { 1000.0, 0 };
		void SetTime(const Electra::FTimeValue& InTimeNow) override { Now = InTimeNow; }
		void SetTime(const Electra::FTimeValue& InLocalTime, const Electra::FTimeValue& InUTCTime) override { Now = InUTCTime; }
		Electra::FTimeValue GetTime() override { return Now; }
		Electra::FTimeValue MapToSyncTime(const Electra::FTimeValue& InTimeToMap) override { return InTimeToMap; }
	};

	/** Session services with the real HTTP manager, entity cache, CMCD handler and a fixed-stream ABR. */
	class FSRSession : public Electra::IPlayerSessionServices
	{
	public:
		FSRClock Clock;
		Electra::TSharedPtrTS<Electra::IElectraHttpManager> HTTPManager;
		Electra::TSharedPtrTS<Electra::IPlayerEntityCache> EntityCache;
		Electra::TSharedPtrTS<Electra::FCMCDHandler> CMCD;
		Electra::TSharedPtrTS<Electra::IAdaptiveStreamSelector> ABR;
		Electra::FParamDictTS Options;
		Electra::FParamDictTS MediaInfo;
		std::atomic<int32> NumErrors { 0 };

		FSRSession()
		{
			HTTPManager = Electra::IElectraHttpManager::Create();
			EntityCache = Electra::IPlayerEntityCache::Create(this);
			CMCD = Electra::MakeSharedTS<Electra::FCMCDHandler>(this);
			ABR = Electra::IAdaptiveStreamSelector::Create(this);
			ABR->SetFormatType(Electra::EMediaFormatType::ISOBMFF);
		}

		void PostError(const Electra::FErrorDetail& Error) override { ++NumErrors; }
		void PostLog(Electra::Facility::EFacility, Electra::IInfoLog::ELevel, const FString&) override {}
		void SendMessageToPlayer(Electra::TSharedPtrTS<Electra::IPlayerMessage> PlayerMessage) override {}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		Electra::ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return &Clock; }
		TSharedPtr<Electra::IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::IElectraHttpManager> GetHTTPManager() override { return HTTPManager; }
		Electra::TSharedPtrTS<Electra::IAdaptiveStreamSelector> GetStreamSelector() override { return ABR; }
		Electra::IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		Electra::IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<Electra::FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<Electra::FCodecSelectionPriorities>(); }
		Electra::TSharedPtrTS<Electra::IPlayerEntityCache> GetEntityCache() override { return EntityCache; }
		Electra::TSharedPtrTS<Electra::IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::IPlaylistReader> GetManifestReader() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::FContentSteeringHandler> GetContentSteeringHandler() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::FCMCDHandler> GetCMCDHandler() override { return CMCD; }
		Electra::IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return nullptr; }
		Electra::FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		Electra::FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return false; }
		const Electra::FVariantValue GetOptionValue(const FName& InOption) override { return Electra::FVariantValue(); }
		Electra::TSharedPtrTS<Electra::FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const Electra::FTimeValue& InEndAtTime, Electra::IPlayerSessionServices::EPlayEndReason InEndingReason, Electra::TSharedPtrTS<Electra::IPlayerSessionServices::IPlayEndReason> InCustomManifestObject) override {}
		Electra::IPlayerSessionServices::ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<Electra::FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const Electra::IPlayerSessionServices::FPlaylistProperty& InProperty) override { return Electra::IPlayerSessionServices::ECustomPropertyResult::Default; }
		Electra::IPlayerSessionServices::FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(Electra::EStreamType InForStreamType) override { return Electra::IPlayerSessionServices::FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, Electra::FStreamSelectionAttributes& OutAttributes, Electra::EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }
	};

	class FSRMemoryProvider : public Electra::IAccessUnitMemoryProvider
	{
	public:
		void* AUAllocate(EDataType InType, SIZE_T InSize, SIZE_T InAlignment) override { return FMemory::Malloc(InSize ? InSize : 1, InAlignment ? (uint32)InAlignment : 16U); }
		void AUDeallocate(EDataType InType, void* InAddr) override { FMemory::Free(InAddr); }
	};

	class FSRRepresentation : public Electra::IPlaybackAssetRepresentation
	{
	public:
		Electra::FCodecTypeFormat Format;
		FString GetUniqueIdentifier() const override { return TEXT("rep1"); }
		const Electra::FCodecTypeFormat& GetCodecTypeFormat() const override { return Format; }
		int32 GetBitrate() const override { return 128000; }
		int32 GetQualityIndex() const override { return 0; }
		bool CanBePlayed() const override { return true; }
	};

	/** What the reader handed to the player for one access unit. */
	struct FRecordedAU
	{
		Electra::EStreamType Type = Electra::EStreamType::Unsupported;
		double PTS = -1.0;
		double DTS = -1.0;
		double Duration = -1.0;
		TArray<uint8> Data;
		bool bIsDummyData = false;
		bool bIsSideloaded = false;
		uint32 FourCC = 0;
	};

	/** Records every access unit and the download statistics of every closed segment. */
	class FSRListener : public Electra::IStreamReader::StreamReaderEventListener
	{
	public:
		FCriticalSection Lock;
		TArray<FRecordedAU> AUs;
		TArray<Electra::Metrics::FSegmentDownloadStats> Closed;
		std::atomic<int32> NumOpened { 0 };
		std::atomic<int32> NumClosed { 0 };

		std::atomic<bool> bRefuseAUs { false };
		std::atomic<int32> NumRefused { 0 };

		bool OnFragmentAccessUnitReceived(Electra::FAccessUnit* InAU) override
		{
			if (bRefuseAUs)
			{
				// A full buffer: the reader keeps the access unit and offers it again later.
				++NumRefused;
				return false;
			}
			FRecordedAU R;
			R.Type = InAU->ESType;
			R.PTS = InAU->PTS.GetAsSeconds();
			R.DTS = InAU->DTS.GetAsSeconds();
			R.Duration = InAU->Duration.GetAsSeconds();
			R.Data = TArray<uint8>(static_cast<const uint8*>(InAU->AUData), (int32)InAU->AUSize);
			R.bIsDummyData = InAU->bIsDummyData;
			R.bIsSideloaded = InAU->bIsSideloaded;
			R.FourCC = InAU->AUCodecData.IsValid() ? InAU->AUCodecData->CodecTypeFormat.FourCC : 0;
			{
				FScopeLock ScopeLock(&Lock);
				AUs.Emplace(MoveTemp(R));
			}
			Electra::FAccessUnit::Release(InAU);
			return true;
		}
		void OnFragmentReachedEOS(Electra::EStreamType InStreamType, TSharedPtr<const Electra::FBufferSourceInfo, ESPMode::ThreadSafe> InStreamSourceInfo) override {}
		void OnFragmentOpen(Electra::TSharedPtrTS<Electra::IStreamSegment> InRequest) override { ++NumOpened; }
		void OnFragmentClose(Electra::TSharedPtrTS<Electra::IStreamSegment> InRequest) override
		{
			Electra::Metrics::FSegmentDownloadStats Stats;
			InRequest->GetDownloadStats(Stats);
			{
				FScopeLock ScopeLock(&Lock);
				Closed.Emplace(MoveTemp(Stats));
			}
			++NumClosed;
		}
	};

	/** One reader with its session. The reader is closed (worker threads joined) before the session goes away. */
	struct FSRRig
	{
		FSRSession Session;
		FSRMemoryProvider Memory;
		FSRListener Listener;
		TUniquePtr<Electra::FStreamSegmentReaderCommon> Reader;

		FSRRig()
		{
			Reader = MakeUnique<Electra::FStreamSegmentReaderCommon>();
			Electra::IStreamReader::CreateParam Param;
			Param.MemoryProvider = &Memory;
			Param.EventListener = &Listener;
			Reader->Create(&Session, Param);
		}
		~FSRRig()
		{
			Reader->Close();
			Reader.Reset();
		}

		/** Adds the request and waits up to 5 seconds until the reader closes it. */
		bool Run(const Electra::TSharedPtrTS<Electra::FStreamSegmentRequestCommon>& InRequest)
		{
			const int32 ClosedBefore = Listener.NumClosed;
			if (Reader->AddRequest(1, InRequest) != Electra::IStreamReader::EAddResult::Added)
			{
				return false;
			}
			const double EndTime = FPlatformTime::Seconds() + 5.0;
			while(Listener.NumClosed == ClosedBefore && FPlatformTime::Seconds() < EndTime)
			{
				FPlatformProcess::Sleep(0.005f);
			}
			return Listener.NumClosed > ClosedBefore;
		}
		Electra::Metrics::FSegmentDownloadStats LastStats()
		{
			FScopeLock ScopeLock(&Listener.Lock);
			return Listener.Closed.Num() ? Listener.Closed.Last() : Electra::Metrics::FSegmentDownloadStats();
		}
		TArray<FRecordedAU> TakeAUs()
		{
			FScopeLock ScopeLock(&Listener.Lock);
			TArray<FRecordedAU> Out = MoveTemp(Listener.AUs);
			Listener.AUs.Reset();
			return Out;
		}
	};

	static int32 IndexOf(Electra::EStreamType InType)
	{
		return InType == Electra::EStreamType::Video ? 0 : InType == Electra::EStreamType::Audio ? 1 : 2;
	}

	static FString DataURL(const TCHAR* InMime, const TArray<uint8>& InBytes)
	{
		return FString::Printf(TEXT("data:%s;base64,%s"), InMime, *FBase64::Encode(InBytes));
	}

	static TArray<uint8> Bytes(const char* InText)
	{
		return TArray<uint8>(reinterpret_cast<const uint8*>(InText), (int32)FCStringAnsi::Strlen(InText));
	}

	/** An HLS request for one stream type with a one second segment in 100ns units. */
	static Electra::TSharedPtrTS<Electra::FStreamSegmentRequestCommon> MakeRequest(Electra::EStreamType InType, const FString& InMediaURL)
	{
		Electra::TSharedPtrTS<Electra::FStreamSegmentRequestCommon> Req = Electra::MakeSharedTS<Electra::FStreamSegmentRequestCommon>();
		Req->StreamingProtocol = Electra::FStreamSegmentRequestCommon::EStreamingProtocol::HLS;
		Req->StreamType = InType;
		Req->Representation = Electra::MakeSharedTS<FSRRepresentation>();
		Req->SourceBufferInfo[IndexOf(InType)] = Electra::MakeSharedTS<Electra::FBufferSourceInfo>();
		Req->PeriodStart = Electra::FTimeValue::GetZero();
		Req->Segment.MediaURL.Url.URL = InMediaURL;
		Req->Segment.Timescale = (uint32)HNS;
		Req->Segment.Duration = HNS;
		Req->Segment.MediaLocalFirstAUTime = 0;
		Req->Segment.MediaLocalLastAUTime = TNumericLimits<int64>::Max();
		Req->bIgnoreVideo = InType != Electra::EStreamType::Video;
		Req->bIgnoreAudio = InType != Electra::EStreamType::Audio;
		Req->bIgnoreSubtitles = InType != Electra::EStreamType::Subtitle;
		return Req;
	}

	/** CRC_32 as defined in ISO/IEC 13818-1 Annex A. */
	static uint32 Crc32Mpeg(const TArray<uint8>& InData)
	{
		uint32 Crc = 0xffffffffU;
		for(uint8 Byte : InData)
		{
			Crc ^= uint32(Byte) << 24;
			for(int32 Bit=0; Bit<8; ++Bit)
			{
				Crc = (Crc & 0x80000000U) ? ((Crc << 1) ^ 0x04c11db7U) : (Crc << 1);
			}
		}
		return Crc;
	}

	static TArray<uint8> MakeSection(uint8 InTableId, uint16 InTableIdExtension, uint8 InVersion, const TArray<uint8>& InBody)
	{
		const int32 SectionLength = 5 + InBody.Num() + 4;
		TArray<uint8> S = { InTableId, uint8(0xb0 | ((SectionLength >> 8) & 0x0f)), uint8(SectionLength & 0xff), uint8(InTableIdExtension >> 8), uint8(InTableIdExtension & 0xff), uint8(0xc1 | ((InVersion & 0x1f) << 1)), 0, 0 };
		S.Append(InBody);
		const uint32 Crc = Crc32Mpeg(S);
		S.Append({ uint8(Crc >> 24), uint8(Crc >> 16), uint8(Crc >> 8), uint8(Crc) });
		return S;
	}

	static const int32 kPMTPid = 0x1000;
	static const int32 kAudioPid = 0x101;

	static TArray<uint8> MakePAT(int32 InNumPrograms = 1)
	{
		TArray<uint8> Body;
		for(int32 i=0; i<InNumPrograms; ++i)
		{
			const uint16 Pid = uint16(kPMTPid + i);
			Body.Append({ 0, uint8(1 + i), uint8(0xe0 | (Pid >> 8)), uint8(Pid) });
		}
		return MakeSection(0x00, 1, 0, Body);
	}

	/** PMT for program 1 with one audio stream of the given stream type. */
	static TArray<uint8> MakePMT(uint8 InStreamType, uint8 InVersion = 0, uint16 InPid = kAudioPid)
	{
		TArray<uint8> Body = { uint8(0xe0 | (InPid >> 8)), uint8(InPid), 0xf0, 0x00, InStreamType, uint8(0xe0 | (InPid >> 8)), uint8(InPid), 0xf0, 0x00 };
		return MakeSection(0x02, 1, InVersion, Body);
	}

	static TArray<uint8> MakePES(uint64 InPTS, const TArray<uint8>& InES)
	{
		TArray<uint8> P = { 0x00, 0x00, 0x01, 0xc0, 0, 0, 0x80, 0x80, 5 };
		P.Add(uint8(0x20 | uint8((InPTS >> 29) & 0x0e) | 1));
		P.Add(uint8(InPTS >> 22));
		P.Add(uint8(((InPTS >> 14) & 0xfe) | 1));
		P.Add(uint8(InPTS >> 7));
		P.Add(uint8(((InPTS << 1) & 0xfe) | 1));
		P.Append(InES);
		const int32 Length = P.Num() - 6;
		P[4] = uint8(Length >> 8);
		P[5] = uint8(Length);
		return P;
	}

	/** One ADTS frame (ISO/IEC 13818-7 6.2): AAC-LC, 44.1 kHz, 2 channels, payload filled with InFill. */
	static TArray<uint8> MakeADTS(int32 InPayload, uint8 InFill)
	{
		const int32 Len = InPayload + 7;
		TArray<uint8> F = { 0xff, 0xf1, uint8((1 << 6) | (4 << 2)), uint8((2 << 6) | ((Len >> 11) & 3)), uint8((Len >> 3) & 0xff), uint8(((Len & 7) << 5) | 0x1f), 0xfc };
		for(int32 i=0; i<InPayload; ++i)
		{
			F.Add(uint8(InFill + i));
		}
		return F;
	}

	/** One MPEG-1 Layer III mono frame at 32 kbps / 48 kHz (96 bytes). */
	static TArray<uint8> MakeMP3Frame(uint8 InFill)
	{
		TArray<uint8> F;
		F.Init(InFill, 96);
		F[0] = 0xff;
		F[1] = 0xfb;
		F[2] = 0x14;
		F[3] = 0xc4;
		return F;
	}

	/** Builds transport stream packets with per-PID continuity counters. */
	struct FTSWriter
	{
		TArray<uint8> Out;
		TMap<int32, uint8> CC;

		void Packet(int32 InPID, bool bInStart, const uint8* InPayload, int32 InNum)
		{
			uint8& C = CC.FindOrAdd(InPID, 15);
			C = (C + 1) & 15;
			const int32 PayloadNum = FMath::Min(InNum, 184);
			const bool bHaveAF = PayloadNum < 184;
			Out.Add(0x47);
			Out.Add(uint8((bInStart ? 0x40 : 0) | ((InPID >> 8) & 0x1f)));
			Out.Add(uint8(InPID));
			Out.Add(uint8(((bHaveAF ? 3 : 1) << 4) | C));
			if (bHaveAF)
			{
				const int32 AFLength = 183 - PayloadNum;
				Out.Add(uint8(AFLength));
				if (AFLength > 0)
				{
					Out.Add(0x00);
					for(int32 i=1; i<AFLength; ++i)
					{
						Out.Add(0xff);
					}
				}
			}
			Out.Append(InPayload, PayloadNum);
		}
		void Section(int32 InPID, const TArray<uint8>& InSection)
		{
			TArray<uint8> Payload = { 0 };
			Payload.Append(InSection);
			Payload.SetNum(184);
			for(int32 i=InSection.Num() + 1; i<184; ++i)
			{
				Payload[i] = 0xff;
			}
			Packet(InPID, true, Payload.GetData(), Payload.Num());
		}
		void Stream(int32 InPID, const TArray<uint8>& InData)
		{
			int32 Pos = 0;
			while(Pos < InData.Num())
			{
				const int32 Num = FMath::Min(InData.Num() - Pos, 184);
				Packet(InPID, Pos == 0, InData.GetData() + Pos, Num);
				Pos += Num;
			}
		}
		void Program(uint8 InStreamType = 0x0f)
		{
			Section(0, MakePAT());
			Section(kPMTPid, MakePMT(InStreamType));
		}
	};

	/** Two PES packets with two ADTS frames each, at PTS 1.0 s and 1.1 s (90 kHz clock). */
	static void WriteAACPES(FTSWriter& W, uint64 InFirstPTS = 90000)
	{
		W.Stream(kAudioPid, MakePES(InFirstPTS, [] { TArray<uint8> A = MakeADTS(20, 0x10); A.Append(MakeADTS(20, 0x30)); return A; }()));
		W.Stream(kAudioPid, MakePES(InFirstPTS + 9000, [] { TArray<uint8> A = MakeADTS(20, 0x50); A.Append(MakeADTS(20, 0x70)); return A; }()));
	}

	/** ID3v2.4 tag with one PRIV frame. The HLS timestamp owner carries the 33 bit PTS of the first frame (RFC 8216 3.4). */
	static TArray<uint8> MakeID3(const char* InOwner, uint64 InPTS90k)
	{
		TArray<uint8> Body = Bytes(InOwner);
		Body.Add(0);
		for(int32 i=7; i>=0; --i)
		{
			Body.Add(uint8(InPTS90k >> (i * 8)));
		}
		TArray<uint8> Frame = { 'P', 'R', 'I', 'V', uint8(Body.Num() >> 24), uint8(Body.Num() >> 16), uint8(Body.Num() >> 8), uint8(Body.Num()), 0, 0 };
		Frame.Append(Body);
		const int32 Size = Frame.Num();
		TArray<uint8> Tag = { 'I', 'D', '3', 4, 0, 0, uint8((Size >> 21) & 0x7f), uint8((Size >> 14) & 0x7f), uint8((Size >> 7) & 0x7f), uint8(Size & 0x7f) };
		Tag.Append(Frame);
		return Tag;
	}

	static const char* const HLSTimestampOwner = "com.apple.streaming.transportStreamTimestamp";
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderTSTimestampAdjustTest, "Media.Electra.Contract.SegmentReader.TSFirstTimestampIsMappedToSegmentTime", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderTSTimestampAdjustTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	FTSWriter W;
	W.Program();
	WriteAACPES(W, 900000);
	FSRRig Rig;
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, DataURL(TEXT("video/mp2t"), W.Out));
	Req->TimestampVars.bGetAndAdjustByFirstTimestamp = true;
	Req->Segment.Time = 5 * HNS;
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
	{
		return false;
	}
	TArray<FRecordedAU> AUs = Rig.TakeAUs();
	if (!TestEqual(TEXT("Four access units"), AUs.Num(), 4))
	{
		return false;
	}
	// The first PTS (10 s) becomes the segment time (5 s); later ones keep their distance to it.
	TestEqual(TEXT("First AU at segment time"), AUs[0].PTS, 5.0, 0.0005);
	TestEqual(TEXT("Second PES 0.1 s later"), AUs[2].PTS, 5.1, 0.0005);
	TestTrue(TEXT("Raw adjustment value kept for the next segment"), Req->TimestampVars.Internal.RawAdjustmentValue.IsSet() && Req->TimestampVars.Internal.RawAdjustmentValue.GetValue() == 900000);
	TestTrue(TEXT("First audio DTS recorded"), Req->TimestampVars.Local.First[IndexOf(EStreamType::Audio)].IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderTSInitSegmentTest, "Media.Electra.Contract.SegmentReader.TSInitSegmentProgramAppliesToMediaSegment", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderTSInitSegmentTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	// EXT-X-MAP for a transport stream: the init section is the PAT and PMT, the media segment has only the PES packets.
	FTSWriter Init;
	Init.Program();
	FTSWriter Media;
	WriteAACPES(Media);
	const FString InitURL = DataURL(TEXT("video/mp2t"), Init.Out);
	FSRRig Rig;
	for(int32 Pass=0; Pass<2; ++Pass)
	{
		Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, DataURL(TEXT("video/mp2t"), Media.Out));
		Req->Segment.InitializationURL.Url.URL = InitURL;
		if (!TestTrue(*FString::Printf(TEXT("Pass %d segment closed"), Pass), Rig.Run(Req)))
		{
			return false;
		}
		TArray<FRecordedAU> AUs = Rig.TakeAUs();
		// The second pass gets the init section from the entity cache.
		TestEqual(*FString::Printf(TEXT("Pass %d access units from the PES packets"), Pass), AUs.Num(), 4);
		TestTrue(*FString::Printf(TEXT("Pass %d successful"), Pass), Rig.LastStats().bWasSuccessful);
	}
	IPlayerEntityCache::FCacheItem Cached;
	TestTrue(TEXT("Init section is cached as raw packets"), Rig.Session.EntityCache->GetCachedEntity(Cached, InitURL, FString()) && Cached.RawPayloadData.IsValid() && Cached.RawPayloadData->Num() > 0 && (Cached.RawPayloadData->Num() % 188) == 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderTSMultiProgramTest, "Media.Electra.Contract.SegmentReader.TSWithTwoProgramsFails", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderTSMultiProgramTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	// RFC 8216 3.2: a transport stream segment must contain a single MPEG-2 program.
	FTSWriter W;
	W.Section(0, MakePAT(2));
	W.Section(kPMTPid, MakePMT(0x0f));
	W.Section(kPMTPid + 1, MakeSection(0x02, 2, 0, { 0xe1, 0x03, 0xf0, 0x00, 0x0f, 0xe1, 0x03, 0xf0, 0x00 }));
	WriteAACPES(W);
	FSRRig Rig;
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(MakeRequest(EStreamType::Audio, DataURL(TEXT("video/mp2t"), W.Out)))))
	{
		return false;
	}
	Metrics::FSegmentDownloadStats Stats = Rig.LastStats();
	TestFalse(TEXT("Download is not successful"), Stats.bWasSuccessful);
	TestTrue(TEXT("Failure names the single program rule"), Stats.FailureReason.Contains(TEXT("single program")));
	TestEqual(TEXT("No access units"), Rig.TakeAUs().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderBadInitTest, "Media.Electra.Contract.SegmentReader.UnusableInitSegmentFailsTheSegment", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderBadInitTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	struct FCase
	{
		const char* Init;
		const TCHAR* Expected;
	};
	const FCase Cases[] = {
		{ "abc", TEXT("too small") },
		{ "this is no init segment", TEXT("supported format") },
	};
	FTSWriter Media;
	Media.Program();
	WriteAACPES(Media);
	FSRRig Rig;
	for(const FCase& C : Cases)
	{
		Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, DataURL(TEXT("video/mp2t"), Media.Out));
		Req->Segment.InitializationURL.Url.URL = DataURL(TEXT("application/octet-stream"), Bytes(C.Init));
		if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
		{
			return false;
		}
		Metrics::FSegmentDownloadStats Stats = Rig.LastStats();
		TestFalse(*FString::Printf(TEXT("'%s' fails"), C.Expected), Stats.bWasSuccessful);
		TestTrue(*FString::Printf(TEXT("Failure says '%s'"), C.Expected), Stats.FailureReason.Contains(C.Expected));
		TestEqual(*FString::Printf(TEXT("'%s' delivers no media"), C.Expected), Rig.TakeAUs().Num(), 0);
	}
	// The media segment is never opened when the init segment fails.
	TestEqual(TEXT("No media segment opened"), Rig.Listener.NumOpened.load(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderUnknownFormatTest, "Media.Electra.Contract.SegmentReader.UnrecognizedMediaSegmentFails", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderUnknownFormatTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	FSRRig Rig;
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(MakeRequest(EStreamType::Audio, DataURL(TEXT("application/octet-stream"), Bytes("0123456789abcdefghij"))))))
	{
		return false;
	}
	Metrics::FSegmentDownloadStats Stats = Rig.LastStats();
	TestFalse(TEXT("Not successful"), Stats.bWasSuccessful);
	TestTrue(TEXT("Failure says the format is unknown"), Stats.FailureReason.Contains(TEXT("determine format")));
	TestEqual(TEXT("No access units"), Rig.TakeAUs().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderPackedAACTest, "Media.Electra.Contract.SegmentReader.PackedAACUsesID3Timestamp", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderPackedAACTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	TArray<uint8> Data = MakeID3(HLSTimestampOwner, 180000);
	Data.Append(MakeADTS(30, 0x20));
	Data.Append(MakeADTS(30, 0x40));
	Data.Append(MakeADTS(30, 0x60));
	FSRRig Rig;
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(MakeRequest(EStreamType::Audio, DataURL(TEXT("audio/aac"), Data)))))
	{
		return false;
	}
	TestTrue(TEXT("Successful"), Rig.LastStats().bWasSuccessful);
	TArray<FRecordedAU> AUs = Rig.TakeAUs();
	if (!TestEqual(TEXT("One access unit per ADTS frame"), AUs.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("First frame at the ID3 timestamp (2 s)"), AUs[0].PTS, 2.0, 0.0005);
	TestEqual(TEXT("Next frame 1024 samples later"), AUs[1].PTS, 2.0 + 1024.0 / 44100.0, 0.0005);
	TestTrue(TEXT("Payload without ADTS header"), AUs[2].Data.Num() == 30 && AUs[2].Data[0] == 0x60);
	TestEqual(TEXT("AAC codec"), AUs[0].FourCC, Utils::Make4CC('m','p','4','a'));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderPackedMP3Test, "Media.Electra.Contract.SegmentReader.PackedMPEGAudioUsesID3Timestamp", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderPackedMP3Test::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	TArray<uint8> Data = MakeID3(HLSTimestampOwner, 90000);
	Data.Append(MakeMP3Frame(0x01));
	Data.Append(MakeMP3Frame(0x02));
	FSRRig Rig;
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(MakeRequest(EStreamType::Audio, DataURL(TEXT("audio/mpeg"), Data)))))
	{
		return false;
	}
	TArray<FRecordedAU> AUs = Rig.TakeAUs();
	if (!TestEqual(TEXT("One access unit per MPEG audio frame"), AUs.Num(), 2))
	{
		return false;
	}
	// MPEG-1 Layer III: 1152 samples per frame at 48 kHz.
	TestEqual(TEXT("First frame at 1 s"), AUs[0].PTS, 1.0, 0.0005);
	TestEqual(TEXT("Second frame 24 ms later"), AUs[1].PTS, 1.0 + 1152.0 / 48000.0, 0.0005);
	TestTrue(TEXT("Whole frame is the payload"), AUs[1].Data.Num() == 96 && AUs[1].Data[4] == 0x02);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderPackedAudioErrorsTest, "Media.Electra.Contract.SegmentReader.PackedAudioWithoutUsableTimestampOrTypeFails", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderPackedAudioErrorsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	struct FCase
	{
		const char* Owner;
		const TCHAR* Mime;
		EStreamType Type;
		bool bAACSync;
		const TCHAR* Expected;
	};
	const FCase Cases[] = {
		{ "com.example.other", TEXT("audio/aac"), EStreamType::Audio, true, TEXT("'PRIV' tag") },
		{ HLSTimestampOwner, TEXT("application/octet-stream"), EStreamType::Audio, true, TEXT("Unsupported packed audio type") },
		{ HLSTimestampOwner, TEXT("audio/aac"), EStreamType::Video, true, TEXT("audio only") },
		{ HLSTimestampOwner, TEXT("audio/aac"), EStreamType::Audio, false, TEXT("sync word") },
	};
	FSRRig Rig;
	for(const FCase& C : Cases)
	{
		TArray<uint8> Data = MakeID3(C.Owner, 90000);
		TArray<uint8> Frame = MakeADTS(30, 0x20);
		if (!C.bAACSync)
		{
			Frame[0] = 0x12;
		}
		Data.Append(Frame);
		if (!TestTrue(TEXT("Segment closed"), Rig.Run(MakeRequest(C.Type, DataURL(C.Mime, Data)))))
		{
			return false;
		}
		Metrics::FSegmentDownloadStats Stats = Rig.LastStats();
		TestFalse(*FString::Printf(TEXT("'%s' fails"), C.Expected), Stats.bWasSuccessful);
		TestTrue(*FString::Printf(TEXT("Failure says '%s' (got '%s')"), C.Expected, *Stats.FailureReason), Stats.FailureReason.Contains(C.Expected));
		TestEqual(*FString::Printf(TEXT("'%s' delivers nothing"), C.Expected), Rig.TakeAUs().Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderWebVTTInitTest, "Media.Electra.Contract.SegmentReader.WebVTTInitSegmentIsPrependedToCues", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderWebVTTInitTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	const char* const Header = "WEBVTT\n\n";
	const char* const Cues = "00:00:01.000 --> 00:00:02.000\nCue text\n";
	FSRRig Rig;
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Subtitle, DataURL(TEXT("text/vtt"), Bytes(Cues)));
	Req->CodecTypeFormat[IndexOf(EStreamType::Subtitle)].FourCC = Utils::Make4CC('w','v','t','t');
	Req->Segment.InitializationURL.Url.URL = DataURL(TEXT("text/vtt"), Bytes(Header));
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
	{
		return false;
	}
	TArray<FRecordedAU> AUs = Rig.TakeAUs();
	if (!TestEqual(TEXT("One access unit"), AUs.Num(), 1))
	{
		return false;
	}
	TArray<uint8> Expected = Bytes(Header);
	Expected.Append(Bytes(Cues));
	TestTrue(TEXT("Init header followed by the cues"), AUs[0].Data == Expected);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderRawSubtitleErrorsTest, "Media.Electra.Contract.SegmentReader.RawWebVTTNeedsSubtitleStreamAndWVTTCodec", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderRawSubtitleErrorsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	const char* const Text = "WEBVTT\n\n00:00:01.000 --> 00:00:02.000\nHi\n";
	FSRRig Rig;
	// Subtitle stream with another codec.
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Subtitle, DataURL(TEXT("text/vtt"), Bytes(Text)));
	Req->CodecTypeFormat[IndexOf(EStreamType::Subtitle)].FourCC = Utils::Make4CC('s','t','p','p');
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
	{
		return false;
	}
	TestTrue(TEXT("Other codec fails"), !Rig.LastStats().bWasSuccessful && Rig.LastStats().FailureReason.Contains(TEXT("WebVTT only")));
	// WebVTT data on an audio stream.
	if (!TestTrue(TEXT("Second segment closed"), Rig.Run(MakeRequest(EStreamType::Audio, DataURL(TEXT("text/vtt"), Bytes(Text))))))
	{
		return false;
	}
	TestTrue(TEXT("Audio stream fails"), !Rig.LastStats().bWasSuccessful && Rig.LastStats().FailureReason.Contains(TEXT("subtitles only")));
	TestEqual(TEXT("Nothing delivered"), Rig.TakeAUs().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderSideloadTest, "Media.Electra.Contract.SegmentReader.SideloadedFileIsDeliveredAndCached", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderSideloadTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	const TArray<uint8> Payload = Bytes("WEBVTT\n\n00:00:00.000 --> 00:01:00.000\nSide loaded\n");
	const FString URL = DataURL(TEXT("text/vtt"), Payload);
	FSRRig Rig;
	for(int32 Pass=0; Pass<2; ++Pass)
	{
		Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Subtitle, URL);
		Req->Segment.bIsSideload = true;
		Req->Segment.Duration = 60 * HNS;
		Req->CodecTypeFormat[IndexOf(EStreamType::Subtitle)].FourCC = Utils::Make4CC('w','v','t','t');
		if (!TestTrue(*FString::Printf(TEXT("Pass %d closed"), Pass), Rig.Run(Req)))
		{
			return false;
		}
		Metrics::FSegmentDownloadStats Stats = Rig.LastStats();
		TestTrue(*FString::Printf(TEXT("Pass %d successful"), Pass), Stats.bWasSuccessful);
		TArray<FRecordedAU> AUs = Rig.TakeAUs();
		if (TestEqual(*FString::Printf(TEXT("Pass %d one access unit"), Pass), AUs.Num(), 1))
		{
			TestTrue(*FString::Printf(TEXT("Pass %d marked side-loaded"), Pass), AUs[0].bIsSideloaded);
			TestTrue(*FString::Printf(TEXT("Pass %d payload is the file"), Pass), AUs[0].Data == Payload);
			TestEqual(*FString::Printf(TEXT("Pass %d duration from the request"), Pass), AUs[0].Duration, 60.0, 0.0005);
			TestEqual(*FString::Printf(TEXT("Pass %d codec from the request"), Pass), AUs[0].FourCC, Utils::Make4CC('w','v','t','t'));
		}
		// The first pass downloads the file; the second one is served from the entity cache without a download.
		if (Pass == 0)
		{
			TestEqual(TEXT("First pass downloads the file"), Stats.NumBytesDownloaded, (int64)Payload.Num());
		}
		else
		{
			TestEqual(TEXT("Second pass downloads nothing"), Stats.NumBytesDownloaded, (int64)0);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderFillerTest, "Media.Electra.Contract.SegmentReader.FillerSegmentInsertsDummyAccessUnits", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderFillerTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	FSRRig Rig;
	// A multiplexed HLS segment that is known to be missing: every selected stream gets filler for the segment duration.
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, FString());
	Req->bInsertFillerData = true;
	Req->bIsMultiplex = true;
	Req->bIgnoreVideo = false;
	Req->bIgnoreSubtitles = false;
	Req->SourceBufferInfo[IndexOf(EStreamType::Video)] = Electra::MakeSharedTS<FBufferSourceInfo>();
	Req->SourceBufferInfo[IndexOf(EStreamType::Subtitle)] = Electra::MakeSharedTS<FBufferSourceInfo>();
	Req->Segment.Time = 10 * HNS;
	Req->Segment.Duration = HNS / 2;
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
	{
		return false;
	}
	TArray<FRecordedAU> AUs = Rig.TakeAUs();
	if (!TestTrue(TEXT("Filler access units"), AUs.Num() > 0))
	{
		return false;
	}
	double Total[3] = { 0.0, 0.0, 0.0 };
	int32 Count[3] = { 0, 0, 0 };
	double FirstDTS[3] = { -1.0, -1.0, -1.0 };
	bool bAllDummy = true;
	for(const FRecordedAU& AU : AUs)
	{
		bAllDummy &= AU.bIsDummyData;
		const int32 Idx = IndexOf(AU.Type);
		FirstDTS[Idx] = Count[Idx] ? FirstDTS[Idx] : AU.DTS;
		Total[Idx] += AU.Duration;
		++Count[Idx];
	}
	TestTrue(TEXT("All filler is dummy data"), bAllDummy);
	// Default filler durations: video 1/30 s, audio 1/20 s, subtitles 1/10 s.
	// 1/30 s is not exact in the time base, so the last video filler frame may only carry the rounding rest.
	TestTrue(*FString::Printf(TEXT("Video filler frames (got %d)"), Count[0]), Count[0] == 15 || Count[0] == 16);
	TestEqual(TEXT("Audio filler frames"), Count[1], 10);
	TestEqual(TEXT("Subtitle filler frames"), Count[2], 5);
	for(int32 i=0; i<3; ++i)
	{
		TestEqual(*FString::Printf(TEXT("Stream %d filler starts at the segment time"), i), FirstDTS[i], 10.0, 0.0005);
		TestEqual(*FString::Printf(TEXT("Stream %d filler covers the segment duration"), i), Total[i], 0.5, 0.0005);
	}

	// Without any stream to fill there is nothing to set up and the segment fails.
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> NoTracks = MakeRequest(EStreamType::Audio, FString());
	NoTracks->bInsertFillerData = true;
	NoTracks->SourceBufferInfo[IndexOf(EStreamType::Audio)].Reset();
	if (!TestTrue(TEXT("Second segment closed"), Rig.Run(NoTracks)))
	{
		return false;
	}
	TestFalse(TEXT("No track to fill fails"), Rig.LastStats().bWasSuccessful);
	TestEqual(TEXT("No filler without a track"), Rig.TakeAUs().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderNoLoadTest, "Media.Electra.Contract.SegmentReader.EndOfStreamAndFalloffSegmentsLoadNothing", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderNoLoadTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	FSRRig Rig;
	for(int32 Kind=0; Kind<2; ++Kind)
	{
		// The URL is not loadable; it must not be touched.
		Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, TEXT("file:///this/file/does/not/exist.ts"));
		Req->bIsEOSSegment = Kind == 0;
		Req->bIsFalloffSegment = Kind == 1;
		if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
		{
			return false;
		}
		Metrics::FSegmentDownloadStats Stats = Rig.LastStats();
		TestTrue(*FString::Printf(TEXT("Kind %d is not an error"), Kind), Stats.bWasSuccessful);
		TestEqual(*FString::Printf(TEXT("Kind %d downloads nothing"), Kind), Stats.NumBytesDownloaded, (int64)0);
		TestEqual(*FString::Printf(TEXT("Kind %d falloff flag"), Kind), Stats.bWasFalloffSegment, Kind == 1);
	}
	TestEqual(TEXT("No access units"), Rig.TakeAUs().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderAddRequestTest, "Media.Electra.Contract.SegmentReader.InvalidRequestsAreNotEnqueued", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderAddRequestTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	FSRRig Rig;
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Start = MakeRequest(EStreamType::Video, FString());
	Start->bIsInitialStartRequest = true;
	TestTrue(TEXT("Initial start request is an error"), Rig.Reader->AddRequest(1, Start) == IStreamReader::EAddResult::Error);
	TestEqual(TEXT("Initial start request posts a player error"), Rig.Session.NumErrors.load(), 1);
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Unsupported = MakeRequest(EStreamType::Unsupported, FString());
	TestTrue(TEXT("Unsupported stream type is an error"), Rig.Reader->AddRequest(1, Unsupported) == IStreamReader::EAddResult::Error);
	TestEqual(TEXT("Nothing opened"), Rig.Listener.NumOpened.load(), 0);

	// Creating a reader without a listener or memory provider is refused.
	FStreamSegmentReaderCommon Other;
	IStreamReader::CreateParam Param;
	Param.MemoryProvider = &Rig.Memory;
	TestEqual(TEXT("Missing listener"), (int32)Other.Create(&Rig.Session, Param), (int32)UEMEDIA_ERROR_BAD_ARGUMENTS);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderTSRolloverTest, "Media.Electra.Contract.SegmentReader.TSTimestampRolloverKeepsTimeContinuous", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderTSRolloverTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	// ISO/IEC 13818-1 2.4.3.7: PTS is a 33 bit counter of a 90 kHz clock that wraps to zero.
	const uint64 Wrap = 1ULL << 33;
	FTSWriter W;
	W.Program();
	W.Stream(kAudioPid, MakePES(Wrap - 4500, MakeADTS(20, 0x10)));
	W.Stream(kAudioPid, MakePES(4500, MakeADTS(20, 0x20)));
	FSRRig Rig;
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, DataURL(TEXT("video/mp2t"), W.Out));
	if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
	{
		return false;
	}
	TArray<FRecordedAU> AUs = Rig.TakeAUs();
	if (!TestEqual(TEXT("Two access units"), AUs.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("Second PES 0.1 s after the first across the wrap"), AUs[1].PTS - AUs[0].PTS, 0.1, 0.0005);
	TestEqual(TEXT("Rollover offset is kept for the next segment"), Req->TimestampVars.Internal.Rollover[IndexOf(EStreamType::Audio)].RawPTSOffset, Wrap);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderTimestampCheckTest, "Media.Electra.Contract.SegmentReader.SegmentNotLaterThanExpectedIsSkipped", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderTimestampCheckTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	FTSWriter W;
	W.Program();
	WriteAACPES(W);
	TArray<uint8> Packed = MakeID3(HLSTimestampOwner, 90000);
	Packed.Append(MakeADTS(30, 0x20));
	const FString URLs[2] = { DataURL(TEXT("video/mp2t"), W.Out), DataURL(TEXT("audio/aac"), Packed) };
	FSRRig Rig;
	for(int32 i=0; i<2; ++i)
	{
		// Both segments start at 1 s, but the player expects data after 2 s (it already has the earlier data).
		Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, URLs[i]);
		Req->TimestampVars.Next.bCheck = true;
		Req->TimestampVars.Next.ExpectedLargerThan[IndexOf(EStreamType::Audio)].SetFromSeconds(2.0);
		if (!TestTrue(TEXT("Segment closed"), Rig.Run(Req)))
		{
			return false;
		}
		Metrics::FSegmentDownloadStats Stats = Rig.LastStats();
		TestTrue(*FString::Printf(TEXT("Segment %d marked as failed check"), i), Req->TimestampVars.Next.bFailed);
		TestTrue(*FString::Printf(TEXT("Segment %d reported as skipped"), i), Stats.bWasSkipped);
		TestEqual(*FString::Printf(TEXT("Segment %d delivers nothing"), i), Rig.TakeAUs().Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderCancelTest, "Media.Electra.Contract.SegmentReader.CancelEndsABlockedSegment", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderCancelTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	FTSWriter W;
	W.Program();
	WriteAACPES(W);
	FSRRig Rig;
	Rig.Listener.bRefuseAUs = true;
	auto WaitFor = [](TFunction<bool()> InCondition) -> bool
	{
		const double EndTime = FPlatformTime::Seconds() + 5.0;
		while(!InCondition() && FPlatformTime::Seconds() < EndTime)
		{
			FPlatformProcess::Sleep(0.005f);
		}
		return InCondition();
	};
	for(int32 Pass=0; Pass<2; ++Pass)
	{
		const int32 RefusedBefore = Rig.Listener.NumRefused;
		const int32 ClosedBefore = Rig.Listener.NumClosed;
		Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Req = MakeRequest(EStreamType::Audio, DataURL(TEXT("video/mp2t"), W.Out));
		if (!TestTrue(TEXT("Added"), Rig.Reader->AddRequest(1, Req) == IStreamReader::EAddResult::Added))
		{
			return false;
		}
		// The receiver is full, so the reader waits with the access units it has.
		if (!TestTrue(*FString::Printf(TEXT("Pass %d reader offers data to the full receiver"), Pass), WaitFor([&]() { return Rig.Listener.NumRefused > RefusedBefore; })))
		{
			return false;
		}
		TestEqual(*FString::Printf(TEXT("Pass %d not closed while blocked"), Pass), Rig.Listener.NumClosed.load(), ClosedBefore);
		if (Pass == 0)
		{
			Rig.Reader->CancelRequest(EStreamType::Audio, false);
		}
		else
		{
			Rig.Reader->CancelRequests();
		}
		TestTrue(*FString::Printf(TEXT("Pass %d cancel ends the segment with a close notification"), Pass), WaitFor([&]() { return Rig.Listener.NumClosed > ClosedBefore; }));
	}
	TestEqual(TEXT("Nothing delivered"), Rig.TakeAUs().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSegmentReaderRequestStreamsTest, "Media.Electra.Contract.SegmentReader.RequestReportsDependentAndEndedStreams", ElectraStreamSegmentReaderTests::TestFlags)
bool FElectraSegmentReaderRequestStreamsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraStreamSegmentReaderTests;
	using namespace Electra;
	// A multiplexed segment depends on the other selected stream types it carries.
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Mux = MakeRequest(EStreamType::Video, FString());
	Mux->bIsMultiplex = true;
	Mux->bIgnoreVideo = false;
	Mux->bIgnoreAudio = false;
	Mux->bIgnoreSubtitles = true;
	TArray<Electra::TSharedPtrTS<IStreamSegment>> Deps;
	Mux->GetDependentStreams(Deps);
	if (TestEqual(TEXT("Muxed video depends on audio only"), Deps.Num(), 1))
	{
		TestTrue(TEXT("Dependent is audio"), Deps[0]->GetType() == EStreamType::Audio);
	}

	// A start request lists its explicit dependents; those that already ended are reported as ended.
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> Start = MakeRequest(EStreamType::Video, FString());
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> V = MakeRequest(EStreamType::Video, FString());
	Electra::TSharedPtrTS<FStreamSegmentRequestCommon> A = MakeRequest(EStreamType::Audio, FString());
	V->Segment.Time = 10 * HNS;
	V->Segment.MediaLocalFirstAUTime = 12 * HNS;
	V->Segment.Duration = 4 * HNS;
	A->bIsEOSSegment = true;
	Start->DependentStreams = { V, A };
	Start->GetDependentStreams(Deps);
	TestTrue(TEXT("Explicit dependents are returned"), Deps.Num() == 2 && Deps[0] == V && Deps[1] == A);
	TArray<Electra::TSharedPtrTS<IStreamSegment>> Ended;
	Start->GetEndedStreams(Ended);
	TestTrue(TEXT("Only the ended dependent is reported"), Ended.Num() == 1 && Ended[0] == A);
	Start->bIsEOSSegment = true;
	Start->GetEndedStreams(Ended);
	TestTrue(TEXT("An ended request reports itself first"), Ended.Num() == 2 && Ended[0] == Start && Ended[1] == A);

	// The startup delay comes from the first dependent: start 10 s, 2 s into the 4 s segment.
	FTimeValue StartTime, IntoSegment, SegmentDuration;
	if (TestTrue(TEXT("Startup delay available"), Start->GetStartupDelay(StartTime, IntoSegment, SegmentDuration)))
	{
		TestEqual(TEXT("Start time"), StartTime.GetAsSeconds(), 10.0, 0.0005);
		TestEqual(TEXT("Time into segment"), IntoSegment.GetAsSeconds(), 2.0, 0.0005);
		TestEqual(TEXT("Segment duration"), SegmentDuration.GetAsSeconds(), 4.0, 0.0005);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
