// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/StableSort.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Hash/xxhash.h"
#include "IO/IoHash.h"
#include "Logging/LogVerbosity.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ShippedSearchIndex.h"
#include "UObject/SoftObjectPath.h"

namespace UE::SemanticSearch::Private::Tests
{
namespace ShippedSearchIndexTest
{
	constexpr int32 CodeSize = 8;
	constexpr int32 FixedHeaderBytes = 4 * sizeof(uint32) + sizeof(uint64);
	constexpr int32 SectionEntryBytes = 2 * sizeof(uint32) + 2 * sizeof(uint64);

	FString MakeTempPath()
	{
		return FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / FGuid::NewGuid().ToString() + TEXT(".bin");
	}

	FShippedIndexHeader MakeHeader()
	{
		FShippedIndexHeader Header;
		Header.CodebookHash = FIoHash::HashBuffer(TEXT("Codebook"), 16);
		Header.Dimension = 32;
		Header.CodeSize = CodeSize;
		Header.ProviderConfigHash = 0x12345678;
		return Header;
	}

	FShippedIndexRecord MakeRecord(FString ObjectPath, FString Caption, TArray<FString> Keywords, int32 Seed)
	{
		FShippedIndexRecord Record;
		Record.ObjectPath = MoveTemp(ObjectPath);
		Record.Caption = MoveTemp(Caption);
		Record.Keywords = MoveTemp(Keywords);
		Record.Codes.SetNumUninitialized(CodeSize);
		for (int32 Index = 0; Index < CodeSize; ++Index)
		{
			Record.Codes[Index] = static_cast<uint8>(Seed * 31 + Index * 7);
		}
		return Record;
	}

	/** One record per case the format treats specially, in no particular order. */
	TArray<FShippedIndexRecord> MakeSpecialRecords()
	{
		FString LoneHigh = TEXT("Lone high surrogate ");
		LoneHigh.AppendChar(static_cast<TCHAR>(0xD800));
		FString LoneLow;
		LoneLow.AppendChar(static_cast<TCHAR>(0xDC00));
		LoneLow += TEXT(" lone low surrogate");
		FString Swapped = TEXT("Surrogates in the wrong order ");
		Swapped.AppendChar(static_cast<TCHAR>(0xDE00));
		Swapped.AppendChar(static_cast<TCHAR>(0xD83D));
		FString NonCharacter = TEXT("Noncharacter ");
		NonCharacter.AppendChar(static_cast<TCHAR>(0xFFFF));
		FString LoneName = TEXT("X");
		LoneName.AppendChar(static_cast<TCHAR>(0xD800));
		const FString LonePath = TEXT("/Game/Text/") + LoneName + TEXT(".") + LoneName;

		TArray<FShippedIndexRecord> Records;
		int32 Seed = 0;
		const auto Add = [&Records, &Seed](FString ObjectPath, FString Caption, TArray<FString> Keywords)
			{
				Records.Add(MakeRecord(MoveTemp(ObjectPath), MoveTemp(Caption), MoveTemp(Keywords), ++Seed));
			};
		Add(TEXT("/Game/Props/Chair.Chair"), TEXT("A wooden chair"), {TEXT("chair"), TEXT("wood")});
		Add(TEXT("/Game/Props/chair.chair"), TEXT("Same path as the chair but for case"), {TEXT("chair")});
		Add(TEXT("/Game/Props/Chair.chair"), TEXT("Object name differs from the package name by case"), {});
		Add(TEXT("/Game/Props/Chair.ChairB"), TEXT("Object name that only starts like the package name"), {TEXT("b")});
		Add(TEXT("/Game/Props/Chair.Chair:Subobject"), TEXT("A subobject"), {TEXT("sub"), TEXT("object")});
		Add(TEXT("/Game/Props/Chairs/Chair.Chair"), FString(), {});
		Add(TEXT("/Game/Dots/Name.With.Dots"), TEXT("Dots in the object name"), {TEXT("dots")});
		Add(TEXT("/Game/Dots/A.B.A.B"), TEXT("Dots in the package name"), {});
		Add(TEXT("/Game/Trailing."), TEXT("Empty object name"), {});
		Add(TEXT("NoSlash.NoSlash"), TEXT("No package path"), {});
		Add(FString(), TEXT("Empty path"), {FString(), TEXT("after an empty keyword")});
		Add(TEXT("/Game/\u00C9t\u00E9/\u00C9t\u00E9.\u00C9t\u00E9"), TEXT("Caf\u00E9 cr\u00E8me, \u4E2D\u6587, \U0001F600"), {TEXT("caf\u00E9"), TEXT("\U0001F600")});
		Add(TEXT("/Game/Text/Lone"), LoneHigh, {LoneLow, Swapped, NonCharacter});
		Add(LonePath, Swapped, {LoneHigh});
		Add(TEXT("/Game/Text/Duplicate.Duplicate"), TEXT("First of two records with one path"), {});
		Add(TEXT("/Game/Text/Duplicate.Duplicate"), TEXT("Second of two records with one path"), {TEXT("second")});
		return Records;
	}

	/** Count generated records, shuffled. */
	TArray<FShippedIndexRecord> MakeRecords(int32 Count, int32 Seed)
	{
		TArray<FShippedIndexRecord> Records;
		Records.Reserve(Count);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const FString Name = FString::Printf(TEXT("Asset%d"), Index);
			const FString ObjectName = Index % 9 == 0 ? Name + TEXT("_C") : Name;
			TArray<FString> Keywords;
			for (int32 Keyword = 0; Keyword < Index % 6; ++Keyword)
			{
				Keywords.Add(FString::Printf(TEXT("keyword%d"), (Index + Keyword) % 40));
			}
			Records.Add(MakeRecord(FString::Printf(TEXT("/Game/Folder%d/Sub%d/%s.%s"), Index % 13, Index % 5, *Name, *ObjectName),
				FString::Printf(TEXT("Generated asset %d of %d, with a caption long enough to compress"), Index, Count), MoveTemp(Keywords),
				Seed + Index));
		}
		FRandomStream Random(Seed);
		for (int32 Index = Records.Num() - 1; Index > 0; --Index)
		{
			Records.Swap(Index, Random.RandRange(0, Index));
		}
		return Records;
	}

	TArray<FShippedIndexRecord> SortByPath(TArray<FShippedIndexRecord> Records)
	{
		Algo::StableSort(Records, [](const FShippedIndexRecord& A, const FShippedIndexRecord& B)
			{
				return A.ObjectPath.Compare(B.ObjectPath, ESearchCase::CaseSensitive) < 0;
			});
		return Records;
	}

	/** FString's operator== ignores case, which would hide a round trip that changes it. */
	bool IsSameText(const FString& Caption, const TArray<FString>& Keywords, const FShippedIndexRecord& Expected)
	{
		if (!Caption.Equals(Expected.Caption, ESearchCase::CaseSensitive) || Keywords.Num() != Expected.Keywords.Num())
		{
			return false;
		}
		for (int32 Keyword = 0; Keyword < Keywords.Num(); ++Keyword)
		{
			if (!Keywords[Keyword].Equals(Expected.Keywords[Keyword], ESearchCase::CaseSensitive))
			{
				return false;
			}
		}
		return true;
	}

	bool IsSameRecord(const FShippedIndexRecord& A, const FShippedIndexRecord& B)
	{
		return A.ObjectPath.Equals(B.ObjectPath, ESearchCase::CaseSensitive) && A.Codes == B.Codes && IsSameText(A.Caption, A.Keywords, B);
	}

	bool TestSameRecords(FAutomationTestBase& Test, const FString& What, TConstArrayView<FShippedIndexRecord> Expected, TConstArrayView<FShippedIndexRecord> Actual)
	{
		if (!Test.TestEqual(What + TEXT(": record count"), Actual.Num(), Expected.Num()))
		{
			return false;
		}
		for (int32 Index = 0; Index < Expected.Num(); ++Index)
		{
			if (!IsSameRecord(Expected[Index], Actual[Index]))
			{
				Test.AddError(FString::Printf(TEXT("%s: record %d differs (expected %s, read %s)"), *What, Index, *Expected[Index].ObjectPath,
					*Actual[Index].ObjectPath));
				return false;
			}
		}
		return true;
	}

	bool TestSameHeader(FAutomationTestBase& Test, const FString& What, const FShippedIndexHeader& Expected, const FShippedIndexHeader& Actual)
	{
		return Test.TestTrue(What + TEXT(": codebook hash"), Actual.CodebookHash == Expected.CodebookHash)
			&& Test.TestEqual(What + TEXT(": dimension"), Actual.Dimension, Expected.Dimension)
			&& Test.TestEqual(What + TEXT(": code size"), Actual.CodeSize, Expected.CodeSize)
			&& Test.TestEqual(What + TEXT(": provider config hash"), Actual.ProviderConfigHash, Expected.ProviderConfigHash);
	}

	struct FSectionEntry
	{
		uint32 Kind = 0;
		uint32 Tag = 0;
		uint64 Offset = 0;
		uint64 Size = 0;
	};

	TArray<FSectionEntry> ReadDirectory(const TArray<uint8>& File)
	{
		uint32 Count = 0;
		FMemory::Memcpy(&Count, File.GetData() + 12, sizeof(Count));
		TArray<FSectionEntry> Entries;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			const uint8* Entry = File.GetData() + FixedHeaderBytes + Index * SectionEntryBytes;
			FSectionEntry& Section = Entries.AddDefaulted_GetRef();
			FMemory::Memcpy(&Section.Kind, Entry, sizeof(uint32));
			FMemory::Memcpy(&Section.Tag, Entry + 4, sizeof(uint32));
			FMemory::Memcpy(&Section.Offset, Entry + 8, sizeof(uint64));
			FMemory::Memcpy(&Section.Size, Entry + 16, sizeof(uint64));
		}
		return Entries;
	}

	int32 GetHeaderEnd(int32 SectionCount)
	{
		return FixedHeaderBytes + SectionCount * SectionEntryBytes + sizeof(uint64);
	}

	/** The file with sections added before and after its own, each holding Payload, and a header hash that matches. */
	TArray<uint8> AddSections(const TArray<uint8>& File, TConstArrayView<FSectionEntry> Before, TConstArrayView<FSectionEntry> After, TConstArrayView<uint8> Payload)
	{
		const TArray<FSectionEntry> Own = ReadDirectory(File);
		const int32 SectionCount = Before.Num() + Own.Num() + After.Num();
		const int32 Shift = GetHeaderEnd(SectionCount) - GetHeaderEnd(Own.Num());
		TArray<FSectionEntry> Entries;
		const auto AddExtra = [&Entries, &File, Shift, Payload](const FSectionEntry& Extra)
			{
				FSectionEntry& Entry = Entries.Add_GetRef(Extra);
				Entry.Offset = File.Num() + Shift;
				Entry.Size = Payload.Num();
			};
		for (const FSectionEntry& Extra : Before)
		{
			AddExtra(Extra);
		}
		for (FSectionEntry Section : Own)
		{
			Section.Offset += Shift;
			Entries.Add(Section);
		}
		for (const FSectionEntry& Extra : After)
		{
			AddExtra(Extra);
		}

		TArray<uint8> Result(File.GetData(), FixedHeaderBytes);
		const uint32 Count = SectionCount;
		FMemory::Memcpy(Result.GetData() + 12, &Count, sizeof(Count));
		for (const FSectionEntry& Entry : Entries)
		{
			Result.Append(reinterpret_cast<const uint8*>(&Entry.Kind), sizeof(uint32));
			Result.Append(reinterpret_cast<const uint8*>(&Entry.Tag), sizeof(uint32));
			Result.Append(reinterpret_cast<const uint8*>(&Entry.Offset), sizeof(uint64));
			Result.Append(reinterpret_cast<const uint8*>(&Entry.Size), sizeof(uint64));
		}
		const uint64 HeaderHash = FXxHash64::HashBuffer(Result.GetData(), Result.Num()).Hash;
		Result.Append(reinterpret_cast<const uint8*>(&HeaderHash), sizeof(HeaderHash));
		Result.Append(MakeArrayView(File).RightChop(GetHeaderEnd(Own.Num())));
		Result.Append(Payload);
		return Result;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShippedSearchIndexRoundTripTest,
	"System.SemanticSearch.ShippedIndex.RoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FShippedSearchIndexRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace ShippedSearchIndexTest;

	const FString Path = MakeTempPath();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Path);
	};
	const FShippedIndexHeader Header = MakeHeader();

	// Around the path block (8192 records) and text block (192 records) sizes
	for (const int32 Count : {0, 1, 191, 192, 193, 8191, 8192, 8193, 2500})
	{
		TArray<FShippedIndexRecord> Records = MakeRecords(Count, Count);
		if (Count == 2500)
		{
			Records.Append(MakeSpecialRecords());
		}
		const FString What = FString::Printf(TEXT("%d records"), Records.Num());
		if (!TestTrue(What + TEXT(": write"), WriteShippedIndex(Path, Header, Records)))
		{
			return false;
		}
		FShippedIndexHeader ReadHeader;
		TArray<FShippedIndexRecord> ReadRecords;
		if (!TestTrue(What + TEXT(": read"), ReadShippedIndex(Path, ReadHeader, ReadRecords)))
		{
			return false;
		}
		TestSameHeader(*this, What, Header, ReadHeader);
		TestSameRecords(*this, What + TEXT(", read in path order"), SortByPath(MoveTemp(Records)), ReadRecords);
	}

	TArray<FShippedIndexRecord> Records = MakeSpecialRecords();
	Records[1].Codes.Pop();
	AddExpectedMessagePlain(TEXT("bytes of codes instead of"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("A record with the wrong code size isn't written"), WriteShippedIndex(Path, Header, Records));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShippedSearchIndexStreamingTest,
	"System.SemanticSearch.ShippedIndex.ReadsBlocksOnDemand",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FShippedSearchIndexStreamingTest::RunTest(const FString& Parameters)
{
	using namespace ShippedSearchIndexTest;

	const FString Path = MakeTempPath();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Path);
	};
	const FShippedIndexHeader Header = MakeHeader();
	TArray<FShippedIndexRecord> Records = MakeRecords(1100, 3);
	Records[0].ObjectPath = TEXT("/Game/Level.Level:PersistentLevel.Actor");
	Records[1].ObjectPath = TEXT("/Game/PackageOnly");
	Records[2].ObjectPath = TEXT("StaticMesh'/Game/Mesh.Mesh'");
	if (!TestTrue(TEXT("Write"), WriteShippedIndex(Path, Header, Records)))
	{
		return false;
	}
	const TArray<FShippedIndexRecord> Sorted = SortByPath(Records);

	FShippedIndexBlocks TextBlocks;
	{
		FShippedIndexReader AssetReader;
		if (!TestTrue(TEXT("Open for registry lookup"), AssetReader.Open(Path)))
		{
			return false;
		}
		for (const FShippedIndexRecord& Record : Sorted)
		{
			FSoftObjectPath AssetPath;
			if (!AssetReader.ReadNextAssetPath(AssetPath) || AssetPath != FSoftObjectPath(Record.ObjectPath))
			{
				AddError(FString::Printf(TEXT("Asset path mismatch for %s"), *Record.ObjectPath));
				return false;
			}
		}

		FShippedIndexReader Reader;
		if (!TestTrue(TEXT("Open"), Reader.Open(Path)) || !TestEqual(TEXT("Record count"), Reader.Num(), Sorted.Num()))
		{
			return false;
		}
		TestSameHeader(*this, TEXT("Reader"), Header, Reader.GetHeader());
		TConstArrayView<uint8> Codes;
		TestTrue(TEXT("Read the codes"), Reader.ReadCodes(Codes));
		bool bPathsMatch = true;
		for (int32 Index = 0; Index < Sorted.Num(); ++Index)
		{
			FStringView ObjectPath;
			bPathsMatch &= Reader.ReadNextObjectPath(ObjectPath) && ObjectPath.Equals(Sorted[Index].ObjectPath, ESearchCase::CaseSensitive)
				&& FMemory::Memcmp(Codes.GetData() + Index * CodeSize, Sorted[Index].Codes.GetData(), CodeSize) == 0;
		}
		TestTrue(TEXT("Every path and code matches"), bPathsMatch);
		FStringView PastEnd;
		TestFalse(TEXT("No path after the last record"), Reader.ReadNextObjectPath(PastEnd));

		// Out of order, within a block, back into an earlier block, and the last record
		for (const int32 Index : {5, 3, 300, 129, 1099, 0})
		{
			FShippedIndexRecord Text;
			TestTrue(FString::Printf(TEXT("Text of record %d"), Index), Reader.ReadText(Index, Text.Caption, Text.Keywords)
				&& IsSameText(Text.Caption, Text.Keywords, Sorted[Index]));
		}
		TextBlocks = Reader.GetTextBlocks();
	}

	for (const int32 Index : {0, 191, 192, 550, 1099})
	{
		FString Caption;
		TArray<FString> Keywords;
		TestTrue(FString::Printf(TEXT("On-demand text of record %d"), Index), ReadShippedIndexText(Path, TextBlocks, Index, Caption, Keywords)
			&& IsSameText(Caption, Keywords, Sorted[Index]));
	}
	FString Caption;
	TArray<FString> Keywords;
	TestFalse(TEXT("No text before the first record"), ReadShippedIndexText(Path, TextBlocks, -1, Caption, Keywords));
	TestFalse(TEXT("No text after the last record"), ReadShippedIndexText(Path, TextBlocks, Sorted.Num(), Caption, Keywords));

	TestTrue(TEXT("Rewrite the same content"), WriteShippedIndex(Path, Header, Records));
	TestTrue(TEXT("A file rewritten with the same content still serves the text"), ReadShippedIndexText(Path, TextBlocks, 1099, Caption, Keywords));

	// Only the last caption changes, so every earlier block keeps its bytes and its offset, yet none is served for the old load
	Records.FindByPredicate([&Sorted](const FShippedIndexRecord& Record) { return Record.ObjectPath.Equals(Sorted.Last().ObjectPath, ESearchCase::CaseSensitive); })->Caption += TEXT(" (changed)");
	TestTrue(TEXT("Replace the file"), WriteShippedIndex(Path, Header, Records));
	for (const int32 Index : {0, 191, 192, 550, 1099})
	{
		TestFalse(FString::Printf(TEXT("A replaced file doesn't serve the text of record %d"), Index),
			ReadShippedIndexText(Path, TextBlocks, Index, Caption, Keywords));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShippedSearchIndexUnknownSectionsTest,
	"System.SemanticSearch.ShippedIndex.SkipsUnknownSections",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FShippedSearchIndexUnknownSectionsTest::RunTest(const FString& Parameters)
{
	using namespace ShippedSearchIndexTest;

	const FString Path = MakeTempPath();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Path);
	};
	const FShippedIndexHeader Header = MakeHeader();
	const TArray<FShippedIndexRecord> Records = MakeRecords(300, 11);
	TArray<uint8> File;
	if (!TestTrue(TEXT("Write"), WriteShippedIndex(Path, Header, Records)) || !TestTrue(TEXT("Load"), FFileHelper::LoadFileToArray(File, *Path)))
	{
		return false;
	}

	// A section of an unknown kind, a second vector set, and the text of another language, none of which parse
	const TArray<uint8> Payload = {1, 2, 3, 4, 5, 6, 7};
	const FSectionEntry Unknown{99, 0};
	const FSectionEntry OtherVectorSet{2, 1};
	const FSectionEntry OtherLanguage{3, 1};
	const TArray<uint8> Extended = AddSections(File, {Unknown}, {OtherVectorSet, OtherLanguage}, Payload);
	if (!TestTrue(TEXT("Save the extended file"), FFileHelper::SaveArrayToFile(Extended, *Path)))
	{
		return false;
	}
	FShippedIndexHeader ReadHeader;
	TArray<FShippedIndexRecord> ReadRecords;
	TestTrue(TEXT("A file with sections the reader doesn't know is read"), ReadShippedIndex(Path, ReadHeader, ReadRecords));
	TestSameRecords(*this, TEXT("Extended file"), SortByPath(Records), ReadRecords);

	// The same entries naming known kinds and tags are parsed, and rejected
	const FSectionEntry SecondText{3, 0};
	TestTrue(TEXT("Save the file with a second text section"), FFileHelper::SaveArrayToFile(AddSections(File, {}, {SecondText}, Payload), *Path));
	AddExpectedMessagePlain(TEXT("is truncated or corrupt"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("A second text section of the same language is rejected"), ReadShippedIndex(Path, ReadHeader, ReadRecords));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShippedSearchIndexCorruptionTest,
	"System.SemanticSearch.ShippedIndex.RejectsTruncatedAndCorruptFiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FShippedSearchIndexCorruptionTest::RunTest(const FString& Parameters)
{
	using namespace ShippedSearchIndexTest;

	const FString Path = MakeTempPath();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Path);
	};
	const FShippedIndexHeader Header = MakeHeader();
	TArray<FShippedIndexRecord> Records = MakeRecords(300, 5);
	Records.Append(MakeSpecialRecords());
	TArray<uint8> Good;
	if (!TestTrue(TEXT("Write"), WriteShippedIndex(Path, Header, Records)) || !TestTrue(TEXT("Load"), FFileHelper::LoadFileToArray(Good, *Path)))
	{
		return false;
	}
	const TArray<FSectionEntry> Sections = ReadDirectory(Good);
	if (!TestEqual(TEXT("Paths, vector set and text sections"), Sections.Num(), 3))
	{
		return false;
	}

	// Lengths in the header and directory, at the start of each section, spread over each section, and near the end
	TArray<int32> Lengths;
	for (int32 Length = 0; Length <= GetHeaderEnd(Sections.Num()); ++Length)
	{
		Lengths.Add(Length);
	}
	for (const FSectionEntry& Section : Sections)
	{
		for (int64 Step = 0; Step < 24; ++Step)
		{
			Lengths.Add(static_cast<int32>(Section.Offset + Section.Size * Step / 24));
		}
		Lengths.Add(static_cast<int32>(Section.Offset + 1));
	}
	for (int32 Length = Good.Num() - 16; Length < Good.Num(); ++Length)
	{
		Lengths.Add(Length);
	}

	// Every byte of the header and directory, the tables at the start of each section, and bytes spread over each section
	TArray<int32> Positions;
	for (int32 Position = 0; Position < GetHeaderEnd(Sections.Num()); ++Position)
	{
		Positions.Add(Position);
	}
	for (const FSectionEntry& Section : Sections)
	{
		for (int64 Position = 0; Position < FMath::Min<int64>(64, Section.Size); ++Position)
		{
			Positions.Add(static_cast<int32>(Section.Offset + Position));
		}
		for (int64 Step = 1; Step < 24; ++Step)
		{
			Positions.Add(static_cast<int32>(Section.Offset + Section.Size * Step / 24));
		}
		Positions.Add(static_cast<int32>(Section.Offset + Section.Size - 1));
	}

	// Each rejected read logs one warning
	AddExpectedMessagePlain(TEXT("is truncated or corrupt"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains,
		Lengths.Num() + Positions.Num());

	FShippedIndexHeader ReadHeader;
	TArray<FShippedIndexRecord> ReadRecords;
	for (const int32 Length : Lengths)
	{
		FFileHelper::SaveArrayToFile(MakeArrayView(Good).Left(Length), *Path);
		if (!TestFalse(FString::Printf(TEXT("A file truncated to %d of %d bytes is rejected"), Length, Good.Num()), ReadShippedIndex(Path, ReadHeader, ReadRecords)))
		{
			return false;
		}
	}
	for (const int32 Position : Positions)
	{
		TArray<uint8> Bad = Good;
		Bad[Position] ^= 0x01;
		FFileHelper::SaveArrayToFile(Bad, *Path);
		if (!TestFalse(FString::Printf(TEXT("A file with byte %d of %d changed is rejected"), Position, Good.Num()), ReadShippedIndex(Path, ReadHeader, ReadRecords)))
		{
			return false;
		}
		TestTrue(TEXT("A rejected read returns no records"), ReadRecords.IsEmpty());
	}

	// A load streams the file, so a corrupt text block fails only the reads that need it
	const FSectionEntry& Text = Sections[2];
	TArray<uint8> Bad = Good;
	Bad[static_cast<int32>(Text.Offset + Text.Size - 1)] ^= 0x01;
	FFileHelper::SaveArrayToFile(Bad, *Path);
	FShippedIndexReader Reader;
	TConstArrayView<uint8> Codes;
	FShippedIndexRecord Record;
	TestTrue(TEXT("A file with a corrupt last text block opens"), Reader.Open(Path) && Reader.ReadCodes(Codes));
	TestTrue(TEXT("The first text block is still read"), Reader.ReadText(0, Record.Caption, Record.Keywords));
	TestFalse(TEXT("The corrupt last text block isn't read"), Reader.ReadText(Reader.Num() - 1, Record.Caption, Record.Keywords));
	return true;
}

}

#endif // WITH_DEV_AUTOMATION_TESTS
