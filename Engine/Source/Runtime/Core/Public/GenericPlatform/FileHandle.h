// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

template <typename ValueType, typename ErrorType> class TValueOrError;
namespace UE::UnifiedError { class FError; }

/** 
 * File handle interface. 
**/
class IFileHandle
{
public:
	/** Destructor, also the only way to close the file handle **/
	virtual ~IFileHandle() = default;

	/** Return the current write or read position. **/
	virtual int64		Tell() = 0;
	/** 
	 * Change the current write or read position. 
	 * @param NewPosition	new write or read position
	 * @return				true if the operation completed successfully.
	**/
	virtual bool		Seek(int64 NewPosition) = 0;

	/** 
	 * Change the current write or read position, relative to the end of the file.
	 * @param NewPositionRelativeToEnd	new write or read position, relative to the end of the file should be <=0!
	 * @return							true if the operation completed successfully.
	**/
	virtual bool		SeekFromEnd(int64 NewPositionRelativeToEnd = 0) = 0;

	/** 
	 * Read bytes from the file.
	 * @param Destination	Buffer to holds the results, should be at least BytesToRead in size.
	 * @param BytesToRead	Number of bytes to read into the destination.
	 * @return				true if the operation completed successfully. Returns false if a read is attempted
	 *						while the read position is already at the end of the file.
	 * @remark				If BytesToRead is larger than the bytes remaining in the file from the current read position
	 *						the Read() will return true if the underlying file read could read all remaining bytes.
	**/
	virtual bool		Read(uint8* Destination, int64 BytesToRead) = 0;

	/** 
	 * Read bytes from the file at the given offset.
	 * @param Destination	Buffer to hold the results, should be at least BytesToRead in size.
	 * @param BytesToRead	Number of bytes to read into the destination.
	 * @param Offset		Position in the file to read from, independent of the position reported by Tell(). Must not be
	 *						negative.
	 * @return				true if all BytesToRead bytes were read. Returns false if Offset is negative or if
	 *						Offset + BytesToRead extends past the end of the file. A zero-length read within the file succeeds.
	 * @remark				Unlike Read(), a request that extends past the end of the file is a failure, not a short read;
	 *						callers must clamp BytesToRead to Size() - Offset themselves. The contents of Destination
	 *						are unspecified when ReadAt() returns false.
	 * @remark				The current position reported by Tell() is not changed by ReadAt().
	**/
	virtual bool		ReadAt(uint8* Destination, int64 BytesToRead, int64 Offset) = 0;

	/** 
	 * Write bytes to the file.
	 * @param Source		Buffer to write, should be at least BytesToWrite in size.
	 * @param BytesToWrite	Number of bytes to write.
	 * @return				true if the operation completed successfully.
	**/
	virtual bool		Write(const uint8* Source, int64 BytesToWrite) = 0;

	/**
	 * Write bytes to the file at the given offset.
	 * @param Source		Buffer to write, should be at least BytesToWrite in size. Must not be null.
	 * @param BytesToWrite	Number of bytes to write.
	 * @param Offset		Write position in the file. Must not be negative.
	 * @return				true if the operation completed successfully. Returns false if Source is null (even for a
	 *						zero-length write) or if Offset or BytesToWrite is negative; a zero-length write with a valid
	 *						Source succeeds without touching the file.
	 * @remark				The current position reported by Tell() is not changed by WriteAt().
	 * @remark				Writing at an offset past the end of the file extends the file. The bytes between the old end of the
	 *						file and Offset are undefined: zero on every platform that documents the behaviour, but do not rely on it.
	 * @remark				Not supported on handles that were not opened for writing: the call fails, and may assert
	 *						in checked builds.
	 * @remark				Handles whose transport has no positional write (the network file handles) return false; callers
	 *						can fall back to Seek() and Write().
	 * @remark				Like the rest of this interface, WriteAt() does not make the handle safe for concurrent use;
	 *						callers must serialize calls on the same handle.
	**/
	virtual bool		WriteAt(const uint8* Source, int64 BytesToWrite, int64 Offset) = 0;

	/**
	 * Flushes file handle to disk.
	 * @param bFullFlush	true to flush everything about the file (including its meta-data) with a strong guarantee that it will be on disk by the time this function returns, 
	 *						or false to let the operating/file system have more leeway about when the data actually gets written to disk
	 * @return				true if operation completed successfully.
	**/
	virtual bool		Flush(const bool bFullFlush = false) = 0;

	/** 
	 * Truncate the file to the given size (in bytes).
	 * @param NewSize		Truncated file size (in bytes).
	 * @return				true if the operation completed successfully.
	 * @remark				A NewSize larger than the current size extends the file; the contents of the new bytes are undefined.
	**/
	virtual bool		Truncate(int64 NewSize) = 0;

	/**
	 * Minimizes optional system or process cache kept for the file.
	**/
	virtual void		ShrinkBuffers()
	{
	}

	/**
	 * Deallocates the storage of a range of the file without changing its size. The whole units of
	 * IPlatformFile::GetDeallocationGranularity inside the range read back as zeros afterwards; other bytes of the range
	 * may be zeroed or left as they are. Doesn't move the file position.
	 * Open the handle with IPlatformFile::OpenWrite and bAppend = true, so the file isn't truncated. A mapping of the file
	 * that must stay open during the call has to be opened with IPlatformFile::EOpenMappedFlags::AllowWrite and without
	 * OpenForWrite, and the handle then needs bAllowRead = true too, or the file can't be opened for writing (on Windows
	 * it fails with a sharing violation).
	 * The file must be sparse (see SetSparse), or UE::Core::ArgumentError is returned. Call SetSparse before the first
	 * write. On some platforms a file made sparse after it was written through the same
	 * handle doesn't report the freed storage until that handle is closed.
	 * Never deallocate a range that is still memory mapped and in use. Other ranges of the file may stay mapped. What a
	 * mapping of a deallocated range reads afterwards is undefined: zeros on some platforms, the old bytes on others.
	 * @param Offset		Start of the range in bytes. Must be >= 0.
	 * @param Length		Length of the range in bytes. Must be > 0, and Offset + Length must not exceed MAX_int64.
	 *						The range is not clamped: the part past the end of the file is ignored and the file size
	 *						never changes.
	 * @return				Success if the platform call succeeded or there was nothing to deallocate. Success doesn't
	 *						mean storage was freed (the range may hold no whole unit, or the file system may keep the
	 *						blocks); use GetAllocatedSize to see what is allocated. Otherwise UE::Core::ArgumentError for
	 *						an invalid range or a handle not open for writing, UE::Core::UnsupportedError if the platform
	 *						or file can't deallocate, or UE::Core::SystemError with the error code of the failed call.
	**/
	CORE_API virtual TValueOrError<void, UE::UnifiedError::FError> DeallocateRange(int64 Offset, int64 Length);

	/**
	 * Can exceed Size(): storage is allocated in blocks, and some file systems preallocate past the end.
	 * @return				The bytes of storage allocated to the file. Otherwise UE::Core::UnsupportedError if the
	 *						platform or file can't tell, or UE::Core::SystemError with the error code of the failed call.
	**/
	CORE_API virtual TValueOrError<int64, UE::UnifiedError::FError> GetAllocatedSize();

	/**
	 * Marks the file as sparse, which some platforms require before DeallocateRange frees anything. The handle must be
	 * open for writing.
	 * @return				Success if the file is sparse or the platform doesn't need it. Otherwise UE::Core::ArgumentError
	 *						for a handle not open for writing, UE::Core::UnsupportedError if the platform or file can't
	 *						deallocate ranges, or UE::Core::SystemError with the error code of the failed call.
	**/
	CORE_API virtual TValueOrError<void, UE::UnifiedError::FError> SetSparse();

public:
	/////////// Utility Functions. These have a default implementation that uses the pure virtual operations.

	/** Return the total size of the file **/
	CORE_API virtual int64		Size();
};
