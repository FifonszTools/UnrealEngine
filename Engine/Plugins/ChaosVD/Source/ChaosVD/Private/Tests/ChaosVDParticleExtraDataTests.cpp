// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVDTracedStructTestTypes.h"

#include "ChaosVisualDebugger/ChaosVDMemWriterReader.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "ChaosVisualDebugger/ChaosVDSerializedNameTable.h"
#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "UObject/StructOnScope.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_CHAOS_VISUAL_DEBUGGER

namespace Chaos::VisualDebugger::ExtraDataTests
{
	/**
	 * A payload of two FChaosVDExtraDataTestRecord entries, the description of the struct and the names they use, as a
	 * recording made on 2026-12-09 holds them. Kept as bytes so that a later change to the format, or to the struct, still has
	 * to read recordings made before it. Never regenerate them: add a new frozen recording next to them instead.
	 */
	const uint8 FrozenPayload[] =
	{
		0x03, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x21, 0x52, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x93, 0xC8, 0x34, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x98, 0xC8, 0x34, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x7D, 0x00, 0x00, 0x00, 0xDB, 0xCF, 0xD4,
		0x22, 0x0B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x40, 0x01, 0x02, 0x96, 0xC8, 0x34, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09,
		0x00, 0x00, 0x00, 0x52, 0x65, 0x63, 0x6F, 0x72, 0x64, 0x20, 0x31, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x40, 0x65, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x50, 0x61, 0x72, 0x74,
		0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x59, 0x4A, 0x03,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3E, 0x85, 0x4B, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x01, 0x00, 0x00,
		0x18, 0x41, 0x98, 0xC8, 0x34, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x79, 0x00, 0x00, 0x00, 0xDB, 0xCF, 0xD4, 0x22, 0x0C, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0x40, 0x00, 0x01, 0x10, 0x03, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x52, 0x65, 0x63,
		0x6F, 0x72, 0x64, 0x20, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x40, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x18, 0x40, 0x66, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x50, 0x61, 0x72, 0x74, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02,
		0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x59, 0x4A, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x3F, 0x85, 0x4B, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F, 0x00,
	};

	const uint8 FrozenDescription[] =
	{
		0xDB, 0xCF, 0xD4, 0x22, 0x0B, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x43, 0x6F, 0x75, 0x6E, 0x74, 0x00, 0x06, 0x00, 0x00, 0x00, 0x69, 0x6E,
		0x74, 0x33, 0x32, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x53, 0x70, 0x65, 0x65, 0x64, 0x00,
		0x07, 0x00, 0x00, 0x00, 0x64, 0x6F, 0x75, 0x62, 0x6C, 0x65, 0x00, 0x03, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00,
		0x00, 0x62, 0x41, 0x63, 0x74, 0x69, 0x76, 0x65, 0x00, 0x05, 0x00, 0x00, 0x00, 0x62, 0x6F, 0x6F, 0x6C, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x4D, 0x6F, 0x64, 0x65, 0x00, 0x1D, 0x00, 0x00, 0x00, 0x45, 0x43, 0x68, 0x61, 0x6F, 0x73, 0x56,
		0x44, 0x54, 0x72, 0x61, 0x63, 0x65, 0x64, 0x53, 0x74, 0x72, 0x75, 0x63, 0x74, 0x54, 0x65, 0x73, 0x74, 0x45, 0x6E, 0x75, 0x6D, 0x00, 0x04, 0x01,
		0x2D, 0x00, 0x00, 0x00, 0x2F, 0x53, 0x63, 0x72, 0x69, 0x70, 0x74, 0x2F, 0x43, 0x68, 0x61, 0x6F, 0x73, 0x56, 0x44, 0x2E, 0x45, 0x43, 0x68, 0x61,
		0x6F, 0x73, 0x56, 0x44, 0x54, 0x72, 0x61, 0x63, 0x65, 0x64, 0x53, 0x74, 0x72, 0x75, 0x63, 0x74, 0x54, 0x65, 0x73, 0x74, 0x45, 0x6E, 0x75, 0x6D,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x54, 0x61, 0x67, 0x00, 0x06, 0x00, 0x00, 0x00, 0x46, 0x4E, 0x61, 0x6D, 0x65, 0x00, 0x05,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x4C, 0x61, 0x62, 0x65, 0x6C, 0x00, 0x08, 0x00, 0x00, 0x00, 0x46,
		0x53, 0x74, 0x72, 0x69, 0x6E, 0x67, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x4C, 0x6F, 0x63,
		0x61, 0x74, 0x69, 0x6F, 0x6E, 0x00, 0x08, 0x00, 0x00, 0x00, 0x46, 0x56, 0x65, 0x63, 0x74, 0x6F, 0x72, 0x00, 0x07, 0x00, 0x1B, 0x00, 0x00, 0x00,
		0x2F, 0x53, 0x63, 0x72, 0x69, 0x70, 0x74, 0x2F, 0x43, 0x6F, 0x72, 0x65, 0x55, 0x4F, 0x62, 0x6A, 0x65, 0x63, 0x74, 0x2E, 0x56, 0x65, 0x63, 0x74,
		0x6F, 0x72, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x58, 0x00, 0x07, 0x00, 0x00, 0x00, 0x64, 0x6F, 0x75, 0x62, 0x6C, 0x65, 0x00,
		0x03, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x59, 0x00, 0x07, 0x00, 0x00, 0x00, 0x64, 0x6F, 0x75, 0x62,
		0x6C, 0x65, 0x00, 0x03, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x5A, 0x00, 0x07, 0x00, 0x00, 0x00, 0x64,
		0x6F, 0x75, 0x62, 0x6C, 0x65, 0x00, 0x03, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x50, 0x61, 0x72, 0x74,
		0x00, 0x20, 0x00, 0x00, 0x00, 0x46, 0x43, 0x68, 0x61, 0x6F, 0x73, 0x56, 0x44, 0x45, 0x78, 0x74, 0x72, 0x61, 0x44, 0x61, 0x74, 0x61, 0x54, 0x65,
		0x73, 0x74, 0x52, 0x65, 0x63, 0x6F, 0x72, 0x64, 0x50, 0x61, 0x72, 0x74, 0x00, 0x07, 0x00, 0x2F, 0x00, 0x00, 0x00, 0x2F, 0x53, 0x63, 0x72, 0x69,
		0x70, 0x74, 0x2F, 0x43, 0x68, 0x61, 0x6F, 0x73, 0x56, 0x44, 0x2E, 0x43, 0x68, 0x61, 0x6F, 0x73, 0x56, 0x44, 0x45, 0x78, 0x74, 0x72, 0x61, 0x44,
		0x61, 0x74, 0x61, 0x54, 0x65, 0x73, 0x74, 0x52, 0x65, 0x63, 0x6F, 0x72, 0x64, 0x50, 0x61, 0x72, 0x74, 0x00, 0x02, 0x00, 0x00, 0x00, 0x06, 0x00,
		0x00, 0x00, 0x43, 0x6F, 0x75, 0x6E, 0x74, 0x00, 0x06, 0x00, 0x00, 0x00, 0x69, 0x6E, 0x74, 0x33, 0x32, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x4C, 0x61, 0x62, 0x65, 0x6C, 0x00, 0x08, 0x00, 0x00, 0x00, 0x46, 0x53, 0x74, 0x72, 0x69, 0x6E,
		0x67, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x49, 0x64, 0x73, 0x00, 0x07, 0x00, 0x00, 0x00,
		0x54, 0x41, 0x72, 0x72, 0x61, 0x79, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x49, 0x64, 0x73,
		0x00, 0x06, 0x00, 0x00, 0x00, 0x69, 0x6E, 0x74, 0x33, 0x32, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00,
		0x00, 0x57, 0x65, 0x69, 0x67, 0x68, 0x74, 0x73, 0x00, 0x05, 0x00, 0x00, 0x00, 0x54, 0x4D, 0x61, 0x70, 0x00, 0x0B, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x02, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x57, 0x65, 0x69, 0x67, 0x68, 0x74, 0x73, 0x5F, 0x4B, 0x65, 0x79, 0x00, 0x06, 0x00, 0x00, 0x00,
		0x46, 0x4E, 0x61, 0x6D, 0x65, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x57, 0x65, 0x69, 0x67,
		0x68, 0x74, 0x73, 0x00, 0x06, 0x00, 0x00, 0x00, 0x66, 0x6C, 0x6F, 0x61, 0x74, 0x00, 0x03, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x06, 0x00, 0x00, 0x00, 0x4C, 0x69, 0x6D, 0x69, 0x74, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x54, 0x4F, 0x70, 0x74, 0x69, 0x6F, 0x6E, 0x61, 0x6C, 0x00,
		0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x4C, 0x69, 0x6D, 0x69, 0x74, 0x00, 0x06, 0x00, 0x00, 0x00,
		0x66, 0x6C, 0x6F, 0x61, 0x74, 0x00, 0x03, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	};

	TSharedRef<FChaosVDSerializableNameTable> MakeFrozenNameTable()
	{
		struct FFrozenName
		{
			uint64 Id;
			int32 Number;
			const TCHAR* Name;
		};
		static const FFrozenName FrozenNames[] =
		{
			{ 86561ull, 0, TEXT("Gameplay") },
			{ 3459219ull, 0, TEXT("TestChannel") },
			{ 3459224ull, 0, TEXT("/Script/ChaosVD.ChaosVDExtraDataTestRecord") },
			{ 3459222ull, 0, TEXT("Runner") },
			{ 1573648ull, 0, TEXT("Walker") },
			{ 215641ull, 0, TEXT("Arm") },
			{ 215941ull, 0, TEXT("Leg") },
		};

		const TSharedRef<FChaosVDSerializableNameTable> NameTable = MakeShared<FChaosVDSerializableNameTable>();
		for (const FFrozenName& Frozen : FrozenNames)
		{
			FChaosVDSerializedNameEntry Entry;
			Entry.NameID = Frozen.Id;
			Entry.NameNumber = Frozen.Number;
			Entry.Name = Frozen.Name;
			NameTable->AddNameToTable(Entry);
		}
		return NameTable;
	}

	template<typename ValueType>
	const ValueType* FindValue(const UStruct& Struct, const void* Data, const TCHAR* Name)
	{
		const FProperty* Property = Struct.FindPropertyByName(FName(Name));
		return Property ? Property->ContainerPtrToValuePtr<ValueType>(Data) : nullptr;
	}

	bool LoadDescription(TConstArrayView<uint8> Bytes)
	{
		TArray<uint8> Copy(Bytes);
		FMemoryReader Reader(Copy);
		return LoadTracedStructDescription(Reader);
	}

	TArray<uint8> WriteDescription(const UScriptStruct& Struct)
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		WriteTracedStructDescription(Writer, Struct);
		return Bytes;
	}

	/** Reads a payload the way the CVD trace processor does. */
	bool ReadPayload(const TArray<uint8>& Bytes, const TSharedRef<FChaosVDSerializableNameTable>& NameTable, FChaosVDParticleExtraData& OutPayload)
	{
		FChaosVDMemoryReader Reader(Bytes, NameTable);
		return OutPayload.Serialize(Reader) && Reader.Tell() == Bytes.Num();
	}

	/** Shows every entry of a payload the way the CVD details panel does. Must never crash, whatever the bytes. */
	int32 ShowEntries(const FChaosVDParticleExtraData& Payload, const TSharedRef<FChaosVDSerializableNameTable>& NameTable)
	{
		int32 NumShown = 0;
		for (const FChaosVDExtraDataCategory& Category : Payload.Categories)
		{
			for (const FChaosVDExtraDataStructEntry& Entry : Category.Entries)
			{
				if (const UScriptStruct* Struct = Entry.FindStructType())
				{
					FStructOnScope Instance(Struct);
					NumShown += Entry.ReadInto(*Struct, Instance.GetStructMemory(), NameTable) ? 1 : 0;
				}
			}
		}
		return NumShown;
	}

	/** Replaces Old with New everywhere in Bytes. They have the same length, and recorded paths are plain characters. */
	int32 ReplaceText(TArray<uint8>& Bytes, const FString& Old, const FString& New)
	{
		check(Old.Len() == New.Len());
		const FTCHARToUTF8 OldText(*Old);
		const FTCHARToUTF8 NewText(*New);
		int32 NumReplaced = 0;
		for (int32 Index = 0; Index + OldText.Length() <= Bytes.Num(); ++Index)
		{
			if (FMemory::Memcmp(&Bytes[Index], OldText.Get(), OldText.Length()) == 0)
			{
				FMemory::Memcpy(&Bytes[Index], NewText.Get(), NewText.Length());
				++NumReplaced;
			}
		}
		return NumReplaced;
	}

	/** The values the frozen payload was recorded with. */
	FChaosVDExtraDataTestRecord MakeRecord(int32 Seed)
	{
		FChaosVDExtraDataTestRecord Record;
		Record.Count = 10 + Seed;
		Record.Speed = 2.5 * Seed;
		Record.bActive = Seed % 2 == 1;
		Record.Mode = Seed % 2 == 1 ? EChaosVDTracedStructTestEnum::Third : EChaosVDTracedStructTestEnum::Second;
		Record.Tag = FName(Seed % 2 == 1 ? TEXT("Runner") : TEXT("Walker"));
		Record.Label = FString::Printf(TEXT("Record %d"), Seed);
		Record.Location = FVector(1.0 * Seed, 2.0 * Seed, 3.0 * Seed);
		Record.Part.Count = 100 + Seed;
		Record.Part.Label = TEXT("Part");
		Record.Ids = { Seed, Seed + 1, Seed + 2 };
		Record.Weights.Add(FName(TEXT("Arm")), 0.25f * static_cast<float>(Seed));
		Record.Weights.Add(FName(TEXT("Leg")), 0.5f * static_cast<float>(Seed));
		if (Seed % 2 == 1)
		{
			Record.Limit = 9.5f;
		}
		return Record;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDExtraDataBackwardsCompatibilityTest, "System.ChaosVD.ExtraData.BackwardsCompatibility",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDExtraDataBackwardsCompatibilityTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::ExtraDataTests;

	// The game that made the recording traced the struct, which makes it a traced struct type.
	(void)&TChaosVDTracedStructRegistration<FChaosVDExtraDataTestRecord>::Instance;

	const TSharedRef<FChaosVDSerializableNameTable> NameTable = MakeFrozenNameTable();
	TestTrue(TEXT("The frozen description loads"), LoadDescription(FrozenDescription));

	FChaosVDParticleExtraData Payload;
	if (!TestTrue(TEXT("The frozen payload reads"), ReadPayload(TArray<uint8>(FrozenPayload, UE_ARRAY_COUNT(FrozenPayload)), NameTable, Payload))
		|| !TestEqual(TEXT("with its category"), Payload.Categories.Num(), 1))
	{
		return false;
	}

	TestEqual(TEXT("Solver"), Payload.SolverID, 3);
	TestEqual(TEXT("Particle"), Payload.ParticleID, 42);
	const FChaosVDExtraDataCategory& Category = Payload.Categories[0];
	TestTrue(TEXT("Category name"), Category.CategoryName == FName(TEXT("Gameplay")));
	TestTrue(TEXT("Channel"), Category.SourceChannelId == FName(TEXT("TestChannel")));
	if (!TestEqual(TEXT("Both entries"), Category.Entries.Num(), 2))
	{
		return false;
	}

	for (int32 Index = 0; Index < Category.Entries.Num(); ++Index)
	{
		const FChaosVDExtraDataStructEntry& Entry = Category.Entries[Index];
		const FChaosVDExtraDataTestRecord Expected = MakeRecord(Index + 1);
		if (!TestTrue(TEXT("A traced struct is created from an older recording"), Entry.FindStructType() == FChaosVDExtraDataTestRecord::StaticStruct()))
		{
			continue;
		}

		FChaosVDExtraDataTestRecord Read;
		if (!TestTrue(TEXT("The entry reads"), Entry.ReadInto(*FChaosVDExtraDataTestRecord::StaticStruct(), &Read, NameTable)))
		{
			continue;
		}
		TestEqual(TEXT("Count"), Read.Count, Expected.Count);
		TestEqual(TEXT("Speed"), Read.Speed, Expected.Speed);
		TestEqual(TEXT("bActive"), Read.bActive, Expected.bActive);
		TestTrue(TEXT("Mode"), Read.Mode == Expected.Mode);
		TestTrue(TEXT("Tag"), Read.Tag == Expected.Tag);
		TestEqual(TEXT("Label"), Read.Label, Expected.Label);
		TestEqual(TEXT("Location"), Read.Location, Expected.Location);
		TestEqual(TEXT("Part.Count"), Read.Part.Count, Expected.Part.Count);
		TestEqual(TEXT("Part.Label"), Read.Part.Label, Expected.Part.Label);
		TestTrue(TEXT("Ids"), Read.Ids == Expected.Ids);
		TestTrue(TEXT("Weights"), Read.Weights.OrderIndependentCompareEqual(Expected.Weights));
		TestTrue(TEXT("Limit"), Read.Limit == Expected.Limit);
	}

	// The same recording opened where the struct isn't known shows the recorded fields.
	{
		FScopedCVar<bool> ShowAsBags(TEXT("p.Chaos.VD.Tool.ShowTracedStructsAsPropertyBags"), /* Value = */ true);
		const FChaosVDExtraDataStructEntry& Entry = Category.Entries[0];
		const UScriptStruct* Bag = Entry.FindStructType();
		if (TestTrue(TEXT("Without the type, the entry shows as a bag"), Bag && IsRecordedStructBag(*Bag)))
		{
			CA_ASSUME(Bag);
			FStructOnScope Instance(Bag);
			const void* Data = Instance.GetStructMemory();
			TestTrue(TEXT("The bag reads"), Entry.ReadInto(*Bag, Instance.GetStructMemory(), NameTable));
			const int32* Count = FindValue<int32>(*Bag, Data, TEXT("Count"));
			TestTrue(TEXT("bag Count"), Count && *Count == 11);
			const FString* Label = FindValue<FString>(*Bag, Data, TEXT("Label"));
			TestTrue(TEXT("bag Label"), Label && *Label == TEXT("Record 1"));
			const FVector* Location = FindValue<FVector>(*Bag, Data, TEXT("Location"));
			TestTrue(TEXT("bag Location"), Location && *Location == FVector(1.0, 2.0, 3.0));
			const float* Limit = FindValue<float>(*Bag, Data, TEXT("Limit"));
			TestTrue(TEXT("bag Limit, a set optional shown as its value"), Limit && *Limit == 9.5f);
			const TMap<FName, float>* Weights = FindValue<TMap<FName, float>>(*Bag, Data, TEXT("Weights"));
			TestTrue(TEXT("bag Weights"), Weights && Weights->FindRef(FName(TEXT("Leg"))) == 0.5f);
		}
	}

	// Entries of recordings made before this format have no type and no bytes, and the rest of the payload still reads.
	{
		TArray<uint8> OldBytes;
		FChaosVDMemoryWriter Writer(OldBytes, NameTable);
		FName OldPath(TEXT("/Script/ChaosVD.ChaosVDExtraDataTestRecord"));
		uint8 OldSerializationMode = 1;
		TArray<uint8> OldStructBytes = { 1, 2, 3 };
		Writer << OldPath;
		Writer << OldSerializationMode;
		Writer << OldStructBytes;

		FChaosVDExtraDataStructEntry OldEntry;
		FChaosVDMemoryReader Reader(OldBytes, NameTable);
		TestTrue(TEXT("An entry of an older format reads"), OldEntry.Serialize(Reader) && Reader.Tell() == OldBytes.Num());
		TestTrue(TEXT("without its type"), OldEntry.StructTypePath.IsNone());
		TestTrue(TEXT("or its bytes"), OldEntry.Bytes.IsEmpty());
		TestNull(TEXT("and shows nothing"), OldEntry.FindStructType());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDExtraDataSafetyTest, "System.ChaosVD.ExtraData.Safety",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDExtraDataSafetyTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::ExtraDataTests;

	// A recording that names a struct with a native serializer never gets CVD to create it or run its serializer.
	{
		FChaosVDExtraDataTestCustomSerializer Written;
		Written.Value = 31;
		FChaosVDExtraDataCategory Category;
		Category.AddEntry(FChaosVDExtraDataTestCustomSerializer::StaticStruct(), static_cast<const void*>(&Written));
		LoadDescription(WriteDescription(*FChaosVDExtraDataTestCustomSerializer::StaticStruct()));
		FChaosVDExtraDataTestCustomSerializer::bSerializerRan = false;

		const FChaosVDExtraDataStructEntry& Entry = Category.Entries[0];
		const UScriptStruct* Struct = Entry.FindStructType();
		TestTrue(TEXT("A struct with a native serializer that isn't traced isn't created"), Struct != FChaosVDExtraDataTestCustomSerializer::StaticStruct());
		if (Struct)
		{
			TestTrue(TEXT("It shows as a bag"), IsRecordedStructBag(*Struct));
			FStructOnScope Instance(Struct);
			TestTrue(TEXT("which reads"), Entry.ReadInto(*Struct, Instance.GetStructMemory(), FChaosVisualDebuggerTrace::GetNameTableInstance()));
			const int32* Value = FindValue<int32>(*Struct, Instance.GetStructMemory(), TEXT("Value"));
			TestTrue(TEXT("with the recorded value"), Value && *Value == 31);
		}
		TestFalse(TEXT("The native serializer never runs"), FChaosVDExtraDataTestCustomSerializer::bSerializerRan);
	}

	const TSharedRef<FChaosVDSerializableNameTable> NameTable = MakeFrozenNameTable();
	LoadDescription(FrozenDescription);
	const TArray<uint8> Frozen(FrozenPayload, UE_ARRAY_COUNT(FrozenPayload));

	// Counts a payload claims are checked before anything is allocated.
	for (const int32 Offset : { 8, 28 })
	{
		for (const int32 Count : { MAX_int32, 257, -1 })
		{
			TArray<uint8> Bytes = Frozen;
			FMemory::Memcpy(&Bytes[Offset], &Count, sizeof(Count));
			FChaosVDParticleExtraData Payload;
			TestFalse(FString::Printf(TEXT("A payload claiming %d %s doesn't read"), Count, Offset == 8 ? TEXT("categories") : TEXT("entries")), ReadPayload(Bytes, NameTable, Payload));
		}
	}

	// An entry claiming more bytes than the payload holds.
	{
		TArray<uint8> Bytes;
		FChaosVDMemoryWriter Writer(Bytes, NameTable);
		FName Path(TEXT("/Script/ChaosVD.ChaosVDExtraDataTestRecord"));
		uint8 Format = 2;
		int32 NumBytes = MAX_int32;
		Writer << Path;
		Writer << Format;
		Writer << NumBytes;
		Bytes.AddZeroed(16);

		FChaosVDExtraDataStructEntry Entry;
		FChaosVDMemoryReader Reader(Bytes, NameTable);
		TestFalse(TEXT("An entry claiming more bytes than are left doesn't read"), Entry.Serialize(Reader));
		TestTrue(TEXT("and holds none"), Entry.Bytes.IsEmpty());
	}

	// No truncated payload reads.
	int32 TruncatedReads = 0;
	for (int32 Length = 0; Length < Frozen.Num(); ++Length)
	{
		FChaosVDParticleExtraData Payload;
		TruncatedReads += ReadPayload(TArray<uint8>(Frozen.GetData(), Length), NameTable, Payload) ? 1 : 0;
	}
	TestEqual(TEXT("No truncated payload reads"), TruncatedReads, 0);

	// Corrupted payloads must never crash or allocate without bound, whether they read or not.
	FRandomStream Random(4242);
	for (int32 Iteration = 0; Iteration < 2000; ++Iteration)
	{
		TArray<uint8> Corrupted = Frozen;
		const int32 NumChanges = Random.RandRange(1, 8);
		for (int32 Change = 0; Change < NumChanges; ++Change)
		{
			Corrupted[Random.RandRange(0, Corrupted.Num() - 1)] = static_cast<uint8>(Random.RandRange(0, 255));
		}
		FChaosVDParticleExtraData Payload;
		if (ReadPayload(Corrupted, NameTable, Payload))
		{
			ShowEntries(Payload, NameTable);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDExtraDataUnknownTypesTest, "System.ChaosVD.ExtraData.UnknownTypes",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDExtraDataUnknownTypesTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::ExtraDataTests;

	// A licensee records its own struct, with its own nested struct and enum, none of which this editor has.
	FChaosVDExtraDataTestLicenseeRecord Written;
	Written.Health = 75;
	Written.Mode = EChaosVDExtraDataTestLicenseeMode::Flying;
	Written.Team = FName(TEXT("Blue"));
	Written.Velocity = FVector(4.0, 5.0, 6.0);
	Written.Part.Level = 3;
	Written.Part.Note = TEXT("Nested");
	Written.Parts.AddDefaulted_GetRef().Level = 7;
	Written.Parts.AddDefaulted_GetRef().Note = TEXT("Second");
	Written.Scores.Add(FName(TEXT("Red")), 12);

	FChaosVDExtraDataCategory Category;
	Category.AddEntry(FChaosVDExtraDataTestLicenseeRecord::StaticStruct(), static_cast<const void*>(&Written));
	FChaosVDExtraDataStructEntry& Entry = Category.Entries[0];
	Entry.StructTypePath = FName(TEXT("/Script/LicenseeGame.LicenseeRecord"));

	// Their paths in the description point to the licensee's modules.
	TArray<uint8> Description = WriteDescription(*FChaosVDExtraDataTestLicenseeRecord::StaticStruct());
	TestTrue(TEXT("The description names the nested types"), ReplaceText(Description, TEXT("/Script/ChaosVD."), TEXT("/Script/LicGame.")) >= 2);
	TestTrue(TEXT("The licensee's description loads"), LoadDescription(Description));

	const UScriptStruct* Bag = Entry.FindStructType();
	if (!TestTrue(TEXT("A struct this editor doesn't have shows as a bag"), Bag && IsRecordedStructBag(*Bag)))
	{
		return false;
	}
	CA_ASSUME(Bag);

	FStructOnScope Instance(Bag);
	const void* Data = Instance.GetStructMemory();
	const TSharedRef<FChaosVDSerializableNameTable> NameTable = FChaosVisualDebuggerTrace::GetNameTableInstance();
	if (!TestTrue(TEXT("The bag reads"), Entry.ReadInto(*Bag, Instance.GetStructMemory(), NameTable)))
	{
		return false;
	}

	const int32* Health = FindValue<int32>(*Bag, Data, TEXT("Health"));
	TestTrue(TEXT("int"), Health && *Health == 75);
	const uint8* Mode = FindValue<uint8>(*Bag, Data, TEXT("Mode"));
	TestTrue(TEXT("An enum this editor doesn't have shows its value"), Mode && *Mode == static_cast<uint8>(EChaosVDExtraDataTestLicenseeMode::Flying));
	const FName* Team = FindValue<FName>(*Bag, Data, TEXT("Team"));
	TestTrue(TEXT("name"), Team && *Team == FName(TEXT("Blue")));
	const FStructProperty* VelocityProperty = CastField<FStructProperty>(Bag->FindPropertyByName(TEXT("Velocity")));
	TestTrue(TEXT("A core type shows as itself"), VelocityProperty && VelocityProperty->Struct == TBaseStructure<FVector>::Get()
		&& *VelocityProperty->ContainerPtrToValuePtr<FVector>(Data) == Written.Velocity);

	const FStructProperty* PartProperty = CastField<FStructProperty>(Bag->FindPropertyByName(TEXT("Part")));
	if (TestTrue(TEXT("A nested struct this editor doesn't have is a bag"), PartProperty && IsRecordedStructBag(*PartProperty->Struct)))
	{
		CA_ASSUME(PartProperty);
		const void* PartData = PartProperty->ContainerPtrToValuePtr<void>(Data);
		const int32* Level = FindValue<int32>(*PartProperty->Struct, PartData, TEXT("Level"));
		TestTrue(TEXT("with its int"), Level && *Level == 3);
		const FString* Note = FindValue<FString>(*PartProperty->Struct, PartData, TEXT("Note"));
		TestTrue(TEXT("and its string"), Note && *Note == TEXT("Nested"));
#if WITH_METADATA
		TestEqual(TEXT("and shows as the recorded type does"), PartProperty->Struct->GetDisplayNameText().ToString(),
			FChaosVDExtraDataTestLicenseePart::StaticStruct()->GetDisplayNameText().ToString());
#endif
	}

	const FArrayProperty* PartsProperty = CastField<FArrayProperty>(Bag->FindPropertyByName(TEXT("Parts")));
	const FStructProperty* PartsInner = PartsProperty ? CastField<FStructProperty>(PartsProperty->Inner) : nullptr;
	if (TestTrue(TEXT("An array of them is an array of bags"), PartsInner && IsRecordedStructBag(*PartsInner->Struct)))
	{
		CA_ASSUME(PartsInner);
		FScriptArrayHelper Parts(PartsProperty, PartsProperty->ContainerPtrToValuePtr<void>(Data));
		if (TestEqual(TEXT("with every element"), Parts.Num(), 2))
		{
			const int32* Level = FindValue<int32>(*PartsInner->Struct, Parts.GetRawPtr(0), TEXT("Level"));
			TestTrue(TEXT("first element"), Level && *Level == 7);
			const FString* Note = FindValue<FString>(*PartsInner->Struct, Parts.GetRawPtr(1), TEXT("Note"));
			TestTrue(TEXT("second element"), Note && *Note == TEXT("Second"));
		}
	}

	const TMap<FName, int32>* Scores = FindValue<TMap<FName, int32>>(*Bag, Data, TEXT("Scores"));
	TestTrue(TEXT("map"), Scores && Scores->FindRef(FName(TEXT("Red"))) == 12);

	// A struct the recording doesn't describe can't be shown, and isn't guessed at.
	FChaosVDExtraDataStructEntry Undescribed;
	Undescribed.StructTypePath = FName(TEXT("/Script/LicenseeGame.Undescribed"));
	Undescribed.Bytes = { 0xEF, 0xBE, 0xAD, 0xDE, 0x01 };
	TestNull(TEXT("A struct the recording doesn't describe shows nothing"), Undescribed.FindStructType());
	return true;
}

#endif
