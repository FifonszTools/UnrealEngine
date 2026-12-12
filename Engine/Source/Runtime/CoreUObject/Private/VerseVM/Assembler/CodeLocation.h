// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2009-2022 Apple Inc. All rights reserved.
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

#pragma once

#include "VerseVM/Assembler/JITCommon.h"

#if WITH_VERSE_VM_JIT

#include "VerseVM/Assembler/MacroAssemblerCodeRef.h"

namespace Verse
{

enum class ENearCallMode : uint8
{
	Regular,
	Tail
};

class FCodeLocationInstruction;
class FCodeLocationLabel;
class FCodeLocationJump;
class FCodeLocationCall;
class FCodeLocationNearCall;
class FCodeLocationDataLabelCompact;
class FCodeLocationDataLabel32;
class FCodeLocationDataLabelPtr;
class FCodeLocationConvertibleLoad;

// The FCodeLocation* types are thin wrappers around FCodePtr that exist only to give linking and
// patching type safety. The *AtOffset methods rediscover a neighbouring location from one that
// was retained, so a patch site only needs to remember a single pointer.
class FCodeLocationCommon : public FCodePtr
{
public:
	FCodeLocationInstruction InstructionAtOffset(int32 Offset);
	FCodeLocationLabel LabelAtOffset(int32 Offset);
	FCodeLocationJump JumpAtOffset(int32 Offset);
	FCodeLocationCall CallAtOffset(int32 Offset);
	FCodeLocationNearCall NearCallAtOffset(int32 Offset, ENearCallMode CallMode);
	FCodeLocationDataLabelPtr DataLabelPtrAtOffset(int32 Offset);
	FCodeLocationDataLabel32 DataLabel32AtOffset(int32 Offset);
	FCodeLocationDataLabelCompact DataLabelCompactAtOffset(int32 Offset);
	FCodeLocationConvertibleLoad ConvertibleLoadAtOffset(int32 Offset);

protected:
	FCodeLocationCommon() = default;

	explicit FCodeLocationCommon(FCodePtr Location)
		: FCodePtr(Location)
	{
	}
};

class FCodeLocationInstruction : public FCodeLocationCommon
{
public:
	FCodeLocationInstruction() = default;
	explicit FCodeLocationInstruction(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationInstruction(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

class FCodeLocationLabel : public FCodeLocationCommon
{
public:
	FCodeLocationLabel() = default;
	explicit FCodeLocationLabel(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationLabel(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

class FCodeLocationJump : public FCodeLocationCommon
{
public:
	FCodeLocationJump() = default;
	explicit FCodeLocationJump(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationJump(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

class FCodeLocationCall : public FCodeLocationCommon
{
public:
	FCodeLocationCall() = default;
	explicit FCodeLocationCall(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationCall(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

class FCodeLocationNearCall : public FCodeLocationCommon
{
public:
	FCodeLocationNearCall() = default;
	explicit FCodeLocationNearCall(FCodePtr Location, ENearCallMode InCallMode)
		: FCodeLocationCommon(Location)
		, StoredCallMode(InCallMode)
	{
	}
	explicit FCodeLocationNearCall(void* Location, ENearCallMode InCallMode)
		: FCodeLocationCommon(FCodePtr(Location))
		, StoredCallMode(InCallMode)
	{
	}

	ENearCallMode CallMode() const { return StoredCallMode; }

private:
	ENearCallMode StoredCallMode = ENearCallMode::Regular;
};

class FCodeLocationDataLabel32 : public FCodeLocationCommon
{
public:
	FCodeLocationDataLabel32() = default;
	explicit FCodeLocationDataLabel32(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationDataLabel32(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

class FCodeLocationDataLabelCompact : public FCodeLocationCommon
{
public:
	FCodeLocationDataLabelCompact() = default;
	explicit FCodeLocationDataLabelCompact(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationDataLabelCompact(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

class FCodeLocationDataLabelPtr : public FCodeLocationCommon
{
public:
	FCodeLocationDataLabelPtr() = default;
	explicit FCodeLocationDataLabelPtr(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationDataLabelPtr(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

class FCodeLocationConvertibleLoad : public FCodeLocationCommon
{
public:
	FCodeLocationConvertibleLoad() = default;
	explicit FCodeLocationConvertibleLoad(FCodePtr Location)
		: FCodeLocationCommon(Location)
	{
	}
	explicit FCodeLocationConvertibleLoad(void* Location)
		: FCodeLocationCommon(FCodePtr(Location))
	{
	}
};

inline FCodeLocationInstruction FCodeLocationCommon::InstructionAtOffset(int32 Offset)
{
	return FCodeLocationInstruction(DataLocation<uint8*>() + Offset);
}

inline FCodeLocationLabel FCodeLocationCommon::LabelAtOffset(int32 Offset)
{
	return FCodeLocationLabel(DataLocation<uint8*>() + Offset);
}

inline FCodeLocationJump FCodeLocationCommon::JumpAtOffset(int32 Offset)
{
	return FCodeLocationJump(DataLocation<uint8*>() + Offset);
}

inline FCodeLocationCall FCodeLocationCommon::CallAtOffset(int32 Offset)
{
	return FCodeLocationCall(DataLocation<uint8*>() + Offset);
}

inline FCodeLocationNearCall FCodeLocationCommon::NearCallAtOffset(int32 Offset, ENearCallMode CallMode)
{
	return FCodeLocationNearCall(DataLocation<uint8*>() + Offset, CallMode);
}

inline FCodeLocationDataLabelPtr FCodeLocationCommon::DataLabelPtrAtOffset(int32 Offset)
{
	return FCodeLocationDataLabelPtr(DataLocation<uint8*>() + Offset);
}

inline FCodeLocationDataLabel32 FCodeLocationCommon::DataLabel32AtOffset(int32 Offset)
{
	return FCodeLocationDataLabel32(DataLocation<uint8*>() + Offset);
}

inline FCodeLocationDataLabelCompact FCodeLocationCommon::DataLabelCompactAtOffset(int32 Offset)
{
	return FCodeLocationDataLabelCompact(DataLocation<uint8*>() + Offset);
}

inline FCodeLocationConvertibleLoad FCodeLocationCommon::ConvertibleLoadAtOffset(int32 Offset)
{
	return FCodeLocationConvertibleLoad(DataLocation<uint8*>() + Offset);
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
