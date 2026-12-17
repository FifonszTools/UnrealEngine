// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryContext.h"

#include "QueryEngine/FileQueries.h"

#include "uLang/Common/Text/FilePathUtils.h"

IQueryContext* GCurrentQueryContext = nullptr;

TQueryHandleUntyped IQueryContext::ReadFile(const uLang::CUTF8String& Path)
{
	const uLang::CUTF8String NormalizedPath = uLang::FilePathUtils::NormalizePath(Path);

	const TQueryHandle<FQueryHash> Hash = Execute(FileHashQuery, NormalizedPath);
	return Execute(ReadFileQuery, NormalizedPath, Hash);
}

TQueryHandle<FDirectoryListing> IQueryContext::ListDirectory(const uLang::CUTF8String& Path, bool bRecurse)
{
	const uLang::CUTF8String NormalizedPath = uLang::FilePathUtils::NormalizePath(Path);

	const TQueryHandle<FQueryHash> Hash = Execute(DirectoryHashQuery, NormalizedPath, bRecurse);
	return Execute(DirectoryListingQuery, NormalizedPath, bRecurse, Hash);
}
