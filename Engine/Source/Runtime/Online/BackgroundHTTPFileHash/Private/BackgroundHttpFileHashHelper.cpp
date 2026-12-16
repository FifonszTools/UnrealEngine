// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "BackgroundHttpFileHashHelper.h"
#include "BackgroundHttpFileHashPrivate.h"

#include "Algo/AllOf.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformFile.h"

#include "Hash/CityHash.h"

#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#include "BuildSettings.h"

DEFINE_LOG_CATEGORY(LogBackgroundHttpFileHash);

namespace UE::BackgroundHttpFileHash::Private
{
	// Different request IDs can hash to the same temp filename, so a mapping that recorded its ID only belongs to that ID.
	// Case-sensitive like the hash, so identities that differ in case never share a temp file after a collision.
	static bool IsMappingFor(const FURLTempFileMapping& Mapping, FStringView URLIdentity, const FString& RequestID)
	{
		return (!Mapping.RequestID.IsSet() || Mapping.RequestID->Equals(RequestID, ESearchCase::CaseSensitive))
			&& FBackgroundHttpFileHashHelper::GetURLIdentityForTempFile(Mapping.URL, RequestID).Equals(URLIdentity, ESearchCase::CaseSensitive);
	}
}

FString FURLTempFileMapping::ToString() const
{
	// if changed make sure to update the format expected in InitFromString!
	FString Result = FString::Printf(TEXT("-URL=%s -TempFilename=%s"), *URL, *TempFilename);
	if (RequestID.IsSet())
	{
		// Last and quoted: readers that don't know the field stop before it, and IDs may contain separators
		Result += FString::Printf(TEXT(" -RequestID=\"%s\""), **RequestID);
	}
	return Result;
}

bool FURLTempFileMapping::InitFromString(const FString& StringIn)
{
	FString URLIn;
	FString TempFilenameIn;

	const bool bDidSuccessfullyParse = FParse::Value(*StringIn, TEXT("-URL="), URLIn)
								&& FParse::Value(*StringIn, TEXT("-TempFilename="), TempFilenameIn);

	// Only set our values if all values parsed successfully
	if (bDidSuccessfullyParse)
	{
		URL = URLIn;
		TempFilename = TempFilenameIn;

		FString RequestIDIn;
		if (FParse::Value(*StringIn, TEXT("-RequestID="), RequestIDIn))
		{
			RequestID = MoveTemp(RequestIDIn);
		}
		else
		{
			RequestID.Reset();
		}
	}

	return bDidSuccessfullyParse;
}

void FBackgroundHttpFileHashHelper::LoadData()
{
	FWriteScopeLock _(URLFileMappingsLock);

	// No reason to load this data more then once
	if (!bHasLoadedURLData)
	{
		FString FileContents;
		const bool bLoadedFile = FFileHelper::LoadFileToString(FileContents, *GetURLMappingFilePathNoLock());
		if (bLoadedFile)
		{
			InitFromStringNoLock(FileContents);
		}
	}

	bHasLoadedURLData = true;
}

void FBackgroundHttpFileHashHelper::SaveData()
{
	FWriteScopeLock _(URLFileMappingsLock); // write due to bIsDirty

	if (!bIsDirty.exchange(false))
	{
		return;
	}

	// Only save to disk if we have already loaded the URLData or we will overwrite it with empty data!
	if (ensureAlwaysMsgf(bHasLoadedURLData, TEXT("Attempt to Save URL Mapping Data before calling LoadData! Skipping as otherwise we would overwrite our persistent data!")))
	{
		FFileHelper::SaveStringToFile(ToStringNoLock(), *GetURLMappingFilePathNoLock());
	}
}

const FString& FBackgroundHttpFileHashHelper::GetTemporaryRootPath()
{
	static FString BackgroundHttpDir = FPaths::Combine(FPlatformMisc::GamePersistentDownloadDir(), TEXT("BackgroundHttp"));
	return BackgroundHttpDir;
}

const FString& FBackgroundHttpFileHashHelper::GetTemporaryDownloadPath()
{
#if PLATFORM_ANDROID || PLATFORM_IOS
    static FString DownloadDir = FPaths::Combine(GetTemporaryRootPath(), BuildSettings::GetBranchName());
    return DownloadDir;
#else
    return GetTemporaryRootPath();
#endif
}

const FString& FBackgroundHttpFileHashHelper::GetTempFileExtension()
{
	static FString TempExtension = ".tmp";
	return TempExtension;
}

const FString& FBackgroundHttpFileHashHelper::GetURLMappingFilePathNoLock()
{
	static FString URLMappingFilePath = FPaths::Combine(GetTemporaryRootPath(), TEXT("URLMap"), TEXT("TempFileURLMappings.urlmap"));
	return URLMappingFilePath;
}

FString FBackgroundHttpFileHashHelper::GetFullPathOfTempFilename(const FString& TempFilename)
{
	// don't take lock here, as other methods taking lock call it
	FString FullFileName = FPaths::SetExtension(FPaths::GetCleanFilename(TempFilename), GetTempFileExtension());
	return FPaths::Combine(GetTemporaryDownloadPath(), FullFileName);
}

FString FBackgroundHttpFileHashHelper::ToString() const
{
	FReadScopeLock _(URLFileMappingsLock);
	return ToStringNoLock();
}

FString FBackgroundHttpFileHashHelper::ToStringNoLock() const
{
	FString ReturnedString;
	for(const TPair<FString, FURLTempFileMapping>& URLMapPair : URLFileMappings)
	{
		const FURLTempFileMapping& URLMapping = URLMapPair.Value;
		ReturnedString.Append(URLMapping.ToString());

		// Add a newline between each entry.
		// This needs to match what we are looking for between entries in InitFromString if changed!
		ReturnedString.Append(TEXT("\r\n"));
	}

	return MoveTemp(ReturnedString);
}

bool FBackgroundHttpFileHashHelper::InitFromString(const FString& StringIn)
{
	FWriteScopeLock _(URLFileMappingsLock);
	return InitFromStringNoLock(StringIn);
}

bool FBackgroundHttpFileHashHelper::InitFromStringNoLock(const FString& StringIn)
{
	// Grab a single line into it's own string
	FString CurrentLine;
	FString RestOfString = StringIn;

	bool bInitSuccess = true;

	// Parse each line of the string until we run out of data
	bool bStillHasMoreToParse = !RestOfString.IsEmpty();
	while (bStillHasMoreToParse)
	{
		// Entries are assumed to be split by a newline. Should be the same as what is setup in the ToString function!
		RestOfString.Split("\r\n", &CurrentLine, &RestOfString);

		// We still have something to parse, so lets go ahead and create an entry in the new mapp
		if (!CurrentLine.IsEmpty())
		{
			FURLTempFileMapping NewMapping;
			const bool bParsedSuccessfully = NewMapping.InitFromString(CurrentLine);

			if (ensureAlwaysMsgf(bParsedSuccessfully, TEXT("Invalid data found in supplied string! Invalid Line: %s"), *CurrentLine))
			{
				// This isn't saved separately as its just always the TempFilename
				FString HashForMap = NewMapping.TempFilename;

				NoteCollisionCountOfLoadedMappingNoLock(NewMapping);

				// Actually add an entry for the URLFileMapping
				URLFileMappings.Add(HashForMap, MoveTemp(NewMapping));
			}
			else
			{
				bInitSuccess = false;
			}
		}

		bStillHasMoreToParse = !RestOfString.IsEmpty();
	}

	bIsDirty = true;
	return bInitSuccess;
}

bool FBackgroundHttpFileHashHelper::FindTempFilenameMappingForURL(const FString& URL, const FString& RequestID, FString& OutTempFilename) const
{
	FReadScopeLock _(URLFileMappingsLock);

	const FURLTempFileMapping* FoundMapping = FindMappingForURLNoLock(URL, RequestID);
	if (nullptr != FoundMapping)
	{
		OutTempFilename = FoundMapping->TempFilename;
		return true;
	}

	return false;
}

const FString* FBackgroundHttpFileHashHelper::FindTempFilenameMappingForURL(const FString& URL) const
{
	FReadScopeLock _(URLFileMappingsLock);

	const FURLTempFileMapping* FoundMapping = FindMappingForURLNoLock(URL, {});
	if (nullptr != FoundMapping)
	{
		return &FoundMapping->TempFilename;
	}

	return nullptr;
}

FString FBackgroundHttpFileHashHelper::FindOrAddTempFilenameMappingForURL(const FString& URL, const FString& RequestID)
{
	FWriteScopeLock _(URLFileMappingsLock);

	const FURLTempFileMapping* FoundMapping = FindMappingForURLNoLock(URL, RequestID);
	if (nullptr != FoundMapping)
	{
		return (FoundMapping->TempFilename);
	}

	// Didn't find a valid old one, so lets add it
	uint32 CollisionCount = 0;
	FString Hash = FindValidFilenameHashForURLNoLock(URL, RequestID, &CollisionCount);
	HighestCollisionCount = FMath::Max(HighestCollisionCount, CollisionCount);
	FURLTempFileMapping& NewMapping = URLFileMappings.FindOrAdd(Hash);
	NewMapping.URL = URL;
	NewMapping.TempFilename = Hash;
	NewMapping.RequestID = RequestID;

	bIsDirty = true;
	return NewMapping.TempFilename;
}

bool FBackgroundHttpFileHashHelper::FindMappedURLForTempFilename(const FString& TempFilename, FString& OutMappedURL) const
{
	// Make sure we are only looking for the base temp filename instead of the full path
	FString BaseFilename = FPaths::GetBaseFilename(TempFilename);

	FReadScopeLock _(URLFileMappingsLock);

	const FURLTempFileMapping* FoundMapping = URLFileMappings.Find(BaseFilename);
	if (nullptr != FoundMapping)
	{
		OutMappedURL = FoundMapping->URL;
		return true;
	}
	else
	{
		return false;
	}
}

const FString* FBackgroundHttpFileHashHelper::FindMappedURLForTempFilename(const FString& TempFilename) const
{
	// Make sure we are only looking for the base temp filename instead of the full path
	FString BaseFilename = FPaths::GetBaseFilename(TempFilename);

	FReadScopeLock _(URLFileMappingsLock);

	const FURLTempFileMapping* FoundMapping = URLFileMappings.Find(BaseFilename);
	return (nullptr != FoundMapping) ? &(FoundMapping->URL) : nullptr;
}

const FURLTempFileMapping* FBackgroundHttpFileHashHelper::FindMappingForURLNoLock(const FString& URL, const FString& RequestID) const
{
	const FStringView Identity = GetURLIdentityForTempFile(URL, RequestID);
	FString Hash = FindValidFilenameHashForIdentityNoLock(Identity, RequestID);
	const FURLTempFileMapping* FoundMapping = URLFileMappings.Find(Hash);

	// We found an already existing entry for the given Hash, so return that temp file mapping
	if (nullptr != FoundMapping)
	{
		//Sanity check that these things match, shouldn't be required as we should always find a valid hash from FindValidFilenameHashForIdentity.
		//Compared by temp-file identity (host stripped when a RequestID names the resource): a mapping made for the same content on
		//another CDN root is this URL's mapping. View comparison - no allocation under the lock.
		if (ensureAlwaysMsgf(UE::BackgroundHttpFileHash::Private::IsMappingFor(*FoundMapping, Identity, RequestID), TEXT("Unexpected result from FindValidFilenameHashForIdentity! Did not match the existing URL! Found:%s , Expected:%s!"), *URL, *(FoundMapping->URL)))
		{
			return FoundMapping;
		}
	}

	return nullptr;
}

FString FBackgroundHttpFileHashHelper::FindValidFilenameHashForURLNoLock(const FString& URL, const FString& RequestID, uint32* OutCollisionCount) const
{
	return FindValidFilenameHashForIdentityNoLock(GetURLIdentityForTempFile(URL, RequestID), RequestID, OutCollisionCount);
}

FString FBackgroundHttpFileHashHelper::FindValidFilenameHashForIdentityNoLock(FStringView URLIdentity, const FString& RequestID, uint32* OutCollisionCount) const
{
	FString HashToReturn;
	uint32 CollisionCountToReturn = 0;
	FString FirstUnusedHash;
	uint32 FirstUnusedCollisionCount = 0;

	// Guards against an infinite loop on a logic error; never reached in practice
	const uint32 MaxCollisionsToTry = 200;

	for (uint32 CollisionCount = 0; CollisionCount < MaxCollisionsToTry; ++CollisionCount)
	{
		// Past the highest collision count in use nothing further can be ours
		if (!FirstUnusedHash.IsEmpty() && CollisionCount > HighestCollisionCount)
		{
			break;
		}

		FString Hash = GenerateHashedFilenameForURLNoLock(URLIdentity, RequestID, CollisionCount);
		const FURLTempFileMapping* FoundMapping = URLFileMappings.Find(Hash);
		if (FoundMapping == nullptr)
		{
			if (FirstUnusedHash.IsEmpty())
			{
				FirstUnusedHash = MoveTemp(Hash);
				FirstUnusedCollisionCount = CollisionCount;
			}
		}
		// Same request ID and identity; the host may differ, see GetURLIdentityForTempFile
		else if (UE::BackgroundHttpFileHash::Private::IsMappingFor(*FoundMapping, URLIdentity, RequestID))
		{
			UE_LOGF(LogBackgroundHttpFileHash, VeryVerbose, "Found valid existing URL Temp File Mapping for %.*ls and %ls at %ls", URLIdentity.Len(), URLIdentity.GetData(), *RequestID, *Hash);
			HashToReturn = MoveTemp(Hash);
			CollisionCountToReturn = CollisionCount;
			break;
		}
		else
		{
			UE_LOGF(LogBackgroundHttpFileHash, Log, "Collision for URL Mapping for %.*ls and %ls with %ls with hash %ls", URLIdentity.Len(), URLIdentity.GetData(), *RequestID, *(FoundMapping->URL), *Hash);
		}
	}

	if (HashToReturn.IsEmpty() && !FirstUnusedHash.IsEmpty())
	{
		UE_LOGF(LogBackgroundHttpFileHash, Verbose, "Found valid unused URL Temp File Mapping for %.*ls and %ls at %ls", URLIdentity.Len(), URLIdentity.GetData(), *RequestID, *FirstUnusedHash);
		HashToReturn = MoveTemp(FirstUnusedHash);
		CollisionCountToReturn = FirstUnusedCollisionCount;
	}

	if (OutCollisionCount != nullptr)
	{
		*OutCollisionCount = CollisionCountToReturn;
	}

	// If we didn't manage to find a valid hash above, fallback to our sanitized URL
	if (HashToReturn.IsEmpty())
	{
		const FString TempFilename = FPaths::MakeValidFileName(FString(URLIdentity) + RequestID);
		UE_LOGF(LogBackgroundHttpFileHash, Error, "Unable to find valid temp filename after max collisions for %.*ls and %ls! Falling back to using sanitized URL %ls. This shouldn't ever be required!", URLIdentity.Len(), URLIdentity.GetData(), *RequestID, *TempFilename);
		
		HashToReturn = TempFilename;
	}

	return MoveTemp(HashToReturn);
}

FStringView FBackgroundHttpFileHashHelper::GetURLIdentityForTempFile(FStringView URL, FStringView RequestID)
{
	// No RequestID: the URL is all that names the download, so the whole URL stays the identity (two unrelated services can
	// share a path). With an id: "scheme://host[:port]/path?query#fragment" -> "/path?query#fragment". The authority ends at
	// the FIRST of '/', '?' or '#' (RFC 3986): a query-only URL such as "https://host?file=a/b" has an empty path and must
	// keep its whole query ("?file=a/b") - searching for the first '/' alone would return "/b" and collapse different
	// query-only URLs onto one temp file. A bare host yields the empty identity. Returned as a view - nothing allocates.
	if (RequestID.IsEmpty())
	{
		return URL;
	}
	const int32 SchemeEnd = URL.Find(TEXTVIEW("://"));
	if (SchemeEnd == INDEX_NONE)
	{
		return URL;
	}
	for (int32 Index = SchemeEnd + 3; Index < URL.Len(); ++Index)
	{
		const TCHAR Char = URL[Index];
		if (Char == TEXT('/') || Char == TEXT('?') || Char == TEXT('#'))
		{
			return URL.Mid(Index);
		}
	}
	return URL.Mid(URL.Len());
}

FString FBackgroundHttpFileHashHelper::GenerateHashedFilenameForURLNoLock(FStringView URLIdentity, const FString& RequestID, uint32 CollisionCount)
{
	// Hash the identity (host-less when a RequestID names the resource - see GetURLIdentityForTempFile): the same file fetched
	// from another CDN root (fail-over, or a root list that differs between Wi-Fi and cellular) must map to the same temp file
	// so its partial bytes resume instead of being orphaned.
	const FString CompleteString = FString::Printf(TEXT("%.*s|%s"), URLIdentity.Len(), URLIdentity.GetData(), *RequestID);
	const TArray<TCHAR, FString::AllocatorType>& UnderlyingCharData = CompleteString.GetCharArray();
	const uint32 Hash = CityHash32(reinterpret_cast<const char*>(UnderlyingCharData.GetData()), (UnderlyingCharData.Num() * sizeof(TCHAR)));
	return FPaths::MakeValidFileName(FString::Printf(TEXT("%d%d"), Hash, CollisionCount));
}

void FBackgroundHttpFileHashHelper::NoteCollisionCountOfLoadedMappingNoLock(const FURLTempFileMapping& Mapping)
{
	const FString RequestID = Mapping.RequestID.Get(FString());
	const FStringView Identity = GetURLIdentityForTempFile(Mapping.URL, RequestID);

	// The filename is the hash followed by the collision count, so the count-0 name minus its trailing '0' is the prefix
	const FString Prefix = GenerateHashedFilenameForURLNoLock(Identity, RequestID, 0).LeftChop(1);
	if (!Mapping.TempFilename.StartsWith(Prefix, ESearchCase::CaseSensitive))
	{
		return;
	}

	const FStringView CountText = FStringView(Mapping.TempFilename).RightChop(Prefix.Len());
	if (CountText.IsEmpty() || !Algo::AllOf(CountText, [](TCHAR Char) { return FChar::IsDigit(Char); }))
	{
		return;
	}

	const uint64 CollisionCount = FCString::Strtoui64(CountText.GetData(), nullptr, 10);
	HighestCollisionCount = static_cast<uint32>(FMath::Max<uint64>(HighestCollisionCount, FMath::Min<uint64>(CollisionCount, MAX_uint32)));
}

void FBackgroundHttpFileHashHelper::DeleteURLMappingsWithoutTempFiles()
{
	FWriteScopeLock _(URLFileMappingsLock);

	TArray<FString> MappingsToRemove;

	for (const TPair<FString, FURLTempFileMapping>& Entry : URLFileMappings)
	{
		const FString FullFilePathForEntry = GetFullPathOfTempFilename(Entry.Value.TempFilename);
		if (!FPaths::FileExists(FullFilePathForEntry))
		{
			MappingsToRemove.Add(Entry.Key);
		}
	}

	for (const FString& Key : MappingsToRemove)
	{
		URLFileMappings.Remove(Key);
	}
	
	bIsDirty = true;
}

void FBackgroundHttpFileHashHelper::RemoveURLMapping(const FString& URL, const FString& RequestID)
{
	FWriteScopeLock _(URLFileMappingsLock);

	const FString Hash = FindValidFilenameHashForURLNoLock(URL, RequestID);
	URLFileMappings.Remove(Hash);
	
	bIsDirty = true;
}
