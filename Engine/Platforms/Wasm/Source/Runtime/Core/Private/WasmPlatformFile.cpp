// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	WasmFile.cpp: Wasm platform implementations of File functions

	NOTE: this file should closely match [ LinuxPlatformFile.cpp ]
		the only difference is "local" storage has special handler (which is
		going to change in the near future when wasm starts using the ASMFS)

=============================================================================*/

#include "WasmPlatformFile.h"

#include "CoreTypes.h"
#include "HAL/PlatformMath.h"
#include "HAL/PlatformProcess.h"
#include "Misc/DateTime.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Containers/UnrealString.h"
#include "Containers/StringConv.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"
#include "Misc/App.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <utime.h>

#include <emscripten/em_asm.h>
#include <emscripten/wasmfs.h>
#include <stdlib.h>

#ifndef O_BINARY
	#define O_BINARY 0
#endif

DEFINE_LOG_CATEGORY_STATIC(LogWasmPlatformFile, Log, All);

// make an FTimeSpan object that represents the "epoch" for time_t (from a stat struct)
const FDateTime WasmEpoch(1970, 1, 1);

namespace
{
	FFileStatData WasmStatToUEFileData(struct stat& FileInfo)
	{
		const bool bIsDirectory = S_ISDIR(FileInfo.st_mode);

		int64 FileSize = -1;
		if (!bIsDirectory)
		{
			FileSize = FileInfo.st_size;
		}

		return FFileStatData(
			WasmEpoch + FTimespan::FromSeconds((double)FileInfo.st_ctime),
			WasmEpoch + FTimespan::FromSeconds((double)FileInfo.st_atime),
			WasmEpoch + FTimespan::FromSeconds((double)FileInfo.st_mtime),
			FileSize,
			bIsDirectory,
			!!(FileInfo.st_mode & S_IWUSR)
			);
	}
}

/**
 * Wasm file handle implementation
**/
class CORE_API FFileHandleWasm : public IFileHandle
{
	enum {READWRITE_SIZE = 1024 * 1024};
	int32 FileHandle;

	FORCEINLINE bool IsValid()
	{
		return FileHandle != -1;
	}

public:
	FFileHandleWasm(int32 InFileHandle, const TCHAR* InFilename)
		: FileHandle(InFileHandle)
		, Filename(InFilename)
	{
		check(FileHandle > -1);
		check(Filename.Len() > 0);

		bUseLocalStorage = Filename.Contains(FString(FApp::GetProjectName()) + TEXT("/Saved/"));
		if ( bUseLocalStorage )
		{
			// currently, need to setup IndexDB mount point -- but this is going to change in the near future to ASMFS
			// currently, SaveGame only really needs this for now -- but, that stuff is implimented in WasmSaveGameSystem.cpp
			// OTOH, Saved/Config/*.ini could also use this persistent feature
		}
	}

	virtual ~FFileHandleWasm()
	{
		close(FileHandle);
		FileHandle = -1;
	}

	virtual int64 Tell() override
	{
		check(IsValid());
		return lseek(FileHandle, 0, SEEK_CUR);
	}

	virtual bool Seek(int64 NewPosition) override
	{
		check(IsValid());
		check(NewPosition >= 0);
		return lseek(FileHandle, NewPosition, SEEK_SET) != -1;
	}

	virtual bool SeekFromEnd(int64 NewPositionRelativeToEnd = 0) override
	{
		check(IsValid());
		check(NewPositionRelativeToEnd <= 0);
		return lseek(FileHandle, NewPositionRelativeToEnd, SEEK_END) != -1;
	}

	virtual bool Read(uint8* Destination, int64 BytesToRead) override
	{
		check(IsValid());

		while (BytesToRead)
		{
			check(BytesToRead >= 0);
			int64 ThisSize = FPlatformMath::Min<int64>(READWRITE_SIZE, BytesToRead);
			check(Destination);
			int64 BytesRead = read(FileHandle, Destination, ThisSize);
			if (BytesRead != ThisSize)
			{
				// Return success if we read as much as was remaining in the file
				return BytesRead > 0 && Tell() == Size();
			}
			Destination += ThisSize;
			BytesToRead -= ThisSize;
		}

		return true;
	}

	virtual bool Write(const uint8* Source, int64 BytesToWrite) override
	{
		check(IsValid());
		while (BytesToWrite)
		{
			check(BytesToWrite >= 0);
			int64 ThisSize = FPlatformMath::Min<int64>(READWRITE_SIZE, BytesToWrite);
			check(Source);
			if (write(FileHandle, Source, ThisSize) != ThisSize)
			{
				return false;
			}
			Source += ThisSize;
			BytesToWrite -= ThisSize;
		}
		return true;
	}

	virtual bool WriteAt(const uint8* Source, int64 BytesToWrite, int64 Offset) override
	{
		check(IsValid());

		if (Source == nullptr || BytesToWrite < 0 || Offset < 0)
		{
			return false;
		}

		if (BytesToWrite == 0)
		{
			return true;
		}

		do
		{
			size_t BytesToWriteSingleCall = static_cast<size_t>(FPlatformMath::Min<int64>(READWRITE_SIZE, BytesToWrite));
			// pwrite() here is Emscripten's WasmFS implementation of the POSIX call: it writes at Offset without moving the
			// file offset and extends the file when writing at or beyond its end. Files under /opfs are backed by
			// FileSystemSyncAccessHandle.write(), which the File System Standard specifies to pad the gap between the old
			// end of file and the write position with 0x00 bytes, or without OPFS by the memory backend, whose buffer grows
			// zero-filled; other WasmFS backends are not covered by that guarantee.
			ssize_t BytesWritten = pwrite(FileHandle, Source, BytesToWriteSingleCall, Offset);

			if (BytesWritten == -1 && errno == EINTR)
			{
				continue;
			}
			if (BytesWritten <= 0)
			{
				return false;
			}

			Offset += BytesWritten;
			BytesToWrite -= BytesWritten;
			Source += BytesWritten;
		} while (BytesToWrite > 0);

		return true;
	}

	virtual bool Flush(const bool bFullFlush = false) override
	{
		check(IsValid());
		return bFullFlush
			? fsync(FileHandle) == 0
			: fdatasync(FileHandle) == 0;
	}

	virtual bool Truncate(int64 NewSize) override
	{
		check(IsValid());
		return ftruncate(FileHandle, NewSize) == 0;
	}

	virtual bool ReadAt(uint8* Destination, int64 BytesToRead, int64 Offset) override
	{
		check(IsValid());

		if (BytesToRead < 0 || Offset < 0 || (BytesToRead + Offset) > Size())
		{
			return false;
		}

		if (BytesToRead == 0)
		{
			return true;
		}

		while (BytesToRead)
		{
			check(BytesToRead >= 0);
			int64 ThisSize = FPlatformMath::Min<int64>(READWRITE_SIZE, BytesToRead);
			check(Destination);
			int64 BytesRead = read(FileHandle, Destination, ThisSize);
			if (BytesRead != ThisSize)
			{
				// Return success if we read as much as was remaining in the file
				return BytesRead > 0 && Tell() == Size();
			}

			Destination += ThisSize;
			BytesToRead -= ThisSize;
		}

		 return true;
	}

private:
	FString Filename;
	bool bUseLocalStorage;
};


/**
 * Wasm File I/O implementation
**/
class CORE_API FWasmPlatformFile : public IPhysicalPlatformFile
{
public:
	// The stage's files are read over HTTP and are read-only; everything else, what the game writes, lives in OPFS
	FWasmPlatformFile()
	{
		// A browser that refuses OPFS (a Safari private window) would fail WasmFS's root request, so the page checks first
		const bool bOpfs = MAIN_THREAD_EM_ASM_INT({ return Module.ueOpfs !== false; }) != 0;
		backend_t WrittenFiles = bOpfs ? wasmfs_create_opfs_backend() : wasmfs_create_memory_backend();
		int err = wasmfs_create_directory("/opfs", 0777, WrittenFiles);
		check(err == 0);
		if (bOpfs)
		{
			UE_LOGF(LogWasmPlatformFile, Log, "Mounted OPFS root directory");
		}
		else
		{
			UE_LOGF(LogWasmPlatformFile, Warning, "This browser gives the page no OPFS: what the game writes is kept in memory until the page closes");
		}
		MountStage();
	}

protected:
	virtual FString NormalizeFilename(const TCHAR* Filename)
	{
		FString Result(Filename);
		FPaths::NormalizeFilename(Result);
		Result.TrimCharInline('/', nullptr);
		return RootOf(FPaths::ConvertRelativePathToFull(Result).Replace(TEXT("../"), TEXT("")));
	}

	virtual FString NormalizeDirectory(const TCHAR* Directory)
	{
		FString Result(Directory);
		FPaths::NormalizeDirectoryName(Result);
		Result.TrimCharInline('/', nullptr);
		return RootOf(FPaths::ConvertRelativePathToFull(Result).Replace(TEXT("../"), TEXT("")));
	}

	/** A stage-relative path under /stage when the page listed it (or a folder of it), else under /opfs */
	FString RootOf(const FString& Relative) const
	{
		return (StagePaths.Contains(Relative) ? TEXT("/stage/") : TEXT("/opfs/")) + Relative;
	}

	/** Whether a normalized path is a listed stage file or folder, which the fetch backend serves read-only */
	bool IsStagePath(const FString& Normalized) const
	{
		return Normalized.StartsWith(TEXT("/stage/"));
	}

	/**
	 * Lists the page's stage files (Module.wasmManifest) under /stage with WasmFS's fetch backend: each file is fetched in
	 * chunks on first read, through the page's service worker, which also folds the backend's "<dir>//<name>" URLs.
	 * The chunk size is the page's ue-stage-chunk-kb (Module.stageFetchChunkKB), 0 for WasmFS's 16 MiB.
	 */
	void MountStage()
	{
		char* Listing = static_cast<char*>(MAIN_THREAD_EM_ASM_PTR({
			const Paths = (Module.wasmManifest || []).map((Entry) => Entry.path);
			return stringToNewUTF8([new URL(".", location.href).href.slice(0, -1), ...Paths].join("\n"));
		}));
		TArray<FString> Lines;
		FString(UTF8_TO_TCHAR(Listing)).ParseIntoArrayLines(Lines);
		free(Listing);
		if (Lines.Num() < 2)
		{
			return;
		}

		// Clamped before the int conversion, which would wrap a huge page value
		const int32 ChunkKB = MAIN_THREAD_EM_ASM_INT({ return Math.min(Math.max(Math.floor(Number(Module.stageFetchChunkKB)) || 0, 0), 1048576); });
		backend_t Fetch = wasmfs_create_fetch_backend(TCHAR_TO_UTF8(*Lines[0]), static_cast<uint32>(ChunkKB) * 1024);
		int Err = wasmfs_create_directory("/stage", 0777, Fetch);
		check(Err == 0);
		int32 NumMounted = 0;
		for (int32 Index = 1; Index < Lines.Num(); ++Index)
		{
			const FString Relative = Lines[Index].TrimChar(TEXT('/'));
			const FString Path = TEXT("/stage/") + Relative;
			for (int32 Slash = Relative.Find(TEXT("/")); Slash != INDEX_NONE;
				Slash = Relative.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Slash + 1))
			{
				StagePaths.Add(Relative.Left(Slash));
				mkdir(TCHAR_TO_UTF8(*(TEXT("/stage/") + Relative.Left(Slash))), 0777);
			}
			const int Fd = wasmfs_create_file(TCHAR_TO_UTF8(*Path), 0444, Fetch);
			if (Fd >= 0)
			{
				close(Fd);
				StagePaths.Add(Relative);
				++NumMounted;
			}
			else
			{
				UE_LOGF(LogWasmPlatformFile, Warning, "Could not list stage file %ls (%d)", *Path, Fd);
			}
		}
		UE_LOGF(LogWasmPlatformFile, Log, "Listed %d stage files from %ls (fetch chunk %d KiB, 0 = default)", NumMounted, *Lines[0], ChunkKB);
	}

	/** Stage-relative paths of the listed files and their folders */
	TSet<FString> StagePaths;

public:
	//~ For visibility of overloads we don't override
	using IPhysicalPlatformFile::IterateDirectory;
	using IPhysicalPlatformFile::IterateDirectoryStat;

	virtual bool FileExists(const TCHAR* Filename) override
	{
		struct stat FileInfo;
		if (stat(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), &FileInfo) != -1)
		{
			return S_ISREG(FileInfo.st_mode);
		}
		return false;
	}

	virtual int64 FileSize(const TCHAR* Filename) override
	{
		struct stat FileInfo;
		FileInfo.st_size = -1;
		stat(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), &FileInfo);
		// make sure to return -1 for directories
		if (S_ISDIR(FileInfo.st_mode))
		{
			FileInfo.st_size = -1;
		}
		return FileInfo.st_size;
	}

	virtual bool DeleteFile(const TCHAR* Filename) override
	{
		return unlink(TCHAR_TO_UTF8(*NormalizeFilename(Filename))) == 0;
	}

	virtual bool IsReadOnly(const TCHAR* Filename) override
	{
		if (access(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), F_OK) == -1)
		{
			return false; // file doesn't exist
		}
		if (access(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), W_OK) == -1)
		{
			return errno == EACCES;
		}
		return false;
	}

	virtual bool MoveFile(const TCHAR* To, const TCHAR* From) override
	{
		return rename(TCHAR_TO_UTF8(*NormalizeFilename(From)), TCHAR_TO_UTF8(*NormalizeFilename(To))) != -1;
	}

	virtual bool SetReadOnly(const TCHAR* Filename, bool bNewReadOnlyValue) override
	{
		struct stat FileInfo;
		if (stat(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), &FileInfo) != -1)
		{
			if (bNewReadOnlyValue)
			{
				FileInfo.st_mode &= ~S_IWUSR;
			}
			else
			{
				FileInfo.st_mode |= S_IWUSR;
			}
			return chmod(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), FileInfo.st_mode) == 0;
		}
		return false;
	}

	virtual FDateTime GetTimeStamp(const TCHAR* Filename) override
	{
		// get file times
		struct stat FileInfo;
		if(stat(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), &FileInfo) == -1)
		{
			return FDateTime::MinValue();
		}

		// convert _stat time to FDateTime
		FTimespan TimeSinceEpoch(0, 0, FileInfo.st_mtime);
		return WasmEpoch + TimeSinceEpoch;
	}

	virtual void SetTimeStamp(const TCHAR* Filename, FDateTime DateTime) override
	{
		// get file times
		struct stat FileInfo;
		if(stat(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), &FileInfo) == -1)
		{
			return;
		}

		// change the modification time only
		struct utimbuf Times;
		Times.actime = FileInfo.st_atime;
		Times.modtime = (time_t)((DateTime - WasmEpoch).GetTotalSeconds());
		utime(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), &Times);
	}

	virtual FDateTime GetAccessTimeStamp(const TCHAR* Filename) override
	{
		// get file times
		struct stat FileInfo;
		if(stat(TCHAR_TO_UTF8(*NormalizeFilename(Filename)), &FileInfo) == -1)
		{
			return FDateTime::MinValue();
		}

		// convert _stat time to FDateTime
		FTimespan TimeSinceEpoch(0, 0, FileInfo.st_atime);
		return WasmEpoch + TimeSinceEpoch;
	}

	virtual FString GetFilenameOnDisk(const TCHAR* Filename) override
	{
		return Filename;
	}

	virtual IFileHandle* OpenRead(const TCHAR* Filename, bool bAllowWrite /*= false*/) override
	{
		FString fn = NormalizeFilename(Filename);
		int32 Handle = open(TCHAR_TO_UTF8(*fn), O_RDONLY | O_BINARY);
		if (Handle != -1)
		{
			return new FFileHandleWasm(Handle, Filename);
		}
		else
		{
			UE_LOGF(LogWasmPlatformFile, Verbose, "Failed to open read: %ls", *fn);
		}
		return NULL;
	}

	virtual IFileHandle* OpenWrite(const TCHAR* Filename, bool bAppend = false, bool bAllowRead = false) override
	{
		int Flags = O_CREAT;
		if (bAppend)
		{
			Flags |= O_APPEND;
		}
		else
		{
			Flags |= O_TRUNC;
		}
		if (bAllowRead)
		{
			Flags |= O_RDWR;
		}
		else
		{
			Flags |= O_WRONLY;
		}

		// The fetch backend cannot write: a listed stage file stays as the page serves it
		const FString Normalized = NormalizeFilename(Filename);
		if (IsStagePath(Normalized))
		{
			UE_LOGF(LogWasmPlatformFile, Warning, "Not writing %ls: it is a stage file, which is read-only", Filename);
			return NULL;
		}

		// create directories if needed.
		if (!CreateDirectoriesFromPath(Filename))
		{
			return NULL;
		}

		int32 Handle = open(TCHAR_TO_UTF8(*Normalized), Flags, S_IRUSR | S_IWUSR);
		if (Handle != -1)
		{
			FFileHandleWasm* FileHandleWasm = new FFileHandleWasm(Handle, Filename);
			if (bAppend)
			{
				FileHandleWasm->SeekFromEnd(0);
			}
			return FileHandleWasm;
		}
		return NULL;
	}

	virtual bool DirectoryExists(const TCHAR* Directory) override
	{
		struct stat FileInfo;
		if (stat(TCHAR_TO_UTF8(*NormalizeFilename(Directory)), &FileInfo) != -1)
		{
			return S_ISDIR(FileInfo.st_mode);
		}
		return false;
	}
	virtual bool CreateDirectory(const TCHAR* Directory) override
	{
		const FString Normalized = NormalizeFilename(Directory);
		if (mkdir(TCHAR_TO_UTF8(*Normalized), 0755) == 0)
		{
			return true;
		}
		// A folder the game writes may have parents only in the stage tree, so its OPFS parents are made first
		return errno == ENOENT && CreateDirectoriesFromPath(Directory) && mkdir(TCHAR_TO_UTF8(*Normalized), 0755) == 0;
	}

	virtual bool DeleteDirectory(const TCHAR* Directory) override
	{
		return rmdir(TCHAR_TO_UTF8(*NormalizeFilename(Directory))) == 0;
	}

	virtual FFileStatData GetStatData(const TCHAR* FilenameOrDirectory) override
	{
		struct stat FileInfo;
		if (stat(TCHAR_TO_UTF8(*NormalizeFilename(FilenameOrDirectory)), &FileInfo) == -1)
		{
			return FFileStatData();
		}

		return WasmStatToUEFileData(FileInfo);
	}

	virtual bool IterateDirectory(const TCHAR* Directory, FDirectoryVisitor& Visitor) override
	{
		const FString DirectoryStr = Directory;
		return IterateDirectoryCommon(Directory, [&](const TCHAR* InEntry, bool bIsDirectory) -> bool
		{
			return Visitor.Visit(*(DirectoryStr / InEntry), bIsDirectory);
		});
	}

	virtual bool IterateDirectoryStat(const TCHAR* Directory, FDirectoryStatVisitor& Visitor) override
	{
		const FString DirectoryStr = Directory;
		const FString NormalizedDirectoryStr = NormalizeFilename(Directory);
		return IterateDirectoryCommon(Directory, [&](const TCHAR* InEntry, bool bIsDirectory) -> bool
		{
			const FString UnicodeEntryName = InEntry;

			struct stat FileInfo;
			const FString AbsoluteUnicodeName = NormalizedDirectoryStr / UnicodeEntryName;
			if (stat(TCHAR_TO_UTF8(*AbsoluteUnicodeName), &FileInfo) != -1)
			{
				return Visitor.Visit(*(DirectoryStr / UnicodeEntryName), WasmStatToUEFileData(FileInfo));
			}
			return true;
		});
	}

	bool IterateDirectoryCommon(const TCHAR* Directory, const TFunctionRef<bool(const TCHAR*, bool)>& Visitor)
	{
		bool Result = false;
		FString Normalized = NormalizeDirectory(Directory);
		DIR* Handle = opendir(TCHAR_TO_UTF8(*Normalized));
		if (Handle)
		{
			Result = true;
			struct dirent *Entry;
			while ((Entry = readdir(Handle)) != NULL)
			{
				if (FCString::Strcmp(UTF8_TO_TCHAR(Entry->d_name), TEXT(".")) && FCString::Strcmp(UTF8_TO_TCHAR(Entry->d_name), TEXT("..")))
				{
					Result = Visitor(UTF8_TO_TCHAR(Entry->d_name), Entry->d_type == DT_DIR);
				}
			}
			closedir(Handle);
		}
		else
		{
			UE_LOGF(LogWasmPlatformFile, Verbose, "Unable to open dir: %ls", *Normalized);
		}
		return Result;
	}

	bool CreateDirectoriesFromPath(const TCHAR* Path)
	{
		// if the file already exists, then directories exist.
		struct stat FileInfo;
		if (stat(TCHAR_TO_UTF8(*NormalizeFilename(Path)), &FileInfo) != -1)
		{
			return true;
		}

		// convert path to native char string.
		int32 Len = strlen(TCHAR_TO_UTF8(*NormalizeFilename(Path)));
		char *DirPath = reinterpret_cast<char *>(FMemory::Malloc((Len+2) * sizeof(char)));
		char *SubPath = reinterpret_cast<char *>(FMemory::Malloc((Len+2) * sizeof(char)));
		strcpy(DirPath, TCHAR_TO_UTF8(*NormalizeFilename(Path)));

		for (int32 i=0; i<Len; ++i)
		{
			SubPath[i] = DirPath[i];

			if (SubPath[i] == '/')
			{
				SubPath[i+1] = 0;

				// directory exists?
				struct stat SubPathFileInfo;
				if (stat(SubPath, &SubPathFileInfo) == -1)
				{
					// nope. create it.
					if (mkdir(SubPath, 0755) == -1)
					{
						int ErrNo = errno;
						UE_LOGF(LogWasmPlatformFile, Warning, "create dir('%s') failed: errno=%d (%s)",
																	DirPath, ErrNo, strerror(ErrNo));
						FMemory::Free(DirPath);
						FMemory::Free(SubPath);
						return false;
					}
				}
			}
		}

		FMemory::Free(DirPath);
		FMemory::Free(SubPath);
		return true;
	}
};

IPlatformFile& IPlatformFile::GetPlatformPhysical()
{
	static FWasmPlatformFile Singleton;
	return Singleton;
}
