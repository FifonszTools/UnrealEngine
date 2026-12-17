// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Demuxer/ParserISO13818-1.h"
#include "BufferedDataReader.h"
#include "ErrorDetail.h"
#include "CodecTypeFormat.h"
#include "Utilities/Utilities.h"

/*
	Tests for the remaining PES paths of the MPEG-2 transport stream demultiplexer (ISO/IEC 13818-1): PMT stream types,
	ADTS AAC access units (ISO/IEC 13818-7), PES header checks and codec format extraction; plus the buffered data reader
	that the MKV and MP4 parsers read files through. All bytes are built in code; nothing is decoded.
*/
namespace ElectraTSPESAndBufferedReaderTests
{
	using namespace Electra;

	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Data reader over an in-memory byte array. */
	class FTSPESMemoryReader : public IGenericDataReader
	{
	public:
		explicit FTSPESMemoryReader(const TArray<uint8>& InData) : Data(InData) {}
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
		FTSPESMemoryReader Reader(InStream);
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

namespace ElectraTSPESAndBufferedReaderTests
{
	static TArray<uint8> Cat3(const TArray<uint8>& InA, const TArray<uint8>& InB, const TArray<uint8>& InC)
	{
		TArray<uint8> Out(InA);
		Out.Append(InB);
		Out.Append(InC);
		return Out;
	}

	/** One ADTS frame (ISO/IEC 13818-7 6.2): AAC-LC, 44.1 kHz, 2 channels, with or without CRC, payload filled with InFill. */
	static TArray<uint8> MakeADTS(int32 InPayload, uint8 InFill, bool bInCRC = false, uint8 InChannels = 2, uint8 InNumRDBs = 0, uint8 InSync0 = 0xff)
	{
		const int32 Len = InPayload + (bInCRC ? 9 : 7);
		TArray<uint8> F = { InSync0, uint8(bInCRC ? 0xf0 : 0xf1), uint8((1 << 6) | (4 << 2) | (InChannels >> 2)), uint8(((InChannels & 3) << 6) | ((Len >> 11) & 3)),
			uint8((Len >> 3) & 0xff), uint8(((Len & 7) << 5) | 0x1f), uint8(0xfc | (InNumRDBs & 3)) };
		if (bInCRC)
		{
			F.Append({ 0x12, 0x34 });
		}
		for(int32 i=0; i<InPayload; ++i)
		{
			F.Add(uint8(InFill + i));
		}
		return F;
	}

	/** PAT plus a PMT for program 1 with one ADTS AAC stream on the audio PID. */
	static void WriteAACProgram(FTSWriter& W)
	{
		W.Sections(0, { MakePAT({ { 1, kPMTPid } }) });
		W.Sections(kPMTPid, { MakePMT(1, { { 0x0f, kAudioPid } }) });
	}

	/** Data provider over a pattern of bytes; counts reads and can fail or abort on demand. */
	class FPatternProvider : public FBufferedDataReader::IDataProvider
	{
	public:
		explicit FPatternProvider(int64 InSize) : Size(InSize) {}
		static uint8 ByteAt(int64 InOffset)
		{
			return uint8((InOffset * 7) ^ (InOffset >> 8));
		}
		int64 OnReadAssetData(void* Destination, int64 NumBytes, int64 FromOffset, int64* OutTotalSize) override
		{
			++NumReads;
			if (OutTotalSize)
			{
				*OutTotalSize = Size;
			}
			if (ForcedResult != 0)
			{
				return ForcedResult;
			}
			const int64 Num = FMath::Max<int64>(0, FMath::Min<int64>(NumBytes, Size - FromOffset));
			uint8* Dst = static_cast<uint8*>(Destination);
			for(int64 i=0; i<Num; ++i)
			{
				Dst[i] = ByteAt(FromOffset + i);
			}
			return Num;
		}
		int64 Size = 0;
		int32 NumReads = 0;
		int64 ForcedResult = 0;
	};
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPESADTSTest, "Media.Electra.Contract.TSDemuxPES.ADTSFramesBecomeAccessUnitsWithConfig", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraTSDemuxPESADTSTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	FTSWriter W;
	WriteAACProgram(W);
	// One PES with only a PTS carrying three ADTS frames, the last one protected by a CRC.
	W.Stream(kAudioPid, MakePES(0xc0, 90000, {}, Cat3(MakeADTS(20, 0x10), MakeADTS(30, 0x40), MakeADTS(10, 0x80, true))));
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, true);
	if (TestTrue(TEXT("Program table"), R.LastTable.IsValid() && R.LastTable->ProgramTable.Contains(1)))
	{
		const IParserISO13818_1::FProgramStreamInfo* Info = R.LastTable->ProgramTable[1].StreamTable.Find(kAudioPid);
		TestTrue(TEXT("Stream type 0x0f is ADTS AAC audio"), Info && Info->StreamType == 0x0f && Info->CodecTypeFormat.Type == FCodecTypeFormat::EType::Audio && Info->CodecTypeFormat.FourCC == Utils::Make4CC('m','p','4','a'));
	}
	if (!TestEqual(TEXT("One PES parsed OK"), R.PESResults.Num(), 1) || !TestTrue(TEXT("PES result OK"), R.PESResults[0] == IParserISO13818_1::EPESPacketResult::Ok))
	{
		return false;
	}
	if (!TestEqual(TEXT("Three access units"), R.ES.Num(), 3))
	{
		return false;
	}
	const int32 Sizes[3] = { 20, 30, 10 };
	const uint8 Fills[3] = { 0x10, 0x40, 0x80 };
	for(int32 i=0; i<3; ++i)
	{
		const IParserISO13818_1::FESPacket& E = R.ES[i];
		TestEqual(*FString::Printf(TEXT("AU %d sub packet number"), i), E.SubPacketNum, i);
		TestTrue(*FString::Printf(TEXT("AU %d is a sync frame"), i), E.bIsSyncFrame);
		TestTrue(*FString::Printf(TEXT("AU %d has the PES PTS"), i), E.PTS.IsSet() && E.PTS.GetValue() == 90000);
		TestFalse(*FString::Printf(TEXT("AU %d has no DTS"), i), E.DTS.IsSet() && E.DTS.GetValue() != E.PTS.GetValue());
		TestEqual(*FString::Printf(TEXT("AU %d stream type"), i), (int32)E.StreamType, 0x0f);
		if (TestTrue(*FString::Printf(TEXT("AU %d data without the ADTS header"), i), E.Data.IsValid() && E.Data->Num() == Sizes[i]))
		{
			TestEqual(*FString::Printf(TEXT("AU %d first payload byte"), i), (int32)(*E.Data)[0], (int32)Fills[i]);
		}
		// AudioSpecificConfig: object type 2 (LC), frequency index 4, channel configuration 2.
		TestTrue(*FString::Printf(TEXT("AU %d CSD"), i), E.CSD.IsValid() && E.CSD->Num() == 2 && (*E.CSD)[0] == 0x12 && (*E.CSD)[1] == 0x10);
	}
	TSharedPtrTS<IParserISO13818_1> Parser = IParserISO13818_1::CreateParser();
	FCodecTypeFormat Ctf;
	if (TestTrue(TEXT("Codec format from the ADTS config"), Parser->ParseCodecFormat(Ctf, R.ES[0])))
	{
		TestEqual(TEXT("mp4a"), Ctf.FourCC, Utils::Make4CC('m','p','4','a'));
		if (TestTrue(TEXT("Audio properties"), Ctf.Properties.IsType<FCodecTypeFormat::FAudio>()))
		{
			TestEqual(TEXT("44.1 kHz"), Ctf.Properties.Get<FCodecTypeFormat::FAudio>().SampleRate, 44100u);
			TestEqual(TEXT("2 channels"), Ctf.Properties.Get<FCodecTypeFormat::FAudio>().NumChannels, 2u);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPESADTSInvalidTest, "Media.Electra.Contract.TSDemuxPES.UnsupportedADTSHeadersAreRejected", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraTSDemuxPESADTSInvalidTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	struct FCase
	{
		const TCHAR* What;
		TArray<uint8> Frame;
		const TCHAR* Message;
	};
	const FCase Cases[] = {
		{ TEXT("More than one raw data block"), MakeADTS(20, 0, false, 2, 1), TEXT("Multiple RDBs in ADTS frame") },
		{ TEXT("Channel configuration 0"), MakeADTS(20, 0, false, 0), TEXT("Channel configuration 0 is not supported") },
		{ TEXT("Broken sync word"), MakeADTS(20, 0, false, 2, 0, 0xfe), TEXT("Incorrect sync value in ADTS header") },
	};
	for(const FCase& C : Cases)
	{
		FTSWriter W;
		WriteAACProgram(W);
		W.Stream(kAudioPid, MakePES(0xc0, 1000, {}, C.Frame));
		AddExpectedMessagePlain(C.Message, EAutomationExpectedMessageFlags::Contains, 0);
		FRunResult R = Run(W.Bytes, 1, { kAudioPid }, true);
		if (TestEqual(FString::Printf(TEXT("%s: one PES"), C.What), R.PESResults.Num(), 1))
		{
			TestTrue(FString::Printf(TEXT("%s: rejected as invalid"), C.What), R.PESResults[0] == IParserISO13818_1::EPESPacketResult::Invalid);
		}
		TestEqual(FString::Printf(TEXT("%s: no access unit"), C.What), R.ES.Num(), 0);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPESADTSSplitTest, "Media.Electra.Contract.TSDemuxPES.ADTSFrameSplitAcrossPESIsJoined", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraTSDemuxPESADTSSplitTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	// Frame B starts in the first PES and ends in the second one. Its bytes must be joined into one access unit.
	const TArray<uint8> A = MakeADTS(16, 0x01);
	const TArray<uint8> B = MakeADTS(40, 0x20);
	const TArray<uint8> C = MakeADTS(12, 0x70);
	TArray<uint8> P1 = A;
	P1.Append(B.GetData(), 10);
	TArray<uint8> P2(B.GetData() + 10, B.Num() - 10);
	P2.Append(C);
	FTSWriter W;
	WriteAACProgram(W);
	W.Stream(kAudioPid, MakePES(0xc0, 9000, {}, P1));
	W.Stream(kAudioPid, MakePES(0xc0, 18000, {}, P2));
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, true);
	if (!TestEqual(TEXT("Three access units"), R.ES.Num(), 3))
	{
		return false;
	}
	TestTrue(TEXT("Frame A"), R.ES[0].Data.IsValid() && *R.ES[0].Data == TArray<uint8>(A.GetData() + 7, 16));
	TestTrue(TEXT("Frame B is joined from both PES packets"), R.ES[1].Data.IsValid() && *R.ES[1].Data == TArray<uint8>(B.GetData() + 7, 40));
	TestTrue(TEXT("Frame C"), R.ES[2].Data.IsValid() && *R.ES[2].Data == TArray<uint8>(C.GetData() + 7, 12));
	TestTrue(TEXT("Frame C has the second PES PTS"), R.ES[2].PTS.IsSet() && R.ES[2].PTS.GetValue() == 18000);
	for(const IParserISO13818_1::EPESPacketResult Res : R.PESResults)
	{
		TestTrue(TEXT("Both PES packets are OK"), Res == IParserISO13818_1::EPESPacketResult::Ok);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPESStreamTypesTest, "Media.Electra.Contract.TSDemuxPES.PMTStreamTypesMapToCodecs", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraTSDemuxPESStreamTypesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	FTSWriter W;
	W.Sections(0, { MakePAT({ { 1, kPMTPid } }) });
	W.Sections(kPMTPid, { MakePMT(1, { { 0x24, 0x100 }, { 0x1b, 0x101 }, { 0x03, 0x102 }, { 0x0f, 0x103 }, { 0x06, 0x104 }, { 0x87, 0x105 } }) });
	FRunResult R = Run(W.Bytes, 1, {}, false);
	if (!TestTrue(TEXT("Program 1 exists"), R.LastTable.IsValid() && R.LastTable->ProgramTable.Contains(1)))
	{
		return false;
	}
	const TSortedMap<int32, IParserISO13818_1::FProgramStreamInfo>& Streams = R.LastTable->ProgramTable[1].StreamTable;
	TestEqual(TEXT("All six streams are listed"), Streams.Num(), 6);
	auto Check = [&](int32 InPID, uint8 InType, FCodecTypeFormat::EType InKind, uint32 InFourCC)
	{
		const IParserISO13818_1::FProgramStreamInfo* S = Streams.Find(InPID);
		if (TestNotNull(*FString::Printf(TEXT("PID 0x%x listed"), InPID), S))
		{
			TestEqual(*FString::Printf(TEXT("PID 0x%x stream type"), InPID), (int32)S->StreamType, (int32)InType);
			TestTrue(*FString::Printf(TEXT("PID 0x%x kind"), InPID), S->CodecTypeFormat.Type == InKind);
			TestEqual(*FString::Printf(TEXT("PID 0x%x FourCC"), InPID), S->CodecTypeFormat.FourCC, InFourCC);
		}
	};
	Check(0x100, 0x24, FCodecTypeFormat::EType::Video, Utils::Make4CC('h','v','c','1'));
	Check(0x101, 0x1b, FCodecTypeFormat::EType::Video, Utils::Make4CC('a','v','c','1'));
	Check(0x102, 0x03, FCodecTypeFormat::EType::Audio, Utils::Make4CC('m','p','g','a'));
	Check(0x103, 0x0f, FCodecTypeFormat::EType::Audio, Utils::Make4CC('m','p','4','a'));
	// Private data and Dolby streams are listed with their stream type but without a codec.
	const IParserISO13818_1::FProgramStreamInfo* Priv = Streams.Find(0x104);
	TestTrue(TEXT("Private stream has no codec"), Priv && Priv->StreamType == 0x06 && Priv->CodecTypeFormat.FourCC == 0);
	const IParserISO13818_1::FProgramStreamInfo* Dolby = Streams.Find(0x105);
	TestTrue(TEXT("Dolby stream has no codec"), Dolby && Dolby->StreamType == 0x87 && Dolby->CodecTypeFormat.FourCC == 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPESMPEGAudioFormatTest, "Media.Electra.Contract.TSDemuxPES.MPEGAudioCodecFormatFromFrameHeader", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraTSDemuxPESMPEGAudioFormatTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	FTSWriter W;
	WriteProgram(W);
	W.Stream(kAudioPid, MakePES(0xc0, 3000, {}, Cat3(MakeMP3Frame(1), MakeMP3Frame(2), TArray<uint8>())));
	FRunResult R = Run(W.Bytes, 1, { kAudioPid }, true);
	if (!TestEqual(TEXT("Two MP3 frames"), R.ES.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("CSD is the 4 byte frame header"), R.ES[0].CSD.IsValid() && R.ES[0].CSD->Num() == 4 && (*R.ES[0].CSD)[0] == 0xff);
	TSharedPtrTS<IParserISO13818_1> Parser = IParserISO13818_1::CreateParser();
	FCodecTypeFormat Ctf;
	if (TestTrue(TEXT("Codec format from the frame header"), Parser->ParseCodecFormat(Ctf, R.ES[0])))
	{
		TestEqual(TEXT("mpga"), Ctf.FourCC, Utils::Make4CC('m','p','g','a'));
		TestEqual(TEXT("Layer III codec string"), Ctf.RFC6381, FString(TEXT("mp4a.40.34")));
		if (TestTrue(TEXT("Audio properties"), Ctf.Properties.IsType<FCodecTypeFormat::FAudio>()))
		{
			TestEqual(TEXT("48 kHz"), Ctf.Properties.Get<FCodecTypeFormat::FAudio>().SampleRate, 48000u);
			TestEqual(TEXT("Mono"), Ctf.Properties.Get<FCodecTypeFormat::FAudio>().NumChannels, 1u);
			TestEqual(TEXT("1152 samples per frame"), Ctf.Properties.Get<FCodecTypeFormat::FAudio>().SamplesPerBlock, 1152u);
		}
	}
	// A packet without a valid header or of an unknown stream type gives no codec format.
	IParserISO13818_1::FESPacket Bad;
	Bad.StreamType = 0x03;
	Bad.CSD = MakeSharedTS<TArray<uint8>>(TArray<uint8>({ 0x12, 0x34, 0x56, 0x78 }));
	FCodecTypeFormat Ctf2;
	TestFalse(TEXT("Header without sync gives no format"), Parser->ParseCodecFormat(Ctf2, Bad));
	Bad.StreamType = 0x06;
	TestFalse(TEXT("Unknown stream type gives no format"), Parser->ParseCodecFormat(Ctf2, Bad));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTSDemuxPESHeaderTest, "Media.Electra.Contract.TSDemuxPES.PESHeaderErrorsAreClassified", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraTSDemuxPESHeaderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	using EResult = IParserISO13818_1::EPESPacketResult;
	TSharedPtrTS<IParserISO13818_1> Parser = IParserISO13818_1::CreateParser();
	auto Parse = [&](const TArray<uint8>& InBytes, uint8 InStreamType) -> EResult
	{
		TSharedPtrTS<IParserISO13818_1::FPESData> Pes = MakeSharedTS<IParserISO13818_1::FPESData>();
		Pes->PID = kAudioPid;
		Pes->StreamType = InStreamType;
		Pes->PacketData = MakeSharedTS<TArray<uint8>>(InBytes);
		TArray<IParserISO13818_1::FESPacket> Out;
		return Parser->ParsePESPacket(Out, Pes);
	};
	const TArray<uint8> Good = MakePES(0xc0, 1000, {}, MakeADTS(8, 0));
	TestTrue(TEXT("Valid PES is OK"), Parse(Good, 0x0f) == EResult::Ok);
	TestTrue(TEXT("Fewer than 6 bytes is invalid"), Parse({ 0, 0, 1, 0xc0, 0 }, 0x0f) == EResult::Invalid);
	TArray<uint8> BadStart = Good;
	BadStart[2] = 2;
	TestTrue(TEXT("Wrong start code is invalid"), Parse(BadStart, 0x0f) == EResult::Invalid);
	TArray<uint8> Short = Good;
	Short.SetNum(Good.Num() - 3);
	TestTrue(TEXT("PES_packet_length past the data is truncated"), Parse(Short, 0x0f) == EResult::Truncated);
	TArray<uint8> Long = Good;
	Long.Append({ 0, 0, 0 });
	TestTrue(TEXT("Data past PES_packet_length is invalid"), Parse(Long, 0x0f) == EResult::Invalid);
	TArray<uint8> Padding = Good;
	Padding[3] = 0xbe;
	TestTrue(TEXT("padding_stream is not supported"), Parse(Padding, 0x0f) == EResult::NotSupported);
	TestTrue(TEXT("Private stream type is not supported"), Parse(Good, 0x06) == EResult::NotSupported);
	TSharedPtrTS<IParserISO13818_1::FPESData> Empty;
	TArray<IParserISO13818_1::FESPacket> Out;
	TestTrue(TEXT("Null PES is invalid"), Parser->ParsePESPacket(Out, Empty) == EResult::Invalid);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBufferedReaderEndianTest, "Media.Electra.Contract.BufferedReader.ReadsEndianValuesAndGrowsPastDefaultReadSize", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraBufferedReaderEndianTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	FPatternProvider Provider(200000);
	FBufferedDataReader R(&Provider);
	auto B = [](int64 InOff) -> uint64 { return FPatternProvider::ByteAt(InOff); };
	uint8 V8 = 0;
	uint16 V16 = 0;
	uint32 V32 = 0;
	uint64 V64 = 0;
	TestTrue(TEXT("Peek U32 BE"), R.PeekU32BE(V32) && V32 == uint32((B(0) << 24) | (B(1) << 16) | (B(2) << 8) | B(3)));
	TestEqual(TEXT("Peek does not advance"), R.GetCurrentOffset(), (int64)0);
	TestTrue(TEXT("Read U8"), R.ReadU8(V8) && V8 == B(0));
	TestTrue(TEXT("Read U16 BE"), R.ReadU16BE(V16) && V16 == uint16((B(1) << 8) | B(2)));
	TestTrue(TEXT("Read U16 LE"), R.ReadU16LE(V16) && V16 == uint16((B(4) << 8) | B(3)));
	TestTrue(TEXT("Read U32 LE"), R.ReadU32LE(V32) && V32 == uint32((B(8) << 24) | (B(7) << 16) | (B(6) << 8) | B(5)));
	uint64 Expect64BE = 0;
	uint64 Expect64LE = 0;
	for(int32 i=0; i<8; ++i)
	{
		Expect64BE = (Expect64BE << 8) | B(9 + i);
		Expect64LE |= B(17 + i) << (8 * i);
	}
	TestTrue(TEXT("Read U64 BE"), R.ReadU64BE(V64) && V64 == Expect64BE);
	TestTrue(TEXT("Read U64 LE"), R.ReadU64LE(V64) && V64 == Expect64LE);
	TestTrue(TEXT("Peek U16 LE / U64 BE / U64 LE succeed"), R.PeekU16LE(V16) && R.PeekU64BE(V64) && R.PeekU64LE(V64) && R.PeekU32LE(V32) && R.PeekU16BE(V16) && R.PeekU8(V8));
	TestTrue(TEXT("Read U32 BE"), R.ReadU32BE(V32) && V32 == uint32((B(25) << 24) | (B(26) << 16) | (B(27) << 8) | B(28)));
	TestEqual(TEXT("Offset after the reads"), R.GetCurrentOffset(), (int64)29);
	TestEqual(TEXT("Total size is known after the first read"), R.GetTotalDataSize(), (int64)200000);
	// 70000 bytes go past the first 64 KiB area and make it grow.
	TArray<uint8> Big;
	if (TestTrue(TEXT("Read 70000 bytes"), R.ReadByteArray(Big, 70000)) && TestEqual(TEXT("70000 bytes returned"), Big.Num(), 70000))
	{
		bool bSame = true;
		for(int32 i=0; i<Big.Num() && bSame; ++i)
		{
			bSame = Big[i] == B(29 + i);
		}
		TestTrue(TEXT("Grown area holds the right bytes"), bSame);
	}
	TestTrue(TEXT("Growing needed another provider read"), Provider.NumReads >= 2);
	TestFalse(TEXT("Not at the end"), R.IsAtEOS());
	TestFalse(TEXT("No error"), R.Failed());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBufferedReaderSeekTest, "Media.Electra.Contract.BufferedReader.SeekReusesCachedAreasAndMergesNeighbours", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraBufferedReaderSeekTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	FPatternProvider Provider(300000);
	FBufferedDataReader R(&Provider);
	uint8 V8 = 0;
	uint32 V32 = 0;
	TestTrue(TEXT("Read at 0"), R.ReadU8(V8) && V8 == FPatternProvider::ByteAt(0));
	TestTrue(TEXT("Seek to 100000"), R.SeekTo(100000));
	TestTrue(TEXT("Read at 100000"), R.ReadU8(V8) && V8 == FPatternProvider::ByteAt(100000));
	TestEqual(TEXT("Two separate areas were read"), Provider.NumReads, 2);
	// Reading from 65000 to 105000 grows the first area into the second one; they are merged.
	TestTrue(TEXT("Seek to 65000"), R.SeekTo(65000));
	TArray<uint8> Span;
	if (TestTrue(TEXT("Read across both areas"), R.ReadByteArray(Span, 40000)) && TestEqual(TEXT("40000 bytes"), Span.Num(), 40000))
	{
		bool bSame = true;
		for(int32 i=0; i<Span.Num() && bSame; ++i)
		{
			bSame = Span[i] == FPatternProvider::ByteAt(65000 + i);
		}
		TestTrue(TEXT("Merged area holds the right bytes"), bSame);
	}
	const int32 ReadsAfterMerge = Provider.NumReads;
	TestEqual(TEXT("Merging needed exactly one more provider read"), ReadsAfterMerge, 3);
	// Data already read is served from memory.
	TestTrue(TEXT("Seek back to 10"), R.SeekTo(10));
	TestTrue(TEXT("Read at 10"), R.ReadU8(V8) && V8 == FPatternProvider::ByteAt(10));
	TestTrue(TEXT("Seek to 99998"), R.SeekTo(99998));
	TestTrue(TEXT("U32 over the old area boundary"), R.ReadU32BE(V32) && V32 == uint32((FPatternProvider::ByteAt(99998) << 24) | (FPatternProvider::ByteAt(99999) << 16) | (FPatternProvider::ByteAt(100000) << 8) | FPatternProvider::ByteAt(100001)));
	TestEqual(TEXT("No provider read for cached data"), Provider.NumReads, ReadsAfterMerge);
	TestTrue(TEXT("SkipOver inside cached data"), R.SkipOver(100));
	TestEqual(TEXT("SkipOver moves the offset"), R.GetCurrentOffset(), (int64)100102);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBufferedReaderEndTest, "Media.Electra.Contract.BufferedReader.EndOfDataAndProviderErrors", ElectraTSPESAndBufferedReaderTests::TestFlags)
bool FElectraBufferedReaderEndTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTSPESAndBufferedReaderTests;
	{
		FPatternProvider Provider(100);
		FBufferedDataReader R(&Provider);
		uint8 V8 = 0;
		TestTrue(TEXT("Read first byte"), R.ReadU8(V8));
		TArray<uint8> Arr;
		TestFalse(TEXT("Reading more than is left fails"), R.ReadByteArray(Arr, 200));
		TestEqual(TEXT("Nothing is returned on failure"), Arr.Num(), 0);
		TestTrue(TEXT("Read the rest"), R.ReadByteArray(Arr, 99) && Arr.Num() == 99 && Arr[98] == FPatternProvider::ByteAt(99));
		TestTrue(TEXT("At end of data"), R.IsAtEOS());
		TestFalse(TEXT("No byte past the end"), R.ReadU8(V8));
		TestFalse(TEXT("Seeking past the end fails"), R.SeekTo(101));
		TestFalse(TEXT("Skipping past the end fails"), R.SkipOver(1));
		TestTrue(TEXT("Seeking to the very end works"), R.SeekTo(100));
		TestFalse(TEXT("End of data is not an error"), R.Failed());
	}
	{
		FPatternProvider Provider(100);
		Provider.ForcedResult = static_cast<int64>(FBufferedDataReader::IDataProvider::EError::Failed);
		FBufferedDataReader R(&Provider);
		uint8 V8 = 0;
		TestFalse(TEXT("Read fails when the provider fails"), R.ReadU8(V8));
		TestTrue(TEXT("Provider failure is reported"), R.Failed() && !R.GetLastError().IsOK());
	}
	{
		FPatternProvider Provider(100);
		Provider.ForcedResult = static_cast<int64>(FBufferedDataReader::IDataProvider::EError::Aborted);
		FBufferedDataReader R(&Provider);
		uint32 V32 = 0;
		TestFalse(TEXT("Read fails when the provider aborts"), R.PeekU32BE(V32));
		TestFalse(TEXT("An abort is not reported as an error"), R.Failed());
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
