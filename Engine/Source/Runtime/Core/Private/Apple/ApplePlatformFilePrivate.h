// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

template <typename ValueType, typename ErrorType> class TValueOrError;
namespace UE::UnifiedError { class FError; }

namespace UE::ApplePlatformFile::Private
{
	/** Unit of st_blocks */
	inline constexpr int64 StatBlockSize = 512;

	/** Deallocates the whole file system blocks inside a range of a file open for writing, see IFileHandle::DeallocateRange */
	TValueOrError<void, UE::UnifiedError::FError> DeallocateFileRange(int32 FileDescriptor, int64 Offset, int64 Length);

	/** Bytes allocated to an open file, see IFileHandle::GetAllocatedSize */
	TValueOrError<int64, UE::UnifiedError::FError> GetAllocatedFileSize(int32 FileDescriptor);

	/** See IPlatformFile::GetDeallocationGranularity, for a path already converted to the platform's */
	int64 GetDeallocationGranularity(const char* PlatformPath);
}
