// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePredictsFieldCompression.h"

#include "Async/UniqueLock.h"
#include "Compression/lz4.h"
#include "Containers/Map.h"
#include "HAL/LowLevelMemStats.h"
#include "HAL/LowLevelMemTracker.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/MemoryWriter.h"
#include "VersePredictsContext.h"
#include "VersePredictsUtils.h"

DECLARE_LLM_MEMORY_STAT(TEXT("VersePredicts"), STAT_VersePredictsLLM, STATGROUP_LLMFULL);
DECLARE_LLM_MEMORY_STAT(TEXT("VersePredictsFieldCompression"), STAT_VersePredictsFieldCompressionLLM, STATGROUP_LLMFULL);
/** Children of Networking roll into its amount: only Networking feeds the summary stat, which each tag writing it would overwrite. */
LLM_DEFINE_TAG(VersePredicts, NAME_None, TEXT("Networking"), GET_STATFNAME(STAT_VersePredictsLLM), NAME_None);
LLM_DEFINE_TAG(VersePredictsFieldCompression, "FieldCompression", "VersePredicts", GET_STATFNAME(STAT_VersePredictsFieldCompressionLLM), NAME_None);

namespace VersePredictsNet
{
	namespace FieldCompressionPrivate
	{
		/** Node ID and section size of a raw section. */
		constexpr int32 RawSectionHeaderBytes = sizeof(int32) + sizeof(uint32);
		/** End-of-records cell and end-of-sections node ID. */
		constexpr int32 RawTrailerBytes = sizeof(uint64) + sizeof(int32);
		/** Node ID of a compressed section. */
		constexpr int32 CompressedSectionHeaderBytes = sizeof(int32);
		constexpr int32 MaxVarIntBytes = 3;
		/** The count that ends a compressed section without a record can be any uint32. */
		constexpr int32 MaxCountVarIntBytes = 5;
		/** The zero block size that ends a compressed packet, so one cut at a block boundary doesn't read as whole. */
		constexpr int32 EndOfBlocksBytes = 1;
		/** Cell, serial, sequence number, flags and field count, and one field's index and size. */
		constexpr int32 MinRecordBytes = sizeof(uint64) + sizeof(uint32) + sizeof(uint32) + sizeof(uint8) + sizeof(uint16) + sizeof(uint16) + sizeof(uint32);
		/** A record tried compressed on its own is tried only when it needs at most this ratio to fit: past it, the trial costs more than it can win. */
		constexpr int32 MaxAloneRatio = 8;
		constexpr int32 Acceleration = 1;
		constexpr int32 FieldEntryHeaderBytes = sizeof(uint16) + sizeof(uint32);
		constexpr int32 MaxFieldLayoutBytes = 2 * MaxFieldPacketRecordBytes;

		constexpr uint32 LiteralTag = 0;

		constexpr int32 FieldHeaderBytesForTag(uint32 Tag)
		{
			return Tag == LiteralTag ? 0 : FieldEntryHeaderBytes;
		}

		/** A field's tag is its wire index plus one; the tag and width rebuild its entry header. */
		struct FColumnGroup
		{
			uint32 Tag;
			int32 Width;
			int32 Count = 0;
			int32 ValueOffset = 0;
			int32 NextValueOffset = 0;
			bool bShuffled = false;
		};

		static_assert(LZ4_COMPRESSBOUND(MaxFieldPacketRecordBytes) < (1 << (7 * MaxVarIntBytes)));

		int32 VarIntBytes(uint32 Value)
		{
			int32 NumBytes = 1;
			for (; Value >= 0x80; Value >>= 7)
			{
				++NumBytes;
			}
			return NumBytes;
		}

		void WriteVarInt(TArray<uint8>& Out, uint32 Value)
		{
			for (; Value >= 0x80; Value >>= 7)
			{
				Out.Add(static_cast<uint8>(Value | 0x80));
			}
			Out.Add(static_cast<uint8>(Value));
		}

		bool ReadVarInt(TConstArrayView<uint8> In, int32& InOutOffset, uint32& OutValue, int32 MaxBytes = MaxVarIntBytes)
		{
			OutValue = 0;
			for (int32 Shift = 0; Shift < 7 * MaxBytes; Shift += 7)
			{
				if (InOutOffset >= In.Num())
				{
					return false;
				}
				const uint8 Byte = In[InOutOffset++];
				OutValue |= static_cast<uint32>(Byte & 0x7F) << Shift;
				if ((Byte & 0x80) == 0)
				{
					return true;
				}
			}
			return false;
		}

		template<typename T>
		void AppendPod(TArray<uint8>& Out, T Value)
		{
			Out.Append(reinterpret_cast<const uint8*>(&Value), sizeof(T));
		}

		template<typename T>
		bool ReadPod(TConstArrayView<uint8> In, int32& InOutOffset, T& OutValue)
		{
			if (In.Num() - InOutOffset < static_cast<int32>(sizeof(T)))
			{
				return false;
			}
			FMemory::Memcpy(&OutValue, In.GetData() + InOutOffset, sizeof(T));
			InOutOffset += sizeof(T);
			return true;
		}

		/** The largest raw size whose LZ4 worst case is at most CompressedBytes. */
		int32 MaxRawForCompressed(int32 CompressedBytes)
		{
			int32 RawBytes = FMath::Max(CompressedBytes - 16, 0);
			while (RawBytes > 0 && LZ4_COMPRESSBOUND(RawBytes) > CompressedBytes)
			{
				--RawBytes;
			}
			return RawBytes;
		}

		int32 DecodeFieldColumns(TConstArrayView<uint8> Block, TArrayView<uint8> Layout, uint8* Values, uint8* Records)
		{
			const int32 Decoded = LZ4_decompress_safe(reinterpret_cast<const char*>(Block.GetData()), reinterpret_cast<char*>(Layout.GetData()), Block.Num(), Layout.Num());
			int32 Offset = 0;
			uint32 NumGroups = 0;
			if (Decoded != Layout.Num() || !ReadVarInt(Layout, Offset, NumGroups) || NumGroups == 0 || NumGroups > static_cast<uint32>(Decoded - Offset) / 3)
			{
				return 0;
			}

			TArray<FColumnGroup, TInlineAllocator<32>> Groups;
			int32 RowBytes = 0;
			int32 ValueBytes = 0;
			int32 NumFragments = 0;
			for (uint32 GroupIndex = 0; GroupIndex < NumGroups; ++GroupIndex)
			{
				uint32 Tag = 0;
				uint32 Width = 0;
				uint32 Count = 0;
				if (!ReadVarInt(Layout, Offset, Tag) || Tag > uint32{MAX_uint16} + 1 || !ReadVarInt(Layout, Offset, Width)
					|| !ReadVarInt(Layout, Offset, Count) || Count == 0)
				{
					return 0;
				}
				const uint32 RowWidth = Width + FieldHeaderBytesForTag(Tag);
				if (RowWidth == 0 || Count > static_cast<uint32>(MaxFieldPacketRecordBytes - RowBytes) / RowWidth)
				{
					return 0;
				}
				const bool bShuffled = Count > 1 && Width > 1;
				Groups.Add({Tag, static_cast<int32>(Width), static_cast<int32>(Count), ValueBytes, ValueBytes, bShuffled});
				RowBytes += static_cast<int32>(Count * RowWidth);
				ValueBytes += static_cast<int32>(Count * Width);
				NumFragments += static_cast<int32>(Count);
			}
			const int32 PlaneStart = Decoded - ValueBytes;
			if (NumFragments > PlaneStart - Offset)
			{
				return 0;
			}
			for (const FColumnGroup& Group : Groups)
			{
				if (Group.bShuffled)
				{
					PredictsByteUnshuffle(Layout.GetData() + PlaneStart + Group.ValueOffset, Values + Group.ValueOffset, Group.Count, Group.Width);
				}
			}

			const TConstArrayView<uint8> Order = Layout.Left(PlaneStart);
			uint8* Dest = Records;
			for (int32 Fragment = 0; Fragment < NumFragments; ++Fragment)
			{
				uint32 GroupIndex = 0;
				if (!ReadVarInt(Order, Offset, GroupIndex) || GroupIndex >= NumGroups || Groups[GroupIndex].Count == 0)
				{
					return 0;
				}
				FColumnGroup& Group = Groups[GroupIndex];
				--Group.Count;
				if (Group.Tag != LiteralTag)
				{
					const uint16 Index = static_cast<uint16>(Group.Tag - 1);
					const uint32 Width = static_cast<uint32>(Group.Width);
					FMemory::Memcpy(Dest, &Index, sizeof(Index));
					FMemory::Memcpy(Dest + sizeof(Index), &Width, sizeof(Width));
					Dest += FieldEntryHeaderBytes;
				}
				const uint8* ValueSource = Group.bShuffled ? Values + Group.NextValueOffset : Layout.GetData() + PlaneStart + Group.NextValueOffset;
				FMemory::Memcpy(Dest, ValueSource, Group.Width);
				Dest += Group.Width;
				Group.NextValueOffset += Group.Width;
			}
			return Offset == PlaneStart ? RowBytes : 0;
		}
	}

	/** One writer's buffers. The compression ones, LZ4 state included, are allocated by the first compressed packet. */
	struct FFieldPacketWriterBuffers::FScratch
	{
		/** The lane writes records through this archive, outside any scope of ours: Record grows here, under the tag. */
		class FRecordWriter final : public FMemoryWriter
		{
		public:
			using FMemoryWriter::FMemoryWriter;

			virtual void Serialize(void* Data, int64 Num) override
			{
				if (Offset + Num > Bytes.Max())
				{
					LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
					Bytes.AddUninitialized(static_cast<int32>(Offset + Num - Bytes.Num()));
				}
				FMemoryWriter::Serialize(Data, Num);
			}
		};

		TUniquePtr<LZ4_stream_t> Stream;
		/** The records in the packet so far, contiguous and never reallocated: LZ4 matches against them where they are. */
		TArray<uint8> Raw;
		TArray<FieldCompressionPrivate::FColumnGroup> Groups;
		TArray<uint16> FragmentGroups;
		TMap<uint64, uint16> GroupByShape;
		TArray<uint16> LatestGroup;
		TArray<uint8> GroupedValues;
		TArray<uint8> Columns;
		TArray<uint8> Record;
		/** At least the largest packet budget seen: a block that doesn't fit the packet is refused anyway. */
		TArray<uint8> Block;
		FRecordWriter RecordWriter{Record};
		bool bHasRepeatedValueGroup = false;

		void AddFragment(uint32 Tag, int32 Width, bool bValueGroup)
		{
			const int32 Slot = Tag == FieldCompressionPrivate::LiteralTag ? Width * 2 + 1 : static_cast<int32>(Tag) * 2;
			if (!LatestGroup.IsValidIndex(Slot))
			{
				LatestGroup.SetNumZeroed(Slot + 1);
			}
			// The index can be from a previous packet. Checking both parts of the key saves clearing the table on every send.
			uint16& GroupIndex = LatestGroup[Slot];
			if (!Groups.IsValidIndex(GroupIndex) || Groups[GroupIndex].Tag != Tag || Groups[GroupIndex].Width != Width)
			{
				const uint64 Shape = (static_cast<uint64>(Tag) << 32) | static_cast<uint32>(Width);
				GroupIndex = GroupByShape.FindOrAdd(Shape, static_cast<uint16>(Groups.Num()));
				if (GroupIndex == Groups.Num())
				{
					Groups.Add({Tag, Width});
				}
			}
			FragmentGroups.Add(GroupIndex);
			const int32 GroupCount = ++Groups[GroupIndex].Count;
			bHasRepeatedValueGroup |= bValueGroup && GroupCount > 1;
		}

		void AddRecordFragments(int32 HeaderBytes, TConstArrayView<FFieldRecordEntry> Fields)
		{
			using FieldCompressionPrivate::LiteralTag;

			LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
			if (HeaderBytes == 0)
			{
				AddFragment(LiteralTag, Record.Num(), /*bValueGroup*/ true);
				return;
			}

			// Cell IDs line up even when only some records carry a resend sequence.
			constexpr int32 CellIDBytes = sizeof(uint64);
			check(HeaderBytes > CellIDBytes);
			AddFragment(LiteralTag, CellIDBytes, /*bValueGroup*/ false);
			AddFragment(LiteralTag, HeaderBytes - CellIDBytes, /*bValueGroup*/ false);
			for (const FFieldRecordEntry& Field : Fields)
			{
				AddFragment(static_cast<uint32>(Field.Key) + 1, Field.Value.Num(), /*bValueGroup*/ true);
			}
		}

		void PrepareToCompress(int32 MaxBytes)
		{
			if (Stream && Raw.Max() >= MaxFieldPacketRecordBytes && Block.Num() >= MaxBytes)
			{
				return;
			}
			LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
			if (!Stream)
			{
				Stream = MakeUnique<LZ4_stream_t>();
				LZ4_initStream(Stream.Get(), sizeof(LZ4_stream_t));
			}
			Raw.Reserve(MaxFieldPacketRecordBytes);
			if (Block.Num() < MaxBytes)
			{
				Block.Reserve(MaxBytes);
				Block.SetNumUninitialized(MaxBytes, EAllowShrinking::No);
			}
		}
	};

	FFieldPacketWriterBuffers::FFieldPacketWriterBuffers() = default;

	FFieldPacketWriterBuffers::~FFieldPacketWriterBuffers()
	{
		if (!ensureMsgf(FreeScratches.Num() == Scratches.Num(), TEXT("A field packet writer outlives the buffers it writes in")))
		{
			LeakScratchesInUse();
		}
	}

	void FFieldPacketWriterBuffers::Trim()
	{
		UE::TUniqueLock Lock(Mutex);
		if (!ensureMsgf(FreeScratches.Num() == Scratches.Num(), TEXT("Field packet buffers trimmed while a writer writes in them")))
		{
			return;
		}
		FreeScratches.Empty();
		Scratches.Empty();
	}

	void FFieldPacketWriterBuffers::LeakScratchesInUse()
	{
		for (TUniquePtr<FScratch>& Scratch : Scratches)
		{
			if (!FreeScratches.Contains(Scratch.Get()))
			{
				// A live writer still uses it: leaked rather than freed under the writer.
				(void)Scratch.Release();
			}
		}
	}

	FFieldPacketWriterBuffers::FScratch& FFieldPacketWriterBuffers::Acquire()
	{
		UE::TUniqueLock Lock(Mutex);
		if (FreeScratches.IsEmpty())
		{
			LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
			FScratch& Scratch = *Scratches.Add_GetRef(MakeUnique<FScratch>());
			FreeScratches.Reserve(Scratches.Num());
			return Scratch;
		}
		return *FreeScratches.Pop(EAllowShrinking::No);
	}

	void FFieldPacketWriterBuffers::Release(FScratch& Scratch)
	{
		UE::TUniqueLock Lock(Mutex);
		FreeScratches.Add(&Scratch);
	}

	FFieldPacketWriter::FFieldPacketWriter(FFieldPacketWriterBuffers& InBuffers, TArray<uint8>& InOutBytes, int32 InMaxBytes, bool bInCompress, bool bInAllowColumns)
		: Buffers(InBuffers)
		, Bytes(InOutBytes)
		, Scratch(InBuffers.Acquire())
		, MaxBytes(InMaxBytes)
		, bCompress(bInCompress)
		, bAllowColumns(bInAllowColumns)
	{
	}

	FFieldPacketWriter::~FFieldPacketWriter()
	{
		Buffers.Release(Scratch);
	}

	bool FFieldPacketWriter::BeginSection(int32 NodeID)
	{
		using namespace FieldCompressionPrivate;

		Bytes.Reset();
		NumRecords = 0;
		if (MaxBytes < 1 + RawSectionHeaderBytes + RawTrailerBytes + MinRecordBytes)
		{
			return false;
		}

		Bytes.Add(static_cast<uint8>(bCompress ? EFieldPacketFormat::LZ4 : EFieldPacketFormat::Raw));
		AppendPod(Bytes, NodeID);
		SectionStart = Bytes.Num();
		if (!bCompress)
		{
			AppendPod(Bytes, uint32{0});
		}

		if (bCompress)
		{
			Scratch.PrepareToCompress(MaxBytes);
			LZ4_resetStream_fast(Scratch.Stream.Get());
			Scratch.Raw.Reset();
			if (bAllowColumns)
			{
				Scratch.Groups.Reset();
				Scratch.GroupByShape.Reset();
				Scratch.FragmentGroups.Reset();
				Scratch.bHasRepeatedValueGroup = false;
			}
			PendingStart = 0;
			bAloneFailed = false;
		}
		return true;
	}

	bool FFieldPacketWriter::CanTakeMore() const
	{
		using namespace FieldCompressionPrivate;

		if (!bCompress)
		{
			return MaxBytes - Bytes.Num() - RawTrailerBytes >= MinRecordBytes;
		}
		if (Scratch.Raw.Num() + MinRecordBytes > MaxFieldPacketRecordBytes)
		{
			return false;
		}
		const int32 FreeBytes = MaxBytes - EndOfBlocksBytes - Bytes.Num();
		return bAloneFailed ? MaxRawForCompressed(FreeBytes - MaxVarIntBytes) >= MinRecordBytes : FreeBytes > 1;
	}

	bool FFieldPacketWriter::MightFit(int32 RawBytes) const
	{
		using namespace FieldCompressionPrivate;

		if (!bCompress)
		{
			return Bytes.Num() + RawBytes + RawTrailerBytes <= MaxBytes;
		}
		if (Scratch.Raw.Num() + RawBytes > MaxFieldPacketRecordBytes)
		{
			return false;
		}
		if (FitsCompressed(Scratch.Raw.Num() - PendingStart + RawBytes) || FitsCompressed(RawBytes))
		{
			return true;
		}
		return !bAloneFailed && RawBytes <= (MaxBytes - EndOfBlocksBytes - Bytes.Num() - MaxVarIntBytes) * MaxAloneRatio;
	}

	int32 FFieldPacketWriter::MakeRoom()
	{
		using namespace FieldCompressionPrivate;

		if (!bCompress)
		{
			return FMath::Max(MaxBytes - Bytes.Num() - RawTrailerBytes, 0);
		}
		FlushPending();
		const int32 RawRoom = MaxRawForCompressed(MaxBytes - EndOfBlocksBytes - Bytes.Num() - MaxVarIntBytes);
		return FMath::Min(RawRoom, MaxFieldPacketRecordBytes - Scratch.Raw.Num());
	}

	FArchive& FFieldPacketWriter::BeginRecord()
	{
		Scratch.Record.Reset();
		Scratch.RecordWriter.Seek(0);
		return Scratch.RecordWriter;
	}

	bool FFieldPacketWriter::TryCommitRecord(int32 HeaderBytes, TConstArrayView<FFieldRecordEntry> Fields)
	{
		using namespace FieldCompressionPrivate;

		const int32 RecordBytes = Scratch.Record.Num();
		if (RecordBytes == 0)
		{
			return false;
		}

		if (!bCompress)
		{
			if (Bytes.Num() + RecordBytes + RawTrailerBytes > MaxBytes)
			{
				return false;
			}
			Bytes.Append(Scratch.Record);
			++NumRecords;
			return true;
		}

		if (Scratch.Raw.Num() + RecordBytes > MaxFieldPacketRecordBytes)
		{
			return false;
		}
		if (FitsCompressed(Scratch.Raw.Num() - PendingStart + RecordBytes))
		{
			Scratch.Raw.Append(Scratch.Record);
		}
		else
		{
			FlushPending();
			if (FitsCompressed(RecordBytes))
			{
				Scratch.Raw.Append(Scratch.Record);
			}
			else if (!TryCommitAlone(RecordBytes))
			{
				return false;
			}
		}

		++NumRecords;
		if (bAllowColumns)
		{
			Scratch.AddRecordFragments(HeaderBytes, Fields);
		}
		return true;
	}

	bool FFieldPacketWriter::EndSection()
	{
		if (NumRecords == 0)
		{
			Bytes.Reset();
			return false;
		}

		WriteSectionEnd(/*EmptySection*/ {});
		return true;
	}

	void FFieldPacketWriter::EndEmptySection(uint64 ServerFrame, uint32 NumSectionsWithRecordsBefore)
	{
		check(NumRecords == 0);
		WriteSectionEnd(FEmptyFieldSection{ServerFrame, NumSectionsWithRecordsBefore});
	}

	void FFieldPacketWriter::WriteSectionEnd(TOptional<FEmptyFieldSection> EmptySection)
	{
		if (bCompress)
		{
			FlushPending();
			FieldCompressionPrivate::WriteVarInt(Bytes, 0);
			if (EmptySection.IsSet())
			{
				FieldCompressionPrivate::AppendPod(Bytes, EmptySection->ServerFrame);
				FieldCompressionPrivate::WriteVarInt(Bytes, EmptySection->NumSectionsWithRecordsBefore);
			}
			if (bAllowColumns && NumRecords > 1 && Scratch.bHasRepeatedValueGroup)
			{
				TryWriteFieldColumns();
			}
		}
		else
		{
			uint64 EndOfRecords = 0;
			int32 EndOfSections = FVersePredictsNode::InvalidID;
			FieldCompressionPrivate::AppendPod(Bytes, EndOfRecords);
			if (EmptySection.IsSet())
			{
				FieldCompressionPrivate::AppendPod(Bytes, EmptySection->ServerFrame);
				FieldCompressionPrivate::AppendPod(Bytes, EmptySection->NumSectionsWithRecordsBefore);
			}
			const uint32 SectionBytes = static_cast<uint32>(Bytes.Num() - SectionStart - sizeof(uint32));
			FMemory::Memcpy(Bytes.GetData() + SectionStart, &SectionBytes, sizeof(SectionBytes));
			FieldCompressionPrivate::AppendPod(Bytes, EndOfSections);
		}
		check(Bytes.Num() <= MaxBytes);
	}

	bool FFieldPacketWriter::FitsCompressed(int32 RawBytes) const
	{
		return Bytes.Num() + FieldCompressionPrivate::MaxVarIntBytes + LZ4_COMPRESSBOUND(RawBytes) <= MaxBytes - FieldCompressionPrivate::EndOfBlocksBytes;
	}

	void FFieldPacketWriter::FlushPending()
	{
		const int32 PendingBytes = Scratch.Raw.Num() - PendingStart;
		if (PendingBytes == 0)
		{
			return;
		}
		const int32 CompressedBytes = LZ4_compress_fast_continue(Scratch.Stream.Get(), reinterpret_cast<const char*>(Scratch.Raw.GetData() + PendingStart),
			reinterpret_cast<char*>(Scratch.Block.GetData()), PendingBytes, Scratch.Block.Num(), FieldCompressionPrivate::Acceleration);
		check(CompressedBytes > 0);
		AppendBlock(CompressedBytes);
		check(Bytes.Num() <= MaxBytes - FieldCompressionPrivate::EndOfBlocksBytes);
	}

	bool FFieldPacketWriter::TryCommitAlone(int32 RecordBytes)
	{
		using namespace FieldCompressionPrivate;

		if (bAloneFailed || RecordBytes > (MaxBytes - EndOfBlocksBytes - Bytes.Num() - MaxVarIntBytes) * MaxAloneRatio)
		{
			return false;
		}

		const int32 RecordStart = Scratch.Raw.Num();
		Scratch.Raw.Append(Scratch.Record);
		const int32 CompressedBytes = LZ4_compress_fast_continue(Scratch.Stream.Get(), reinterpret_cast<const char*>(Scratch.Raw.GetData() + RecordStart),
			reinterpret_cast<char*>(Scratch.Block.GetData()), RecordBytes, Scratch.Block.Num(), FieldCompressionPrivate::Acceleration);
		if (CompressedBytes > 0 && Bytes.Num() + FieldCompressionPrivate::VarIntBytes(CompressedBytes) + CompressedBytes <= MaxBytes - FieldCompressionPrivate::EndOfBlocksBytes)
		{
			AppendBlock(CompressedBytes);
			return true;
		}

		// The stream state now matches against the dropped record, which the client never sees: rebuild it from the blocks sent.
		bAloneFailed = true;
		Scratch.Raw.SetNum(RecordStart, EAllowShrinking::No);
		LZ4_loadDict(Scratch.Stream.Get(), reinterpret_cast<const char*>(Scratch.Raw.GetData()), Scratch.Raw.Num());
		return false;
	}

	void FFieldPacketWriter::AppendBlock(int32 CompressedBytes)
	{
		FieldCompressionPrivate::WriteVarInt(Bytes, static_cast<uint32>(CompressedBytes));
		Bytes.Append(Scratch.Block.GetData(), CompressedBytes);
		PendingStart = Scratch.Raw.Num();
	}

	void FFieldPacketWriter::TryWriteFieldColumns()
	{
		using namespace FieldCompressionPrivate;

		TRACE_CPUPROFILER_EVENT_SCOPE(FFieldPacketWriter::TryWriteFieldColumns);
		LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
		Scratch.Columns.Reset();
		WriteVarInt(Scratch.Columns, Scratch.Groups.Num());
		int32 ValueBytes = 0;
		int32 ShuffledBytes = 0;
		int32 RowBytes = 0;
		for (FColumnGroup& Group : Scratch.Groups)
		{
			WriteVarInt(Scratch.Columns, Group.Tag);
			WriteVarInt(Scratch.Columns, Group.Width);
			WriteVarInt(Scratch.Columns, Group.Count);
			const int32 GroupBytes = Group.Count * Group.Width;
			Group.ValueOffset = ValueBytes;
			ValueBytes += GroupBytes;
			RowBytes += Group.Count * (Group.Width + FieldHeaderBytesForTag(Group.Tag));
			Group.bShuffled = Group.Count > 1 && Group.Width > 1;
			if (Group.bShuffled)
			{
				Group.NextValueOffset = ShuffledBytes;
				ShuffledBytes += GroupBytes;
			}
			else
			{
				Group.NextValueOffset = Group.ValueOffset;
			}
		}
		check(RowBytes == Scratch.Raw.Num());

		int32 OrderBytes = 0;
		for (const uint16 GroupIndex : Scratch.FragmentGroups)
		{
			OrderBytes += VarIntBytes(GroupIndex);
		}
		const int32 PlaneStart = Scratch.Columns.Num() + OrderBytes;
		const int32 LayoutBytes = PlaneStart + ValueBytes;
		constexpr int32 HeaderBytes = sizeof(uint8) + CompressedSectionHeaderBytes;
		const int32 BlockBudget = Bytes.Num() - HeaderBytes - VarIntBytes(LayoutBytes) - 1;
		if (BlockBudget <= 0 || LayoutBytes > MaxFieldLayoutBytes)
		{
			return;
		}

		Scratch.Columns.Reserve(LayoutBytes);
		Scratch.Columns.SetNumUninitialized(LayoutBytes, EAllowShrinking::No);
		Scratch.Columns.SetNum(PlaneStart - OrderBytes, EAllowShrinking::No);
		Scratch.GroupedValues.SetNumUninitialized(ShuffledBytes, EAllowShrinking::No);

		uint8* const Planes = Scratch.Columns.GetData() + PlaneStart;
		int32 SourceOffset = 0;
		int32 ShuffledOffset = 0;
		for (const uint16 GroupIndex : Scratch.FragmentGroups)
		{
			WriteVarInt(Scratch.Columns, GroupIndex);
			FColumnGroup& Group = Scratch.Groups[GroupIndex];
			SourceOffset += FieldHeaderBytesForTag(Group.Tag);
			uint8* const Dest = Group.bShuffled
				? Scratch.GroupedValues.GetData() + Group.NextValueOffset
				: Planes + Group.NextValueOffset;
			FMemory::Memcpy(Dest, Scratch.Raw.GetData() + SourceOffset, Group.Width);
			Group.NextValueOffset += Group.Width;
			SourceOffset += Group.Width;
		}
		check(Scratch.Columns.Num() == PlaneStart);
		Scratch.Columns.SetNumUninitialized(LayoutBytes, EAllowShrinking::No);

		for (const FColumnGroup& Group : Scratch.Groups)
		{
			if (Group.bShuffled)
			{
				PredictsByteShuffle(Scratch.GroupedValues.GetData() + ShuffledOffset, Planes + Group.ValueOffset, Group.Count, Group.Width);
				ShuffledOffset += Group.Count * Group.Width;
			}
		}
		check(ShuffledOffset == ShuffledBytes);

		const int32 BlockBytes = LZ4_compress_fast_extState(Scratch.Stream.Get(), reinterpret_cast<const char*>(Scratch.Columns.GetData()),
			reinterpret_cast<char*>(Scratch.Block.GetData()), LayoutBytes, BlockBudget, Acceleration);
		if (BlockBytes <= 0)
		{
			return;
		}

		Bytes.SetNum(HeaderBytes, EAllowShrinking::No);
		Bytes[0] = static_cast<uint8>(EFieldPacketFormat::LZ4FieldColumns);
		WriteVarInt(Bytes, LayoutBytes);
		Bytes.Append(Scratch.Block.GetData(), BlockBytes);
	}

	bool DecodeFieldPacket(TConstArrayView<uint8> Packet, TArray<uint8>& DecodeBuffer,
		TFunctionRef<void(int32 NodeID, TConstArrayView<uint8> Section, TOptional<FEmptyFieldSection> EmptySection)> OnSection)
	{
		using namespace FieldCompressionPrivate;

		if (Packet.IsEmpty())
		{
			return false;
		}

		const EFieldPacketFormat Format = static_cast<EFieldPacketFormat>(Packet[0]);
		int32 Offset = 1;
		if (Format == EFieldPacketFormat::Raw)
		{
			for (;;)
			{
				int32 NodeID = FVersePredictsNode::InvalidID;
				uint32 SectionBytes = 0;
				if (!ReadPod(Packet, Offset, NodeID))
				{
					return false;
				}
				if (NodeID == FVersePredictsNode::InvalidID)
				{
					return Offset == Packet.Num();
				}
				if (!ReadPod(Packet, Offset, SectionBytes) || SectionBytes > static_cast<uint32>(Packet.Num() - Offset))
				{
					return false;
				}
				TConstArrayView<uint8> Section = Packet.Mid(Offset, static_cast<int32>(SectionBytes));
				Offset += static_cast<int32>(SectionBytes);

				// A section without a record ends with its server frame and its count, which OnSection takes apart from the bytes.
				TOptional<FEmptyFieldSection> EmptySection;
				int32 CellOffset = 0;
				uint64 FirstCell = 0;
				if (ReadPod(Section, CellOffset, FirstCell) && FirstCell == 0)
				{
					FEmptyFieldSection Empty;
					if (!ReadPod(Section, CellOffset, Empty.ServerFrame) || !ReadPod(Section, CellOffset, Empty.NumSectionsWithRecordsBefore)
						|| CellOffset != Section.Num())
					{
						return false;
					}
					EmptySection = Empty;
					Section = Section.Left(static_cast<int32>(sizeof(uint64)));
				}
				OnSection(NodeID, Section, EmptySection);
			}
		}

		const bool bFieldColumns = Format == EFieldPacketFormat::LZ4FieldColumns;
		if (Format != EFieldPacketFormat::LZ4 && !bFieldColumns)
		{
			return false;
		}

		int32 NodeID = FVersePredictsNode::InvalidID;
		if (!ReadPod(Packet, Offset, NodeID) || NodeID == FVersePredictsNode::InvalidID)
		{
			return false;
		}

		constexpr int32 MaxSectionBytes = MaxFieldPacketRecordBytes + sizeof(uint64);
		uint32 LayoutBytes = 0;
		if (bFieldColumns && (!ReadVarInt(Packet, Offset, LayoutBytes) || LayoutBytes == 0 || LayoutBytes > MaxFieldLayoutBytes || Offset >= Packet.Num()))
		{
			return false;
		}
		const int32 ColumnScratchBytes = static_cast<int32>(LayoutBytes) + FMath::Min(static_cast<int32>(LayoutBytes), MaxFieldPacketRecordBytes);
		const int32 BufferBytes = MaxSectionBytes + ColumnScratchBytes;
		if (DecodeBuffer.Num() < BufferBytes)
		{
			LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
			DecodeBuffer.SetNumUninitialized(BufferBytes);
		}
		char* const Records = reinterpret_cast<char*>(DecodeBuffer.GetData());
		int32 RecordBytes = 0;
		TOptional<FEmptyFieldSection> EmptySection;
		if (bFieldColumns)
		{
			TArrayView<uint8> Layout = MakeArrayView(DecodeBuffer.GetData() + MaxSectionBytes, static_cast<int32>(LayoutBytes));
			RecordBytes = DecodeFieldColumns(Packet.RightChop(Offset), Layout, Layout.GetData() + Layout.Num(), reinterpret_cast<uint8*>(Records));
		}
		else
		{
			LZ4_streamDecode_t DecodeStream;
			LZ4_setStreamDecode(&DecodeStream, nullptr, 0);
			for (;;)
			{
				uint32 BlockBytes = 0;
				if (!ReadVarInt(Packet, Offset, BlockBytes) || BlockBytes > static_cast<uint32>(Packet.Num() - Offset))
				{
					return false;
				}
				if (BlockBytes == 0)
				{
					break;
				}
				const int32 Decoded = LZ4_decompress_safe_continue(&DecodeStream, reinterpret_cast<const char*>(Packet.GetData() + Offset), Records + RecordBytes,
					static_cast<int32>(BlockBytes), MaxFieldPacketRecordBytes - RecordBytes);
				if (Decoded <= 0)
				{
					return false;
				}
				RecordBytes += Decoded;
				Offset += static_cast<int32>(BlockBytes);
			}
			// A row packet may hold no record: the server frame and the count after its blocks are then all it carries.
			if (RecordBytes == 0)
			{
				FEmptyFieldSection Empty;
				if (!ReadPod(Packet, Offset, Empty.ServerFrame)
					|| !ReadVarInt(Packet, Offset, Empty.NumSectionsWithRecordsBefore, MaxCountVarIntBytes))
				{
					return false;
				}
				EmptySection = Empty;
			}
			if (Offset != Packet.Num())
			{
				return false;
			}
		}

		// Columns are only written for records.
		if (RecordBytes == 0 && bFieldColumns)
		{
			return false;
		}
		const uint64 EndOfRecords = 0;
		FMemory::Memcpy(Records + RecordBytes, &EndOfRecords, sizeof(uint64));
		const int32 DecodedBytes = RecordBytes + static_cast<int32>(sizeof(uint64));
		OnSection(NodeID, TConstArrayView<uint8>(DecodeBuffer.GetData(), DecodedBytes), EmptySection);
		return true;
	}

	bool CompressFieldPayload(TConstArrayView64<uint8> Raw, TArray64<uint8>& Out)
	{
		if (Raw.IsEmpty() || Raw.Num() > MaxFieldPayloadRawBytes)
		{
			return false;
		}
		LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
		const int32 RawBytes = static_cast<int32>(Raw.Num());
		TArray64<uint8> Compressed;
		Compressed.SetNumUninitialized(sizeof(int32) + LZ4_compressBound(RawBytes));
		FMemory::Memcpy(Compressed.GetData(), &RawBytes, sizeof(int32));
		const int32 CompressedBytes = LZ4_compress_default(reinterpret_cast<const char*>(Raw.GetData()), reinterpret_cast<char*>(Compressed.GetData() + sizeof(int32)),
			RawBytes, static_cast<int32>(Compressed.Num() - sizeof(int32)));
		if (CompressedBytes <= 0 || static_cast<int64>(sizeof(int32)) + CompressedBytes >= Raw.Num())
		{
			return false;
		}
		Compressed.SetNum(sizeof(int32) + CompressedBytes, EAllowShrinking::No);
		Out = MoveTemp(Compressed);
		return true;
	}

	bool DecompressFieldPayload(TConstArrayView64<uint8> Compressed, TArray64<uint8>& OutRaw)
	{
		int32 RawBytes = 0;
		if (Compressed.Num() <= static_cast<int64>(sizeof(int32)) || Compressed.Num() > LZ4_MAX_INPUT_SIZE)
		{
			return false;
		}
		FMemory::Memcpy(&RawBytes, Compressed.GetData(), sizeof(int32));
		// LZ4 decodes to less than 255 bytes per byte it reads: a larger size is corrupt and isn't allocated.
		const int64 MaxDecodedBytes = (Compressed.Num() - static_cast<int64>(sizeof(int32))) * 255;
		if (RawBytes <= 0 || RawBytes > MaxFieldPayloadRawBytes || RawBytes > MaxDecodedBytes)
		{
			return false;
		}
		LLM_SCOPE_BYTAG(VersePredictsFieldCompression);
		OutRaw.SetNumUninitialized(RawBytes);
		const int32 Decoded = LZ4_decompress_safe(reinterpret_cast<const char*>(Compressed.GetData() + sizeof(int32)), reinterpret_cast<char*>(OutRaw.GetData()),
			static_cast<int32>(Compressed.Num() - sizeof(int32)), RawBytes);
		return Decoded == RawBytes;
	}
}
