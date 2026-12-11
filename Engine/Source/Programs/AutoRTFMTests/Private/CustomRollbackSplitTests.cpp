// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Tests the autortfm_extern_api::RollbackWrite contract in CAPI.h when
// CustomRollback writes from nested transactions are committed into their
// parents. The contract says that a write is only split at offsets from its
// start that are a multiple of 8 bytes, so every call covers whole 8-byte
// slots.
//
//   Outer
//   ├── MiddleA        Pads its write log, then InnerA commits into it.
//   │   └── InnerA     Writes Slots[0] and Slots[1] as one 16-byte record.
//   └── MiddleB        Pads its write log by the same amount, then InnerB
//       │              commits into it.
//       └── InnerB     Writes Slots[0] as one 8-byte record.
//
// The padding makes the inner records land at the same byte of a block in
// each middle transaction's write log. If a record were cut where the block
// fills up, both cuts would be at the same byte inside Slots[0]. Outer's write
// log deduplicates writes to the same address, so it would keep a piece of
// Slots[0] from one middle transaction and drop the matching piece from the
// other. A rollback would then see half of Slots[0].
//
// The test sweeps the padding size so that, for some size, the block fills up
// inside a slot. This keeps the test independent of the size of the write
// log's inline head block and of any incidental records.

#include "AutoRTFM.h"
#include "AutoRTFMTestUtils.h"
#include "Catch2Includes.h"
#include "ExternAPI.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{

constexpr size_t SlotSize = 8;
constexpr AutoRTFM::EWriteFlags SlotFlags = AutoRTFM::EWriteFlags::CustomRollback;

// A RollbackWrite callback that checks that every call covers whole, aligned
// slots. Every CustomRollback write in this test is one aligned slot, so a
// call that starts or ends inside a slot means a write was cut. Restores the
// bytes with memcpy so that the test can also check the memory afterwards.
struct FSlotRollbackChecker
{
	// Number of RollbackWrite calls observed.
	size_t NumCalls = 0;
	// Number of calls that did not have the CustomRollback flag.
	size_t NumCallsWithoutCustomRollbackFlag = 0;
	// Number of calls that did not start on a slot boundary.
	size_t NumMisalignedStarts = 0;
	// Number of calls that were not a whole number of slots.
	size_t NumPartialSlots = 0;

	// The first call that failed a check, for diagnostics.
	uintptr_t FirstFailedCallAddress = 0;
	size_t FirstFailedCallSize = 0;

	AUTORTFM_DISABLE void OnRollbackWrite(void* LogicalAddress, const void* Data, size_t Size, autortfm_write_flags Flags)
	{
		NumCalls++;
		if ((Flags & autortfm_write_custom_rollback) == 0)
		{
			NumCallsWithoutCustomRollbackFlag++;
		}

		const uintptr_t Address = reinterpret_cast<uintptr_t>(LogicalAddress);
		const bool bMisalignedStart = (Address % SlotSize) != 0;
		const bool bPartialSlot = (Size % SlotSize) != 0;
		if ((bMisalignedStart || bPartialSlot) && NumMisalignedStarts + NumPartialSlots == 0)
		{
			FirstFailedCallAddress = Address;
			FirstFailedCallSize = Size;
		}
		NumMisalignedStarts += bMisalignedStart ? 1 : 0;
		NumPartialSlots += bPartialSlot ? 1 : 0;

		memcpy(LogicalAddress, Data, Size);
	}
};

FSlotRollbackChecker* GChecker = nullptr;

AUTORTFM_DISABLE void CheckedRollbackWrite(void* Address, const void* Value, size_t Size, autortfm_write_flags Flags)
{
	GChecker->OnRollbackWrite(Address, Value, Size, Flags);
}

// Installs CheckedRollbackWrite() as AutoRTFM's RollbackWrite callback for the
// lifetime of the object, restoring the previous callback on destruction.
class FScopedCheckedRollbackWrite final
{
public:
	explicit FScopedCheckedRollbackWrite(FSlotRollbackChecker& Checker)
		: PrevRollbackWrite(AutoRTFM::GExternAPI.RollbackWrite)
		, PrevChecker(GChecker)
	{
		GChecker = &Checker;
		AutoRTFM::GExternAPI.RollbackWrite = CheckedRollbackWrite;
	}

	~FScopedCheckedRollbackWrite()
	{
		AutoRTFM::GExternAPI.RollbackWrite = PrevRollbackWrite;
		GChecker = PrevChecker;
	}

	FScopedCheckedRollbackWrite(const FScopedCheckedRollbackWrite&) = delete;
	FScopedCheckedRollbackWrite& operator=(const FScopedCheckedRollbackWrite&) = delete;

private:
	decltype(autortfm_extern_api::RollbackWrite) PrevRollbackWrite;
	FSlotRollbackChecker* PrevChecker;
};

// Values written by each transaction. Every byte differs so that a slot built
// from the wrong pieces is visible.
constexpr uint64_t OriginalSlot0 = 0x0101010101010101ull;
constexpr uint64_t OriginalSlot1 = 0x0202020202020202ull;
constexpr uint64_t InnerASlot0 = 0xA0A1A2A3A4A5A6A7ull;
constexpr uint64_t InnerASlot1 = 0xB0B1B2B3B4B5B6B7ull;
constexpr uint64_t InnerBSlot0 = 0xC0C1C2C3C4C5C6C7ull;

// Records an open write of Size bytes at Address with Flags, then fills it with Fill.
AUTORTFM_DISABLE void RecordAndFill(void* Address, size_t Size, AutoRTFM::EWriteFlags Flags, std::byte Fill)
{
	AutoRTFM::RecordOpenWrite(Address, Size, Flags);
	memset(Address, static_cast<int>(Fill), Size);
}

// Records an open CustomRollback write of the 8-byte slot, as TWriteBarrier::SetTransactionally does.
AUTORTFM_DISABLE void SetSlot(uint64_t& Slot, uint64_t Value)
{
	AutoRTFM::RecordOpenWrite(&Slot, sizeof(Slot), SlotFlags);
	Slot = Value;
}

enum class EOutcome
{
	Commit,
	Abort,
};

// Runs the Outer / Middle{A,B} / Inner{A,B} nest described at the top of this
// file. Pad must be at least PadSize bytes, and Slots must be two 8-byte-aligned
// words. Both are heap memory allocated outside the transaction, so that their
// writes are recorded.
AutoRTFM::ETransactionResult RunNest(
	std::byte* Pad, size_t PadSize, uint64_t* Slots, EOutcome MiddleBOutcome, EOutcome OuterOutcome)
{
	return AutoRTFM::Transact([&]  // Outer
	{
		AutoRTFM::Transact([&]  // MiddleA
		{
			AutoRTFM::Open([&] { RecordAndFill(Pad, PadSize, AutoRTFM::EWriteFlags::Default, std::byte{0xAA}); });
			AutoRTFM::Transact([&]  // InnerA
			{
				AutoRTFM::Open([&]
				{
					// Two adjacent slot writes coalesce into one 16-byte record.
					SetSlot(Slots[0], InnerASlot0);
					SetSlot(Slots[1], InnerASlot1);
				});
			});
		});

		AutoRTFM::Transact([&]  // MiddleB
		{
			AutoRTFM::Open([&] { RecordAndFill(Pad, PadSize, AutoRTFM::EWriteFlags::Default, std::byte{0xBB}); });
			AutoRTFM::Transact([&]  // InnerB
			{
				AutoRTFM::Open([&] { SetSlot(Slots[0], InnerBSlot0); });
			});

			if (MiddleBOutcome == EOutcome::Abort)
			{
				AutoRTFM::AbortTransaction();
			}
		});

		if (OuterOutcome == EOutcome::Abort)
		{
			AutoRTFM::AbortTransaction();
		}
	});
}

// Returns true if all Size bytes at Data equal Value.
bool IsFilledWith(const std::byte* Data, size_t Size, std::byte Value)
{
	return std::all_of(Data, Data + Size, [Value](std::byte B) { return B == Value; });
}

// Large enough that, for some pad size, the inner commits would be cut inside
// a slot, whatever the size of the write log's inline head block.
constexpr size_t MaxPadSize = 512;

}  // anonymous namespace

TEST_CASE("CustomRollback.SplitNestedCommit")
{
	AUTORTFM_SCOPED_DISABLE_RETRY();

	std::vector<std::byte> Pad(MaxPadSize);
	std::unique_ptr<uint64_t[]> Slots(new uint64_t[2]);
	REQUIRE((reinterpret_cast<uintptr_t>(Slots.get()) % SlotSize) == 0);

	// Runs the nest for every pad size, and checks that every RollbackWrite
	// call covered whole slots and that memory ends up as expected.
	auto Sweep = [&](EOutcome MiddleBOutcome, EOutcome OuterOutcome,
					 uint64_t ExpectedSlot0, uint64_t ExpectedSlot1, std::byte ExpectedPad)
	{
		const AutoRTFM::ETransactionResult ExpectedResult = OuterOutcome == EOutcome::Abort
			? AutoRTFM::ETransactionResult::AbortedByRequest
			: AutoRTFM::ETransactionResult::Committed;
		const bool bExpectRollback = MiddleBOutcome == EOutcome::Abort || OuterOutcome == EOutcome::Abort;

		for (size_t PadSize = 1; PadSize <= MaxPadSize; PadSize++)
		{
			CATCH_CAPTURE(PadSize);
			memset(Pad.data(), 0, Pad.size());
			Slots[0] = OriginalSlot0;
			Slots[1] = OriginalSlot1;

			FSlotRollbackChecker Checker;
			{
				FScopedCheckedRollbackWrite ScopedRollbackWrite(Checker);
				REQUIRE(RunNest(Pad.data(), PadSize, Slots.get(), MiddleBOutcome, OuterOutcome) == ExpectedResult);
			}

			// The slot writes were all CustomRollback, so any rollback of them
			// must have gone through the callback.
			REQUIRE((Checker.NumCalls > 0) == bExpectRollback);
			REQUIRE(Checker.NumCallsWithoutCustomRollbackFlag == 0);

			CATCH_CAPTURE(reinterpret_cast<uintptr_t>(Slots.get()), Checker.FirstFailedCallAddress, Checker.FirstFailedCallSize);
			REQUIRE(Checker.NumMisalignedStarts == 0);
			REQUIRE(Checker.NumPartialSlots == 0);

			REQUIRE(Slots[0] == ExpectedSlot0);
			REQUIRE(Slots[1] == ExpectedSlot1);
			REQUIRE(IsFilledWith(Pad.data(), PadSize, ExpectedPad));
		}
	};

	// Both middle transactions commit, then Outer aborts. Outer's rollback sees
	// the records that both middle transactions committed into it.
	SECTION("Outer aborts")
	{
		Sweep(EOutcome::Commit, EOutcome::Abort, OriginalSlot0, OriginalSlot1, std::byte{0});
	}

	// MiddleB aborts on its own after InnerB committed into it, then Outer
	// aborts too.
	SECTION("Middle aborts, then outer aborts")
	{
		Sweep(EOutcome::Abort, EOutcome::Abort, OriginalSlot0, OriginalSlot1, std::byte{0});
	}

	// MiddleB aborts on its own and Outer commits. MiddleB's rollback restores
	// Slots[0] to InnerA's value.
	SECTION("Middle aborts, outer commits")
	{
		Sweep(EOutcome::Abort, EOutcome::Commit, InnerASlot0, InnerASlot1, std::byte{0xAA});
	}

	// Everything commits. No rollback happens and every write persists.
	SECTION("Everything commits")
	{
		Sweep(EOutcome::Commit, EOutcome::Commit, InnerBSlot0, InnerASlot1, std::byte{0xBB});
	}
}
