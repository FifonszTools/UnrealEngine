// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Apple/ApplePlatformFile.h"
#include "Containers/UnrealString.h"

class IFileHandle;
class FApplePlatformFile;


/**
 * iOS File I/O implementation
**/
class FIOSPlatformFile : public FApplePlatformFile
{
protected:
	CORE_API virtual FString NormalizeFilename(const TCHAR* Filename) override;
	CORE_API virtual FString NormalizeDirectory(const TCHAR* Directory) override;

public:
	CORE_API FIOSPlatformFile();

	//virtual bool Initialize(IPlatformFile* Inner, const TCHAR* CommandLineParam) override;

	CORE_API virtual bool FileExists(const TCHAR* Filename) override;
	CORE_API virtual int64 FileSize(const TCHAR* Filename) override;
	CORE_API virtual int64 GetDeallocationGranularity(const TCHAR* Path) override;
	CORE_API virtual int64 GetAllocatedFileSize(const TCHAR* Filename) override;
	CORE_API virtual bool DeleteFile(const TCHAR* Filename) override;
	CORE_API virtual bool IsReadOnly(const TCHAR* Filename) override;
	CORE_API virtual bool MoveFile(const TCHAR* To, const TCHAR* From) override;
	CORE_API virtual bool SetReadOnly(const TCHAR* Filename, bool bNewReadOnlyValue) override;

	CORE_API virtual FDateTime GetTimeStamp(const TCHAR* Filename) override;
	CORE_API virtual void SetTimeStamp(const TCHAR* Filename, const FDateTime DateTime) override;
	CORE_API virtual FDateTime GetAccessTimeStamp(const TCHAR* Filename) override;
	CORE_API virtual FString GetFilenameOnDisk(const TCHAR* Filename) override;
    
    CORE_API virtual FString ConvertToAbsolutePathForExternalAppForRead( const TCHAR* Filename ) override;
    CORE_API virtual FString ConvertToAbsolutePathForExternalAppForWrite( const TCHAR* Filename ) override;

	CORE_API virtual FFileStatData GetStatData(const TCHAR* FilenameOrDirectory) override;

	CORE_API virtual IFileHandle* OpenRead(const TCHAR* Filename, bool bAllowWrite = false) override;
	CORE_API virtual IFileHandle* OpenWrite(const TCHAR* Filename, bool bAppend = false, bool bAllowRead = false) override;

	CORE_API virtual bool DirectoryExists(const TCHAR* Directory) override;
	CORE_API virtual bool CreateDirectory(const TCHAR* Directory) override;
	CORE_API virtual bool DeleteDirectory(const TCHAR* Directory) override;

	CORE_API virtual bool IterateDirectory(const TCHAR* Directory, FDirectoryVisitor& Visitor) override;
	CORE_API virtual bool IterateDirectoryStat(const TCHAR* Directory, FDirectoryStatVisitor& Visitor) override;

	CORE_API virtual bool DoesCreatePublicFiles() override;
	CORE_API virtual void SetCreatePublicFiles(bool bCreatePublicFilesIn) override;
	
	// If app has a Shared File Container via the AppGroups capability, return the
	// path or an empty string if it's not found
	static CORE_API FString GetSharedContainerPath(const TCHAR* AppGroupID);
	
protected:
	CORE_API virtual FString ConvertToPlatformPath(const FString& Filename, bool bForWrite, bool bIsPublicWrite) override;
	CORE_API virtual int32 OpenFileForMemMap(const FString& NormalizedFilename, EOpenMappedFlags OpenOptions, FString& OutFinalPath) override;

private:
	bool IterateDirectoryCommon(const TCHAR* Directory, const TFunctionRef<bool(struct dirent*)>& Visitor);

	FString ReadDirectory;
	FString WriteDirectory;
	
	bool bCreatePublicFiles;
};
