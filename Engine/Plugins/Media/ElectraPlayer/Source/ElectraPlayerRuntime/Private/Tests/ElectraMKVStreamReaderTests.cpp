// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "StreamTypes.h"
#include "SynchronizedClock.h"
#include "StreamAccessUnitBuffer.h"
#include "BufferedDataReader.h"
#include "Demuxer/ParserMKV.h"
#include "HTTP/HTTPManager.h"
#include "Player/Manifest.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerStreamFilter.h"
#include "Player/PlayerEntityCache.h"
#include "Player/AdaptiveStreamingPlayerABR.h"
#include "Player/ContentSteeringHandler.h"
#include "Player/CMCDHandler.h"
#include "Player/mkv/ManifestMKV.h"
#include "Player/mkv/StreamReaderMKV.h"
#include <atomic>

/*
	Tests for the Matroska/WebM stream reader (FStreamReaderMKV) and its segment request (FStreamSegmentRequestMKV).
	The reader is driven end to end: a small WebM file built in code is written to the automation transient folder,
	the MKV manifest is built from the parsed header, and the reader loads the clusters through the Electra HTTP manager
	with a file:// URL. Access units are collected by a test listener. Nothing is decoded.
*/

namespace ElectraMKVStreamReaderTests
{
	using namespace Electra;

	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Data reader over an in-memory byte array, used to parse the file header. */
	class FMemReader : public IGenericDataReader
	{
	public:
		explicit FMemReader(const TArray<uint8>& InData) : Data(InData) {}
		int64 ReadData(void* InDestinationBuffer, int64 InNumBytesToRead, int64 InFromOffset) override
		{
			if (InFromOffset >= Data.Num())
			{
				return 0;
			}
			const int64 Num = FMath::Min<int64>(InNumBytesToRead, Data.Num() - InFromOffset);
			if (InDestinationBuffer)
			{
				FMemory::Memcpy(InDestinationBuffer, Data.GetData() + InFromOffset, Num);
			}
			Offset = InFromOffset + Num;
			return Num;
		}
		int64 GetCurrentOffset() const override { return Offset; }
		int64 GetTotalSize() const override { return Data.Num(); }
		bool HasReadBeenAborted() const override { return false; }
		bool HasReachedEOF() const override { return Offset >= Data.Num(); }
	private:
		const TArray<uint8>& Data;
		int64 Offset = 0;
	};

	/** EBML element builders (RFC 8794). Sizes below 127 use a one byte size, larger ones an eight byte size. */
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
	static TArray<uint8> Fill(int32 InNum, uint8 InValue)
	{
		TArray<uint8> B;
		B.Init(InValue, InNum);
		return B;
	}

	// Element IDs from RFC 9559.
	static const uint32 kSegment = 0x18538067;
	static const uint32 kInfo = 0x1549a966;
	static const uint32 kTracks = 0x1654ae6b;
	static const uint32 kCues = 0x1c53bb6b;
	static const uint32 kCluster = 0x1f43b675;

	static TArray<uint8> EBMLHeader()
	{
		return El(0x1a45dfa3, Cat({ UInt(0x4286, 1), UInt(0x42f7, 1), UInt(0x42f2, 4), UInt(0x42f3, 8), Str(0x4282, "webm"), UInt(0x4287, 4), UInt(0x4285, 2) }));
	}
	static TArray<uint8> Track(uint64 InNumber, uint64 InType, const char* InCodecID, const TArray<uint8>& InExtra)
	{
		return El(0xae, Cat({ UInt(0xd7, InNumber), UInt(0x73c5, 0x1000 + InNumber), UInt(0x83, InType), Str(0x86, InCodecID), InExtra }));
	}
	static TArray<uint8> VideoElement(uint32 InWidth, uint32 InHeight)
	{
		return El(0xe0, Cat({ UInt(0xb0, InWidth), UInt(0xba, InHeight), UInt(0x54b0, InWidth), UInt(0x54ba, InHeight) }));
	}
	/** VP8 video track with a 40 ms default duration. */
	static TArray<uint8> VP8Track(uint64 InNumber)
	{
		return Track(InNumber, 1, "V_VP8", Cat({ UInt(0x23e383, 40000000), VideoElement(640, 360) }));
	}
	/** VP9 video track (profile 0, 8 bit) with a 40 ms default duration. */
	static TArray<uint8> VP9Track(uint64 InNumber)
	{
		const TArray<uint8> FeatureList = { 1, 1, 0, 2, 1, 31, 3, 1, 8, 4, 1, 1 };
		return Track(InNumber, 1, "V_VP9", Cat({ UInt(0x23e383, 40000000), El(0x63a2, FeatureList), VideoElement(640, 360) }));
	}
	/** MPEG audio layer 3 track with the given default frame duration. */
	static TArray<uint8> MP3Track(uint64 InNumber, uint64 InDefaultDurationNs = 24000000)
	{
		return Track(InNumber, 2, "A_MPEG/L3", Cat({ UInt(0x23e383, InDefaultDurationNs), El(0xe1, Cat({ Float4(0xb5, 48000.0f), UInt(0x9f, 2) })) }));
	}

	static TArray<uint8> SimpleBlock(uint8 InTrack, int16 InRelTime, bool bInKey, const TArray<uint8>& InData)
	{
		TArray<uint8> P = { uint8(0x80 | InTrack), uint8(uint16(InRelTime) >> 8), uint8(uint16(InRelTime) & 0xff), uint8(bInKey ? 0x80 : 0x00) };
		P.Append(InData);
		return El(0xa3, P);
	}
	/** BlockGroup with one BlockAdditions entry (BlockAddID + BlockAdditional) and no ReferenceBlock, so it is a key frame. */
	static TArray<uint8> BlockGroupWithAddition(uint8 InTrack, int16 InRelTime, const TArray<uint8>& InData, uint64 InAddID, const TArray<uint8>& InAddition)
	{
		TArray<uint8> P = { uint8(0x80 | InTrack), uint8(uint16(InRelTime) >> 8), uint8(uint16(InRelTime) & 0xff), 0x00 };
		P.Append(InData);
		return El(0xa0, Cat({ El(0xa1, P), El(0x75a1, El(0xa6, Cat({ UInt(0xee, InAddID), El(0xa5, InAddition) }))) }));
	}

	// VP8 frame tags (RFC 6386 9.1): bit 0 clear is a key frame and needs the 0x9d 0x01 0x2a start code.
	static TArray<uint8> VP8KeyFrame()
	{
		return { 0x10, 0x02, 0x00, 0x9d, 0x01, 0x2a, 0x80, 0x02, 0x68, 0x01, 0x00, 0x00 };
	}
	static TArray<uint8> VP8InterFrame()
	{
		return { 0x11, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	}

	struct FClusterDesc
	{
		uint64 Timestamp = 0;
		TArray<uint8> Blocks;
		bool bTimestampFirst = true;
	};

	struct FTestFile
	{
		TArray<uint8> Bytes;
		int64 SegmentDataOffset = 0;
		TArray<int64> ClusterFileOffsets;
	};

	/** Builds EBML header + Segment(Info, Tracks, Cues, Clusters). The Cues point at the real cluster positions of InCueTrack. */
	static FTestFile MakeFile(const TArray<uint8>& InTracks, double InDurationMs, const TArray<FClusterDesc>& InClusters, uint64 InCueTrack)
	{
		const TArray<uint8> Head = Cat({ El(kInfo, Float8(0x4489, InDurationMs)), El(kTracks, InTracks) });
		TArray<TArray<uint8>> ClusterBytes;
		for(const FClusterDesc& C : InClusters)
		{
			ClusterBytes.Add(El(kCluster, C.bTimestampFirst ? Cat({ UInt(0xe7, C.Timestamp), C.Blocks }) : Cat({ C.Blocks, UInt(0xe7, C.Timestamp) })));
		}
		// The cue positions change the size of the Cues element, so iterate until the positions are stable.
		TArray<int64> Pos;
		Pos.Init(0, InClusters.Num());
		TArray<uint8> CuesEl;
		for(int32 Iter=0; Iter<8; ++Iter)
		{
			TArray<uint8> Points;
			for(int32 i=0; i<InClusters.Num(); ++i)
			{
				Points.Append(El(0xbb, Cat({ UInt(0xb3, InClusters[i].Timestamp), El(0xb7, Cat({ UInt(0xf7, InCueTrack), UInt(0xf1, (uint64)Pos[i]) })) })));
			}
			CuesEl = El(kCues, Points);
			TArray<int64> NewPos;
			int64 Off = Head.Num() + CuesEl.Num();
			for(int32 i=0; i<InClusters.Num(); ++i)
			{
				NewPos.Add(Off);
				Off += ClusterBytes[i].Num();
			}
			if (NewPos == Pos)
			{
				break;
			}
			Pos = NewPos;
		}
		TArray<uint8> SegPayload = Cat({ Head, CuesEl });
		for(const TArray<uint8>& C : ClusterBytes)
		{
			SegPayload.Append(C);
		}
		FTestFile F;
		F.Bytes = Cat({ EBMLHeader(), El(kSegment, SegPayload) });
		F.SegmentDataOffset = F.Bytes.Num() - SegPayload.Num();
		for(int64 P : Pos)
		{
			F.ClusterFileOffsets.Add(F.SegmentDataOffset + P);
		}
		return F;
	}

	static FTimeValue Ms(int64 InMs)
	{
		return FTimeValue().SetFromMilliseconds(InMs);
	}

	/** Access unit memory from the engine allocator. */
	class FMemoryProvider : public IAccessUnitMemoryProvider
	{
	public:
		void* AUAllocate(EDataType InType, SIZE_T InSize, SIZE_T InAlignment) override
		{
			return FMemory::Malloc(InSize ? InSize : 1, InAlignment);
		}
		void AUDeallocate(EDataType InType, void* InAddr) override
		{
			FMemory::Free(InAddr);
		}
	};

	/** What the listener saw of one access unit. */
	struct FReceivedAU
	{
		EStreamType Type = EStreamType::Unsupported;
		int64 PTSms = 0;
		int64 DurationMs = 0;
		int64 SequenceIndex = 0;
		uint32 PlaybackSequenceID = 0;
		bool bIsSyncSample = false;
		bool bIsFirstInSequence = false;
		bool bIsLastInPeriod = false;
		TArray<uint8> Data;
		TArray<uint8> Alpha;
		TArray<uint8> T35;
		FString Kind;
	};

	/** Collects access units and fragment open/close events. Can refuse deliveries to simulate a full buffer. */
	class FListener : public IStreamReader::StreamReaderEventListener
	{
	public:
		bool OnFragmentAccessUnitReceived(FAccessUnit* InAU) override
		{
			FScopeLock Lock(&Mutex);
			++NumCalls;
			if (RefuseEveryNth > 0 && (NumCalls % RefuseEveryNth) == 0)
			{
				++NumRefused;
				return false;
			}
			FReceivedAU R;
			R.Type = InAU->ESType;
			R.PTSms = InAU->PTS.GetAsMilliseconds();
			R.DurationMs = InAU->Duration.GetAsMilliseconds();
			R.SequenceIndex = InAU->SequenceIndex;
			R.bIsSyncSample = InAU->bIsSyncSample;
			R.bIsFirstInSequence = InAU->bIsFirstInSequence;
			R.bIsLastInPeriod = InAU->bIsLastInPeriod;
			R.Data = TArray<uint8>(reinterpret_cast<const uint8*>(InAU->AUData), (int32)InAU->AUSize);
			if (InAU->BufferSourceInfo.IsValid())
			{
				R.PlaybackSequenceID = InAU->BufferSourceInfo->PlaybackSequenceID;
				R.Kind = InAU->BufferSourceInfo->Kind;
			}
			if (InAU->DynamicSidebandData.IsValid())
			{
				if (const TArray<uint8>* A = InAU->DynamicSidebandData->Find(DynamicSidebandData::VPxAlpha))
				{
					R.Alpha = *A;
				}
				if (const TArray<uint8>* T = InAU->DynamicSidebandData->Find(DynamicSidebandData::ITU_T_35))
				{
					R.T35 = *T;
				}
			}
			AUs.Add(MoveTemp(R));
			// Delivered access units belong to the receiver.
			FAccessUnit::Release(InAU);
			return true;
		}
		void OnFragmentReachedEOS(EStreamType InStreamType, TSharedPtr<const FBufferSourceInfo, ESPMode::ThreadSafe> InStreamSourceInfo) override
		{
		}
		void OnFragmentOpen(TSharedPtrTS<IStreamSegment> InRequest) override
		{
			++NumOpen;
		}
		void OnFragmentClose(TSharedPtrTS<IStreamSegment> InRequest) override
		{
			++NumClose;
		}
		bool WaitForClose(int32 InNumClose, double InSeconds = 5.0)
		{
			const double EndTime = FPlatformTime::Seconds() + InSeconds;
			while(NumClose.load() < InNumClose && FPlatformTime::Seconds() < EndTime)
			{
				FPlatformProcess::Sleep(0.005f);
			}
			return NumClose.load() >= InNumClose;
		}
		TArray<FReceivedAU> Get(EStreamType InType)
		{
			FScopeLock Lock(&Mutex);
			return AUs.FilterByPredicate([InType](const FReceivedAU& In){ return In.Type == InType; });
		}

		FCriticalSection Mutex;
		TArray<FReceivedAU> AUs;
		int32 NumCalls = 0;
		int32 NumRefused = 0;
		int32 RefuseEveryNth = 0;
		std::atomic<int32> NumOpen { 0 };
		std::atomic<int32> NumClose { 0 };
	};

	/** Player session with the real Electra HTTP manager and the real stream selector for a multiplexed format. */
	class FSession : public IPlayerSessionServices
	{
	public:
		TSharedPtrTS<IElectraHttpManager> HTTPManager;
		TSharedPtrTS<IAdaptiveStreamSelector> ABR;
		FParamDictTS Options;
		FParamDictTS MediaInfo;
		std::atomic<int32> NumErrors { 0 };

		FSession()
		{
			HTTPManager = IElectraHttpManager::Create();
			ABR = IAdaptiveStreamSelector::Create(this);
			ABR->SetFormatType(EMediaFormatType::MKV);
		}

		void PostError(const FErrorDetail& Error) override { ++NumErrors; }
		void PostLog(Facility::EFacility, IInfoLog::ELevel, const FString&) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override {}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return nullptr; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return HTTPManager; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return ABR; }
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
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override { return ECustomPropertyResult::Default; }
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, FStreamSelectionAttributes& OutAttributes, EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }
	};

	/** File on disk + parsed manifest + play period + a running stream reader. */
	struct FRig
	{
		FAutomationTestBase& Test;
		FString Dir;
		FString Path;
		FString URL;
		FSession Session;
		FMemoryProvider Memory;
		FListener Listener;
		TSharedPtrTS<IParserMKV> Parser;
		TSharedPtrTS<FManifestMKVInternal> Manifest;
		TSharedPtrTS<IManifest::IPlayPeriod> Period;
		TUniquePtr<FStreamReaderMKV> Reader;

		FRig(FAutomationTestBase& InTest, const TCHAR* InName) : Test(InTest)
		{
			Dir = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("ElectraMKVStreamReader"));
			Path = Dir / InName;
			URL = FString(TEXT("file://")) + Path;
		}
		~FRig()
		{
			if (Reader.IsValid())
			{
				Reader->Close();
				Reader.Reset();
			}
			IFileManager::Get().Delete(*Path, false, true, true);
		}

		bool WriteFile(const TArray<uint8>& InBytes)
		{
			return FFileHelper::SaveArrayToFile(InBytes, *Path);
		}

		/** Parses the full file from memory, writes it to disk and builds the manifest. */
		bool Open(const FTestFile& InFile)
		{
			if (!Test.TestTrue(TEXT("Fixture written"), WriteFile(InFile.Bytes)))
			{
				return false;
			}
			FMemReader MemReader(InFile.Bytes);
			Parser = IParserMKV::CreateParser(nullptr);
			if (!Test.TestTrue(TEXT("Header parses"), Parser->ParseHeader(&MemReader, IParserMKV::EParserFlags::ParseFlag_Default).IsOK()) ||
				!Test.TestTrue(TEXT("Tracks prepare"), Parser->PrepareTracks().IsOK()))
			{
				return false;
			}
			Manifest = MakeSharedTS<FManifestMKVInternal>(nullptr);
			HTTP::FConnectionInfo ConnInfo;
			if (!Test.TestTrue(TEXT("Manifest builds"), Manifest->Build(Parser, URL, ConnInfo).IsOK()))
			{
				return false;
			}
			FPlayStartPosition StartPos;
			StartPos.Time = Ms(0);
			if (!Test.TestTrue(TEXT("Play period found"), Manifest->FindPlayPeriod(Period, StartPos, IManifest::ESearchType::Closest).IsSuccess()) || !Period.IsValid())
			{
				return false;
			}
			Period->Load();
			Period->PrepareForPlay();

			Reader = MakeUnique<FStreamReaderMKV>();
			IStreamReader::CreateParam Param;
			Param.MemoryProvider = &Memory;
			Param.EventListener = &Listener;
			return Test.TestEqual(TEXT("Reader is created"), (int32)Reader->Create(&Session, Param), (int32)UEMEDIA_ERROR_OK);
		}

		TSharedPtrTS<FStreamSegmentRequestMKV> StartingSegment(int64 InStartMs)
		{
			FPlayStartPosition StartPos;
			StartPos.Time = Ms(InStartMs);
			TSharedPtrTS<IStreamSegment> Segment;
			FPlayerSequenceState SeqState;
			if (!Test.TestTrue(TEXT("Starting segment found"), Period->GetStartingSegment(Segment, SeqState, StartPos, IManifest::ESearchType::Before).IsSuccess()) || !Segment.IsValid())
			{
				return nullptr;
			}
			return StaticCastSharedPtr<FStreamSegmentRequestMKV>(Segment);
		}

		/** Adds the request and waits until the reader closes it. */
		bool Load(const TSharedPtrTS<FStreamSegmentRequestMKV>& InRequest, uint32 InPlaybackSequenceID)
		{
			const int32 NumClosed = Listener.NumClose.load();
			if (!Test.TestEqual(TEXT("Request is added"), (int32)Reader->AddRequest(InPlaybackSequenceID, InRequest), (int32)IStreamReader::EAddResult::Added))
			{
				return false;
			}
			return Test.TestTrue(TEXT("Request completes within 5 seconds"), Listener.WaitForClose(NumClosed + 1));
		}
	};

	static TArray<int64> PTSList(const TArray<FReceivedAU>& InAUs)
	{
		TArray<int64> Out;
		for(const FReceivedAU& A : InAUs)
		{
			Out.Add(A.PTSms);
		}
		return Out;
	}
	static FString Join(const TArray<int64>& InValues)
	{
		FString S;
		for(int64 V : InValues)
		{
			S += FString::Printf(TEXT("%s%lld"), S.Len() ? TEXT(",") : TEXT(""), (long long)V);
		}
		return S;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderSegmentTest, "Media.Electra.Contract.MKVStreamReader.SegmentRequestReportsTimesTypesAndDependentStreams", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderSegmentTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	const FTestFile File = MakeFile(Cat({ VP8Track(1), MP3Track(2) }), 1000.0, { { 0, SimpleBlock(1, 0, true, VP8KeyFrame()) } }, 1);
	FMemReader MemReader(File.Bytes);
	TSharedPtrTS<IParserMKV> Parser = IParserMKV::CreateParser(nullptr);
	if (!TestTrue(TEXT("Header parses"), Parser->ParseHeader(&MemReader, IParserMKV::EParserFlags::ParseFlag_Default).IsOK()) || !TestTrue(TEXT("Tracks prepare"), Parser->PrepareTracks().IsOK()))
	{
		return false;
	}

	TSharedPtrTS<FStreamSegmentRequestMKV> Req = MakeSharedTS<FStreamSegmentRequestMKV>();
	Req->MKVParser = Parser;
	Req->EnabledTrackIDs = { 1, 2 };
	Req->PrimaryStreamType = EStreamType::Video;
	Req->FirstPTS = Ms(1000);
	Req->EarliestPTS = Ms(1500);
	Req->SegmentDuration = Ms(2000);
	Req->TimestampSequenceIndex = 3;

	Req->SetPlaybackSequenceID(42);
	const FTimeValue First = Req->GetFirstPTS();
	TestEqual(TEXT("First PTS is the later of EarliestPTS and FirstPTS"), First.GetAsMilliseconds(), (int64)1500);
	TestEqual(TEXT("First PTS carries the sequence index"), First.GetSequenceIndex(), (int64)3);
	Req->EarliestPTS = Ms(500);
	TestEqual(TEXT("First PTS is FirstPTS when EarliestPTS is before it"), Req->GetFirstPTS().GetAsMilliseconds(), (int64)1000);
	const FTimeRange Range = Req->GetTimeRange();
	TestEqual(TEXT("Time range starts at FirstPTS"), Range.Start.GetAsMilliseconds(), (int64)1000);
	TestEqual(TEXT("Time range ends after the segment duration"), Range.End.GetAsMilliseconds(), (int64)3000);
	TestEqual(TEXT("Time range start carries the sequence index"), Range.Start.GetSequenceIndex(), (int64)3);
	TestEqual(TEXT("Time range end carries the sequence index"), Range.End.GetSequenceIndex(), (int64)3);

	TArray<TSharedPtrTS<IStreamSegment>> Dependent;
	Req->GetDependentStreams(Dependent);
	if (TestEqual(TEXT("The multiplexed audio track is the one dependent stream"), Dependent.Num(), 1))
	{
		TestEqual(TEXT("Dependent stream is audio"), (int32)Dependent[0]->GetType(), (int32)EStreamType::Audio);
		TestEqual(TEXT("Dependent stream keeps the playback sequence ID"), Dependent[0]->GetPlaybackSequenceID(), 42U);
	}
	TArray<TSharedPtrTS<IStreamSegment>> Requested;
	Requested.Add(Dependent.Num() ? Dependent[0] : nullptr);
	Req->GetRequestedStreams(Requested);
	TestTrue(TEXT("The requested stream is the request itself"), Requested.Num() == 1 && Requested[0].Get() == Req.Get());

	TArray<TSharedPtrTS<IStreamSegment>> Ended;
	Ended.Add(Req);
	Req->GetEndedStreams(Ended);
	TestEqual(TEXT("A regular segment has no ended streams"), Ended.Num(), 0);
	Req->bIsEOSSegment = true;
	Req->GetEndedStreams(Ended);
	if (TestEqual(TEXT("An end-of-stream segment ends every enabled stream type"), Ended.Num(), 2))
	{
		TestTrue(TEXT("Video and audio have ended"), (Ended[0]->GetType() == EStreamType::Video && Ended[1]->GetType() == EStreamType::Audio) ||
													 (Ended[0]->GetType() == EStreamType::Audio && Ended[1]->GetType() == EStreamType::Video));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderLastClusterTest, "Media.Electra.Contract.MKVStreamReader.LastClusterDeliversAllFramesWithRecalculatedVideoDurations", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderLastClusterTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	// Video frames in decode order with presentation times 0, 100, 30, 70 ms (a reordered sequence) and three audio frames.
	// The third video frame is flagged as a key frame by the container but its VP8 frame tag says it is not one.
	const TArray<uint8> Blocks = Cat({
		SimpleBlock(1, 0, true, VP8KeyFrame()), SimpleBlock(2, 0, true, Fill(16, 0xa1)),
		SimpleBlock(1, 100, false, VP8InterFrame()), SimpleBlock(1, 30, true, VP8InterFrame()), SimpleBlock(2, 24, true, Fill(16, 0xa2)),
		SimpleBlock(1, 70, false, VP8InterFrame()), SimpleBlock(2, 48, true, Fill(16, 0xa3)) });
	const FTestFile File = MakeFile(Cat({ VP8Track(1), MP3Track(2) }), 140.0, { { 0, Blocks } }, 1);
	FRig Rig(*this, TEXT("lastcluster.webm"));
	if (!Rig.Open(File))
	{
		return false;
	}

	// A reader without an event listener cannot be created.
	{
		FStreamReaderMKV Unused;
		IStreamReader::CreateParam Bad;
		Bad.MemoryProvider = &Rig.Memory;
		TestEqual(TEXT("Missing listener is a bad argument"), (int32)Unused.Create(&Rig.Session, Bad), (int32)UEMEDIA_ERROR_BAD_ARGUMENTS);
	}

	TSharedPtrTS<FStreamSegmentRequestMKV> Req = Rig.StartingSegment(0);
	if (!Req.IsValid())
	{
		return false;
	}
	TestTrue(TEXT("The only cluster is the last segment"), Req->bIsLastSegment);
	// An end-of-stream request is accepted but not loaded.
	{
		TSharedPtrTS<FStreamSegmentRequestMKV> EOSReq = MakeSharedTS<FStreamSegmentRequestMKV>(*Req);
		EOSReq->bIsEOSSegment = true;
		TestEqual(TEXT("End-of-stream request is accepted"), (int32)Rig.Reader->AddRequest(1, EOSReq), (int32)IStreamReader::EAddResult::Added);
		FPlatformProcess::Sleep(0.05f);
		TestEqual(TEXT("End-of-stream request opens no fragment"), Rig.Listener.NumOpen.load(), 0);
	}
	Rig.Reader->CancelRequest(EStreamType::Video, true);
	// Every third delivery is refused once, as a full buffer would; the reader must retry it.
	Rig.Listener.RefuseEveryNth = 3;
	if (!Rig.Load(Req, 7))
	{
		return false;
	}
	TestEqual(TEXT("One fragment opened"), Rig.Listener.NumOpen.load(), 1);
	TestTrue(TEXT("Some deliveries were refused and retried"), Rig.Listener.NumRefused > 0);

	const TArray<FReceivedAU> Video = Rig.Listener.Get(EStreamType::Video);
	const TArray<FReceivedAU> Audio = Rig.Listener.Get(EStreamType::Audio);
	TestEqual(TEXT("Video frames in decode order"), Join(PTSList(Video)), FString(TEXT("0,100,30,70")));
	TestEqual(TEXT("Audio frames"), Join(PTSList(Audio)), FString(TEXT("0,24,48")));
	if (Video.Num() == 4)
	{
		TArray<int64> Durations;
		for(const FReceivedAU& A : Video)
		{
			Durations.Add(A.DurationMs);
		}
		// Durations come from the distance to the next presentation time; the last one keeps the default duration.
		TestEqual(TEXT("Video durations are recalculated from presentation order"), Join(Durations), FString(TEXT("30,40,40,30")));
		TestTrue(TEXT("First video frame is a sync sample"), Video[0].bIsSyncSample);
		TestFalse(TEXT("Container key flag is overruled by the VP8 frame tag"), Video[2].bIsSyncSample);
		TestTrue(TEXT("Only the first video frame starts the sequence"), Video[0].bIsFirstInSequence && !Video[1].bIsFirstInSequence && !Video[3].bIsFirstInSequence);
		TestEqual(TEXT("Frame data is delivered"), Video[0].Data, VP8KeyFrame());
		TestEqual(TEXT("Playback sequence ID is set in the source info"), Video[0].PlaybackSequenceID, 7U);
		TestEqual(TEXT("First track is the main kind"), Video[0].Kind, FString(TEXT("main")));
	}
	if (Audio.Num() == 3)
	{
		TestEqual(TEXT("Audio durations are the default duration"), Audio[1].DurationMs, (int64)24);
		TestEqual(TEXT("Audio data is delivered"), Audio[2].Data, Fill(16, 0xa3));
	}
	const Metrics::FSegmentDownloadStats& Ds = Req->DownloadStats;
	TestTrue(TEXT("Download was successful"), Ds.bWasSuccessful);
	TestEqual(TEXT("Representation is the primary track"), Ds.RepresentationID, FString(TEXT("1")));
	TestEqual(TEXT("All cluster bytes were downloaded"), Ds.NumBytesDownloaded, (int64)(File.Bytes.Num() - File.ClusterFileOffsets[0]));
	TestEqual(TEXT("Effective URL is reported"), Ds.URL.URL, Rig.URL);
	TestTrue(TEXT("Downloaded duration is reported"), Ds.DurationDownloaded > 0.1);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderNextClusterTest, "Media.Electra.Contract.MKVStreamReader.FramesWithUnknownDurationWaitForTheNextCluster", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderNextClusterTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	const TArray<FClusterDesc> Clusters = {
		{ 0, Cat({ SimpleBlock(1, 0, true, VP8KeyFrame()), SimpleBlock(1, 40, false, VP8InterFrame()), SimpleBlock(1, 80, false, VP8InterFrame()) }) },
		{ 150, Cat({ SimpleBlock(1, 0, true, VP8KeyFrame()), SimpleBlock(1, 40, false, VP8InterFrame()) }) } };
	const FTestFile File = MakeFile(VP8Track(1), 230.0, Clusters, 1);
	FRig Rig(*this, TEXT("nextcluster.webm"));
	if (!Rig.Open(File))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestMKV> Req1 = Rig.StartingSegment(0);
	if (!Req1.IsValid())
	{
		return false;
	}
	TestFalse(TEXT("First cluster is not the last segment"), Req1->bIsLastSegment);
	TestEqual(TEXT("First segment starts at the first cluster"), Req1->FileStartOffset, File.ClusterFileOffsets[0]);
	if (!Rig.Load(Req1, 1))
	{
		return false;
	}
	// The last frame of the first cluster has no following presentation time yet, so it is held back.
	TestEqual(TEXT("Frames with a known duration are delivered"), Join(PTSList(Rig.Listener.Get(EStreamType::Video))), FString(TEXT("0,40")));

	TSharedPtrTS<IStreamSegment> Next;
	if (!TestTrue(TEXT("Next segment found"), Rig.Period->GetNextSegment(Next, Req1, FPlayStartOptions()).IsSuccess()) || !Next.IsValid())
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestMKV> Req2 = StaticCastSharedPtr<FStreamSegmentRequestMKV>(Next);
	TestTrue(TEXT("Second cluster is the last segment"), Req2->bIsLastSegment);
	if (!Rig.Load(Req2, 1))
	{
		return false;
	}
	const TArray<FReceivedAU> Video = Rig.Listener.Get(EStreamType::Video);
	TestEqual(TEXT("All frames are delivered once"), Join(PTSList(Video)), FString(TEXT("0,40,80,150,190")));
	if (Video.Num() == 5)
	{
		TArray<int64> Durations;
		for(const FReceivedAU& A : Video)
		{
			Durations.Add(A.DurationMs);
		}
		TestEqual(TEXT("Held back frame gets its duration from the next cluster"), Join(Durations), FString(TEXT("40,40,70,40,40")));
	}
	TestTrue(TEXT("Both downloads were successful"), Req1->DownloadStats.bWasSuccessful && Req2->DownloadStats.bWasSuccessful);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderPlayRangeEndTest, "Media.Electra.Contract.MKVStreamReader.PlayRangeEndMarksLastFrameAndStopsReading", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderPlayRangeEndTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	TArray<uint8> Blocks;
	for(int32 i=0; i<6; ++i)
	{
		Blocks.Append(SimpleBlock(1, (int16)(i * 24), true, Fill(20, uint8(0x10 + i))));
	}
	const FTestFile File = MakeFile(MP3Track(1), 144.0, { { 0, Blocks } }, 1);
	FRig Rig(*this, TEXT("playrange.webm"));
	if (!Rig.Open(File))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestMKV> Req = Rig.StartingSegment(0);
	if (!Req.IsValid())
	{
		return false;
	}
	// Presentation must end at 48 ms.
	Req->LastPTS = Ms(48);
	if (!Rig.Load(Req, 2))
	{
		return false;
	}
	const TArray<FReceivedAU> Audio = Rig.Listener.Get(EStreamType::Audio);
	TestEqual(TEXT("Frames up to the end of the play range are delivered"), Join(PTSList(Audio)), FString(TEXT("0,24,48")));
	if (Audio.Num() == 3)
	{
		TestTrue(TEXT("Only the frame at the end time is the last in the period"), !Audio[0].bIsLastInPeriod && !Audio[1].bIsLastInPeriod && Audio[2].bIsLastInPeriod);
	}
	TestTrue(TEXT("Reading stopped before the end of the cluster"), Req->DownloadStats.bWasSuccessful);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderVP9AdditionsTest, "Media.Electra.Contract.MKVStreamReader.VP9BlockAdditionsBecomeT35AndAlphaSidebandData", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderVP9AdditionsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	// WebM: BlockAddID 4 carries ITU-T T.35 metadata, BlockAddID 1 the VP9 alpha channel.
	const TArray<uint8> Frame = { 0x82, 0x49, 0x83, 0x42, 0x00, 0x27, 0xf0, 0x16, 0x70, 0x00, 0x00, 0x00 };
	const TArray<uint8> Blocks = Cat({
		BlockGroupWithAddition(1, 0, Frame, 4, { 0xb5, 0x00, 0x3c }),
		BlockGroupWithAddition(1, 40, Frame, 1, { 0x0a, 0x1f }) });
	const FTestFile File = MakeFile(VP9Track(1), 80.0, { { 0, Blocks } }, 1);
	FRig Rig(*this, TEXT("vp9additions.webm"));
	if (!Rig.Open(File))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestMKV> Req = Rig.StartingSegment(0);
	if (!Req.IsValid() || !Rig.Load(Req, 4))
	{
		return false;
	}
	const TArray<FReceivedAU> Video = Rig.Listener.Get(EStreamType::Video);
	if (!TestEqual(TEXT("Two VP9 frames"), Video.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("BlockAddID 4 is ITU-T T.35 data"), Video[0].T35, TArray<uint8>({ 0xb5, 0x00, 0x3c }));
	TestEqual(TEXT("No alpha with the T.35 frame"), Video[0].Alpha.Num(), 0);
	TestEqual(TEXT("BlockAddID 1 is the alpha channel"), Video[1].Alpha, TArray<uint8>({ 0x0a, 0x1f }));
	TestEqual(TEXT("VP9 frame data is delivered"), Video[1].Data, Frame);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderReorderedEndTest, "Media.Electra.Contract.MKVStreamReader.PlayRangeEndTagsLastFrameInDecodeOrder", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderReorderedEndTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	// Decode order I P B P with presentation times 0, 80, 40, 120 ms. With the play range ending at 80 ms the B frame at 40 ms
	// is the last frame to decode, so it must carry the last-in-period flag even though the P frame at 80 ms comes first.
	const TArray<uint8> Blocks = Cat({ SimpleBlock(1, 0, true, VP8KeyFrame()), SimpleBlock(1, 80, false, VP8InterFrame()),
		SimpleBlock(1, 40, false, VP8InterFrame()), SimpleBlock(1, 120, false, VP8InterFrame()) });
	const FTestFile File = MakeFile(VP8Track(1), 160.0, { { 0, Blocks } }, 1);
	FRig Rig(*this, TEXT("reorderedend.webm"));
	if (!Rig.Open(File))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestMKV> Req = Rig.StartingSegment(0);
	if (!Req.IsValid())
	{
		return false;
	}
	Req->LastPTS = Ms(80);
	if (!Rig.Load(Req, 5))
	{
		return false;
	}
	const TArray<FReceivedAU> Video = Rig.Listener.Get(EStreamType::Video);
	TestEqual(TEXT("Frames needed up to the end time are delivered"), Join(PTSList(Video)), FString(TEXT("0,80,40")));
	if (Video.Num() == 3)
	{
		TestFalse(TEXT("The P frame at the end time is not the last one"), Video[1].bIsLastInPeriod);
		TestTrue(TEXT("The B frame before the end time is the last one"), Video[2].bIsLastInPeriod);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderSkipAndStripTest, "Media.Electra.Contract.MKVStreamReader.UnusableTrackIsSkippedAndStrippedHeaderIsRestored", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderSkipAndStripTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	// Track 1: MPEG audio with header stripping (ContentCompAlgo 3) of the two bytes ff fb. Track 2: a codec the player does not
	// support, so its blocks are skipped over.
	const TArray<uint8> Strip = El(0x6d80, El(0x6240, Cat({ UInt(0x5032, 1), UInt(0x5033, 0), El(0x5034, Cat({ UInt(0x4254, 3), El(0x4255, { 0xff, 0xfb }) })) })));
	const TArray<uint8> AudioEl = El(0xe1, Cat({ Float4(0xb5, 48000.0f), UInt(0x9f, 2) }));
	const TArray<uint8> Tracks = Cat({ Track(1, 2, "A_MPEG/L3", Cat({ UInt(0x23e383, 24000000), AudioEl, Strip })), Track(2, 2, "A_VORBIS", AudioEl) });
	const TArray<uint8> Blocks = Cat({ SimpleBlock(1, 0, true, { 0x90, 0x64, 0x01 }), SimpleBlock(2, 0, true, Fill(40, 0xee)),
		SimpleBlock(1, 24, true, { 0x90, 0x64, 0x02 }) });
	const FTestFile File = MakeFile(Tracks, 48.0, { { 0, Blocks } }, 1);
	FRig Rig(*this, TEXT("skipstrip.webm"));
	if (!Rig.Open(File))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestMKV> Req = Rig.StartingSegment(0);
	if (!Req.IsValid())
	{
		return false;
	}
	TestFalse(TEXT("The unsupported track is not enabled"), Req->EnabledTrackIDs.Contains(2));
	if (!Rig.Load(Req, 6))
	{
		return false;
	}
	const TArray<FReceivedAU> Audio = Rig.Listener.Get(EStreamType::Audio);
	TestEqual(TEXT("Only the frames of the enabled track are delivered"), Join(PTSList(Audio)), FString(TEXT("0,24")));
	if (Audio.Num() == 2)
	{
		TestEqual(TEXT("Stripped header is put in front of the frame"), Audio[0].Data, TArray<uint8>({ 0xff, 0xfb, 0x90, 0x64, 0x01 }));
		TestEqual(TEXT("Stripped header is put in front of every frame"), Audio[1].Data, TArray<uint8>({ 0xff, 0xfb, 0x90, 0x64, 0x02 }));
	}
	TestTrue(TEXT("Download was successful"), Req->DownloadStats.bWasSuccessful);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVStreamReaderParseErrorTest, "Media.Electra.Contract.MKVStreamReader.MalformedClusterReportsParserErrorAndClusterOffset", ElectraMKVStreamReaderTests::TestFlags)
bool FElectraMKVStreamReaderParseErrorTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVStreamReaderTests;
	// The cluster Timestamp must come before the first block (RFC 9559 5.1.3.1); here it comes after it.
	FClusterDesc Bad;
	Bad.Timestamp = 0;
	Bad.Blocks = SimpleBlock(1, 0, true, Fill(20, 0x55));
	Bad.bTimestampFirst = false;
	const FTestFile File = MakeFile(MP3Track(1), 24.0, { Bad }, 1);
	FRig Rig(*this, TEXT("parseerror.webm"));
	if (!Rig.Open(File))
	{
		return false;
	}
	TSharedPtrTS<FStreamSegmentRequestMKV> Req = Rig.StartingSegment(0);
	if (!Req.IsValid() || !Rig.Load(Req, 8))
	{
		return false;
	}
	TestEqual(TEXT("No frame is delivered"), Rig.Listener.Get(EStreamType::Audio).Num(), 0);
	TestEqual(TEXT("Failed cluster offset is the cluster start"), Req->FailedClusterFileOffset, File.ClusterFileOffsets[0]);
	TestFalse(TEXT("The parser error is the failure reason"), Req->DownloadStats.FailureReason.IsEmpty());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
