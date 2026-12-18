// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "uLang/SourceProject/IFileSystem.h"

namespace UE::VerseCodeModel
{

/**
 * uLang's file system over the engine's file manager, for the project a local compile loads from the .vproject. It
 * holds no state, so each compile makes one of its own: the file system of a project is counted by every file of it,
 * without atomics, and must not be shared with another unit or with Solaris. Reads and walks only; what a compile
 * never does fails.
 */
class FFileSystem final : public uLang::IFileSystem
{
public:
	//~ Begin uLang::IFileSystem interface
	virtual bool IterateDirectory(const char* Directory, bool bRecurse, const CFileDirectoryVisitor& Visitor, bool bIsVisitorThreadSafe = false) override;
	virtual bool FileRead(const char* FilePath, const CFileMemAllocator& Allocator) override;
	virtual bool FileWrite(const char* FilePath, const char* Output, const size_t ByteSize, const EWriteFlags WriteFlags = EWriteFlags::None) override;
	virtual bool DeleteFile(const char* FilePath) override;
	virtual bool IsFileNewer(const char* FilePath, const char* ComparisonPath) override;
	virtual bool CopyFile(const char* SourcePath, const char* DestinationPath) override;
	virtual bool DoesFileExist(const char* FilePath) override;
	virtual bool GetFilenameOnDisk(const char* FilePath, uLang::CUTF8String& OutFilenameOnDisk) override;
	virtual bool CreateDirectory(const char* DirPath) override;
	virtual bool DeleteDirectory(const char* DirPath) override;
	virtual bool DoesDirectoryExist(const char* DirPath) override;
	virtual bool FindTempDir(uLang::CUTF8String& OutDir) const override;
	virtual bool MakeTempFile(uLang::CUTF8String& OutFilename) override;
	virtual bool GetCurrentWorkingDirectory(uLang::CUTF8String& OutWorkingDirectory) override;
	virtual bool IsReadOnly(const char* Filename) override;
	virtual bool SetReadOnly(const char* Filename, const bool bReadOnly) override;
	//~ End uLang::IFileSystem interface
};

} // namespace UE::VerseCodeModel
