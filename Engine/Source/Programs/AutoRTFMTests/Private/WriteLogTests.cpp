// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "MemoryStats.h"
#include "WriteLog.h"
#include "Catch2Includes.h"
#include <algorithm>
#include <cstddef>
#include <numeric>
#include <random>
#include <unordered_set>
#include <vector>

TEST_CASE("FWriteLog")
{
	std::mt19937 Rand(0x1234);
	AutoRTFM::FWriteLog WriteLog;

	// Returns a vector with the given size filled with random bytes
	auto RandomBuffer = [&Rand](size_t Size) -> std::vector<std::byte>
	{
		std::vector<std::byte> Out(Size);
		for (size_t I = 0; I < Size; I++)
		{
			Out[I] = static_cast<std::byte>(Rand() & 0xff);
		}
		return Out;
	};

	// Returns a std::vector<size_t> with NumEntries elements all equal to
	// EntrySize
	auto FixedSize = [](size_t EntrySize, size_t NumEntries)
	{
		return std::vector<size_t>(NumEntries, EntrySize);
	};

	// Returns a std::vector<size_t> with NumEntries elements with random values
	// between 1 and MaxSize
	auto RandomSize = [&Rand](size_t NumEntries, size_t MaxSize)
	{
		std::vector<size_t> EntrySizes(NumEntries);
		for (size_t& EntrySize : EntrySizes)
		{
			EntrySize = std::uniform_int_distribution<unsigned int>(1, MaxSize)(Rand);
		}
		return EntrySizes;
	};

	// The order in which to add data to the write log.
	enum class EEntryOrder
	{
		Forwards,  // Sequentially forward
		Backwards, // Sequentially backwards
		Random,    // Random order
	};

	auto CheckWithOrder = [&](std::vector<size_t> EntrySizes, EEntryOrder EntryOrder)
	{
		// Total number of write entries to test
		const size_t NumEntries = EntrySizes.size();

		// Total number of bytes to add to the write log
		const size_t TotalBufferSize = std::reduce(EntrySizes.begin(), EntrySizes.end());

		// Buffer of random data
		std::vector<std::byte> Data = RandomBuffer(TotalBufferSize);

		// An interval in Data
		struct FDataSpan
		{
			size_t Offset;
			size_t Size;
		};

		// Produce a list of data spans on Data. These will be added to the write log in order.
		std::vector<FDataSpan> DataSpans(NumEntries);
		{
			size_t Offset = 0;
			for (size_t I = 0; I < NumEntries; I++)
			{
				FDataSpan& DataSpan = DataSpans[I];
				DataSpan.Offset = Offset;
				DataSpan.Size = EntrySizes[I];
				Offset += EntrySizes[I];
			}
			
			// Shuffle the spans
			switch (EntryOrder)
			{
				case EEntryOrder::Forwards:
					break; // Already forwards
				case EEntryOrder::Backwards:
					std::reverse(std::begin(DataSpans), std::end(DataSpans));
					break;
				case EEntryOrder::Random:
					std::shuffle(std::begin(DataSpans), std::end(DataSpans), Rand);
					break;
			}
		}
		
		// Populate the write log and Entries with the expected write log entries
		std::vector<AutoRTFM::FWriteLogEntry> Entries;
		for (FDataSpan& DataSpan : DataSpans)
		{
			AutoRTFM::FWriteLogEntry Entry{};
			Entry.Data = &Data[DataSpan.Offset];
			Entry.Size = DataSpan.Size;
			Entry.LogicalAddress = reinterpret_cast<std::byte*>(static_cast<uintptr_t>(0x1234000 + DataSpan.Offset));
			if ((Rand() & 3) == 0) // 25% of write log entries can have non-default flags.
			{
				if (Rand() & 1)
				{
					Entry.Flags = Entry.Flags | AutoRTFM::EWriteFlags::NoSanitize;
				}
				if (Rand() & 1)
				{
					Entry.Flags = Entry.Flags | AutoRTFM::EWriteFlags::CustomRollback;
					if (Rand() & 1)
					{
						Entry.Flags = Entry.Flags | AutoRTFM::EWriteFlags::CustomFlag0;
					}
					if (Rand() & 1)
					{
						Entry.Flags = Entry.Flags | AutoRTFM::EWriteFlags::CustomFlag1;
					}
				}
			}
			Entries.push_back(Entry);
			WriteLog.Push(Entry);
		}

		REQUIRE(!WriteLog.IsEmpty());
		REQUIRE(WriteLog.TotalSize() == Data.size());

		SECTION("Forwards iterator")
		{
			AutoRTFM::FWriteLogEntry Expect;
			ptrdiff_t EntryIndex = 0;
			for (AutoRTFM::FWriteLog::Iterator It = WriteLog.begin(); It != WriteLog.end(); ++It)
			{
				AutoRTFM::FWriteLogEntry Got = *It;
				while (Got.Size > 0)
				{
					// Move to the next expectation record when this one is fully empty.
					if (Expect.Size == 0)
					{
						Expect = Entries[EntryIndex++];
					}

					// The actual write log must match the expectation's address and flags.
					REQUIRE(Got.LogicalAddress == Expect.LogicalAddress);
					REQUIRE(Got.Flags == Expect.Flags);

					// Compare the actual contents of the write log with our expectations.
					const size_t NumBytes = std::min(Got.Size, Expect.Size);
					REQUIRE(memcmp(Got.Data, Expect.Data, NumBytes) == 0);
					Got.LogicalAddress += NumBytes;
					Got.Data += NumBytes;
					Got.Size -= NumBytes;
					Expect.LogicalAddress += NumBytes;
					Expect.Data += NumBytes;
					Expect.Size -= NumBytes;
				}
				REQUIRE(Got.Size == 0);
			}
			REQUIRE(EntryIndex == Entries.size());
		}

		SECTION("Reverse iterator")
		{
			AutoRTFM::FWriteLogEntry Expect;
			ptrdiff_t EntryIndex = Entries.size();
			for (AutoRTFM::FWriteLog::ReverseIterator It = WriteLog.rbegin(); It != WriteLog.rend(); ++It)
			{
				AutoRTFM::FWriteLogEntry Got = *It;
				while (Got.Size > 0)
				{
					// Move to the previous expectation record when this one is fully empty.
					if (Expect.Size == 0)
					{
						Expect = Entries[--EntryIndex];
					}

					// The actual write log must match the expectation's address and flags.
					REQUIRE(Got.LogicalAddress + Got.Size == Expect.LogicalAddress + Expect.Size);
					REQUIRE(Got.Flags == Expect.Flags);

					// Compare the actual contents of the write log with our expectations.
					// Since we are reading the lists in reverse, we check the right edge of the data, and 
					// don't need to increment pointers.
					const size_t NumBytes = std::min(Got.Size, Expect.Size);
					REQUIRE(memcmp(Got.Data + Got.Size - NumBytes, Expect.Data + Expect.Size - NumBytes, NumBytes) == 0);
					Got.Size -= NumBytes;
					Expect.Size -= NumBytes;
				}
				REQUIRE(Got.Size == 0);
			}
			REQUIRE(EntryIndex == 0);
		}

		SECTION("ForEachBackward matches reverse iterator")
		{
			std::vector<AutoRTFM::FWriteLogEntry> Expected;
			for (AutoRTFM::FWriteLog::ReverseIterator It = WriteLog.rbegin(); It != WriteLog.rend(); ++It)
			{
				Expected.push_back(*It);
			}
			REQUIRE(Expected.size() == WriteLog.Num());

			size_t Index = 0;
			auto Check = [&](std::byte* LogicalAddress, std::byte* Data, size_t Size)
			{
				REQUIRE(Index < Expected.size());
				const AutoRTFM::FWriteLogEntry& Expect = Expected[Index++];
				REQUIRE(LogicalAddress == Expect.LogicalAddress);
				REQUIRE(Data == Expect.Data);
				REQUIRE(Size == Expect.Size);
				return Expect.Flags;
			};
			constexpr auto CustomRollback = AutoRTFM::EWriteFlags::CustomRollback;
			WriteLog.ForEachBackward(
				/* Regular */ [&](std::byte* LogicalAddress, std::byte* Data, size_t Size)
				{
					const auto ExpectedFlags = Check(LogicalAddress, Data, Size);
					REQUIRE((ExpectedFlags & CustomRollback) != CustomRollback);
				},
				/* CustomRollback */ [&](std::byte* LogicalAddress, std::byte* Data, size_t Size, AutoRTFM::EWriteFlags Flags)
				{
					const auto ExpectedFlags = Check(LogicalAddress, Data, Size);
					REQUIRE((Flags & CustomRollback) == CustomRollback);
					REQUIRE(Flags == ExpectedFlags);
				});
			REQUIRE(Index == Expected.size());
		}

		SECTION("Reset")
		{
			WriteLog.Reset();
			REQUIRE(WriteLog.IsEmpty());
			REQUIRE(WriteLog.Num() == 0u);
			REQUIRE(WriteLog.TotalSize() == 0u);
		}
	};
	
	auto Check = [&](std::vector<size_t> EntrySizes)
	{
		SECTION("Forwards")
		{
			CheckWithOrder(std::move(EntrySizes), EEntryOrder::Forwards);
		}
		SECTION("Backwards")
		{
			CheckWithOrder(std::move(EntrySizes), EEntryOrder::Backwards);
		}
		SECTION("Random")
		{
			CheckWithOrder(std::move(EntrySizes), EEntryOrder::Random);
		}
	};

	SECTION("Empty")
	{
		REQUIRE(WriteLog.IsEmpty());
		REQUIRE(WriteLog.Num() == 0u);
		REQUIRE(WriteLog.TotalSize() == 0u);
	}

	SECTION("EntrySize: 1, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ 1, /* NumEntries */ 32));
	}

	SECTION("EntrySize: 32, NumEntries: 65536")
	{
		Check(FixedSize(/* EntrySize */ 32, /* NumEntries */ 65536));
	}

	SECTION("EntrySize: 1024, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ 1024, /* NumEntries */ 32));
	}

	SECTION("EntrySize: FRegularRecordLayout::MaxSize-1, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FRegularRecordLayout::MaxSize - 1, /* NumEntries */ 32));
	}

	SECTION("EntrySize: FRegularRecordLayout::MaxSize, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FRegularRecordLayout::MaxSize, /* NumEntries */ 32));
	}

	SECTION("EntrySize: FRegularRecordLayout::MaxSize+1, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FRegularRecordLayout::MaxSize + 1, /* NumEntries */ 32));
	}

	SECTION("EntrySize: FRegularRecordLayout::MaxSize*10, NumEntries: 10")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FRegularRecordLayout::MaxSize * 10, /* NumEntries */ 10));
	}

	SECTION("EntrySize: FCustomRollbackRecordLayout::MaxSize-1, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FCustomRollbackRecordLayout::MaxSize - 1, /* NumEntries */ 32));
	}

	SECTION("EntrySize: FCustomRollbackRecordLayout::MaxSize, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FCustomRollbackRecordLayout::MaxSize, /* NumEntries */ 32));
	}

	SECTION("EntrySize: FCustomRollbackRecordLayout::MaxSize+1, NumEntries: 32")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FCustomRollbackRecordLayout::MaxSize + 1, /* NumEntries */ 32));
	}

	SECTION("EntrySize: FCustomRollbackRecordLayout::MaxSize*10, NumEntries: 10")
	{
		Check(FixedSize(/* EntrySize */ AutoRTFM::FWriteLog::FCustomRollbackRecordLayout::MaxSize * 10, /* NumEntries */ 10));
	}

	SECTION("EntrySize: random, NumEntries: 32")
	{
		Check(RandomSize(/* NumEntries */ 32, /* MaxSize */ 0x8000));
	}
}

TEST_CASE("FWriteLog.Reset")
{
	AutoRTFM::FWriteLog WriteLog;
	std::vector<std::byte> Data(256 * 1024);
	for (size_t I = 0; I < Data.size(); I++)
	{
		Data[I] = static_cast<std::byte>(I * 7);
	}

	auto PushEntries = [&]
	{
		// Large entries force the log to allocate heap blocks.
		for (size_t I = 0; I < 4; I++)
		{
			AutoRTFM::FWriteLogEntry Entry{};
			Entry.Data = Data.data();
			Entry.Size = Data.size();
			Entry.LogicalAddress = reinterpret_cast<std::byte*>(static_cast<uintptr_t>(0x1234000 + I * Data.size()));
			WriteLog.Push(Entry);
		}
	};

	const size_t InitialBytes = AutoRTFM::FMemoryStats::GetTotalBytesAllocated();

	SECTION("Reset when empty")
	{
		WriteLog.Reset();
		WriteLog.Reset();
		REQUIRE(WriteLog.IsEmpty());
		REQUIRE(WriteLog.TotalSize() == 0);
		REQUIRE(AutoRTFM::FMemoryStats::GetTotalBytesAllocated() == InitialBytes);
	}

	SECTION("Reset after heap blocks")
	{
		PushEntries();
		REQUIRE(AutoRTFM::FMemoryStats::GetTotalBytesAllocated() > InitialBytes);
		REQUIRE(WriteLog.TotalSize() == 4 * Data.size());

		WriteLog.Reset();
		REQUIRE(WriteLog.IsEmpty());
		REQUIRE(WriteLog.Num() == 0);
		REQUIRE(WriteLog.TotalSize() == 0);
		REQUIRE(AutoRTFM::FMemoryStats::GetTotalBytesAllocated() == InitialBytes);

		// Pushing after a Reset starts from scratch, and can be reset again.
		PushEntries();
		REQUIRE(!WriteLog.IsEmpty());
		REQUIRE(WriteLog.TotalSize() == 4 * Data.size());
		size_t TotalIterated = 0;
		for (AutoRTFM::FWriteLogEntry Entry : WriteLog)
		{
			TotalIterated += Entry.Size;
		}
		REQUIRE(TotalIterated == 4 * Data.size());

		WriteLog.Reset();
		REQUIRE(WriteLog.IsEmpty());
		REQUIRE(AutoRTFM::FMemoryStats::GetTotalBytesAllocated() == InitialBytes);
	}

	SECTION("Reset after small writes in the head block")
	{
		AutoRTFM::FWriteLogEntry Entry{};
		Entry.Data = Data.data();
		Entry.Size = 8;
		Entry.LogicalAddress = reinterpret_cast<std::byte*>(static_cast<uintptr_t>(0x1234000));
		WriteLog.Push(Entry);
		REQUIRE(!WriteLog.IsEmpty());
		WriteLog.Reset();
		REQUIRE(WriteLog.IsEmpty());
		REQUIRE(WriteLog.TotalSize() == 0);
		REQUIRE(AutoRTFM::FMemoryStats::GetTotalBytesAllocated() == InitialBytes);
		WriteLog.Push(Entry);
		REQUIRE(WriteLog.TotalSize() == 8);
	}
}

// RollbackWrite in CAPI.h promises that a CustomRollback write is only split at
// offsets from its start that are a multiple of 8 bytes. This test checks that
// the records FWriteLog produces keep that promise.
//
// The test pushes a random mix of regular writes of any size, which leave the
// blocks filled to arbitrary bytes, and slot-aligned CustomRollback writes. It
// checks the records of that log, and of a second log that the first log's
// records are pushed into, as happens when a nested transaction commits into
// its parent.
//
// The test also pins the implementation, which is stricter than the contract.
// Every CustomRollback record starts and ends at the start or end of a pushed
// write, or at a multiple of FCustomRollbackRecordLayout::MaxSize from the
// start of one. This catches a write cut where a block happens to fill up,
// even when the block fills at a multiple of 8 bytes.
TEST_CASE("FWriteLog.CustomRollbackRecordsAreNotCut")
{
	using AutoRTFM::EWriteFlags;
	constexpr size_t MaxSize = AutoRTFM::FWriteLog::FCustomRollbackRecordLayout::MaxSize;
	constexpr size_t SlotSize = 8;
	constexpr size_t MaxRegularSize = 64;
	constexpr size_t MaxCustomRollbackSlots = 3 * MaxSize / SlotSize + 5;

	std::mt19937 Rand(0x5eed);

	// The bytes that every write is copied from. Their values don't matter
	// here, because the FWriteLog test case checks the contents of records.
	std::vector<std::byte> Source(MaxCustomRollbackSlots * SlotSize);

	auto IsCustomRollback = [](EWriteFlags Flags)
	{
		return (Flags & EWriteFlags::CustomRollback) == EWriteFlags::CustomRollback;
	};

	// Returns a random size in [Min, Max].
	auto RandomSize = [&Rand](size_t Min, size_t Max)
	{
		return Min + static_cast<size_t>(Rand()) % (Max - Min + 1);
	};

	for (int Iteration = 0; Iteration < 50; Iteration++)
	{
		CATCH_CAPTURE(Iteration);

		AutoRTFM::FWriteLog Child;

		// Every address that may start or end a CustomRollback record.
		std::unordered_set<uintptr_t> CustomRollbackEdges;

		// Pushes Num random regular writes of 1..MaxRegularSize bytes to Log, at
		// addresses from *NextAddress.
		auto PushRegularWrites = [&](AutoRTFM::FWriteLog& Log, uintptr_t& NextAddress, size_t Num)
		{
			for (size_t I = 0; I < Num; I++)
			{
				AutoRTFM::FWriteLogEntry Entry{};
				Entry.LogicalAddress = reinterpret_cast<std::byte*>(NextAddress);
				Entry.Data = Source.data();
				Entry.Size = RandomSize(1, MaxRegularSize);
				Entry.Flags = (Rand() & 1) ? EWriteFlags::Default : EWriteFlags::NoSanitize;
				Log.Push(Entry);
				NextAddress += Entry.Size + (Rand() & 1);  // Sometimes adjacent, so that they coalesce.
			}
		};

		uintptr_t NextRegularAddress = 0x10000000;
		uintptr_t NextSlotAddress = 0x20000000;
		for (int Write = 0; Write < 400; Write++)
		{
			if (Rand() & 1)
			{
				PushRegularWrites(Child, NextRegularAddress, 1);
				continue;
			}

			// A CustomRollback write of whole slots. It is usually a few
			// slots, and sometimes more than MaxSize bytes.
			const size_t NumSlots = (Rand() % 16 == 0) ? RandomSize(1, MaxCustomRollbackSlots) : RandomSize(1, 4);

			AutoRTFM::FWriteLogEntry Entry{};
			Entry.LogicalAddress = reinterpret_cast<std::byte*>(NextSlotAddress);
			Entry.Data = Source.data();
			Entry.Size = NumSlots * SlotSize;
			// Different flags on adjacent writes stop them coalescing.
			Entry.Flags = (Rand() & 3) ? EWriteFlags::CustomRollback : (EWriteFlags::CustomRollback | EWriteFlags::CustomFlag0);
			Child.Push(Entry);

			for (size_t Offset = 0; Offset < Entry.Size; Offset += MaxSize)
			{
				CustomRollbackEdges.insert(NextSlotAddress + Offset);
			}
			CustomRollbackEdges.insert(NextSlotAddress + Entry.Size);

			NextSlotAddress += Entry.Size + ((Rand() & 1) ? 0 : SlotSize);  // Sometimes adjacent, so that they coalesce.
		}
		const size_t ExpectedTotalSize = Child.TotalSize();

		// Checks that every CustomRollback record in Log is whole slots, at most
		// MaxSize bytes, and starts and ends at an edge of a pushed write. Uses
		// ForEachBackward(), which is how FTransaction::Undo() visits records.
		auto CheckCustomRollbackRecords = [&](const AutoRTFM::FWriteLog& Log)
		{
			size_t NumRecords = 0;
			size_t NumCustomRollbackRecords = 0;
			Log.ForEachBackward(
				/* Regular */ [&](std::byte*, std::byte*, size_t) { NumRecords++; },
				/* CustomRollback */ [&](std::byte* LogicalAddress, std::byte*, size_t Size, EWriteFlags Flags)
				{
					NumRecords++;
					NumCustomRollbackRecords++;
					const uintptr_t Start = reinterpret_cast<uintptr_t>(LogicalAddress);
					CATCH_CAPTURE(Start, Size);
					REQUIRE(IsCustomRollback(Flags));
					REQUIRE(Size <= MaxSize);
					REQUIRE(Start % SlotSize == 0);
					REQUIRE(Size % SlotSize == 0);
					REQUIRE(CustomRollbackEdges.count(Start) == 1);
					REQUIRE(CustomRollbackEdges.count(Start + Size) == 1);
				});
			REQUIRE(NumRecords == Log.Num());
			REQUIRE(NumCustomRollbackRecords > 0);
		};

		// The records of the log the writes were pushed to.
		CheckCustomRollbackRecords(Child);

		// The records of a parent log that the child's records are pushed into.
		// Fill the parent's blocks to an arbitrary byte first, as the parent
		// transaction's own writes would.
		AutoRTFM::FWriteLog Parent;
		uintptr_t NextParentAddress = 0x30000000;
		const size_t NumParentWrites = RandomSize(0, 64);
		PushRegularWrites(Parent, NextParentAddress, NumParentWrites);
		const size_t ParentOwnSize = Parent.TotalSize();

		for (AutoRTFM::FWriteLogEntry Record : Child)
		{
			Parent.Push(Record);
		}

		REQUIRE(Parent.TotalSize() == ParentOwnSize + ExpectedTotalSize);
		CheckCustomRollbackRecords(Parent);
	}
}