// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackageWriterToMemoryTest.h"

#if WITH_EDITORONLY_DATA

#include "Serialization/ArchiveProxy.h"
#include "UObject/LinkerSave.h"
#include "UObject/PackageOffsetTable.h"
#include "UObject/PackageOffsetTableBuilder.h"

#if WITH_TESTS

#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "IO/IoHash.h"
#include "Memory/SharedBuffer.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/BasePackageWriter.h"
#include "Serialization/LargeMemoryWriter.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/PackageWriterToMemory.h"
#include "Tests/TestHarnessAdapter.h"
#include "UObject/ObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/PackageFileSummary.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"

#endif // WITH_TESTS

namespace UE::PackageWriter::Tests
{

class FArchiveAtDataStartOffset final : public FArchiveProxy
{
public:
	FArchiveAtDataStartOffset(FArchive& InInnerArchive, int64 InDataStartOffset)
	: FArchiveProxy(InInnerArchive)
	, DataStartOffset(InDataStartOffset)
	, InnerStart(InInnerArchive.Tell())
	{
	}

	virtual int64 Tell() override
	{
		return DataStartOffset + InnerArchive.Tell() - InnerStart;
	}

private:
	int64 DataStartOffset;
	int64 InnerStart;
};

static uint8 GetLinkerAdditionalDataByte(int32 Index)
{
	return uint8(0x40 + Index % 0x40);
}

} // namespace UE::PackageWriter::Tests

void UPackageWriterToMemoryTestObject::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);
	BulkData.Serialize(Ar, this);
	EditorBulkData.Serialize(Ar, this);

	FLinkerSave* LinkerSave = Ar.IsSaving() ? Cast<FLinkerSave>(Ar.GetLinker()) : nullptr;
	if (LinkerSave && (LinkerAdditionalDataSize > 0 || LinkerAdditionalDataSpotNum > 0))
	{
		LinkerSave->AdditionalDataToAppend.Add([DataSize = LinkerAdditionalDataSize, SpotNum = LinkerAdditionalDataSpotNum](FLinkerSave& ExportsArchive, FArchive& DataArchive, int64 DataStartOffset)
		{
			using namespace UE::PackageWriter::Tests;

			FArchiveAtDataStartOffset DataAtFileOffset(DataArchive, DataStartOffset);
#if WITH_OFFSET_TABLE
			for (int32 SpotIndex = 0; SpotIndex < SpotNum; ++SpotIndex)
			{
				const char SpotName[FPackageOffsetTable::FFourCc::CcNum + 1] = { 't', 's', char('a' + SpotIndex / 26), char('a' + SpotIndex % 26), '\0' };
				FPackageOffsetTableBuilder::FSpanScope SpotSpan = ExportsArchive.OffsetTable.Open(FPackageOffsetTable::FFourCc(SpotName), DataAtFileOffset);
				uint8 SpotByte = uint8(SpotIndex);
				DataAtFileOffset << SpotByte;
			}
#endif
			for (int32 Index = 0; Index < DataSize; ++Index)
			{
				uint8 DataByte = GetLinkerAdditionalDataByte(Index);
				DataAtFileOffset << DataByte;
			}
		});
	}
}

#if WITH_TESTS

namespace UE::PackageWriter::Tests
{

class FPackageWriterWithoutCapabilities final : public FBasePackageWriter
{
public:
	virtual void BeginPackage(const FBeginPackageInfo& Info) override
	{
	}

	virtual void CommitPackage(FCommitPackageInfo&& Info) override
	{
	}

	virtual void WritePackageData(const FPackageInfo& Info, FLargeMemoryWriter& ExportsArchive, const TArray<FFileRegion>& FileRegions) override
	{
		LinkerArchiveBytes = TArray64<uint8>(ExportsArchive.GetData(), ExportsArchive.TotalSize());
	}

	virtual void WriteBulkData(const FBulkDataInfo& Info, const FIoBuffer& BulkData, const TArray<FFileRegion>& FileRegions) override
	{
	}

	virtual void WriteBulkDataPayloadInfo(FName PackageName, FBulkDataPayloadInfo&& PayloadInfo) override
	{
	}

	virtual void WriteAdditionalFile(const FAdditionalFileInfo& Info, const FIoBuffer& FileData) override
	{
	}

	virtual void WriteLinkerAdditionalData(const FLinkerAdditionalDataInfo& Info, const FIoBuffer& Data, const TArray<FFileRegion>& FileRegions) override
	{
		++LinkerAdditionalDataNum;
	}

	virtual void WritePackageTrailer(const FPackageTrailerInfo& Info, const FIoBuffer& Data) override
	{
	}

	TArray64<uint8> LinkerArchiveBytes;
	int32 LinkerAdditionalDataNum = 0;
};

struct FTestPackage
{
	UPackage* Package = nullptr;
	UPackageWriterToMemoryTestObject* Object = nullptr;
	FString Filename;
};

static FSavePackageArgs MakeSaveArgs()
{
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	SaveArgs.bSlowTask = false;
	return SaveArgs;
}

static bool SaveToFile(const FTestPackage& TestPackage, TArray64<uint8>& OutPackageFileBytes)
{
	const FSavePackageResultStruct Result = UPackage::Save(TestPackage.Package, nullptr, *TestPackage.Filename, MakeSaveArgs());
	return Result.IsSuccessful() && FFileHelper::LoadFileToArray(OutPackageFileBytes, *TestPackage.Filename);
}

static bool SaveToMemory(const FTestPackage& TestPackage, FSavePackageContext& SavePackageContext, FSharedBuffer& OutPackageFileBytes)
{
	FPackageWriterToMemory* PackageWriter = static_cast<FPackageWriterToMemory*>(SavePackageContext.PackageWriter);
	PackageWriter->BeginPackage({ TestPackage.Package->GetFName(), TestPackage.Filename });
	FSavePackageArgs SaveArgs = MakeSaveArgs();
	SaveArgs.SavePackageContext = &SavePackageContext;
	const FSavePackageResultStruct Result = UPackage::Save(TestPackage.Package, nullptr, *TestPackage.Filename, SaveArgs);
	IPackageWriter::FCommitPackageInfo CommitInfo;
	CommitInfo.PackageName = TestPackage.Package->GetFName();
	CommitInfo.Status = Result.IsSuccessful() ? IPackageWriter::ECommitStatus::Success : IPackageWriter::ECommitStatus::Error;
	CommitInfo.WriteOptions = IPackageWriter::EWriteOptions::Write;
	PackageWriter->CommitPackage(MoveTemp(CommitInfo));
	OutPackageFileBytes = PackageWriter->ReleasePackageFileBytes().MoveToShared();
	return Result.IsSuccessful() && !OutPackageFileBytes.IsNull();
}

static bool ReadSummaryAndOffsetTable(FMemoryView PackageFileBytes, FPackageFileSummary& OutSummary, FPackageOffsetTable& OutOffsetTable)
{
	FMemoryReaderView Reader(PackageFileBytes, /*bIsPersistent*/ true);
	Reader << OutSummary;
	if (Reader.IsError() || OutSummary.Tag != PACKAGE_FILE_TAG)
	{
		return false;
	}
	return !OutSummary.HasOffsetTable() || OutSummary.ReadOffsetTable(Reader, OutOffsetTable);
}

static FIoHash HashPackageFileAsSaved(FMemoryView PackageFileBytes, const FPackageFileSummary& Summary)
{
	TArray64<uint8> HashedBytes(static_cast<const uint8*>(PackageFileBytes.GetData()), Summary.PayloadTocOffset);
	FMemory::Memzero(HashedBytes.GetData() + Summary.GetSavedHashRelativeOffset(), sizeof(FIoHash));
	return FIoHash::HashBuffer(HashedBytes.GetData(), HashedBytes.Num());
}

static bool AreSameBytes(FMemoryView MemoryBytes, const TArray64<uint8>& FileBytes)
{
	return MemoryBytes.GetSize() == uint64(FileBytes.Num()) && FMemory::Memcmp(MemoryBytes.GetData(), FileBytes.GetData(), FileBytes.Num()) == 0;
}

TEST_CASE_NAMED(FPackageWriterToMemoryTest, "CoreUObject::Serialization::PackageWriterToMemory", "[CoreUObject][Serialization][SavePackage][EngineFilter]")
{
	const FString Root = FString::Printf(TEXT("/Temp/Tests/PackageWriterToMemory_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

	IConsoleVariable* TableCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("save.PackageOffsetTableEnabled"));
	REQUIRE(TableCVar != nullptr);
	const bool bTableWasEnabled = TableCVar->GetBool();
	TableCVar->Set(true, ECVF_SetByCode);
	ON_SCOPE_EXIT { TableCVar->Set(bTableWasEnabled, ECVF_SetByCode); };

	TArray<FTestPackage> TestPackages;
	ON_SCOPE_EXIT
	{
		for (const FTestPackage& TestPackage : TestPackages)
		{
			TestPackage.Object->ClearFlags(RF_Public | RF_Standalone);
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		for (const FTestPackage& TestPackage : TestPackages)
		{
			IFileManager::Get().Delete(*TestPackage.Filename, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
		}
		IFileManager::Get().DeleteDirectory(*FPackageName::LongPackageNameToFilename(Root), /*RequireExists*/ false, /*Tree*/ true);
	};

	const auto NewTestPackage = [&Root, &TestPackages](const TCHAR* Name) -> FTestPackage
	{
		FTestPackage& TestPackage = TestPackages.AddDefaulted_GetRef();
		TestPackage.Package = CreatePackage(*(Root / Name));
		TestPackage.Object = NewObject<UPackageWriterToMemoryTestObject>(TestPackage.Package, TEXT("Object"), RF_Public | RF_Standalone);
		TestPackage.Object->Value = 42;
		TestPackage.Filename = FPaths::ConvertRelativePathToFull(FPackageName::LongPackageNameToFilename(TestPackage.Package->GetName(), FPackageName::GetAssetPackageExtension()));
		return TestPackage;
	};

	const auto SetBulkData = [](const FTestPackage& TestPackage, int32 Size)
	{
		TestPackage.Object->BulkData.Lock(LOCK_READ_WRITE);
		uint8* Payload = static_cast<uint8*>(TestPackage.Object->BulkData.Realloc(Size));
		for (int32 Index = 0; Index < Size; ++Index)
		{
			Payload[Index] = uint8(0x80 + Index % 0x40);
		}
		TestPackage.Object->BulkData.Unlock();
	};

	const auto CheckSameAsFileSave = [](const FTestPackage& TestPackage, FSharedBuffer& OutMemoryBytes, FPackageFileSummary& OutSummary, FPackageOffsetTable& OutOffsetTable)
	{
		FSavePackageContext SavePackageContext(nullptr, new FPackageWriterToMemory());
		TArray64<uint8> FileBytes;
		if (!SaveToMemory(TestPackage, SavePackageContext, OutMemoryBytes) || !SaveToFile(TestPackage, FileBytes))
		{
			return false;
		}
		CHECK(AreSameBytes(OutMemoryBytes.GetView(), FileBytes));

		if (!ReadSummaryAndOffsetTable(OutMemoryBytes.GetView(), OutSummary, OutOffsetTable))
		{
			return false;
		}
		CHECK(OutSummary.HasOffsetTable());
		if (OutSummary.PayloadTocOffset < int64(sizeof(uint32)) || uint64(OutSummary.PayloadTocOffset) > OutMemoryBytes.GetSize())
		{
			return false;
		}
		CHECK(HashPackageFileAsSaved(OutMemoryBytes.GetView(), OutSummary) == OutSummary.GetSavedHash());

		uint32 EndTag = 0;
		FMemory::Memcpy(&EndTag, static_cast<const uint8*>(OutMemoryBytes.GetData()) + OutSummary.PayloadTocOffset - sizeof(EndTag), sizeof(EndTag));
		CHECK(EndTag == PACKAGE_FILE_TAG);
		return true;
	};

	SECTION("A package without appended data is saved as a save to a file saves it")
	{
		const FTestPackage TestPackage = NewTestPackage(TEXT("Plain"));
		FSharedBuffer MemoryBytes;
		FPackageFileSummary Summary;
		FPackageOffsetTable OffsetTable;
		REQUIRE(CheckSameAsFileSave(TestPackage, MemoryBytes, Summary, OffsetTable));
		CHECK(!OffsetTable.Find("bulk"));
		CHECK(OffsetTable.GetOverflowOffset() == 0);
	}

	SECTION("Bulk data is appended and the bulk spot spans it")
	{
		const int32 BulkDataSize = 4096;
		const FTestPackage TestPackage = NewTestPackage(TEXT("BulkData"));
		SetBulkData(TestPackage, BulkDataSize);
		FSharedBuffer MemoryBytes;
		FPackageFileSummary Summary;
		FPackageOffsetTable OffsetTable;
		REQUIRE(CheckSameAsFileSave(TestPackage, MemoryBytes, Summary, OffsetTable));
		const FPackageOffsetTable::FSpan BulkSpan = OffsetTable.Find("bulk");
		REQUIRE(BulkSpan);
		CHECK(BulkSpan.Offset >= Summary.TotalHeaderSize);
		CHECK(BulkSpan.Size >= BulkDataSize);
		CHECK(BulkSpan.Offset + BulkSpan.Size <= Summary.PayloadTocOffset - int64(sizeof(uint32)));
	}

	SECTION("Editor bulk data is stored in the package trailer")
	{
		const int32 PayloadSize = 2048;
		const FTestPackage TestPackage = NewTestPackage(TEXT("EditorBulkData"));
		FUniqueBuffer Payload = FUniqueBuffer::Alloc(PayloadSize);
		uint32 PayloadState = 0x9e3779b9;
		for (int32 Index = 0; Index < PayloadSize; ++Index)
		{
			PayloadState = PayloadState * 1664525 + 1013904223;
			static_cast<uint8*>(Payload.GetData())[Index] = uint8(PayloadState >> 24);
		}
		TestPackage.Object->EditorBulkData.UpdatePayload(Payload.MoveToShared(), TestPackage.Object);
		FSharedBuffer MemoryBytes;
		FPackageFileSummary Summary;
		FPackageOffsetTable OffsetTable;
		REQUIRE(CheckSameAsFileSave(TestPackage, MemoryBytes, Summary, OffsetTable));
		CHECK(MemoryBytes.GetSize() - Summary.PayloadTocOffset > uint64(PayloadSize));
	}

	SECTION("Linker additional data is appended at the offset its callback is given")
	{
		const int32 DataSize = 1000;
		const FTestPackage TestPackage = NewTestPackage(TEXT("LinkerAdditionalData"));
		TestPackage.Object->LinkerAdditionalDataSize = DataSize;
		TestPackage.Object->LinkerAdditionalDataSpotNum = 1;
		FSharedBuffer MemoryBytes;
		FPackageFileSummary Summary;
		FPackageOffsetTable OffsetTable;
		REQUIRE(CheckSameAsFileSave(TestPackage, MemoryBytes, Summary, OffsetTable));
		const FPackageOffsetTable::FSpan DataSpan = OffsetTable.Find("tsaa");
		REQUIRE(DataSpan);
		CHECK(DataSpan.Size == 1);
		REQUIRE(uint64(DataSpan.Offset + 1 + DataSize) <= MemoryBytes.GetSize());
		const uint8* Data = static_cast<const uint8*>(MemoryBytes.GetData()) + DataSpan.Offset + 1;
		bool bSameData = true;
		for (int32 Index = 0; Index < DataSize; ++Index)
		{
			bSameData &= Data[Index] == GetLinkerAdditionalDataByte(Index);
		}
		CHECK(bSameData);
	}

	SECTION("Rows that do not fit the primary block are written in an overflow block after the appended data")
	{
		const int32 SpotNum = 40;
		const int32 DataSizeNum = 4;
		int32 PaddedOverflowNum = 0;
		for (int32 DataSizeRemainder = 0; DataSizeRemainder < DataSizeNum; ++DataSizeRemainder)
		{
			const int32 DataSize = 300 + DataSizeRemainder;
			const FTestPackage TestPackage = NewTestPackage(*FString::Printf(TEXT("Overflow%d"), DataSizeRemainder));
			SetBulkData(TestPackage, 512);
			TestPackage.Object->LinkerAdditionalDataSize = DataSize;
			TestPackage.Object->LinkerAdditionalDataSpotNum = SpotNum;
			FSharedBuffer MemoryBytes;
			FPackageFileSummary Summary;
			FPackageOffsetTable OffsetTable;
			REQUIRE(CheckSameAsFileSave(TestPackage, MemoryBytes, Summary, OffsetTable));
			CHECK(OffsetTable.Num() > OffsetTable.GetPrimaryNum());
			const FPackageOffsetTable::FSpan BulkSpan = OffsetTable.Find("bulk");
			const FPackageOffsetTable::FSpan LastSpotSpan = OffsetTable.Find("tsbn");
			REQUIRE(BulkSpan);
			REQUIRE(LastSpotSpan);
			CHECK(LastSpotSpan.Offset >= BulkSpan.Offset + BulkSpan.Size);
			const int64 EndOfAppendedData = LastSpotSpan.Offset + LastSpotSpan.Size + DataSize;
			CHECK(OffsetTable.GetOverflowOffset() >= EndOfAppendedData);
			CHECK(OffsetTable.GetOverflowOffset() < Summary.PayloadTocOffset);
			if (OffsetTable.GetOverflowOffset() > EndOfAppendedData)
			{
				++PaddedOverflowNum;
			}
		}
		CHECK(PaddedOverflowNum > 0);
	}

	SECTION("A writer saves several packages, and a second save of a package gives the same bytes")
	{
		const FTestPackage First = NewTestPackage(TEXT("First"));
		const FTestPackage Second = NewTestPackage(TEXT("Second"));
		SetBulkData(Second, 256);

		FSavePackageContext SavePackageContext(nullptr, new FPackageWriterToMemory());
		FSharedBuffer FirstBytes;
		FSharedBuffer SecondBytes;
		FSharedBuffer FirstBytesAgain;
		REQUIRE(SaveToMemory(First, SavePackageContext, FirstBytes));
		REQUIRE(SaveToMemory(Second, SavePackageContext, SecondBytes));
		REQUIRE(SaveToMemory(First, SavePackageContext, FirstBytesAgain));
		CHECK(FirstBytes.GetView().EqualBytes(FirstBytesAgain.GetView()));

		TArray64<uint8> FileBytes;
		REQUIRE(SaveToFile(First, FileBytes));
		CHECK(AreSameBytes(FirstBytes.GetView(), FileBytes));
		REQUIRE(SaveToFile(Second, FileBytes));
		CHECK(AreSameBytes(SecondBytes.GetView(), FileBytes));
	}

	SECTION("Without the offset table a package is still saved as a save to a file saves it")
	{
		TableCVar->Set(false, ECVF_SetByCode);
		ON_SCOPE_EXIT { TableCVar->Set(true, ECVF_SetByCode); };

		const FTestPackage TestPackage = NewTestPackage(TEXT("WithoutOffsetTable"));
		SetBulkData(TestPackage, 512);
		TestPackage.Object->LinkerAdditionalDataSize = 300;
		FSavePackageContext SavePackageContext(nullptr, new FPackageWriterToMemory());
		FSharedBuffer MemoryBytes;
		TArray64<uint8> FileBytes;
		REQUIRE(SaveToMemory(TestPackage, SavePackageContext, MemoryBytes));
		REQUIRE(SaveToFile(TestPackage, FileBytes));
		CHECK(AreSameBytes(MemoryBytes.GetView(), FileBytes));

		FPackageFileSummary Summary;
		FPackageOffsetTable OffsetTable;
		REQUIRE(ReadSummaryAndOffsetTable(MemoryBytes.GetView(), Summary, OffsetTable));
		CHECK(!Summary.HasOffsetTable());
	}

	SECTION("A package that is not committed with success gives no bytes, and the writer saves the next package")
	{
		const FTestPackage TestPackage = NewTestPackage(TEXT("NotCommitted"));
		SetBulkData(TestPackage, 512);
		TestPackage.Object->LinkerAdditionalDataSize = 300;
		FPackageWriterToMemory* PackageWriter = new FPackageWriterToMemory();
		FSavePackageContext SavePackageContext(nullptr, PackageWriter);
		PackageWriter->BeginPackage({ TestPackage.Package->GetFName(), TestPackage.Filename });
		FSavePackageArgs SaveArgs = MakeSaveArgs();
		SaveArgs.SavePackageContext = &SavePackageContext;
		REQUIRE(UPackage::Save(TestPackage.Package, nullptr, *TestPackage.Filename, SaveArgs).IsSuccessful());
		IPackageWriter::FCommitPackageInfo CommitInfo;
		CommitInfo.PackageName = TestPackage.Package->GetFName();
		CommitInfo.Status = IPackageWriter::ECommitStatus::Error;
		CommitInfo.WriteOptions = IPackageWriter::EWriteOptions::Write;
		PackageWriter->CommitPackage(MoveTemp(CommitInfo));
		CHECK(PackageWriter->ReleasePackageFileBytes().IsNull());

		FSharedBuffer MemoryBytes;
		TArray64<uint8> FileBytes;
		REQUIRE(SaveToMemory(TestPackage, SavePackageContext, MemoryBytes));
		REQUIRE(SaveToFile(TestPackage, FileBytes));
		CHECK(AreSameBytes(MemoryBytes.GetView(), FileBytes));
	}

	SECTION("A writer without the capability gets no offset table and no overflow block")
	{
		const FTestPackage TestPackage = NewTestPackage(TEXT("WithoutCapabilities"));
		SetBulkData(TestPackage, 512);
		TestPackage.Object->LinkerAdditionalDataSize = 300;
		TestPackage.Object->LinkerAdditionalDataSpotNum = 40;
		FPackageWriterWithoutCapabilities* PackageWriter = new FPackageWriterWithoutCapabilities();
		FSavePackageContext SavePackageContext(nullptr, PackageWriter);
		PackageWriter->BeginPackage({ TestPackage.Package->GetFName(), TestPackage.Filename });
		FSavePackageArgs SaveArgs = MakeSaveArgs();
		SaveArgs.SavePackageContext = &SavePackageContext;
		REQUIRE(UPackage::Save(TestPackage.Package, nullptr, *TestPackage.Filename, SaveArgs).IsSuccessful());

		FPackageFileSummary Summary;
		FPackageOffsetTable OffsetTable;
		REQUIRE(ReadSummaryAndOffsetTable(MakeMemoryView(PackageWriter->LinkerArchiveBytes), Summary, OffsetTable));
		CHECK(!Summary.HasOffsetTable());
		CHECK(PackageWriter->LinkerAdditionalDataNum == 1);
	}
}

} // namespace UE::PackageWriter::Tests

#endif // WITH_TESTS

#endif // WITH_EDITORONLY_DATA
