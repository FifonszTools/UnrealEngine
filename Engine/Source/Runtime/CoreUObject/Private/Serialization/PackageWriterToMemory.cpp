// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Serialization/PackageWriterToMemory.h"

#include "Hash/Blake3.h"
#include "Serialization/LargeMemoryWriter.h"
#include "UObject/ObjectVersion.h"

namespace UE::PackageWriter::Private
{

static constexpr uint32 PackageFileEndTag = PACKAGE_FILE_TAG;

} // namespace UE::PackageWriter::Private

FUniqueBuffer FPackageWriterToMemory::ReleasePackageFileBytes()
{
	return MoveTemp(PackageFileBytes);
}

IPackageWriter::FCapabilities FPackageWriterToMemory::GetCapabilities() const
{
	FCapabilities Capabilities;
	Capabilities.bWritePackageFileLayout = true;
	return Capabilities;
}

void FPackageWriterToMemory::BeginPackage(const FBeginPackageInfo& Info)
{
	LinkerArchiveBytes.Reset();
	SegmentsBeforeEndTag.Reset();
	PackageTrailer = FIoBuffer();
	PackageFileBytes.Reset();
}

void FPackageWriterToMemory::CommitPackage(FCommitPackageInfo&& Info)
{
	using namespace UE::PackageWriter::Private;

	if (Info.Status == ECommitStatus::Success && !LinkerArchiveBytes.IsNull())
	{
		uint64 PackageFileSize = LinkerArchiveBytes.GetSize() + sizeof(PackageFileEndTag) + PackageTrailer.GetSize();
		for (const FIoBuffer& Segment : SegmentsBeforeEndTag)
		{
			PackageFileSize += Segment.GetSize();
		}
		FUniqueBuffer PackageFile = FUniqueBuffer::Alloc(PackageFileSize);
		FMutableMemoryView Remaining = PackageFile.GetView();
		Remaining = Remaining.CopyFrom(LinkerArchiveBytes.GetView());
		for (const FIoBuffer& Segment : SegmentsBeforeEndTag)
		{
			Remaining = Remaining.CopyFrom(Segment.GetView());
		}
		Remaining = Remaining.CopyFrom(MakeMemoryView(&PackageFileEndTag, sizeof(PackageFileEndTag)));
		Remaining.CopyFrom(PackageTrailer.GetView());
		PackageFileBytes = MoveTemp(PackageFile);
	}
	LinkerArchiveBytes.Reset();
	SegmentsBeforeEndTag.Reset();
	PackageTrailer = FIoBuffer();
}

void FPackageWriterToMemory::WritePackageData(const FPackageInfo& Info, FLargeMemoryWriter& ExportsArchive, const TArray<FFileRegion>& FileRegions)
{
	const int64 Size = ExportsArchive.TotalSize();
	LinkerArchiveBytes = FUniqueBuffer::TakeOwnership(ExportsArchive.ReleaseOwnership(), Size, FMemory::Free);
}

void FPackageWriterToMemory::WriteBulkData(const FBulkDataInfo& Info, const FIoBuffer& BulkData, const TArray<FFileRegion>& FileRegions)
{
	checkf(Info.BulkDataType == FBulkDataInfo::BulkSegment, TEXT("A save to a file appends only the default bulk data, %s also has bulk data of type %d"), *Info.PackageName.ToString(), int32(Info.BulkDataType));
	SegmentsBeforeEndTag.Add(BulkData);
}

void FPackageWriterToMemory::WriteBulkDataPayloadInfo(FName PackageName, FBulkDataPayloadInfo&& PayloadInfo)
{
}

void FPackageWriterToMemory::WriteAdditionalFile(const FAdditionalFileInfo& Info, const FIoBuffer& FileData)
{
}

void FPackageWriterToMemory::WriteLinkerAdditionalData(const FLinkerAdditionalDataInfo& Info, const FIoBuffer& Data, const TArray<FFileRegion>& FileRegions)
{
	SegmentsBeforeEndTag.Add(Data);
}

int64 FPackageWriterToMemory::GetExportsFooterSize()
{
	return sizeof(UE::PackageWriter::Private::PackageFileEndTag);
}

FIoHash FPackageWriterToMemory::HashPackageFileUpToTrailer(FMemoryView LinkerArchive)
{
	using namespace UE::PackageWriter::Private;

	FBlake3 Hasher;
	Hasher.Update(LinkerArchive);
	for (const FIoBuffer& Segment : SegmentsBeforeEndTag)
	{
		Hasher.Update(Segment.GetView());
	}
	Hasher.Update(&PackageFileEndTag, sizeof(PackageFileEndTag));
	return FIoHash(Hasher.Finalize());
}

void FPackageWriterToMemory::WritePackageTrailer(const FPackageTrailerInfo& Info, const FIoBuffer& Data)
{
	PackageTrailer = Data;
}

TUniquePtr<FLargeMemoryWriter> FPackageWriterToMemory::CreateLinkerExportsArchive(FName PackageName, UObject* Asset, uint16 MultiOutputIndex)
{
	checkf(false, TEXT("Only a cook writes the exports of %s into a separate archive"), *PackageName.ToString());
	return nullptr;
}
