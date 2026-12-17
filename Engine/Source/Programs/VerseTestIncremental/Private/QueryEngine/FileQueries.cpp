// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/FileQueries.h"

#include "QueryEngine/QueryFileSystem.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Logging/LogMacros.h"
#include "Misc/CString.h"
#include "Templates/UnrealTemplate.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseFileQueries, Display, All);

// 1 - initial version
static constexpr uint32 GFileHashQueryVersion = 1;

// 1 - initial version
// 2 - a file that cannot be read gives an empty handle even if its size was known
static constexpr uint32 GReadFileQueryVersion = 2;

// 1 - initial version
static constexpr uint32 GDirectoryHashQueryVersion = 1;

// 1 - initial version
static constexpr uint32 GDirectoryListingQueryVersion = 1;

static void RegisterFileQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&FileHashQuery, "FileHashQuery")
		.AddVersion(GFileHashQueryVersion)
		.SetExternal();

	Session.RegisterQuery(&ReadFileQuery, "ReadFileQuery")
		.AddVersion(GReadFileQueryVersion);

	Session.RegisterQuery(&DirectoryHashQuery, "DirectoryHashQuery")
		.AddVersion(GDirectoryHashQueryVersion)
		.SetExternal();

	Session.RegisterQuery(&DirectoryListingQuery, "DirectoryListingQuery")
		.AddVersion(GDirectoryListingQueryVersion);
}
static const FQueryRegistrar GFileQueriesRegistrar(&RegisterFileQueries);

// False if the directory cannot be enumerated
static bool ScanDirectory(IQueryFileSystem& FileSystem, const uLang::CUTF8String& Path, bool bRecurse, EFileAccess Access, FDirectoryListing& OutListing)
{
	const bool bScanned = FileSystem.ScanDirectory(Path, bRecurse, Access, [&OutListing](const char* Name, const char* DirPath, bool bIsDirectory)
	{
		OutListing.Entries.Add(FDirectoryEntry{uLang::CUTF8String(Name), uLang::CUTF8String(DirPath), bIsDirectory});
	});

	// The file system gives no order, and the hash needs one.
	OutListing.Entries.Sort([](const FDirectoryEntry& A, const FDirectoryEntry& B)
	{
		const int32 DirOrder = FCStringAnsi::Strcmp(A.DirPath.AsCString(), B.DirPath.AsCString());
		return DirOrder != 0 ? DirOrder < 0 : FCStringAnsi::Strcmp(A.Name.AsCString(), B.Name.AsCString()) < 0;
	});
	return bScanned;
}

FQueryHash HashDirectory(IQueryFileSystem& FileSystem, const uLang::CUTF8String& Path, bool bRecurse)
{
	FDirectoryListing Listing;
	if (!ScanDirectory(FileSystem, Path, bRecurse, EFileAccess::Hash, Listing))
	{
		return FQueryHash();
	}

	// The content hash DirectoryListingQuery's output gets
	const TArray64<uint8> Blob = PackData(Listing);
	return FQueryHash::HashBuffer(Blob.GetData(), static_cast<uint64>(Blob.Num()));
}

void DirectoryHashQuery(IQueryContext& Context, TOutputHandle<FQueryHash> OutHandle, uLang::CUTF8String Path, bool bRecurse)
{
	// Until hashes are supplied from outside, the only way to get one is to scan the directory.
	OutHandle.Finalize(HashDirectory(Context.GetFileSystem(), Path, bRecurse));
}

void DirectoryListingQuery(IQueryContext& Context, TOutputHandle<FDirectoryListing> OutHandle, uLang::CUTF8String Path, bool bRecurse, TQueryHandle<FQueryHash> ExpectedHash)
{
	const FQueryHash Expected = *ExpectedHash.Get();
	if (Expected.IsZero())
	{
		OutHandle.FinalizeEmpty();
		return;
	}

	FDirectoryListing Listing;
	if (!ScanDirectory(Context.GetFileSystem(), Path, bRecurse, EFileAccess::Contents, Listing))
	{
		// The directory went away after it was hashed. Stands in for aborting the query.
		UE_LOGF(LogVerseFileQueries, Error, "Could not enumerate `%s`, which was hashed earlier.", Path.AsCString());
		OutHandle.FinalizeEmpty();
		return;
	}

	// As ReadFileQuery: a directory that changed after it was hashed is only logged for now.
	OutHandle.Finalize(MoveTemp(Listing));
	const FQueryHash ActualHash = OutHandle.GetContentHash();
	if (ActualHash != Expected)
	{
		UE_LOGF(LogVerseFileQueries, Error, "`%s` was enumerated at hash %ls, but its hash was %ls when requested.", Path.AsCString(), *LexToString(ActualHash), *LexToString(Expected));
	}
}

FQueryHash HashFile(IQueryFileSystem& FileSystem, const uLang::CUTF8String& Path)
{
	TArray<uint8> Bytes;
	const bool bRead = FileSystem.ReadFile(Path, EFileAccess::Hash, [&Bytes](uint64 NumBytes) -> void*
	{
		Bytes.SetNumUninitialized(static_cast<int32>(NumBytes));
		return Bytes.GetData();
	});

	// A zero hash stands for a file that cannot be read
	return bRead ? FQueryHash::HashBuffer(Bytes.GetData(), static_cast<uint64>(Bytes.Num())) : FQueryHash();
}

void FileHashQuery(IQueryContext& Context, TOutputHandle<FQueryHash> OutHandle, uLang::CUTF8String Path)
{
	// Until hashes are supplied from outside, the only way to get one is to read the file.
	OutHandle.Finalize(HashFile(Context.GetFileSystem(), Path));
}

void ReadFileQuery(IQueryContext& Context, FOutputHandleUntyped OutHandle, uLang::CUTF8String Path, TQueryHandle<FQueryHash> ExpectedHash)
{
	const FQueryHash Expected = *ExpectedHash.Get();
	if (Expected.IsZero())
	{
		OutHandle.FinalizeEmpty();
		return;
	}

	TArray64<uint8> Bytes;
	const bool bRead = Context.GetFileSystem().ReadFile(Path, EFileAccess::Contents, [&Bytes](uint64 NumBytes) -> void*
	{
		Bytes.SetNumUninitialized(static_cast<int64>(NumBytes));
		return Bytes.GetData();
	});

	if (!bRead)
	{
		// The file went away after it was hashed. Stands in for aborting the query.
		UE_LOGF(LogVerseFileQueries, Error, "Could not read `%s`, which was hashed earlier.", Path.AsCString());
		OutHandle.FinalizeEmpty();
		return;
	}

	// Detect if the file changed after it was hashed as that would inject nondeterminism. Only logged for now.
	// The content hash of raw bytes is the hash of the file, so finalizing is the one hash pass.
	OutHandle.FinalizeBytes(MoveTemp(Bytes));
	const FQueryHash ActualHash = OutHandle.GetContentHash();
	if (ActualHash != Expected)
	{
		UE_LOGF(LogVerseFileQueries, Error, "`%s` was read at hash %ls, but its hash was %ls when requested.", Path.AsCString(), *LexToString(ActualHash), *LexToString(Expected));
	}
}
