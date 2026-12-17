// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Demuxer/ParserISO13818-1.h"
#include "BufferedDataReader.h"
#include "ErrorDetail.h"

/*
	Tests for the MPEG-2 transport stream demultiplexer (ISO/IEC 13818-1) used by the Electra player for HLS .ts segments.
	All transport stream packets are built in code, 188 bytes each. Payloads are dummy bytes; nothing is decoded.
*/

namespace ElectraTSDemuxTests
{
	using namespace Electra;

	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Data reader over an in-memory byte array. */
	class FTSMemoryReader : public IGenericDataReader
	{
	public:
		explicit FTSMemoryReader(const TArray<uint8>& InData) : Data(InData) {}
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

	/** CRC_32 as defined in ISO/IEC 13818-1 Annex A (polynomial 0x04C11DB7, initial value 0xFFFFFFFF, no reflection). */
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

	/** Builds a long-form PSI section with a correct CRC_32. */
	static TArray<uint8> MakeSection(uint8 InTableId, uint16 InTableIdExtension, uint8 InVersion, const TArray<uint8>& InBody)
	{
		const int32 SectionLength = 5 + InBody.Num() + 4;
		TArray<uint8> S;
		S.Add(InTableId);
		S.Add(uint8(0xb0 | ((SectionLength >> 8) & 0x0f)));
		S.Add(uint8(SectionLength & 0xff));
		S.Add(uint8(InTableIdExtension >> 8));
		S.Add(uint8(InTableIdExtension & 0xff));
		S.Add(uint8(0xc1 | ((InVersion & 0x1f) << 1)));
		S.Add(0);
		S.Add(0);
		S.Append(InBody);
		const uint32 Crc = Crc32Mpeg(S);
		S.Add(uint8(Crc >> 24));
		S.Add(uint8(Crc >> 16));
		S.Add(uint8(Crc >> 8));
		S.Add(uint8(Crc));
		return S;
	}

	static TArray<uint8> MakePAT(const TArray<TPair<uint16, uint16>>& InProgramToPMTPid, uint8 InVersion = 0)
	{
		TArray<uint8> Body;
		for(const TPair<uint16, uint16>& P : InProgramToPMTPid)
		{
			Body.Add(uint8(P.Key >> 8));
			Body.Add(uint8(P.Key));
			Body.Add(uint8(0xe0 | (P.Value >> 8)));
			Body.Add(uint8(P.Value));
		}
		return MakeSection(0x00, 1, InVersion, Body);
	}

	/** Stream list entries are (stream_type, elementary_PID). */
	static TArray<uint8> MakePMT(uint16 InProgram, const TArray<TPair<uint8, uint16>>& InStreams, uint8 InVersion = 0)
	{
		TArray<uint8> Body;
		const uint16 PCRPid = InStreams.Num() ? InStreams[0].Value : 0x1fff;
		Body.Add(uint8(0xe0 | (PCRPid >> 8)));
		Body.Add(uint8(PCRPid));
		Body.Add(0xf0);
		Body.Add(0x00);
		for(const TPair<uint8, uint16>& S : InStreams)
		{
			Body.Add(S.Key);
			Body.Add(uint8(0xe0 | (S.Value >> 8)));
			Body.Add(uint8(S.Value));
			Body.Add(0xf0);
			Body.Add(0x00);
		}
		return MakeSection(0x02, InProgram, InVersion, Body);
	}

	/** Builds a PES packet. A zero length field is written when bInUnbounded is set (allowed for video only). */
	static TArray<uint8> MakePES(uint8 InStreamId, TOptional<uint64> InPTS, TOptional<uint64> InDTS, const TArray<uint8>& InES, bool bInUnbounded = false)
	{
		auto PutTimestamp = [](TArray<uint8>& Out, uint8 InPrefix, uint64 InTime)
		{
			Out.Add(uint8(uint8(InPrefix << 4) | uint8((InTime >> 29) & 0x0e) | 1));
			Out.Add(uint8(InTime >> 22));
			Out.Add(uint8(((InTime >> 14) & 0xfe) | 1));
			Out.Add(uint8(InTime >> 7));
			Out.Add(uint8(((InTime << 1) & 0xfe) | 1));
		};
		TArray<uint8> Opt;
		uint8 Flags = 0;
		if (InPTS.IsSet() && InDTS.IsSet())
		{
			Flags = 0xc0;
			PutTimestamp(Opt, 3, InPTS.GetValue());
			PutTimestamp(Opt, 1, InDTS.GetValue());
		}
		else if (InPTS.IsSet())
		{
			Flags = 0x80;
			PutTimestamp(Opt, 2, InPTS.GetValue());
		}
		const int32 Length = bInUnbounded ? 0 : 3 + Opt.Num() + InES.Num();
		TArray<uint8> P = { 0x00, 0x00, 0x01, InStreamId, uint8(Length >> 8), uint8(Length), 0x80, Flags, uint8(Opt.Num()) };
		P.Append(Opt);
		P.Append(InES);
		return P;
	}

	/** One MPEG-1 Layer III mono frame at 32 kbps / 48 kHz. Such a frame is 96 bytes long. */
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
		TArray<uint8> Bytes;
		TMap<int32, uint8> CC;

		uint8 NextCC(int32 InPID)
		{
			uint8& C = CC.FindOrAdd(InPID, 15);
			C = (C + 1) & 15;
			return C;
		}

		/** Writes one packet and returns how many payload bytes were placed into it. */
		int32 Packet(int32 InPID, bool bInStart, const uint8* InPayload, int32 InNum, TOptional<uint64> InPCRBase = {}, bool bInRAI = false, int32 InForceCC = -1)
		{
			const bool bNeedFlags = InPCRBase.IsSet() || bInRAI;
			const int32 MinAF = bNeedFlags ? (1 + 1 + (InPCRBase.IsSet() ? 6 : 0)) : 0;
			const int32 PayloadNum = FMath::Min(InNum, 184 - MinAF);
			const bool bHaveAF = bNeedFlags || PayloadNum < 184;
			const uint8 Counter = InForceCC >= 0 ? uint8(InForceCC) : NextCC(InPID);
			if (InForceCC >= 0)
			{
				CC.Add(InPID, uint8(InForceCC));
			}
			const uint8 AFC = bHaveAF ? (PayloadNum ? 3 : 2) : 1;
			const int32 Start = Bytes.Num();
			Bytes.Add(0x47);
			Bytes.Add(uint8((bInStart ? 0x40 : 0) | ((InPID >> 8) & 0x1f)));
			Bytes.Add(uint8(InPID));
			Bytes.Add(uint8((AFC << 4) | Counter));
			if (bHaveAF)
			{
				const int32 AFLength = 183 - PayloadNum;
				Bytes.Add(uint8(AFLength));
				if (AFLength > 0)
				{
					Bytes.Add(uint8((bInRAI ? 0x40 : 0) | (InPCRBase.IsSet() ? 0x10 : 0)));
					int32 Used = 1;
					if (InPCRBase.IsSet())
					{
						const uint64 Base = InPCRBase.GetValue();
						const uint32 Ext = 17;
						Bytes.Add(uint8(Base >> 25));
						Bytes.Add(uint8(Base >> 17));
						Bytes.Add(uint8(Base >> 9));
						Bytes.Add(uint8(Base >> 1));
						Bytes.Add(uint8(((Base & 1) << 7) | 0x7e | ((Ext >> 8) & 1)));
						Bytes.Add(uint8(Ext));
						Used += 6;
					}
					for(; Used < AFLength; ++Used)
					{
						Bytes.Add(0xff);
					}
				}
			}
			Bytes.Append(InPayload, PayloadNum);
			check(Bytes.Num() - Start == 188);
			return PayloadNum;
		}

		/** Writes a whole PES packet (or any payload unit) into as many packets as needed. */
		void Stream(int32 InPID, const TArray<uint8>& InData, TOptional<uint64> InPCRBase = {}, bool bInRAI = false)
		{
			int32 Pos = 0;
			bool bFirst = true;
			while(Pos < InData.Num())
			{
				Pos += Packet(InPID, bFirst, InData.GetData() + Pos, InData.Num() - Pos, bFirst ? InPCRBase : TOptional<uint64>(), bFirst && bInRAI);
				bFirst = false;
			}
		}

		/** Writes one or more sections into a single packet starting with pointer_field 0, padded with 0xFF. */
		void Sections(int32 InPID, const TArray<TArray<uint8>>& InSections)
		{
			TArray<uint8> Payload;
			Payload.Add(0);
			for(const TArray<uint8>& S : InSections)
			{
				Payload.Append(S);
			}
			check(Payload.Num() <= 184);
			while(Payload.Num() < 184)
			{
				Payload.Add(0xff);
			}
			Packet(InPID, true, Payload.GetData(), Payload.Num());
		}
	};

	/** Result of driving the parser over a complete stream like the HLS stream reader does. */
	struct FRunResult
	{
		TArray<TSharedPtrTS<IParserISO13818_1::FPESData>> PES;
		TArray<IParserISO13818_1::FESPacket> ES;
		TArray<IParserISO13818_1::EPESPacketResult> PESResults;
		TSharedPtrTS<const IParserISO13818_1::FProgramTable> LastTable;
		int32 NumNewProgram = 0;
		IParserISO13818_1::EParseState FinalState = IParserISO13818_1::EParseState::Continue;
		FErrorDetail LastError;
	};

	static FRunResult Run(const TArray<uint8>& InStream, int32 InProgram, const TArray<int32>& InSelectPIDs, bool bInParsePES, uint64 InTimestampOffset = 0)
	{
		FRunResult R;
		FTSMemoryReader Reader(InStream);
		TSharedPtrTS<IParserISO13818_1> Parser = IParserISO13818_1::CreateParser();
		IParserISO13818_1::FSourceInfo SourceInfo;
		SourceInfo.TimestampOffset = InTimestampOffset;
		R.FinalState = Parser->BeginParsing(nullptr, &Reader, IParserISO13818_1::EParserFlags::ParseFlag_Default, SourceInfo);
		if (R.FinalState != IParserISO13818_1::EParseState::Continue)
		{
			R.LastError = Parser->GetLastError();
			return R;
		}
		// The loop limit only protects the test from a parser that never ends.
		for(int32 Guard=0; Guard<10000; ++Guard)
		{
			const IParserISO13818_1::EParseState State = Parser->Parse(nullptr, &Reader);
			if (State == IParserISO13818_1::EParseState::NewProgram)
			{
				++R.NumNewProgram;
				R.LastTable = Parser->GetCurrentProgramTable();
				Parser->SelectProgramStreams(InProgram, InSelectPIDs);
			}
			else if (State == IParserISO13818_1::EParseState::HavePESPacket)
			{
				TSharedPtrTS<IParserISO13818_1::FPESData> PES = Parser->GetPESPacket();
				if (bInParsePES)
				{
					R.PESResults.Add(Parser->ParsePESPacket(R.ES, PES));
				}
				if (PES.IsValid() && PES->PacketData.IsValid())
				{
					R.PES.Add(PES);
				}
			}
			else if (State != IParserISO13818_1::EParseState::Continue)
			{
				R.FinalState = State;
				break;
			}
		}
		R.LastError = Parser->GetLastError();
		return R;
	}

	static const int32 kPMTPid = 0x1000;
	static const int32 kAudioPid = 0x101;
	static const int32 kVideoPid = 0x100;

	/** PAT and PMT for program 1 with one MPEG audio stream and one AVC video stream. */
	static void WriteProgram(FTSWriter& W)
	{
		W.Sections(0, { MakePAT({ { 1, kPMTPid } }) });
		W.Sections(kPMTPid, { MakePMT(1, { { 0x03, kAudioPid }, { 0x1b, kVideoPid } }) });
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxProgramTableTest, "Media.Electra.Contract.TSDemux.PATAndPMTBuildProgramTable", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxProgramTableTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, false);
	TestEqual(TEXT("One new program is announced"), R.NumNewProgram, 1);
	TestEqual(TEXT("Stream ends with EOS"), (int32)R.FinalState, (int32)IParserISO13818_1::EParseState::EOS);
	if (!TestTrue(TEXT("Program table present"), R.LastTable.IsValid()))
	{
		return false;
	}
	const IParserISO13818_1::FProgramStream* Program = R.LastTable->ProgramTable.Find(1);
	if (!TestNotNull(TEXT("Program 1 is listed"), Program))
	{
		return false;
	}
	TestEqual(TEXT("Program 1 has two elementary streams"), Program->StreamTable.Num(), 2);
	const IParserISO13818_1::FProgramStreamInfo* Audio = Program->StreamTable.Find(kAudioPid);
	const IParserISO13818_1::FProgramStreamInfo* Video = Program->StreamTable.Find(kVideoPid);
	TestTrue(TEXT("Audio PID is listed with stream_type 0x03"), Audio && Audio->StreamType == 0x03);
	TestTrue(TEXT("Video PID is listed with stream_type 0x1b"), Video && Video->StreamType == 0x1b);
	TestTrue(TEXT("Audio stream is typed as audio"), Audio && Audio->CodecTypeFormat.Type == FCodecTypeFormat::EType::Audio);
	TestTrue(TEXT("Video stream is typed as video"), Video && Video->CodecTypeFormat.Type == FCodecTypeFormat::EType::Video);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxMultiProgramTest, "Media.Electra.Contract.TSDemux.MultiProgramTableKeepsStreamsPerProgram", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxMultiProgramTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	// Two programs, each with its own PMT PID and its own elementary stream.
	FTSWriter W;
	W.Sections(0, { MakePAT({ { 1, 0x1000 }, { 2, 0x1100 } }) });
	W.Sections(0x1000, { MakePMT(1, { { 0x0f, 0x101 } }) });
	W.Sections(0x1100, { MakePMT(2, { { 0x03, 0x201 } }) });
	FRunResult R = Run(W.Bytes, 2, { 0x201 }, false);
	if (!TestTrue(TEXT("Program table present"), R.LastTable.IsValid()))
	{
		return false;
	}
	const IParserISO13818_1::FProgramStream* P1 = R.LastTable->ProgramTable.Find(1);
	const IParserISO13818_1::FProgramStream* P2 = R.LastTable->ProgramTable.Find(2);
	if (!TestNotNull(TEXT("Program 1 listed"), P1) || !TestNotNull(TEXT("Program 2 listed"), P2))
	{
		return false;
	}
	TestTrue(TEXT("Program 1 lists its own PID 0x101"), P1->StreamTable.Contains(0x101));
	TestFalse(TEXT("Program 1 does not list program 2's PID 0x201"), P1->StreamTable.Contains(0x201));
	TestTrue(TEXT("Program 2 lists its own PID 0x201"), P2->StreamTable.Contains(0x201));
	TestFalse(TEXT("Program 2 does not list program 1's PID 0x101"), P2->StreamTable.Contains(0x101));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxSectionsInOnePacketTest, "Media.Electra.Contract.TSDemux.SecondSectionInSamePacketIsParsed", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxSectionsInOnePacketTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	// The PMT PID carries a short private section followed by the PMT section inside the same packet.
	FTSWriter W;
	W.Sections(0, { MakePAT({ { 1, kPMTPid } }) });
	W.Sections(kPMTPid, { MakeSection(0x80, 1, 0, { 0x12, 0x34 }), MakePMT(1, { { 0x03, kAudioPid } }) });
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, false);
	TestEqual(TEXT("The PMT that follows the private section announces the program"), R.NumNewProgram, 1);
	const IParserISO13818_1::FProgramStream* P1 = R.LastTable.IsValid() ? R.LastTable->ProgramTable.Find(1) : nullptr;
	TestTrue(TEXT("Program 1 lists the audio PID"), P1 && P1->StreamTable.Contains(kAudioPid));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxBadCRCTest, "Media.Electra.Contract.TSDemux.SectionWithBadCRCIsIgnored", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxBadCRCTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	W.Sections(0, { MakePAT({ { 1, kPMTPid } }) });
	// First PMT lists a wrong PID and has a damaged CRC, the repeated PMT is correct.
	TArray<uint8> BadPMT = MakePMT(1, { { 0x03, 0x1ff } });
	BadPMT.Last() ^= 0x5a;
	W.Sections(kPMTPid, { BadPMT });
	W.Sections(kPMTPid, { MakePMT(1, { { 0x03, kAudioPid } }) });
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, false);
	TestEqual(TEXT("Only the PMT with a valid CRC announces a program"), R.NumNewProgram, 1);
	const IParserISO13818_1::FProgramStream* P1 = R.LastTable.IsValid() ? R.LastTable->ProgramTable.Find(1) : nullptr;
	TestTrue(TEXT("Program uses the PID from the valid PMT"), P1 && P1->StreamTable.Contains(kAudioPid));
	TestFalse(TEXT("PID from the damaged PMT is not used"), P1 && P1->StreamTable.Contains(0x1ff));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxSyncLossTest, "Media.Electra.Contract.TSDemux.LostSyncByteFailsWithError", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxSyncLossTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	const int32 BadPacket = W.Bytes.Num();
	W.Stream(kAudioPid, MakePES(0xc0, 90000, {}, MakeMP3Frame(1)));
	W.Bytes[BadPacket] = 0x46;
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, false);
	TestEqual(TEXT("Parser fails on a packet without sync byte"), (int32)R.FinalState, (int32)IParserISO13818_1::EParseState::Failed);
	TestTrue(TEXT("An error is reported"), R.LastError.IsError());
	TestTrue(TEXT("Error names the sync byte"), R.LastError.GetMessage().Contains(TEXT("sync_byte")));
	TestEqual(TEXT("No PES packet is produced from the damaged packet"), R.PES.Num(), 0);

	// Init data that is not a multiple of 188 bytes is rejected right away.
	TSharedPtrTS<IParserISO13818_1> Parser = IParserISO13818_1::CreateParser();
	FTSMemoryReader Reader(W.Bytes);
	IParserISO13818_1::FSourceInfo SourceInfo;
	TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> Init = MakeShared<TArray<uint8>, ESPMode::ThreadSafe>(W.Bytes);
	Init->SetNum(100);
	SourceInfo.InitSegmentData = Init;
	TestEqual(TEXT("Init data of wrong size fails"), (int32)Parser->BeginParsing(nullptr, &Reader, IParserISO13818_1::EParserFlags::ParseFlag_Default, SourceInfo), (int32)IParserISO13818_1::EParseState::Failed);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPTSDTSTest, "Media.Electra.Contract.TSDemux.PTSAndDTSWrapAt33Bits", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxPTSDTSTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	W.Stream(kAudioPid, MakePES(0xc0, 0x1fffffff0ULL, 0x1ffffffe0ULL, MakeMP3Frame(1)));
	W.Stream(kAudioPid, MakePES(0xc0, 90000, {}, MakeMP3Frame(2)));
	// A timestamp offset of 0x20 moves both values across the 33 bit boundary.
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, true, 0x20);
	if (!TestEqual(TEXT("Two audio frames"), R.ES.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("First PTS wrapped to 0x10"), R.ES[0].PTS.IsSet() && R.ES[0].PTS.GetValue() == 0x10);
	TestTrue(TEXT("First DTS wrapped to 0"), R.ES[0].DTS.IsSet() && R.ES[0].DTS.GetValue() == 0);
	TestTrue(TEXT("Second PTS is 90000 + offset"), R.ES[1].PTS.IsSet() && R.ES[1].PTS.GetValue() == 90000 + 0x20);
	TestFalse(TEXT("Second packet has no DTS"), R.ES[1].DTS.IsSet());
	TestEqual(TEXT("Frame data is one complete frame"), R.ES[0].Data.IsValid() ? R.ES[0].Data->Num() : 0, 96);
	TestEqual(TEXT("Stream type is carried to the frame"), (int32)R.ES[0].StreamType, 0x03);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxUnboundedPESAtEndTest, "Media.Electra.Contract.TSDemux.UnboundedVideoPESIsDeliveredAtEndOfStream", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxUnboundedPESAtEndTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	TArray<uint8> ES;
	ES.Init(0x11, 50);
	const TArray<uint8> PES = MakePES(0xe0, 9000, {}, ES, true);
	W.Stream(kVideoPid, PES);
	FRunResult R = Run(W.Bytes, 1, { kVideoPid }, false);
	TestEqual(TEXT("Stream ends with EOS"), (int32)R.FinalState, (int32)IParserISO13818_1::EParseState::EOS);
	if (!TestEqual(TEXT("The open video PES packet is delivered at the end of the stream"), R.PES.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("All PES bytes are delivered"), R.PES[0]->PacketData->Num(), PES.Num());
	TestEqual(TEXT("PES is reported for the video PID"), R.PES[0]->PID, kVideoPid);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxUnboundedPESNextStartTest, "Media.Electra.Contract.TSDemux.UnboundedVideoPESEndsAtNextStart", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxUnboundedPESNextStartTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	TArray<uint8> ES;
	ES.Init(0x22, 300);
	const TArray<uint8> First = MakePES(0xe0, 9000, {}, ES, true);
	W.Stream(kVideoPid, First);
	W.Stream(kVideoPid, MakePES(0xe0, 12000, {}, ES, true));
	FRunResult R = Run(W.Bytes, 1, { kVideoPid }, false);
	if (!TestTrue(TEXT("At least the first PES is delivered"), R.PES.Num() >= 1))
	{
		return false;
	}
	TestEqual(TEXT("First PES spans two TS packets and is delivered complete"), R.PES[0]->PacketData->Num(), First.Num());
	TestTrue(TEXT("First PES starts with its start code"), (*R.PES[0]->PacketData)[3] == 0xe0 && (*R.PES[0]->PacketData)[0] == 0 && (*R.PES[0]->PacketData)[2] == 1);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxContinuityGapTest, "Media.Electra.Contract.TSDemux.ContinuityCounterGapDropsPES", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxContinuityGapTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	TArray<uint8> TwoFrames = MakeMP3Frame(1);
	TwoFrames.Append(MakeMP3Frame(1));
	// First PES needs two packets. The second packet skips one continuity counter value.
	const TArray<uint8> Lost = MakePES(0xc0, 1000, {}, TwoFrames);
	int32 Pos = W.Packet(kAudioPid, true, Lost.GetData(), Lost.Num());
	const int32 CC = (W.CC[kAudioPid] + 2) & 15;
	W.Packet(kAudioPid, false, Lost.GetData() + Pos, Lost.Num() - Pos, {}, false, CC);
	W.Stream(kAudioPid, MakePES(0xc0, 5000, {}, TwoFrames));
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, false);
	if (!TestEqual(TEXT("Only the PES without a gap is delivered"), R.PES.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("Delivered PES is complete"), R.PES[0]->PacketData->Num(), Lost.Num());
	TestEqual(TEXT("Delivered PES is the second one"), (*R.PES[0]->PacketData)[13], (uint8)(((5000 << 1) & 0xfe) | 1));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxDuplicateTest, "Media.Electra.Contract.TSDemux.DuplicatePacketIsIgnored", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxDuplicateTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	TArray<uint8> TwoFrames = MakeMP3Frame(1);
	TwoFrames.Append(MakeMP3Frame(2));
	const TArray<uint8> PES = MakePES(0xc0, 1000, {}, TwoFrames);
	int32 Pos = W.Packet(kAudioPid, true, PES.GetData(), PES.Num());
	// ISO/IEC 13818-1 2.4.3.3 allows a packet to be sent twice with the same continuity_counter.
	const int32 DupStart = W.Bytes.Num() - 188;
	W.Bytes.Append(W.Bytes.GetData() + DupStart, 188);
	W.Packet(kAudioPid, false, PES.GetData() + Pos, PES.Num() - Pos);
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, true);
	if (!TestEqual(TEXT("One PES is delivered"), R.PES.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("PES has its exact size, the duplicate added nothing"), R.PES[0]->PacketData->Num(), PES.Num());
	TestEqual(TEXT("Both audio frames are found"), R.ES.Num(), 2);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPCRTest, "Media.Electra.Contract.TSDemux.AdaptationFieldPCRAndRandomAccess", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxPCRTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	const uint64 PCRBase = 0x1234567ffULL;
	W.Stream(kAudioPid, MakePES(0xc0, 1000, {}, MakeMP3Frame(1)), PCRBase, true);
	W.Stream(kAudioPid, MakePES(0xc0, 4000, {}, MakeMP3Frame(1)));
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, false);
	if (!TestEqual(TEXT("Two PES packets"), R.PES.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("PCR is base * 300 + extension"), R.PES[0]->PCR.IsSet() && R.PES[0]->PCR.GetValue() == PCRBase * 300 + 17);
	TestTrue(TEXT("random_access_indicator is carried"), R.PES[0]->bRandomAccessIndicator);
	TestFalse(TEXT("Second PES has no PCR"), R.PES[1]->PCR.IsSet());
	TestFalse(TEXT("Second PES has no random access flag"), R.PES[1]->bRandomAccessIndicator);
	TestEqual(TEXT("PES with stuffing in the adaptation field has exact size"), R.PES[1]->PacketData->Num(), 14 + 96);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxSplitFrameTest, "Media.Electra.Contract.TSDemux.AudioFrameSplitAcrossPESKeepsItsOwnPTS", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxSplitFrameTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	// Frame 2 starts in PES A (PTS 9000) and ends in PES B (PTS 18000). Frame 3 starts in PES B.
	TArray<uint8> Frames = MakeMP3Frame(1);
	Frames.Append(MakeMP3Frame(2));
	Frames.Append(MakeMP3Frame(3));
	TArray<uint8> PartA(Frames.GetData(), 96 + 48);
	TArray<uint8> PartB(Frames.GetData() + 96 + 48, 48 + 96);
	FTSWriter W;
	WriteProgram(W);
	W.Stream(kAudioPid, MakePES(0xc0, 9000, {}, PartA));
	W.Stream(kAudioPid, MakePES(0xc0, 18000, {}, PartB));
	AddExpectedMessagePlain(TEXT("too small for a complete MPEG audio frame"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, true);
	if (!TestEqual(TEXT("Three complete frames"), R.ES.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("Frame 2 is assembled from both PES packets"), R.ES[1].Data.IsValid() ? (*R.ES[1].Data)[95] : 0, (uint8)2);
	// ISO/IEC 13818-1 2.4.3.7: a PTS refers to the first access unit that *starts* in the PES packet.
	TestTrue(TEXT("Frame 3 carries the PTS of PES B"), R.ES[2].PTS.IsSet() && R.ES[2].PTS.GetValue() == 18000);
	TestTrue(TEXT("Frame 2 does not carry the PTS of PES B"), R.ES[1].PTS.IsSet() && R.ES[1].PTS.GetValue() != 18000);
	TestTrue(TEXT("Frame 2 carries the PTS of PES A where it started"), R.ES[1].PTS.IsSet() && R.ES[1].PTS.GetValue() == 9000);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxTruncatedTailTest, "Media.Electra.Contract.TSDemux.TruncatedLastPacketKeepsEarlierPES", ElectraTSDemuxTests::TestFlags)
bool FElectraTSDemuxTruncatedTailTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSDemuxTests;
	FTSWriter W;
	WriteProgram(W);
	W.Stream(kAudioPid, MakePES(0xc0, 1000, {}, MakeMP3Frame(1)));
	W.Stream(kAudioPid, MakePES(0xc0, 4000, {}, MakeMP3Frame(1)));
	W.Bytes.SetNum(W.Bytes.Num() - 88);
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, false);
	TestTrue(TEXT("Parsing terminates with EOS or read error"), R.FinalState == IParserISO13818_1::EParseState::EOS || R.FinalState == IParserISO13818_1::EParseState::ReadError);
	TestEqual(TEXT("The complete PES before the cut is delivered"), R.PES.Num(), 1);

	// A PES with mismatching frame headers inside is rejected.
	TArray<uint8> Mixed = MakeMP3Frame(1);
	TArray<uint8> Other = MakeMP3Frame(1);
	Other[2] = 0x10;	// 44.1 kHz instead of 48 kHz
	Mixed.Append(Other);
	FTSWriter W2;
	WriteProgram(W2);
	W2.Stream(kAudioPid, MakePES(0xc0, 1000, {}, Mixed));
	AddExpectedMessagePlain(TEXT("Mismatching frame header"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	FRunResult R2 = Run(W2.Bytes, 1, { kAudioPid }, true);
	TestTrue(TEXT("PES with mixed frame headers is reported invalid"), R2.PESResults.Num() >= 1 && R2.PESResults[0] == IParserISO13818_1::EPESPacketResult::Invalid);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
