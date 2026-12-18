// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelFileSystem.h"

#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
#include "Serialization/Archive.h"
#include "Templates/UniquePtr.h"
#include "ULangUEUtils.h"

namespace UE::VerseCodeModel
{

namespace Private
{
	/** Hands uLang what Solaris's file system broker does: the file's name, and the full path of its folder. */
	class FFileSystemVisitor final : public IPlatformFile::FDirectoryVisitor
	{
	public:
		FFileSystemVisitor(const uLang::IFileSystem::CFileDirectoryVisitor& InVisitor, bool bIsVisitorThreadSafe)
			: IPlatformFile::FDirectoryVisitor(bIsVisitorThreadSafe ? EDirectoryVisitorFlags::ThreadSafe : EDirectoryVisitorFlags::None)
			, Visitor(InVisitor)
		{
		}

		virtual bool Visit(const TCHAR* FilenameOrDirectory, bool bIsDirectory) override
		{
			const FString Path(FilenameOrDirectory);
			const FString FileName = FPaths::GetCleanFilename(Path);
			const FString DirPath = FPaths::ConvertRelativePathToFull(FPaths::GetPath(Path));
			return Visitor(FULangConversionUtils::FStringToULangStr(FileName).AsCString(), FULangConversionUtils::FStringToULangStr(DirPath).AsCString(), bIsDirectory);
		}

	private:
		const uLang::IFileSystem::CFileDirectoryVisitor& Visitor;
	};
}

bool FFileSystem::IterateDirectory(const char* Directory, bool bRecurse, const CFileDirectoryVisitor& Visitor, bool bIsVisitorThreadSafe)
{
	Private::FFileSystemVisitor EngineVisitor(Visitor, bIsVisitorThreadSafe);
	return bRecurse
		? IFileManager::Get().IterateDirectoryRecursively(UTF8_TO_TCHAR(Directory), EngineVisitor)
		: IFileManager::Get().IterateDirectory(UTF8_TO_TCHAR(Directory), EngineVisitor);
}

bool FFileSystem::FileRead(const char* FilePath, const CFileMemAllocator& Allocator)
{
	// The bytes as they are on disk: uLang strips a UTF-8 byte order mark and refuses UTF-16 itself.
	const TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(UTF8_TO_TCHAR(FilePath)));
	if (!Reader.IsValid())
	{
		return false;
	}

	const int64 Size = Reader->TotalSize();
	if (Size <= 0)
	{
		return true;
	}

	void* const Memory = Allocator(static_cast<size_t>(Size));
	if (Memory == nullptr)
	{
		return false;
	}

	Reader->Serialize(Memory, Size);
	return !Reader->IsError();
}

bool FFileSystem::FileWrite(const char* FilePath, const char* Output, const size_t ByteSize, const EWriteFlags WriteFlags)
{
	return false;
}

bool FFileSystem::DeleteFile(const char* FilePath)
{
	return false;
}

bool FFileSystem::IsFileNewer(const char* FilePath, const char* ComparisonPath)
{
	FDateTime TimeStamp;
	FDateTime ComparisonTimeStamp;
	IFileManager::Get().GetTimeStampPair(UTF8_TO_TCHAR(FilePath), UTF8_TO_TCHAR(ComparisonPath), TimeStamp, ComparisonTimeStamp);
	return TimeStamp > ComparisonTimeStamp;
}

bool FFileSystem::CopyFile(const char* SourcePath, const char* DestinationPath)
{
	return false;
}

bool FFileSystem::DoesFileExist(const char* FilePath)
{
	return IFileManager::Get().FileExists(UTF8_TO_TCHAR(FilePath));
}

bool FFileSystem::GetFilenameOnDisk(const char* FilePath, uLang::CUTF8String& OutFilenameOnDisk)
{
	const FString FilenameOnDisk = IFileManager::Get().GetFilenameOnDisk(UTF8_TO_TCHAR(FilePath));
	if (FilenameOnDisk.IsEmpty())
	{
		return false;
	}

	OutFilenameOnDisk = FULangConversionUtils::FStringToULangStr(FilenameOnDisk);
	return true;
}

bool FFileSystem::CreateDirectory(const char* DirPath)
{
	return false;
}

bool FFileSystem::DeleteDirectory(const char* DirPath)
{
	return false;
}

bool FFileSystem::DoesDirectoryExist(const char* DirPath)
{
	return IFileManager::Get().DirectoryExists(UTF8_TO_TCHAR(DirPath));
}

bool FFileSystem::FindTempDir(uLang::CUTF8String& OutDir) const
{
	OutDir = FULangConversionUtils::FStringToULangStr(FPlatformProcess::UserTempDir());
	return true;
}

bool FFileSystem::MakeTempFile(uLang::CUTF8String& OutFilename)
{
	return false;
}

bool FFileSystem::GetCurrentWorkingDirectory(uLang::CUTF8String& OutWorkingDirectory)
{
	OutWorkingDirectory = FULangConversionUtils::FStringToULangStr(FPlatformProcess::GetCurrentWorkingDirectory());
	return true;
}

bool FFileSystem::IsReadOnly(const char* Filename)
{
	return IFileManager::Get().IsReadOnly(UTF8_TO_TCHAR(Filename));
}

bool FFileSystem::SetReadOnly(const char* Filename, const bool bReadOnly)
{
	return false;
}

} // namespace UE::VerseCodeModel
