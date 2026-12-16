// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

//Simple data wrapper used to hold a mapping of a URL to the temp file holding the finished download of that URL in the BackgroundHTTP Temp folder
struct FURLTempFileMapping
{
public:
	FString URL;
	FString TempFilename;
	// Request ID the temp file belongs to. Unset when the saved mapping has none; such a mapping matches on URL identity alone.
	TOptional<FString> RequestID;

	FURLTempFileMapping()
		: URL()
		, TempFilename()
	{
	}
	
	FURLTempFileMapping(const FString& URLIn, const FString& TempFilenameIn)
		: URL(URLIn)
		, TempFilename(TempFilenameIn)
	{
	}
	
	//Creates an FString representation of this FURLTempFileMapping
	FString ToString() const;
	
	//Sets the values of this FURLTempFileMapping from the string representation
	//Returns if the parse was successful or not
	bool InitFromString(const FString& StringIn);
};

/**
*Helper that handles generating unique hashed file paths to use store to store BackgroundHTTP work once completed.
*Can be saved and loaded to/from disk to handle persistence across session when background work is compelted without any
*usefull program state.
*NOTE: This is in it's own separate module as some platforms (IOS, etc.) need to include this functionality in ApplicationCore
*and thus fully adding a dependency to those modules on BackgroundHTTP would not work
*/
class FBackgroundHttpFileHashHelper
{
public:
	FBackgroundHttpFileHashHelper()
		: bHasLoadedURLData(false)
		, bIsDirty(false)
		, URLFileMappings()
		, URLFileMappingsLock()
	{
	}

	// Handles loading URL Mapping data from disk. No operation if data has previously been loaded.
	BACKGROUNDHTTPFILEHASH_API void LoadData();

	// Handles saving URL Mapping data to disk. No operation if data isn't dirty
	BACKGROUNDHTTPFILEHASH_API void SaveData();

	// Creates an FString representation of this FBackgroundHttpFileHashHelper's URL mappings. Used for serializing to/from disk
	BACKGROUNDHTTPFILEHASH_API FString ToString() const;

	// Sets the values of this FBackgroundHttpFileHashHelper from the string representation
	// Returns if the parse was successful or not
	BACKGROUNDHTTPFILEHASH_API bool InitFromString(const FString& StringIn);

	// Looks for a temp filename mapping for the given URL. If one isn't found returns false and does NOT generate one.
	BACKGROUNDHTTPFILEHASH_API bool FindTempFilenameMappingForURL(const FString& URL, const FString& RequestID, FString& OutTempFilename) const;
	UE_DEPRECATED(5.8, "Please use FindTempFilenameMappingForURL with RequestID and reference out arguments instead")
	BACKGROUNDHTTPFILEHASH_API const FString* FindTempFilenameMappingForURL(const FString& URL) const;

	// Looks for a temp filename mapping for the given URL. If one isn't found a new one is generated and returned.
	// Returns a copy, since other threads may change the mappings as soon as the lock is released.
	BACKGROUNDHTTPFILEHASH_API FString FindOrAddTempFilenameMappingForURL(const FString& URL, const FString& RequestID);

	// Removes URL mapping
	BACKGROUNDHTTPFILEHASH_API void RemoveURLMapping(const FString& URL, const FString& RequestID);
	UE_DEPRECATED(5.8, "Please use RemoveURLMapping with RequestID argument instead")
	void RemoveURLMapping(const FString& URL) { RemoveURLMapping(URL, {}); }

	// Looks for a URL mapped to the supplied TempFilename. Nullptr returned if one isn't found
	BACKGROUNDHTTPFILEHASH_API bool FindMappedURLForTempFilename(const FString& TempFilename, FString& OutMappedURL) const;

	UE_DEPRECATED(5.7, "Please use FindMappedURLForTempFilename with reference out argument instead")
	BACKGROUNDHTTPFILEHASH_API const FString* FindMappedURLForTempFilename(const FString& TempFilename) const;

	// Deletes any URLMapping that doesn't have a corresponding Temp file actually on disk.
	BACKGROUNDHTTPFILEHASH_API void DeleteURLMappingsWithoutTempFiles();

	// Get our base directory used to store Temp files
	static BACKGROUNDHTTPFILEHASH_API const FString& GetTemporaryRootPath();

    // Get temporary download path
    static BACKGROUNDHTTPFILEHASH_API const FString& GetTemporaryDownloadPath();
    
	// Helper function that returns the file extension used by our BackgroundHTTP temp files
	static BACKGROUNDHTTPFILEHASH_API const FString& GetTempFileExtension();

	// Helper function that returns a full path representation of the given TempFilename
	static BACKGROUNDHTTPFILEHASH_API FString GetFullPathOfTempFilename(const FString& TempFilename);

	// The part of a URL that identifies a download for temp-file purposes. A view into URL - never allocates.
	//  - With a non-empty RequestID: the URL with its scheme and authority removed ("/path?query#fragment"; a query-only URL
	//    keeps its whole query, so "https://host?file=a/b" -> "?file=a/b"). The same content is served from several CDN roots
	//    (fail-over lists, roots that differ between networks - an internal cache on Wi-Fi, a public CDN on cellular), so keying
	//    a temp file on the full URL made a partial download unresumable as soon as the first root changed between sessions.
	//    The RequestID is part of the hash and of the ownership check, so a request only ever meets temp files that another
	//    request with the SAME id created for the same path - callers that supply ids (the install bundle sources) name the
	//    resource with them.
	//  - With an empty RequestID (the deprecated URL-only overloads, callers that identify a download by URL alone): the full
	//    URL, as before. Two unrelated services can share a path ("/manifest.json"); without an id nothing else tells them
	//    apart, so they must not share a temp file.
	// URLs without "://" are returned whole. Case is preserved, and identities are compared case-sensitively like the temp filename hash.
	static BACKGROUNDHTTPFILEHASH_API FStringView GetURLIdentityForTempFile(FStringView URL, FStringView RequestID);

private:
	// Same as ToString but doesn't take a lock 
	BACKGROUNDHTTPFILEHASH_API FString ToStringNoLock() const;

	// Same as InitFromString but doesn't take a lock 
	BACKGROUNDHTTPFILEHASH_API bool InitFromStringNoLock(const FString& StringIn);

	// Helper function that just returns the filepath we use to save/load our URL mapping data
	static BACKGROUNDHTTPFILEHASH_API const FString& GetURLMappingFilePathNoLock();

	// Looks for a temp filename mapping for the given URL. If one isn't found returns nullptr an does NOT generate one.
	BACKGROUNDHTTPFILEHASH_API const FURLTempFileMapping* FindMappingForURLNoLock(const FString& URL, const FString& RequestID) const;

	// Finds the hash that should be used to refer to this URL+RequestID. Either finds the hash used in the map to reference the
	// URLFileMappings entry for this URL+RequestID or returns the hash we should use (the next valid hash entry) without inserting it into the map.
	// OutCollisionCount receives the collision count of the returned hash.
	BACKGROUNDHTTPFILEHASH_API FString FindValidFilenameHashForURLNoLock(const FString& URL, const FString& RequestID, uint32* OutCollisionCount = nullptr) const;
	// Same, for an identity the caller already derived with GetURLIdentityForTempFile (derived once per lookup; the collision
	// loop and the ownership checks run under URLFileMappingsLock and must not re-derive or allocate per iteration).
	BACKGROUNDHTTPFILEHASH_API FString FindValidFilenameHashForIdentityNoLock(FStringView URLIdentity, const FString& RequestID, uint32* OutCollisionCount = nullptr) const;

	// Raises HighestCollisionCount to the collision count a loaded mapping's filename was generated with, when it can be derived
	void NoteCollisionCountOfLoadedMappingNoLock(const FURLTempFileMapping& Mapping);

	// Creates a hashed Filename with a modifier for the given collision count.
	static BACKGROUNDHTTPFILEHASH_API FString GenerateHashedFilenameForURLNoLock(FStringView URLIdentity, const FString& RequestID, uint32 CollisionCount);

	// Used to make sure that we have called LoadData before any operations that depend on it
	std::atomic<bool> bHasLoadedURLData;

	// Tracks if we have changed data since our last call to SaveData()
	std::atomic<bool> bIsDirty;

	// Stores our FURLTempFileMapping mapped to a Hashed filename
	TMap<FString, FURLTempFileMapping> URLFileMappings;

	// Highest collision count of any mapping. Removing a mapping leaves later collision counts of its hash in place, so
	// lookups keep probing past unused hashes up to this count.
	uint32 HighestCollisionCount = 0;

	// Access lock for URLFileMappings
	mutable FRWLock URLFileMappingsLock;
};

typedef TSharedRef<FBackgroundHttpFileHashHelper, ESPMode::ThreadSafe> BackgroundHttpFileHashHelperRef;
typedef TSharedPtr<FBackgroundHttpFileHashHelper, ESPMode::ThreadSafe> BackgroundHttpFileHashHelperPtr;
