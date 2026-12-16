// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePredictsFieldCompression.h"

#include "Async/Fundamental/Scheduler.h"
#include "Compression/lz4.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "Serialization/Archive.h"
#include "Tasks/Task.h"
#include "VersePredictsContext.h"
#include "VersePredictsNetTypes.h"
#include "VersePredictsUtils.h"

#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

namespace VersePredictsFieldCompressionTests
{
	/** A record shaped like the lane's: cell, serial, sequence number, flags, two fields. bNoisy fills the values with random bytes. */
	TArray<uint8> MakeRecord(FRandomStream& Random, uint64 Cell, uint32 Seq, int32 ValueBytes, bool bNoisy)
	{
		TArray<uint8> Record;
		auto Append = [&Record](const void* Data, int32 NumBytes)
		{
			Record.Append(static_cast<const uint8*>(Data), NumBytes);
		};
		const uint32 Serial = Seq * 3;
		const uint8 Flags = 0;
		const uint16 NumFields = 2;
		Append(&Cell, sizeof(Cell));
		Append(&Serial, sizeof(Serial));
		Append(&Seq, sizeof(Seq));
		Append(&Flags, sizeof(Flags));
		Append(&NumFields, sizeof(NumFields));
		for (uint16 Field = 0; Field < NumFields; ++Field)
		{
			const uint32 NumBytes = static_cast<uint32>(ValueBytes);
			Append(&Field, sizeof(Field));
			Append(&NumBytes, sizeof(NumBytes));
			for (int32 Index = 0; Index < ValueBytes; ++Index)
			{
				Record.Add(bNoisy ? static_cast<uint8>(Random.RandHelper(256)) : static_cast<uint8>((Index * 7 + Field) & 0x1F));
			}
		}
		return Record;
	}

	/** Commits the records that fit, in order, stopping at the first one that doesn't; returns the records it committed, concatenated. */
	TArray<uint8> FillPacket(VersePredictsNet::FFieldPacketWriter& Writer, const TArray<TArray<uint8>>& Records, int32& OutNumCommitted)
	{
		TArray<uint8> Committed;
		OutNumCommitted = 0;
		for (const TArray<uint8>& Record : Records)
		{
			if (!Writer.CanTakeMore())
			{
				break;
			}
			Writer.BeginRecord().Serialize(const_cast<uint8*>(Record.GetData()), Record.Num());
			if (!Writer.TryCommitRecord())
			{
				break;
			}
			Committed.Append(Record);
			++OutNumCommitted;
		}
		return Committed;
	}

	/** Whether Packet decodes to one section of NodeID and exactly Committed. */
	bool DecodesExactly(TConstArrayView<uint8> Packet, TArray<uint8>& DecodeBuffer, int32 NodeID, TConstArrayView<uint8> Committed)
	{
		int32 NumSections = 0;
		bool bMatches = false;
		const bool bDecoded = VersePredictsNet::DecodeFieldPacket(Packet, DecodeBuffer, [&NumSections, &bMatches, NodeID, Committed](
			int32 SectionNodeID, TConstArrayView<uint8> Section, TOptional<VersePredictsNet::FEmptyFieldSection> EmptySection)
		{
			++NumSections;
			uint64 EndOfRecords = 1;
			const int32 RecordBytes = Section.Num() - static_cast<int32>(sizeof(uint64));
			if (RecordBytes >= 0)
			{
				FMemory::Memcpy(&EndOfRecords, Section.GetData() + RecordBytes, sizeof(uint64));
			}
			// Only a section without a record comes with a server frame and a count.
			bMatches = SectionNodeID == NodeID && EndOfRecords == 0 && RecordBytes == Committed.Num()
				&& FMemory::Memcmp(Section.GetData(), Committed.GetData(), Committed.Num()) == 0
				&& EmptySection.IsSet() == Committed.IsEmpty();
		});
		return bDecoded && NumSections == 1 && bMatches;
	}

	/** Decodes Packet and checks it holds one section of NodeID and exactly Committed. */
	bool DecodesTo(FAutomationTestBase& Test, const TCHAR* What, TConstArrayView<uint8> Packet, int32 NodeID, TConstArrayView<uint8> Committed)
	{
		TArray<uint8> DecodeBuffer;
		return Test.TestTrue(FString::Printf(TEXT("%s: decodes to the committed records"), What),
			DecodesExactly(Packet, DecodeBuffer, NodeID, Committed));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsByteShuffleTest, "Verse.Predicts.FieldCompression.ByteShuffle",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsByteShuffleTest::RunTest(const FString& Parameters)
{
	FRandomStream Random(493);
	for (const int32 Width : {0, 1, 2, 3, 4, 7, 8, 9, 11, 15, 16, 17, 20, 24, 32, 79, 80, 81})
	{
		for (const int32 Count : {0, 1, 7, 8, 9, 15, 16, 17, 23, 24, 25, 32, 33})
		{
			// Offset by one byte and pad past the end to catch unaligned accesses and full-vector tail stores.
			TArray<uint8> Rows;
			Rows.Init(0xd3, 1 + Width * Count + 16);
			TArray<uint8> Planes = Rows;
			TArray<uint8> Shuffled = Rows;
			TArray<uint8> Unshuffled = Rows;
			for (int32 Element = 0; Element < Count; ++Element)
			{
				for (int32 Byte = 0; Byte < Width; ++Byte)
				{
					const uint8 Value = static_cast<uint8>(Random.RandHelper(256));
					Rows[1 + Element * Width + Byte] = Value;
					Planes[1 + Byte * Count + Element] = Value;
				}
			}

			PredictsByteShuffle(Rows.GetData() + 1, Shuffled.GetData() + 1, Count, Width);
			PredictsByteUnshuffle(Planes.GetData() + 1, Unshuffled.GetData() + 1, Count, Width);
			TestTrue(FString::Printf(TEXT("shuffle %d elements of %d bytes into the reference planes"), Count, Width), Shuffled == Planes);
			TestTrue(FString::Printf(TEXT("unshuffle %d elements of %d bytes into the reference rows"), Count, Width), Unshuffled == Rows);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketRoundTripTest, "Verse.Predicts.FieldCompression.RoundTrip",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	const int32 NodeID = 3;
	VersePredictsNet::FFieldPacketWriterBuffers Buffers;
	for (const bool bNoisy : {false, true})
	{
		FRandomStream Random(bNoisy ? 7 : 11);
		TArray<TArray<uint8>> Records;
		for (int32 Index = 0; Index < 400; ++Index)
		{
			Records.Add(MakeRecord(Random, 0x100000000ull + Index, Index + 1, 8 + Random.RandHelper(48), bNoisy));
		}

		for (const int32 MaxBytes : {40, 64, 200, 916, 1400, 8000})
		{
			int32 NumCommitted[2] = {};
			for (const bool bCompress : {false, true})
			{
				const FString What = FString::Printf(TEXT("%s records, %d bytes, %s"), bNoisy ? TEXT("noisy") : TEXT("regular"), MaxBytes, bCompress ? TEXT("LZ4") : TEXT("raw"));
				TArray<uint8> Bytes;
				VersePredictsNet::FFieldPacketWriter Writer{Buffers, Bytes, MaxBytes, bCompress, /*bAllowColumns*/ true};
				if (!Writer.BeginSection(NodeID))
				{
					TestTrue(*FString::Printf(TEXT("%s: only a packet too small for any record refuses a section"), *What), MaxBytes < 64);
					continue;
				}
				const TArray<uint8> Committed = FillPacket(Writer, Records, NumCommitted[bCompress]);
				const bool bHasRecords = Writer.EndSection();
				TestEqual(*FString::Printf(TEXT("%s: the section ends with records only if any went in"), *What), bHasRecords, NumCommitted[bCompress] > 0);
				TestTrue(*FString::Printf(TEXT("%s: the packet fits its budget"), *What), Bytes.Num() <= MaxBytes);
				if (MaxBytes >= 200)
				{
					TestTrue(*FString::Printf(TEXT("%s: records go in"), *What), NumCommitted[bCompress] > 0);
				}
				if (bHasRecords)
				{
					DecodesTo(*this, *What, Bytes, NodeID, Committed);
				}
			}
			if (!bNoisy && MaxBytes >= 200)
			{
				TestTrue(*FString::Printf(TEXT("regular records, %d bytes: compression fits more records"), MaxBytes), NumCommitted[1] > NumCommitted[0]);
			}
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketColumnSelectionTest, "Verse.Predicts.FieldCompression.ColumnSelection",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketColumnSelectionTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;
	using namespace VersePredictsNet;

	FFieldPacketWriterBuffers Buffers;
	auto&& Compare = [this, &Buffers](const TCHAR* What, const TArray<TArray<uint8>>& Records, int32 Budget, bool bExpectColumns)
	{
		TArray<uint8> Packets[2];
		TArray<uint8> Committed[2];
		int32 Counts[2] = {};
		for (const bool bColumns : {false, true})
		{
			FFieldPacketWriter Writer{Buffers, Packets[bColumns], Budget, /*bCompress*/ true, bColumns};
			Writer.BeginSection(3);
			Committed[bColumns] = FillPacket(Writer, Records, Counts[bColumns]);
			if (!TestTrue(What, Writer.EndSection()))
			{
				return;
			}
		}

		TestEqual(TEXT("same record count"), Counts[0], Counts[1]);
		TestTrue(TEXT("same records in order"), Committed[0] == Committed[1]);
		DecodesTo(*this, What, Packets[1], 3, Committed[0]);
		TestEqual(TEXT("columns off sends LZ4 rows"), Packets[0][0], static_cast<uint8>(EFieldPacketFormat::LZ4));
		const bool bUsedColumns = Packets[1][0] == static_cast<uint8>(EFieldPacketFormat::LZ4FieldColumns);
		TestEqual(What, bUsedColumns, bExpectColumns);
		TestTrue(TEXT("only a strictly smaller complete packet replaces rows"), bUsedColumns ? Packets[1].Num() < Packets[0].Num() : Packets[1] == Packets[0]);
		AddInfo(FString::Printf(TEXT("%s: %d records, %d bytes as rows, %d sent"), What, Counts[1], Packets[0].Num(), Packets[1].Num()));

		if (bUsedColumns)
		{
			TArray<uint8> DecodeBuffer;
			auto&& Reject = [this, &DecodeBuffer](const TArray<uint8>& Packet)
			{
				TestFalse(TEXT("a malformed column packet is rejected"), DecodeFieldPacket(Packet, DecodeBuffer,
					[this](int32, TConstArrayView<uint8>, TOptional<FEmptyFieldSection>)
				{
					AddError(TEXT("a malformed column packet delivered a section"));
				}));
			};
			TArray<uint8> Truncated = Packets[1];
			Truncated.Pop();
			Reject(Truncated);
			auto&& RejectLayout = [&](TArray<uint8> Layout)
			{
				TArray<uint8> Corrupt(Packets[1].GetData(), 1 + sizeof(int32));
				Corrupt.Add(static_cast<uint8>(Layout.Num()));
				const int32 Start = Corrupt.AddUninitialized(LZ4_COMPRESSBOUND(Layout.Num()));
				const int32 Size = LZ4_compress_default(reinterpret_cast<const char*>(Layout.GetData()), reinterpret_cast<char*>(Corrupt.GetData() + Start), Layout.Num(), Corrupt.Num() - Start);
				check(Size > 0);
				Corrupt.SetNum(Start + Size);
				Reject(Corrupt);
			};
			RejectLayout({1, 0, 0, 1, 0}); // Empty literal fragment.
			RejectLayout({1, 0, 1, 2, 0, 1, 7, 8}); // Unknown group.
			RejectLayout({2, 0, 1, 1, 0, 1, 1, 0, 0, 7, 8}); // Uses the first group twice.
			RejectLayout({1, 1, 0, 0x80, 0x80, 1}); // Entry headers alone would exceed the decoded record limit.
		}
	};

	TArray<TArray<uint8>> Records;
	for (int32 Index = 0; Index < 128; ++Index)
	{
		TArray<uint8>& Record = Records.AddDefaulted_GetRef();
		const int32 Words = Index < 16 ? 8 : Index == 16 ? 3 : 5;
		for (int32 Word = 0; Word < Words; ++Word)
		{
			const uint64 Value = (static_cast<uint64>(Word + 1) << 48) | static_cast<uint64>(Index * 31 + Word);
			Record.Append(reinterpret_cast<const uint8*>(&Value), sizeof(Value));
		}
	}
	Compare(TEXT("mixed runs of ID-like words"), Records, 8192, true);
	Compare(TEXT("a packet cut in a run"), Records, 916, true);

	FRandomStream Random(37);
	Records.Reset();
	Records.Add(MakeRecord(Random, 7, 3, 100, /*bNoisy*/ true));
	Compare(TEXT("a single record"), Records, 916, false);
	const TArray<uint8> Duplicate = Records[0];
	Records.Add(Duplicate);
	Compare(TEXT("two identical noisy rows"), Records, 916, false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldValueColumnsTest, "Verse.Predicts.FieldCompression.FieldValueColumns",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldValueColumnsTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;
	using namespace VersePredictsNet;

	FFieldPacketWriterBuffers Buffers;
	TArray<uint8> Packets[2];
	TArray<uint8> Accepted[2];
	for (const bool bColumns : {false, true})
	{
		FFieldPacketWriter Writer{Buffers, Packets[bColumns], 4096, true, bColumns};
		Writer.BeginSection(17);
		for (int32 Index = 0; Index < 128; ++Index)
		{
			TArray<uint8> Record;
			auto&& Append = [&Record](const auto& Value) { Record.Append(reinterpret_cast<const uint8*>(&Value), sizeof(Value)); };
			Append(uint64{0x123400000000} + Index);
			Append(static_cast<uint32>(Index + 7));
			Append(static_cast<uint32>(Index * 11));
			const bool bOwnFrame = Index % 2 == 0;
			const bool bResend = Index % 7 == 0;
			EFieldRecordFlags Flags = bOwnFrame ? EFieldRecordFlags::OwnServerFrame : EFieldRecordFlags::None;
			Flags |= bResend ? EFieldRecordFlags::Resend : EFieldRecordFlags::None;
			Append(static_cast<uint8>(Flags));
			if (bOwnFrame)
			{
				Append(uint64{32});
				Append(static_cast<uint8>(Index % 3));
			}
			if (bResend)
			{
				Append(static_cast<uint32>(Index));
			}
			const uint16 FieldCount = Index % 11 == 0 ? 0 : bOwnFrame ? 3 : 1;
			Append(FieldCount);
			const int32 HeaderBytes = Record.Num();
			const uint64 Position[] = {uint64{0xFF00000000} + Index, uint64{0xA200000000} + Index * 2};
			TArray<FFieldRecordEntry, TInlineAllocator<3>> Entries;
			if (FieldCount > 1)
			{
				Entries.Emplace(MAX_uint16, TConstArrayView<uint8>());
				Entries.Emplace(1, MakeArrayView(reinterpret_cast<const uint8*>(Position), 4));
			}
			if (FieldCount > 0)
			{
				Entries.Emplace(2, MakeArrayView(reinterpret_cast<const uint8*>(Position), Index % 5 == 0 ? 7 : static_cast<int32>(sizeof(Position))));
			}
			for (const FFieldRecordEntry& Entry : Entries)
			{
				Append(Entry.Key);
				Append(static_cast<uint32>(Entry.Value.Num()));
				Record.Append(Entry.Value.GetData(), Entry.Value.Num());
			}
			Writer.BeginRecord().Serialize(Record.GetData(), Record.Num());
			if (!Writer.TryCommitRecord(HeaderBytes, Entries))
			{
				break;
			}
			Accepted[bColumns].Append(Record);
		}
		if (!TestTrue(TEXT("a packet was produced"), Writer.EndSection()))
		{
			return false;
		}
	}
	TestTrue(TEXT("field grouping preserved the packet cut"), Accepted[0] == Accepted[1]);
	TestEqual(TEXT("mixed records chose field columns"), Packets[1][0], static_cast<uint8>(EFieldPacketFormat::LZ4FieldColumns));
	TestTrue(TEXT("complete field packet is smaller"), Packets[1].Num() < Packets[0].Num());
	if (!DecodesTo(*this, TEXT("mixed record headers, field sets and widths"), Packets[1], 17, Accepted[0]))
	{
		return false;
	}

	// Records that share only header shapes, with every field appearing once, skip the column trial and stay LZ4 rows.
	FFieldPacketWriterBuffers SingletonBuffers[2];
	TArray<uint8> SingletonPackets[2];
	TArray<uint8> SingletonAccepted;
	for (const bool bColumns : {false, true})
	{
		FFieldPacketWriter Writer{SingletonBuffers[bColumns], SingletonPackets[bColumns], 4096, true, bColumns};
		Writer.BeginSection(17);
		for (uint16 FieldIndex = 0; FieldIndex < 16; ++FieldIndex)
		{
			TArray<uint8> Record;
			auto&& Append = [&Record](const auto& Value) { Record.Append(reinterpret_cast<const uint8*>(&Value), sizeof(Value)); };
			Append(uint64{0x987600000000ull});
			Append(static_cast<uint32>(FieldIndex + 1));
			Append(static_cast<uint32>(FieldIndex + 1));
			Append(uint8{0});
			Append(uint16{1});
			const int32 HeaderBytes = Record.Num();
			const uint64 Value = 0;
			const FFieldRecordEntry Entries[] = {{FieldIndex, MakeArrayView(reinterpret_cast<const uint8*>(&Value), static_cast<int32>(sizeof(Value)))}};
			Append(FieldIndex);
			Append(static_cast<uint32>(sizeof(Value)));
			Append(Value);
			Writer.BeginRecord().Serialize(Record.GetData(), Record.Num());
			TestTrue(TEXT("singleton-field record fits"), Writer.TryCommitRecord(HeaderBytes, Entries));
			if (!bColumns)
			{
				SingletonAccepted.Append(Record);
			}
		}
		if (!TestTrue(TEXT("singleton-field packet ends"), Writer.EndSection()))
		{
			return false;
		}
	}
	TestEqual(TEXT("records with no repeated field group stay LZ4 rows"), SingletonPackets[1][0], static_cast<uint8>(EFieldPacketFormat::LZ4));
	TestTrue(TEXT("singleton-field packet matches LZ4 rows"), SingletonPackets[1] == SingletonPackets[0]);
	return DecodesTo(*this, TEXT("records with no repeated field group"), SingletonPackets[1], 17, SingletonAccepted);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketRejectedRecordTest, "Verse.Predicts.FieldCompression.RejectedRecord",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketRejectedRecordTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	// A record tried on its own and dropped must leave nothing the next blocks match against: the client never sees it.
	FRandomStream Random(5);
	VersePredictsNet::FFieldPacketWriterBuffers Buffers;
	for (const int32 MaxBytes : {300, 916})
	{
		TArray<uint8> Bytes;
		VersePredictsNet::FFieldPacketWriter Writer{Buffers, Bytes, MaxBytes, /*bCompress*/ true, /*bAllowColumns*/ true};
		TestTrue(TEXT("the section starts"), Writer.BeginSection(1));
		TArray<uint8> Committed;
		uint32 Seq = 1;
		auto CommitRegular = [&Writer, &Random, &Committed, &Seq]()
		{
			const TArray<uint8> Record = MakeRecord(Random, 77, Seq++, 24, /*bNoisy*/ false);
			Writer.BeginRecord().Serialize(const_cast<uint8*>(Record.GetData()), Record.Num());
			if (!Writer.TryCommitRecord())
			{
				return false;
			}
			Committed.Append(Record);
			return true;
		};
		for (int32 Index = 0; Index < 3; ++Index)
		{
			TestTrue(TEXT("the first records go in"), CommitRegular());
		}

		// Noise larger than the packet can't go in by its worst case or compressed on its own: it is tried alone and dropped. It ends with a
		// copy of the record that goes in next, whose noise matches nothing else and which lands where the dropped noise began: an encoder
		// still matching against the dropped bytes finds the copy past the record and breaks the decode.
		const TArray<uint8> Next = MakeRecord(Random, 79, Seq++, 40, /*bNoisy*/ true);
		TArray<uint8> Large = MakeRecord(Random, 78, Seq++, 1000, /*bNoisy*/ true);
		Large.Append(Next);
		Writer.BeginRecord().Serialize(Large.GetData(), Large.Num());
		TestFalse(TEXT("a record larger than the room left is dropped"), Writer.TryCommitRecord());
		Writer.BeginRecord().Serialize(const_cast<uint8*>(Next.GetData()), Next.Num());
		TestTrue(TEXT("the record copied into the dropped one goes in"), Writer.TryCommitRecord());
		Committed.Append(Next);

		int32 NumAfterDrop = 0;
		while (Writer.CanTakeMore() && CommitRegular())
		{
			++NumAfterDrop;
		}
		TestTrue(*FString::Printf(TEXT("records still go in after the dropped one (%d)"), NumAfterDrop), NumAfterDrop > 0);

		TestTrue(TEXT("the section has records"), Writer.EndSection());
		TestTrue(TEXT("the packet fits its budget"), Bytes.Num() <= MaxBytes);
		DecodesTo(*this, TEXT("after a dropped record"), Bytes, 1, Committed);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketMalformedTest, "Verse.Predicts.FieldCompression.Malformed",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketMalformedTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	FRandomStream Random(9);
	TArray<TArray<uint8>> Records;
	for (int32 Index = 0; Index < 60; ++Index)
	{
		Records.Add(MakeRecord(Random, 500 + Index, Index + 1, 16, /*bNoisy*/ false));
	}
	TArray<uint8> Bytes;
	VersePredictsNet::FFieldPacketWriterBuffers Buffers;
	VersePredictsNet::FFieldPacketWriter Writer{Buffers, Bytes, 916, /*bCompress*/ true, /*bAllowColumns*/ true};
	Writer.BeginSection(2);
	int32 NumCommitted = 0;
	FillPacket(Writer, Records, NumCommitted);
	if (!TestTrue(TEXT("the packet to corrupt has records"), Writer.EndSection() && Bytes.Num() > 16))
	{
		return false;
	}

	TArray<uint8> DecodeBuffer;
	auto Decode = [&DecodeBuffer](TConstArrayView<uint8> Packet)
	{
		return VersePredictsNet::DecodeFieldPacket(Packet, DecodeBuffer,
			[](int32, TConstArrayView<uint8>, TOptional<VersePredictsNet::FEmptyFieldSection>) {});
	};
	TestFalse(TEXT("an empty packet is malformed"), Decode({}));
	TArray<uint8> UnknownFormat = Bytes;
	UnknownFormat[0] = MAX_uint8;
	TestFalse(TEXT("an unknown format is refused"), Decode(UnknownFormat));
	UnknownFormat[0] = 2;
	TestFalse(TEXT("the unused format byte 2 is refused"), Decode(UnknownFormat));
	for (const int32 Truncated : {1, 3, 5, 6, 7})
	{
		TestFalse(*FString::Printf(TEXT("a packet cut to %d bytes is malformed"), Truncated), Decode(MakeArrayView(Bytes.GetData(), Truncated)));
	}
	TestFalse(TEXT("a packet cut at a block boundary, before its end, is malformed"), Decode(MakeArrayView(Bytes.GetData(), Bytes.Num() - 1)));
	TArray<uint8> Trailing = Bytes;
	Trailing.Add(0);
	TestFalse(TEXT("a packet with bytes after its end is malformed"), Decode(Trailing));

	// Corruption anywhere must fail or decode within bounds, never read or write outside them.
	for (int32 Trial = 0; Trial < 2000; ++Trial)
	{
		TArray<uint8> Corrupt = Bytes;
		const int32 NumFlips = 1 + Random.RandHelper(4);
		for (int32 Flip = 0; Flip < NumFlips; ++Flip)
		{
			Corrupt[1 + Random.RandHelper(Corrupt.Num() - 1)] ^= static_cast<uint8>(1 + Random.RandHelper(255));
		}
		VersePredictsNet::DecodeFieldPacket(Corrupt, DecodeBuffer,
			[this](int32, TConstArrayView<uint8> Section, TOptional<VersePredictsNet::FEmptyFieldSection>)
		{
			TestTrue(TEXT("a decoded section is within the most a packet decodes to"),
				Section.Num() <= VersePredictsNet::MaxFieldPacketRecordBytes + static_cast<int32>(sizeof(uint64)));
		});
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketEmptySectionTest, "Verse.Predicts.FieldCompression.EmptySection",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketEmptySectionTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	// A section without a record carries the server frame and the count its writer gave it.
	const int32 NodeID = 5;
	const uint64 ServerFrame = 0x1122334455ull;
	VersePredictsNet::FFieldPacketWriterBuffers Buffers;
	TArray<uint8> DecodeBuffer;
	auto Decode = [&DecodeBuffer](TConstArrayView<uint8> Packet)
	{
		return VersePredictsNet::DecodeFieldPacket(Packet, DecodeBuffer,
			[](int32, TConstArrayView<uint8>, TOptional<VersePredictsNet::FEmptyFieldSection>) {});
	};
	// Raw, the count is four bytes.
	// Compressed, it is a varint: one byte under 128, five for the largest.
	struct FCountCase
	{
		uint32 Count;
		int32 CompressedBytes;
	};
	const FCountCase CountCases[] = {{5, 1}, {300, 2}, {MAX_uint32, 5}};
	for (const bool bCompress : {false, true})
	{
		for (const FCountCase& Case : CountCases)
		{
			const FString What = FString::Printf(TEXT("%s, count %u"), bCompress ? TEXT("LZ4") : TEXT("raw"), Case.Count);
			TArray<uint8> Bytes;
			VersePredictsNet::FFieldPacketWriter Writer{Buffers, Bytes, 64, bCompress, /*bAllowColumns*/ true};
			if (!TestTrue(*FString::Printf(TEXT("%s: a section begins in 64 bytes"), *What), Writer.BeginSection(NodeID)))
			{
				continue;
			}
			Writer.EndEmptySection(ServerFrame, Case.Count);
			const int32 ExpectedBytes = bCompress ? 14 + Case.CompressedBytes : 29 + static_cast<int32>(sizeof(uint32));
			if (!TestEqual(*FString::Printf(TEXT("%s: an empty section is its format, node, end, frame and count"), *What),
				Bytes.Num(), ExpectedBytes))
			{
				continue;
			}
			DecodesTo(*this, *FString::Printf(TEXT("%s, no record"), *What), Bytes, NodeID, {});
			TOptional<VersePredictsNet::FEmptyFieldSection> Decoded;
			VersePredictsNet::DecodeFieldPacket(Bytes, DecodeBuffer,
				[&Decoded](int32, TConstArrayView<uint8>, TOptional<VersePredictsNet::FEmptyFieldSection> EmptySection)
			{
				Decoded = EmptySection;
			});
			if (!TestTrue(*FString::Printf(TEXT("%s: the section comes with its server frame and its count"), *What), Decoded.IsSet()))
			{
				continue;
			}
			TestEqual(*FString::Printf(TEXT("%s: the server frame comes back"), *What), Decoded->ServerFrame, ServerFrame);
			TestEqual(*FString::Printf(TEXT("%s: the count comes back"), *What), Decoded->NumSectionsWithRecordsBefore, Case.Count);

			TestFalse(*FString::Printf(TEXT("%s: an empty section cut by a byte is malformed"), *What),
				Decode(MakeArrayView(Bytes.GetData(), Bytes.Num() - 1)));
			TArray<uint8> Trailing = Bytes;
			Trailing.Add(0);
			TestFalse(*FString::Printf(TEXT("%s: an empty section with a byte after its end is malformed"), *What), Decode(Trailing));
		}
	}

	// Columns are only written for records, so a column packet without a layout stays malformed.
	TArray<uint8> EmptyColumns;
	EmptyColumns.Add(static_cast<uint8>(VersePredictsNet::EFieldPacketFormat::LZ4FieldColumns));
	EmptyColumns.Append(reinterpret_cast<const uint8*>(&NodeID), sizeof(NodeID));
	EmptyColumns.Add(0);
	TestFalse(TEXT("a column packet without a layout is malformed"), Decode(EmptyColumns));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketRecordLimitTest, "Verse.Predicts.FieldCompression.RecordLimit",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketRecordLimitTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	// Records that compress to almost nothing fill the LZ4 window before the packet: the writer stops at the window, the decoder takes it.
	FRandomStream Random(13);
	TArray<TArray<uint8>> Records;
	for (int32 Index = 0; Index < 1000; ++Index)
	{
		Records.Add(MakeRecord(Random, 42, 7, 200, /*bNoisy*/ false));
	}
	TArray<uint8> Bytes;
	VersePredictsNet::FFieldPacketWriterBuffers Buffers;
	VersePredictsNet::FFieldPacketWriter Writer{Buffers, Bytes, 65535, /*bCompress*/ true, /*bAllowColumns*/ true};
	Writer.BeginSection(4);
	int32 NumCommitted = 0;
	const TArray<uint8> Committed = FillPacket(Writer, Records, NumCommitted);
	TestTrue(TEXT("the section has records"), Writer.EndSection());
	TestTrue(*FString::Printf(TEXT("the records stop at the window (%d bytes)"), Committed.Num()), Committed.Num() <= VersePredictsNet::MaxFieldPacketRecordBytes && Committed.Num() > VersePredictsNet::MaxFieldPacketRecordBytes - Records[0].Num());
	TestTrue(TEXT("the packet is far smaller than its budget"), Bytes.Num() < 65535 / 4);
	DecodesTo(*this, TEXT("a packet at the window"), Bytes, 4, Committed);

	// A packet whose blocks decode past the window is malformed, however it was made.
	TArray<uint8> Zeros;
	Zeros.SetNumZeroed(VersePredictsNet::MaxFieldPacketRecordBytes + 4096);
	TArray<uint8> Oversized;
	Oversized.Add(static_cast<uint8>(VersePredictsNet::EFieldPacketFormat::LZ4));
	const int32 NodeID = 4;
	Oversized.Append(reinterpret_cast<const uint8*>(&NodeID), sizeof(NodeID));
	LZ4_stream_t Stream;
	LZ4_initStream(&Stream, sizeof(Stream));
	TArray<uint8> Block;
	Block.SetNumUninitialized(LZ4_COMPRESSBOUND(16 * 1024));
	for (int32 Offset = 0; Offset < Zeros.Num(); Offset += 16 * 1024)
	{
		const int32 BlockRaw = FMath::Min(16 * 1024, Zeros.Num() - Offset);
		const int32 BlockBytes = LZ4_compress_fast_continue(&Stream, reinterpret_cast<const char*>(Zeros.GetData() + Offset), reinterpret_cast<char*>(Block.GetData()), BlockRaw, Block.Num(), 1);
		check(BlockBytes > 0 && BlockBytes < 0x4000);
		Oversized.Add(static_cast<uint8>((BlockBytes & 0x7F) | 0x80));
		Oversized.Add(static_cast<uint8>(BlockBytes >> 7));
		Oversized.Append(Block.GetData(), BlockBytes);
	}
	Oversized.Add(0);
	TArray<uint8> DecodeBuffer;
	TestFalse(TEXT("a packet that decodes past the window is malformed"), VersePredictsNet::DecodeFieldPacket(Oversized, DecodeBuffer,
		[](int32, TConstArrayView<uint8>, TOptional<VersePredictsNet::FEmptyFieldSection>) {}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketRawSectionsTest, "Verse.Predicts.FieldCompression.RawSections",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketRawSectionsTest::RunTest(const FString& Parameters)
{
	// The raw form keeps the lane's layout, several sections included, so a server with compression off is read as before.
	TArray<uint8> Packet;
	Packet.Add(static_cast<uint8>(VersePredictsNet::EFieldPacketFormat::Raw));
	auto AppendSection = [&Packet](int32 NodeID, TConstArrayView<uint8> Section)
	{
		const uint32 SectionBytes = static_cast<uint32>(Section.Num());
		Packet.Append(reinterpret_cast<const uint8*>(&NodeID), sizeof(NodeID));
		Packet.Append(reinterpret_cast<const uint8*>(&SectionBytes), sizeof(SectionBytes));
		Packet.Append(Section);
	};
	// The first section holds no record and ends with its server frame and its count of 7, the second holds one cell and has neither.
	const uint8 First[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 7, 0, 0, 0};
	const uint8 Second[] = {0xAA, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	const uint64 FirstServerFrame = 0x0807060504030201ull;
	const int32 BytesUpToEndOfRecords = static_cast<int32>(sizeof(uint64));
	AppendSection(1, First);
	AppendSection(2, Second);
	const int32 EndOfSections = FVersePredictsNode::InvalidID;
	Packet.Append(reinterpret_cast<const uint8*>(&EndOfSections), sizeof(EndOfSections));

	struct FSeenSection
	{
		int32 NodeID;
		int32 NumBytes;
		TOptional<VersePredictsNet::FEmptyFieldSection> EmptySection;
	};
	TArray<FSeenSection> Seen;
	TArray<uint8> DecodeBuffer;
	auto Ignore = [](int32, TConstArrayView<uint8>, TOptional<VersePredictsNet::FEmptyFieldSection>) {};
	const bool bDecoded = VersePredictsNet::DecodeFieldPacket(Packet, DecodeBuffer,
		[&Seen](int32 NodeID, TConstArrayView<uint8> Section, TOptional<VersePredictsNet::FEmptyFieldSection> EmptySection)
	{
		Seen.Add(FSeenSection{NodeID, Section.Num(), EmptySection});
	});
	TestTrue(TEXT("a raw packet with two sections decodes"), bDecoded);
	if (TestEqual(TEXT("sections of the raw packet"), Seen.Num(), 2))
	{
		TestTrue(TEXT("the section without a record comes with its node and its bytes up to the end of records"),
			Seen[0].NodeID == 1 && Seen[0].NumBytes == BytesUpToEndOfRecords);
		if (TestTrue(TEXT("the section without a record comes with what follows its end of records"), Seen[0].EmptySection.IsSet()))
		{
			TestEqual(TEXT("the server frame of the section without a record"), Seen[0].EmptySection->ServerFrame, FirstServerFrame);
			TestEqual(TEXT("the count of the section without a record"), Seen[0].EmptySection->NumSectionsWithRecordsBefore, uint32{7});
		}
		TestTrue(TEXT("the section with a record comes whole with its node, and with no server frame or count"),
			Seen[1].NodeID == 2 && Seen[1].NumBytes == static_cast<int32>(UE_ARRAY_COUNT(Second)) && !Seen[1].EmptySection.IsSet());
	}

	TArray<uint8> Overrun = Packet;
	const uint32 TooLong = 1000;
	FMemory::Memcpy(Overrun.GetData() + 1 + sizeof(int32), &TooLong, sizeof(TooLong));
	TestFalse(TEXT("a section longer than the packet is malformed"), VersePredictsNet::DecodeFieldPacket(Overrun, DecodeBuffer, Ignore));
	TArray<uint8> Trailing = Packet;
	Trailing.Add(0);
	TestFalse(TEXT("a raw packet with bytes after its end is malformed"), VersePredictsNet::DecodeFieldPacket(Trailing, DecodeBuffer, Ignore));
	TestFalse(TEXT("a raw packet without its end is malformed"),
		VersePredictsNet::DecodeFieldPacket(MakeArrayView(Packet.GetData(), Packet.Num() - sizeof(int32)), DecodeBuffer, Ignore));

	// The first section again, cut after its end of records, then after its server frame.
	for (const int32 BytesCut : {static_cast<int32>(sizeof(uint64) + sizeof(uint32)), static_cast<int32>(sizeof(uint32))})
	{
		TArray<uint8> Cut = Packet;
		const uint32 CutSectionBytes = static_cast<uint32>(static_cast<int32>(UE_ARRAY_COUNT(First)) - BytesCut);
		FMemory::Memcpy(Cut.GetData() + 1 + sizeof(int32), &CutSectionBytes, sizeof(CutSectionBytes));
		const int32 FirstSectionOffset = 1 + static_cast<int32>(sizeof(int32) + sizeof(uint32));
		Cut.RemoveAt(FirstSectionOffset + static_cast<int32>(CutSectionBytes), BytesCut);
		TestFalse(*FString::Printf(TEXT("a raw section without a record that lacks its last %d bytes is malformed"), BytesCut),
			VersePredictsNet::DecodeFieldPacket(Cut, DecodeBuffer, Ignore));
	}
	TestTrue(TEXT("raw packets decode without the buffer"), DecodeBuffer.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketInterleavedWritersTest, "Verse.Predicts.FieldCompression.InterleavedWriters",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketInterleavedWritersTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	FRandomStream Random(17);
	TArray<TArray<uint8>> Records[2];
	for (int32 Index = 0; Index < 200; ++Index)
	{
		Records[0].Add(MakeRecord(Random, 1000 + Index, Index + 1, 24, /*bNoisy*/ false));
		Records[1].Add(MakeRecord(Random, 5000 + Index, Index + 1, 32, /*bNoisy*/ true));
	}

	VersePredictsNet::FFieldPacketWriterBuffers Buffers;
	for (int32 Round = 0; Round < 2; ++Round)
	{
		TArray<uint8> Bytes[2];
		TArray<uint8> Committed[2];
		VersePredictsNet::FFieldPacketWriter First{Buffers, Bytes[0], 916, /*bCompress*/ true, /*bAllowColumns*/ true};
		VersePredictsNet::FFieldPacketWriter Second{Buffers, Bytes[1], 916, /*bCompress*/ true, /*bAllowColumns*/ true};
		VersePredictsNet::FFieldPacketWriter* Writers[2] = {&First, &Second};
		TestTrue(TEXT("both sections start"), First.BeginSection(1) && Second.BeginSection(2));
		for (int32 Index = 0; Index < 200; ++Index)
		{
			for (int32 Which = 0; Which < 2; ++Which)
			{
				VersePredictsNet::FFieldPacketWriter& Writer = *Writers[Which];
				if (!Writer.CanTakeMore())
				{
					continue;
				}
				const TArray<uint8>& Record = Records[Which][Index];
				Writer.BeginRecord().Serialize(const_cast<uint8*>(Record.GetData()), Record.Num());
				if (Writer.TryCommitRecord())
				{
					Committed[Which].Append(Record);
				}
			}
		}
		TestTrue(TEXT("both sections have records"), First.EndSection() && Second.EndSection());
		DecodesTo(*this, TEXT("the first of two interleaved writers"), Bytes[0], 1, Committed[0]);
		DecodesTo(*this, TEXT("the second of two interleaved writers"), Bytes[1], 2, Committed[1]);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPacketParallelWritersTest, "Verse.Predicts.FieldCompression.ParallelWriters",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPacketParallelWritersTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	constexpr int32 NumTasks = 16;
	constexpr int32 NumRounds = 40;
	TArray<TArray<uint8>> Records;
	FRandomStream Random(19);
	for (int32 Index = 0; Index < 300; ++Index)
	{
		Records.Add(MakeRecord(Random, 2000 + Index, Index + 1, 8 + Random.RandHelper(40), /*bNoisy*/ Index % 3 == 0));
	}

	VersePredictsNet::FFieldPacketWriterBuffers Buffers;
	int32 PeakWriters = 0;
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		std::atomic<int32> NumFailed{0};
		std::atomic<int32> NumLiveWriters{0};
		std::atomic<int32> PassPeakWriters{0};
		auto WriteRounds = [&Buffers, &Records, &NumFailed, &NumLiveWriters, &PassPeakWriters](int32 Task)
		{
			TArray<uint8> DecodeBuffer;
			for (int32 Round = 0; Round < NumRounds; ++Round)
			{
				const int32 First = (Task * 7 + Round * 13) % Records.Num();
				TArray<TArray<uint8>> Slice;
				for (int32 Index = 0; Index < 60; ++Index)
				{
					Slice.Add(Records[(First + Index) % Records.Num()]);
				}
				TArray<uint8> Bytes;
				TArray<uint8> Committed;
				{
					VersePredictsNet::FFieldPacketWriter Writer{Buffers, Bytes, 600 + Task * 37, /*bCompress*/ Round % 4 != 0, /*bAllowColumns*/ true};
					const int32 LiveWriters = ++NumLiveWriters;
					int32 Peak = PassPeakWriters.load();
					while (LiveWriters > Peak && !PassPeakWriters.compare_exchange_weak(Peak, LiveWriters))
					{
					}
					int32 NumCommitted = 0;
					const bool bBegan = Writer.BeginSection(Task + 1);
					if (bBegan)
					{
						Committed = FillPacket(Writer, Slice, NumCommitted);
					}
					const bool bEnded = bBegan && Writer.EndSection();
					--NumLiveWriters;
					if (!bEnded)
					{
						++NumFailed;
						continue;
					}
				}
				if (!DecodesExactly(Bytes, DecodeBuffer, Task + 1, Committed))
				{
					++NumFailed;
				}
			}
		};

		// Tasks, as the net driver's parallel connection tick launches them: ParallelFor runs on one thread on a dedicated server.
		TArray<UE::Tasks::TTask<void>> Tasks;
		for (int32 Task = 0; Task < NumTasks; ++Task)
		{
			Tasks.Add(UE::Tasks::Launch(UE_SOURCE_LOCATION, [&WriteRounds, Task]() { WriteRounds(Task); }));
		}
		UE::Tasks::Wait(Tasks);
		TestEqual(*FString::Printf(TEXT("pass %d: every packet written in parallel decodes to its own records"), Pass), NumFailed.load(), 0);
		PeakWriters = FMath::Max(PeakWriters, PassPeakWriters.load());
		Buffers.Trim();
	}
	// Scheduling decides whether writers overlap, so the peak is reported rather than asserted.
	AddInfo(FString::Printf(TEXT("At most %d writers were alive at once, on %u task workers"), PeakWriters, LowLevelTasks::FScheduler::Get().GetNumWorkers()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVersePredictsFieldPayloadTest, "Verse.Predicts.FieldCompression.Payload",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)

bool FVersePredictsFieldPayloadTest::RunTest(const FString& Parameters)
{
	using namespace VersePredictsFieldCompressionTests;

	FRandomStream Random(3);
	TArray64<uint8> Raw;
	for (int32 Index = 0; Index < 40; ++Index)
	{
		Raw.Append(MakeRecord(Random, 900 + Index, Index + 1, 3000, /*bNoisy*/ false));
	}

	TArray64<uint8> Compressed;
	if (!TestTrue(TEXT("a regular payload compresses"), VersePredictsNet::CompressFieldPayload(Raw, Compressed)))
	{
		return false;
	}
	TestTrue(TEXT("and gets smaller"), Compressed.Num() < Raw.Num());
	TArray64<uint8> Decompressed;
	TestTrue(TEXT("it decompresses"), VersePredictsNet::DecompressFieldPayload(Compressed, Decompressed));
	TestTrue(TEXT("to the same bytes"), Decompressed == Raw);
	TArray64<uint8> OverLimit = Compressed;
	const int32 TooManyBytes = static_cast<int32>(VersePredictsNet::MaxFieldPayloadRawBytes) + 1;
	FMemory::Memcpy(OverLimit.GetData(), &TooManyBytes, sizeof(int32));
	TestFalse(TEXT("a payload that claims more than the limit is refused"), VersePredictsNet::DecompressFieldPayload(OverLimit, Decompressed));
	TestFalse(TEXT("a truncated payload is refused"), VersePredictsNet::DecompressFieldPayload(TConstArrayView64<uint8>(Compressed.GetData(), Compressed.Num() - 1), Decompressed));
	TArray64<uint8> Implausible = Compressed;
	Implausible.SetNum(sizeof(int32) + 16);
	const int32 ImplausibleBytes = 1000000;
	FMemory::Memcpy(Implausible.GetData(), &ImplausibleBytes, sizeof(int32));
	TArray64<uint8> Untouched;
	TestFalse(TEXT("a payload that claims more than LZ4 can decode from its size is refused"), VersePredictsNet::DecompressFieldPayload(Implausible, Untouched));
	TestEqual(TEXT("and nothing is allocated for what it claims"), Untouched.Max(), static_cast<int64>(0));

	TArray64<uint8> Zeros;
	Zeros.SetNumZeroed(8 * 1024 * 1024);
	TArray64<uint8> CompressedZeros;
	TestTrue(TEXT("zeros compress"), VersePredictsNet::CompressFieldPayload(Zeros, CompressedZeros));
	TestTrue(TEXT("a payload near LZ4's highest ratio decompresses"), VersePredictsNet::DecompressFieldPayload(CompressedZeros, Decompressed) && Decompressed == Zeros);

	TArray64<uint8> Noise;
	for (int32 Index = 0; Index < 4096; ++Index)
	{
		Noise.Add(static_cast<uint8>(Random.RandHelper(256)));
	}
	TArray64<uint8> Unchanged = {1, 2, 3};
	TestFalse(TEXT("a payload that doesn't shrink stays raw"), VersePredictsNet::CompressFieldPayload(Noise, Unchanged));
	TestTrue(TEXT("and the output is untouched"), Unchanged == TArray64<uint8>{1, 2, 3});
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
