// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "IO/IoBuffer.h"
#include "IO/IoHash.h"
#include "Memory/MemoryView.h"
#include "Memory/SharedBuffer.h"
#include "Serialization/BasePackageWriter.h"

/**
 * Saves a package that is not cooked to memory, with the bytes a save to a file writes.
 * Saves one package at a time: BeginPackage, UPackage::Save, CommitPackage, then ReleasePackageFileBytes.
 */
class FPackageWriterToMemory : public FBasePackageWriter
{
public:
	/** Gives the package file of the last package committed with success, null when there is none. */
	COREUOBJECT_API FUniqueBuffer ReleasePackageFileBytes();

	//~ Begin IPackageWriter Interface
	COREUOBJECT_API virtual FCapabilities GetCapabilities() const override;
	COREUOBJECT_API virtual void BeginPackage(const FBeginPackageInfo& Info) override;
	COREUOBJECT_API virtual void CommitPackage(FCommitPackageInfo&& Info) override;
	COREUOBJECT_API virtual void WritePackageData(const FPackageInfo& Info, FLargeMemoryWriter& ExportsArchive, const TArray<FFileRegion>& FileRegions) override;
	COREUOBJECT_API virtual void WriteBulkData(const FBulkDataInfo& Info, const FIoBuffer& BulkData, const TArray<FFileRegion>& FileRegions) override;
	COREUOBJECT_API virtual void WriteBulkDataPayloadInfo(FName PackageName, FBulkDataPayloadInfo&& PayloadInfo) override;
	COREUOBJECT_API virtual void WriteAdditionalFile(const FAdditionalFileInfo& Info, const FIoBuffer& FileData) override;
	COREUOBJECT_API virtual void WriteLinkerAdditionalData(const FLinkerAdditionalDataInfo& Info, const FIoBuffer& Data, const TArray<FFileRegion>& FileRegions) override;
	COREUOBJECT_API virtual int64 GetExportsFooterSize() override;
	COREUOBJECT_API virtual FIoHash HashPackageFileUpToTrailer(FMemoryView LinkerArchive) override;
	COREUOBJECT_API virtual void WritePackageTrailer(const FPackageTrailerInfo& Info, const FIoBuffer& Data) override;
	COREUOBJECT_API virtual TUniquePtr<FLargeMemoryWriter> CreateLinkerExportsArchive(FName PackageName, UObject* Asset, uint16 MultiOutputIndex) override;
	//~ End IPackageWriter Interface

private:
	FUniqueBuffer LinkerArchiveBytes;
	TArray<FIoBuffer> SegmentsBeforeEndTag;
	FIoBuffer PackageTrailer;
	FUniqueBuffer PackageFileBytes;
};
