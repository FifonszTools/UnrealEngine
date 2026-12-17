// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessCtti.h"
#include "QueryEngine/NessCoreBindings.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHash.h"

#include "Containers/Array.h"

#include "uLang/Common/Text/UTF8String.h"

class IQueryFileSystem;

// Hash of the file's bytes, zero if it cannot be opened
FQueryHash HashFile(IQueryFileSystem& FileSystem, const uLang::CUTF8String& Path);

// As HashFile.
// Depends on nothing the session tracks, so the session has to be told when it is out of date.
void FileHashQuery(IQueryContext& Context, TOutputHandle<FQueryHash> OutHandle, uLang::CUTF8String Path);

// The file's bytes. ExpectedHash is FileHashQuery's output for Path. The output is empty if that hash is zero.
void ReadFileQuery(IQueryContext& Context, FOutputHandleUntyped OutHandle, uLang::CUTF8String Path, TQueryHandle<FQueryHash> ExpectedHash);

struct FDirectoryEntry
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Name;
	FOffsetString DirPath; // The directory that holds it
	bool bIsDirectory = false;
};
NESS_REFLECT_STRUCT(, FDirectoryEntry, void, Name, DirPath, bIsDirectory);

struct FDirectoryListing
{
	static constexpr bool bUsesPackedSerializer = true;

	// Sorted by DirPath, then Name
	TOffsetArray<FDirectoryEntry> Entries;
};
NESS_REFLECT_STRUCT(, FDirectoryListing, void, Entries);

// Hash of the directory's saved FDirectoryListing, zero if it cannot be enumerated
FQueryHash HashDirectory(IQueryFileSystem& FileSystem, const uLang::CUTF8String& Path, bool bRecurse);

// As HashDirectory.
// Depends on nothing the session tracks, so the session has to be told when it is out of date.
void DirectoryHashQuery(IQueryContext& Context, TOutputHandle<FQueryHash> OutHandle, uLang::CUTF8String Path, bool bRecurse);

// The directory's entries. ExpectedHash is DirectoryHashQuery's output for Path and bRecurse. The output is empty if that hash is zero.
void DirectoryListingQuery(IQueryContext& Context, TOutputHandle<FDirectoryListing> OutHandle, uLang::CUTF8String Path, bool bRecurse, TQueryHandle<FQueryHash> ExpectedHash);
