// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
#include "Templates/UnrealTemplate.h"

#include "ULangUEUtils.h"
#include "uLang/SourceProject/IFileSystem.h"

class AUTORTFM_DISABLE FSolFileSystemBroker final : public uLang::IFileSystem
{
public:
	virtual bool IterateDirectory(const char* Directory, bool bRecursive, const CFileDirectoryVisitor& Visitor, bool bIsVisitorThreadSafe) override
	{
		class AUTORTFM_ENABLE FSolVisitor : public IPlatformFile::FDirectoryVisitor
		{
		public:
			const CFileDirectoryVisitor& Visitor;
			FSolVisitor(const CFileDirectoryVisitor& InVisitor, bool bIsVisitorThreadSafe)
				: IPlatformFile::FDirectoryVisitor(bIsVisitorThreadSafe ? EDirectoryVisitorFlags::ThreadSafe : EDirectoryVisitorFlags::None)
				, Visitor(InVisitor)
			{
			}

			virtual bool Visit(const TCHAR* FilenameOrDirectory, bool bIsDirectory) override
			{
				const FString PathStr(FilenameOrDirectory);
				const FString FileName = FPaths::GetCleanFilename(PathStr);
				const FString DirPath = FPaths::ConvertRelativePathToFull(FPaths::GetPath(PathStr));

				return Visitor(FULangConversionUtils::FStringToULangStr(FileName).AsCString(), FULangConversionUtils::FStringToULangStr(DirPath).AsCString(), bIsDirectory);
			}
		};

		FSolVisitor UeVisitor(Visitor, bIsVisitorThreadSafe);

		bool bResult = false;
		if (bRecursive)
		{
			bResult = IFileManager::Get().IterateDirectoryRecursively(UTF8_TO_TCHAR(Directory), UeVisitor);
		}
		else
		{
			bResult = IFileManager::Get().IterateDirectory(UTF8_TO_TCHAR(Directory), UeVisitor);
		}
		return bResult;
	}

	virtual bool FileRead(const char* FilePath, const CFileMemAllocator& Allocator) override
	{
		TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(UTF8_TO_TCHAR(FilePath)));
		if (!Reader)
		{
			return false;
		}

		int64 Size = Reader->TotalSize();
		if (!Size)
		{
			return true;
		}

		void* Memory = Allocator(IntCastChecked<size_t>(Size));
		Reader->Serialize(Memory, Size);

		return true;
	}

	virtual bool FileWrite(const char* FilePath, const char* Output, const size_t ByteSize, const EWriteFlags WriteFlags = EWriteFlags::None) override
	{
		int32_t Flags = 0;
		if (WriteFlags & EWriteFlags::EvenIfReadOnly)
		{
			Flags |= EFileWrite::FILEWRITE_EvenIfReadOnly;
		}
		TUniquePtr<FArchive> Writer(IFileManager::Get().CreateFileWriter(UTF8_TO_TCHAR(FilePath), Flags));
		if (!Writer)
		{
			return false;
		}

		Writer->Serialize((void*)(Output), ByteSize);
		return true;
	}

	virtual bool DeleteFile(const char* FilePath) override
	{
		return IFileManager::Get().Delete(UTF8_TO_TCHAR(FilePath), /* RequireExists */true, /*EvenReadOnly*/true, /*Quiet*/true);
	}

	virtual bool IsFileNewer(const char* FilePath, const char* ComparisonPath) override 
	{
		FDateTime Lhs, Rhs;
		IFileManager::Get().GetTimeStampPair(UTF8_TO_TCHAR(FilePath), UTF8_TO_TCHAR(ComparisonPath), Lhs, Rhs);
		return Lhs > Rhs;
	}

	virtual bool CopyFile(const char* SourcePath, const char* DestinationPath) override
	{
		const bool bReplace = true;
		const bool bEvenIfReadOnly = true;
		const bool bAttributes = false;
		return IFileManager::Get().Copy(UTF8_TO_TCHAR(DestinationPath), UTF8_TO_TCHAR(SourcePath), bReplace, bEvenIfReadOnly, bAttributes) == COPY_OK;
	}

	virtual bool DoesFileExist(const char* FilePath) override
	{
		return IFileManager::Get().FileExists(UTF8_TO_TCHAR(FilePath));
	}

	virtual bool GetFilenameOnDisk(const char* FilePath, uLang::CUTF8String& OutFilenameOnDisk) override
	{
		FString FilenameOnDiskFString = IFileManager::Get().GetFilenameOnDisk(UTF8_TO_TCHAR(FilePath));
		if (FilenameOnDiskFString.Len())
		{
			OutFilenameOnDisk = FULangConversionUtils::FStringToULangStr(FilenameOnDiskFString);
			return true;
		}
		else
		{
			return false;
		}
	}

	virtual bool CreateDirectory(const char* DirPath) override
	{
		return IFileManager::Get().MakeDirectory(UTF8_TO_TCHAR(DirPath), true);
	}

	virtual bool DeleteDirectory(const char* DirPath) override 
	{
		const bool bRequireExists = false;
		const bool bTree = true;
		return IFileManager::Get().DeleteDirectory(UTF8_TO_TCHAR(DirPath), bRequireExists, bTree);
	}

	virtual bool DoesDirectoryExist(const char* DirPath) override 
	{
		return IFileManager::Get().DirectoryExists(UTF8_TO_TCHAR(DirPath));
	}

	virtual bool GetCurrentWorkingDirectory(uLang::CUTF8String& OutWorkingDirectory) override
	{
		OutWorkingDirectory = FULangConversionUtils::FStringToULangStr(FPlatformProcess::GetCurrentWorkingDirectory());
		return true;
	}

	/// @copydoc IFileSystem::FindTempDir(CUTF8String& OutDir)
	virtual bool FindTempDir(uLang::CUTF8String& OutDir) const override
	{
		const TCHAR* UserTempDirPath = FPlatformProcess::UserTempDir();
		OutDir = FULangConversionUtils::FStringToULangStr(UserTempDirPath);
		return true;
	};

	/// @copydoc IFileSystem::MakeTempFile(CUTF8String& OutFilename)
	virtual bool MakeTempFile(uLang::CUTF8String& OutFilename) override
	{
		uLang::CUTF8String TempDirPath;
		const bool bTempDirFound = this->FindTempDir(TempDirPath);
		if (!bTempDirFound)
		{
			return false;
		}
		const FString TempFilename = FPaths::CreateTempFilename(*FULangConversionUtils::ULangStrToFString(TempDirPath), TEXT("tmp"), TEXT(".tmp"));
		const bool bFileCreated = this->FileWrite(TCHAR_TO_UTF8(*TempFilename), "", 0, EWriteFlags::None);
		OutFilename = FULangConversionUtils::FStringToULangStr(TempFilename);
		return bFileCreated;
	}

	virtual bool IsReadOnly(const char* Filename) override
	{
		return FPlatformFileManager::Get().GetPlatformFile().IsReadOnly(UTF8_TO_TCHAR(Filename));
	}

	virtual bool SetReadOnly(const char* Filename, const bool bReadOnly) override
	{
		return FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(UTF8_TO_TCHAR(Filename), true);
	}
};
