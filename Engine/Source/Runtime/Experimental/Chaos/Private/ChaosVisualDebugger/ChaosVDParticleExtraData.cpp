// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"

#include "ChaosVisualDebugger/ChaosVDMemWriterReader.h"
#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "Logging/LogMacros.h"
#include "Serialization/MemoryReader.h"
#include "UObject/Class.h"

DEFINE_LOG_CATEGORY_STATIC(LogChaosVDParticleExtraData, Log, All);

namespace Chaos::VisualDebugger
{
	FStringView FChaosVDParticleExtraData::WrapperTypeName = TEXT("FChaosVDParticleExtraData");

	/** Bytes written by WriteStruct. Recordings that predate it hold another value here, and their bytes are dropped on load. */
	static constexpr uint8 TracedStructFormat = 2;

	bool FChaosVDExtraDataStructEntry::Serialize(FArchive& Ar)
	{
		Ar << StructTypePath;

		uint8 Format = TracedStructFormat;
		Ar << Format;

		if (Ar.IsLoading())
		{
			// Read the size by hand: TArray would allocate any size a recording claims.
			int32 NumBytes = 0;
			Ar << NumBytes;
			if (Ar.IsError() || NumBytes < 0 || NumBytes > Ar.TotalSize() - Ar.Tell())
			{
				Ar.SetError();
				return false;
			}
			Bytes.SetNumUninitialized(NumBytes);
			Ar.Serialize(Bytes.GetData(), NumBytes);

			if (Format != TracedStructFormat)
			{
				StructTypePath = NAME_None;
				Bytes.Empty();
			}
		}
		else
		{
			Ar << Bytes;
		}

		return !Ar.IsError();
	}

	void FChaosVDExtraDataStructEntry::SerializeFrom(const UScriptStruct& Struct, const void* Data, const TSharedRef<FChaosVDSerializableNameTable>& NameTable)
	{
		StructTypePath = GetTracedStructPath(Struct);
		FChaosVDMemoryWriter Writer(Bytes, NameTable);
		WriteStruct(Writer, Struct, Data);
	}

	const UScriptStruct* FChaosVDExtraDataStructEntry::FindStructType() const
	{
		FMemoryReader Reader(Bytes);
		return FindRecordedStructType(StructTypePath, Reader);
	}

	bool FChaosVDExtraDataStructEntry::ReadInto(const UScriptStruct& Struct, void* Data, const TSharedRef<FChaosVDSerializableNameTable>& NameTable) const
	{
		FChaosVDMemoryReader Reader(Bytes, NameTable);
		return ReadStruct(Reader, Struct, Data) && Reader.Tell() == Bytes.Num();
	}

	void FChaosVDExtraDataCategory::AddEntry(UScriptStruct* Struct, const void* Data)
	{
#if WITH_CHAOS_VISUAL_DEBUGGER
		if (Struct && Data)
		{
			Entries.AddDefaulted_GetRef().SerializeFrom(*Struct, Data, FChaosVisualDebuggerTrace::GetNameTableInstance());
		}
#endif
	}

	bool FChaosVDExtraDataCategory::Serialize(FArchive& Ar)
	{
		Ar << CategoryName;
		Ar << SourceChannelId;

		int32 NumEntries = Entries.Num();
		Ar << NumEntries;
		if (Ar.IsLoading())
		{
			constexpr int32 MaxExpectedEntries = 256;
			if (NumEntries < 0 || NumEntries > MaxExpectedEntries)
			{
				UE_LOGF(LogChaosVDParticleExtraData, Warning,
					"FChaosVDExtraDataCategory::Serialize - Invalid NumEntries (%d) for category '%ls', expected 0..%d. Data may be corrupt.",
					NumEntries, *CategoryName.ToString(), MaxExpectedEntries);
				Ar.SetError();
				return false;
			}
			Entries.SetNum(NumEntries);
		}
		for (FChaosVDExtraDataStructEntry& Entry : Entries)
		{
			Entry.Serialize(Ar);
		}
		return !Ar.IsError();
	}

	bool FChaosVDParticleExtraData::Serialize(FArchive& Ar)
	{
		Ar << SolverID;
		Ar << ParticleID;

		int32 NumCategories = Categories.Num();
		Ar << NumCategories;
		if (Ar.IsLoading())
		{
			constexpr int32 MaxExpectedCategories = 256;
			if (NumCategories < 0 || NumCategories > MaxExpectedCategories)
			{
				UE_LOGF(LogChaosVDParticleExtraData, Warning,
					"FChaosVDParticleExtraData::Serialize - Invalid NumCategories (%d), expected 0..%d. Data may be corrupt.",
					NumCategories, MaxExpectedCategories);
				Ar.SetError();
				return false;
			}
			Categories.SetNum(NumCategories);
		}
		for (FChaosVDExtraDataCategory& Category : Categories)
		{
			Category.Serialize(Ar);
		}
		return !Ar.IsError();
	}

	void TraceChaosVDParticleExtraData(int32 SolverID, int32 ParticleID, FChaosVDParticleExtraData& InExtraData)
	{
#if WITH_CHAOS_VISUAL_DEBUGGER
		if (!FChaosVisualDebuggerTrace::IsTracing())
		{
			return;
		}

		InExtraData.SolverID = SolverID;
		InExtraData.ParticleID = ParticleID;

		TArray<uint8> Buffer;
		const TSharedRef<FChaosVDSerializableNameTable> NameTable = FChaosVisualDebuggerTrace::GetNameTableInstance();
		FChaosVDMemoryWriter Writer(Buffer, NameTable);

		InExtraData.Serialize(Writer);

		FChaosVisualDebuggerTrace::TraceBinaryData(Buffer, FChaosVDParticleExtraData::WrapperTypeName);
#endif
	}
}
