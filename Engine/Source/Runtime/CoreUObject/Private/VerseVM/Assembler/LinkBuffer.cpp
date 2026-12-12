// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2012-2023 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "VerseVM/Assembler/LinkBuffer.h"

#if WITH_VERSE_VM_JIT

#include "VerseVM/Assembler/AssemblyComments.h"
#include "VerseVM/Assembler/Disassembler/Disassembler.h"
#include "VerseVM/Assembler/ExecutableAllocator.h"

namespace Verse
{

bool GVerseJITDumpDisassembly = false;

FLinkBuffer::FLinkBuffer(FMacroAssembler& MacroAssembler)
{
	LinkCode(MacroAssembler);
}

FLinkBuffer::FLinkBuffer(FMacroAssembler& MacroAssembler, FCodePtr Code, size_t Size)
	: StoredSize(Size)
	, bIsRewriting(true)
	, StoredCode(Code)
{
	LinkCode(MacroAssembler);
}

FCodeRef FLinkBuffer::FinalizeCode(const char* DebugName, bool bDumpDisassembly)
{
	PerformFinalization();

	checkSlow(bDidAllocate);
	FCodeRef Result = ExecutableMemory ? FCodeRef(ExecutableMemory.ToSharedRef()) : FCodeRef::CreateSelfManagedCodeRef(StoredCode);

	if (bDumpDisassembly)
	{
		uint8* ExecutableAddress = Result.Code().DataLocation<uint8*>();
		UE_LOGF(LogVerseVM, Display, "Generated JIT code for %s: [%p, %p) %" SIZE_T_FMT " bytes:", DebugName ? DebugName : "<unnamed>", ExecutableAddress, ExecutableAddress + Size(), Size());
		if (!TryToDisassemble(ExecutableAddress, Size(), TEXT("    ")))
		{
			UE_LOGF(LogVerseVM, Display, "    <disassembler not available in this build>");
		}
	}

	return Result;
}

#if PLATFORM_CPU_ARM_FAMILY
namespace
{
FORCEINLINE void RecordLinkOffsets(FAssemblerData& Storage, int32 RegionStart, int32 RegionEnd, int32 Offset)
{
	int32 Ptr = RegionStart / static_cast<int32>(sizeof(int32));
	const int32 End = RegionEnd / static_cast<int32>(sizeof(int32));
	int32* Offsets = reinterpret_cast<int32*>(Storage.Buffer());
	while (Ptr < End)
	{
		Offsets[Ptr++] = Offset;
	}
}
} // namespace
#endif

void FLinkBuffer::LinkCode(FMacroAssembler& MacroAssembler)
{
	Allocate(MacroAssembler);
	if (!bDidAllocate)
	{
		return;
	}
	checkSlow(Code());

#if PLATFORM_CPU_ARM_FAMILY
	const size_t InitialSize = MacroAssembler.Assembler.CodeSize();
	TArray<FARM64Assembler::LinkRecord>& JumpsToLink = MacroAssembler.jumpsToLink();
	AssemblerStorage = MacroAssembler.Assembler.Buffer().ReleaseAssemblerData();
	uint8* InData = AssemblerStorage.Buffer();
	uint8* CodeOutData = static_cast<uint8*>(Code());

	TArray<uint8> OutBuffer;
	OutBuffer.SetNumUninitialized(static_cast<int32>(StoredSize));
	uint8* OutData = OutBuffer.GetData();
	check(::Align(OutData, sizeof(uint32)) == OutData);
	check(::Align(CodeOutData, sizeof(uint32)) == CodeOutData);

	int32 ReadPtr = 0;
	int32 WritePtr = 0;
	const int32 JumpCount = JumpsToLink.Num();

	for (int32 i = 0; i < JumpCount; ++i)
	{
		FARM64Assembler::LinkRecord& LinkRecord = JumpsToLink[i];
		const int32 Offset = ReadPtr - WritePtr;
		checkSlow(!(Offset & 1));

		const size_t RegionSize = static_cast<size_t>(LinkRecord.from() - ReadPtr);
		const uint32* CopySource = reinterpret_cast<const uint32*>(InData + ReadPtr);
		const uint32* CopyEnd = reinterpret_cast<const uint32*>(InData + ReadPtr + RegionSize);
		uint32* CopyDst = reinterpret_cast<uint32*>(OutData + WritePtr);
		checkSlow(!(RegionSize % sizeof(uint32)));
		checkSlow(!(ReadPtr % static_cast<int32>(sizeof(uint32))));
		checkSlow(!(WritePtr % static_cast<int32>(sizeof(uint32))));
		while (CopySource != CopyEnd)
		{
			*CopyDst++ = *CopySource++;
		}
		RecordLinkOffsets(AssemblerStorage, ReadPtr, LinkRecord.from(), Offset);
		ReadPtr += static_cast<int32>(RegionSize);
		WritePtr += static_cast<int32>(RegionSize);

		const uint8* Target;
		const intptr_t To = LinkRecord.to(&MacroAssembler.Assembler);
		if (LinkRecord.isThunk())
		{
			Target = reinterpret_cast<const uint8*>(To);
		}
		else if (To >= LinkRecord.from())
		{
			Target = CodeOutData + To - Offset;
		}
		else
		{
			Target = CodeOutData + To - ExecutableOffsetFor(static_cast<int32>(To));
		}

		const FARM64Assembler::JumpLinkType JumpLinkType = FARM64Assembler::computeJumpType(LinkRecord, CodeOutData + WritePtr, Target);
		if (FARM64Assembler::canCompact(LinkRecord.type()))
		{
			const int32 Delta = FARM64Assembler::jumpSizeDelta(LinkRecord.type(), JumpLinkType);
			if (Delta)
			{
				WritePtr -= Delta;
				RecordLinkOffsets(AssemblerStorage, LinkRecord.from() - Delta, ReadPtr, ReadPtr - WritePtr);
			}
		}
		LinkRecord.setFrom(&MacroAssembler.Assembler, WritePtr);
	}

	{
		uint32* Dst = reinterpret_cast<uint32*>(OutData + WritePtr);
		const uint32* Src = reinterpret_cast<const uint32*>(InData + ReadPtr);
		const size_t Bytes = InitialSize - static_cast<size_t>(ReadPtr);
		check(!(reinterpret_cast<uintptr_t>(Dst) % sizeof(uint32)));
		check(!(reinterpret_cast<uintptr_t>(Src) % sizeof(uint32)));
		check(!(Bytes % sizeof(uint32)));
		for (size_t i = 0; i < Bytes; i += sizeof(uint32))
		{
			*Dst++ = *Src++;
		}
	}
	RecordLinkOffsets(AssemblerStorage, ReadPtr, static_cast<int32>(InitialSize), ReadPtr - WritePtr);

	for (int32 i = 0; i < JumpCount; ++i)
	{
		FARM64Assembler::LinkRecord& LinkRecord = JumpsToLink[i];
		uint8* Location = CodeOutData + LinkRecord.from();
		const intptr_t To = LinkRecord.to(&MacroAssembler.Assembler);
		uint8* Target = LinkRecord.isThunk() ? reinterpret_cast<uint8*>(To) : (CodeOutData + To - ExecutableOffsetFor(static_cast<int32>(To)));
		FARM64Assembler::link<JitMemcpyRepatch>(LinkRecord, OutData + LinkRecord.from(), Location, Target);
	}

	const size_t CompactSize = static_cast<size_t>(WritePtr) + InitialSize - static_cast<size_t>(ReadPtr);
	if (!ExecutableMemory)
	{
		FARM64Assembler::fillNops<JitMemcpyRepatch>(OutData + CompactSize, InitialSize - CompactSize);
	}
	else
	{
		StoredSize = CompactSize;
		ExecutableMemory->Shrink(StoredSize);
	}

	PerformJITMemcpy(CodeOutData, OutData, StoredSize);
	JumpsToLink.Reset();
#else
	{
		FScopedJITWriteScope WriteScope;
		FAssemblerBuffer& Buffer = MacroAssembler.Assembler.Buffer();
		PerformJITMemcpy(Code(), Buffer.Data(), Buffer.CodeSize());
	}
#endif

	LinkTasks = MoveTemp(MacroAssembler.LinkTasks);
	LateLinkTasks = MoveTemp(MacroAssembler.LateLinkTasks);

	LinkComments(MacroAssembler);
}

void FLinkBuffer::Allocate(FMacroAssembler& MacroAssembler)
{
	size_t InitialSize = MacroAssembler.Assembler.CodeSize();
	if (StoredCode)
	{
		V_DIE_IF_MSG(InitialSize > StoredSize, "Rewritten JIT code (%zu bytes) does not fit in the %zu byte block it replaces", InitialSize, StoredSize);
		MacroAssembler.EmitNops(StoredSize - InitialSize);
		bDidAllocate = true;
		return;
	}

	// Pad to the allocation granule with traps so falling off the end of a block is loud.
	while (InitialSize % FExecutableAllocator::AllocationGranule)
	{
		MacroAssembler.Breakpoint();
		InitialSize = MacroAssembler.Assembler.CodeSize();
	}

	ExecutableMemory = FExecutableAllocator::Get().Allocate(InitialSize);
	if (!ExecutableMemory)
	{
		return;
	}
	StoredCode = FCodePtr(ExecutableMemory->Start());
	StoredSize = InitialSize;
	bDidAllocate = true;
}

void FLinkBuffer::LinkComments(FMacroAssembler& MacroAssembler)
{
	if (MacroAssembler.Comments.IsEmpty() || !ExecutableMemory)
	{
		return;
	}

	FAssemblyCommentRegistry::FCommentMap Map;
	for (TPair<FLabel, FString>& Comment : MacroAssembler.Comments)
	{
		const uintptr_t Key = reinterpret_cast<uintptr_t>(LocationOf(Comment.Key).Get());
		if (FString* Existing = Map.Find(Key))
		{
			*Existing += TEXT("\n; ");
			*Existing += Comment.Value;
		}
		else
		{
			Map.Add(Key, MoveTemp(Comment.Value));
		}
	}
	MacroAssembler.Comments.Reset();

	FAssemblyCommentRegistry::Get().RegisterCodeRange(ExecutableMemory->Start(), ExecutableMemory->End(), MoveTemp(Map));
}

void FLinkBuffer::PerformFinalization()
{
	{
		FScopedJITWriteScope WriteScope;
		for (TFunction<void(FLinkBuffer&)>& Task : LinkTasks)
		{
			Task(*this);
		}
		for (TFunction<void(FLinkBuffer&)>& Task : LateLinkTasks)
		{
			Task(*this);
		}
	}

#if DO_GUARD_SLOW
	checkSlow(!bCompleted);
	checkSlow(IsValid());
	bCompleted = true;
#endif

	FMacroAssembler::CacheFlush(Code(), Size());
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
