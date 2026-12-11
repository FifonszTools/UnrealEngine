// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "VerseVM/VVMWriteBarrier.h"
#include "VerseVM/Inline/VVMWriteBarrierInline.h"

#include "AutoRTFM.h"
#include "HAL/Platform.h"
#include "VerseVM/VVMCell.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMFrame.h"
#include "VerseVM/VVMLog.h"
#include <cstdint>

namespace Verse
{

void RollbackAutoRTFMWrite(void* LogicalAddress, const void* Data, size_t Size, autortfm_write_flags Flags)
{
	using Word = uintptr_t;
	static_assert(sizeof(TWriteBarrier<VValue>) == sizeof(Word));
	static_assert(sizeof(VFramePtr) == sizeof(Word));
	constexpr size_t WordSize = sizeof(Word);

	FAccessContextPromise Context;

	// Every CustomRollback write the VM records is a single pointer-sized slot,
	// at an address aligned to the slot size (see AutoRTFMWriteFlagsFor and
	// FAccessContext::WriteTransactionally). AutoRTFM only splits a write at
	// offsets from its start that are a multiple of 8 bytes (see RollbackWrite
	// in AutoRTFM/CAPI.h), so every call covers whole, aligned slots.
	V_DIE_UNLESS((reinterpret_cast<uintptr_t>(LogicalAddress) & (WordSize - 1)) == 0);
	V_DIE_UNLESS((Size & (WordSize - 1)) == 0);

	Word* const Target = reinterpret_cast<Word*>(LogicalAddress);
	size_t const Count = Size / sizeof(Word);
	for (size_t I = 0; I < Count; I++)
	{
		std::byte const* const Source = reinterpret_cast<const std::byte*>(Data) + sizeof(Word) * I;
		uintptr_t Value = FPlatformMemory::ReadUnaligned<Word>(Source);
		switch (static_cast<AutoRTFM::EWriteFlags>(Flags & ~autortfm_write_no_sanitize))
		{
			case AutoRTFMWriteFlagsFor<VValue>:
			{
				TWriteBarrier<VValue>* ValueSlot = reinterpret_cast<TWriteBarrier<VValue>*>(&Target[I]);
				ValueSlot->Set(Context, VValue::Decode(Value));
				break;
			}
			case AutoRTFMWriteFlagsFor<TAux<void>>:
			{
				TWriteBarrier<TAux<void>>* AuxSlot = reinterpret_cast<TWriteBarrier<TAux<void>>*>(&Target[I]);
				AuxSlot->Set(Context, TAux<void>(BitCast<void*>(Value)));
				break;
			}
			case AutoRTFMWriteFlagsFor<VCell*>:
			{
				TWriteBarrier<VCell>* ValueSlot = reinterpret_cast<TWriteBarrier<VCell>*>(&Target[I]);
				ValueSlot->Set(Context, BitCast<VCell*>(Value));
				break;
			}
			case AutoRTFMWriteFlagsFor<VFrame*>:
			{
				VFramePtr* FrameSlot = reinterpret_cast<VFramePtr*>(&Target[I]);
				FrameSlot->Set(Context, BitCast<VFrame*>(Value));
				break;
			}
			default:
				V_DIE("unhandled AutoRTFM::EWriteFlags for HandleAutoRTFMCustomRollback");
				break;
		}
	}
}

} // namespace Verse
#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)
