// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Serialization/LargeMemoryData.h"

#include "AutoRTFM.h"
#include "Containers/LockFreeList.h"
#include "HAL/IConsoleManager.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"


int32 GPooledLargeMemoryData_MaxPoolLength = 2;
static FAutoConsoleVariableRef CPooledLargeMemoryData_MaxPoolLength(
	TEXT("s.LargeMemoryDataMaxPoolLength"),
	GPooledLargeMemoryData_MaxPoolLength,
	TEXT("Limit LargeMemoryData pool size to the given number of elements."),
	ECVF_Default

);
static constexpr int64 GPooledLargeMemoryData_MaxElementSize = 128 * 1024;
static thread_local int32 GPooledLargeMemoryData_MaxPoolLengthOverride = INDEX_NONE;
static constexpr int64 GLargeMemoryData_MinBufferSize = 64 * 1024;

/*----------------------------------------------------------------------------
	FLargeMemoryData
----------------------------------------------------------------------------*/

FLargeMemoryData::FLargeMemoryData(const int64 PreAllocateBytes)
	: Data(nullptr)
	, NumBytes(0)
	, MaxBytes(0)
{
	Reserve(FMemory::QuantizeSize(FMath::Max<int64>(GLargeMemoryData_MinBufferSize, PreAllocateBytes)));
}

FLargeMemoryData::~FLargeMemoryData()
{
	if (Data)
	{
		FMemory::Free(Data);
	}
}

bool FLargeMemoryData::Write(void* InData, int64 InOffset, int64 InNum)
{
	// Allow InData to be null if InNum == 0.
	if (InOffset >= 0 && (InData ? InNum >= 0 : InNum == 0))
	{
		// Grow the buffer to the offset position even if InNum == 0.
		NumBytes = FMath::Max<int64>(NumBytes, InOffset + InNum);
		if (NumBytes > MaxBytes)
		{
			GrowBuffer();
		}

		if (InNum)
		{
			FMemory::Memcpy(&Data[InOffset], InData, InNum);
		}

		return true;
	}
	else
	{
		return false;
	}
}

bool FLargeMemoryData::Read(void* OutData, int64 InOffset, int64 InNum) const
{
	// Allow OutData to be null if InNum == 0.
	if (InOffset >= 0 && (OutData ? InNum >= 0 : InNum == 0) && (InOffset + InNum <= NumBytes))
	{
		if (InNum)
		{
			FMemory::Memcpy(OutData, &Data[InOffset], InNum);
		}

		return true;
	}
	else
	{
		return false;
	}
}

uint8* FLargeMemoryData::ReleaseOwnership()
{
	uint8* ReturnData = Data;

	Data = nullptr;
	NumBytes = 0;
	MaxBytes = 0;

	return ReturnData;
}

void FLargeMemoryData::Reserve(int64 NewMax)
{
	if (MaxBytes < NewMax)
	{
		// Allocate slack proportional to the buffer size. Min 64 KB
		MaxBytes = NewMax;

		Data = (uint8*)FMemory::Realloc(Data, MaxBytes);
	}
}

void FLargeMemoryData::GrowBuffer()
{
	// Allocate slack proportional to the buffer size. Min 64 KB
	MaxBytes = FMath::Max<int64>(GLargeMemoryData_MinBufferSize, FMemory::QuantizeSize(NumBytes + 3 * NumBytes / 8 + 16));

	if (Data)
	{
		Data = (uint8*)FMemory::Realloc(Data, MaxBytes);
	}
	else
	{
		Data = (uint8*)FMemory::Malloc(MaxBytes);
	}
}

/*----------------------------------------------------------------------------
	FPooledLargeMemoryData
----------------------------------------------------------------------------*/

TLockFreePointerListUnordered<FLargeMemoryData, 0> FPooledLargeMemoryData::FreeList;
std::atomic<int32> FPooledLargeMemoryData::FreeListLength;

FPooledLargeMemoryData::FScopedMaxPoolLengthOverride::FScopedMaxPoolLengthOverride(int32 MaxPoolLength)
{
	check(MaxPoolLength >= 0);
	AutoRTFM::Open([&]
	{
		PreviousOverride = GPooledLargeMemoryData_MaxPoolLengthOverride;
		GPooledLargeMemoryData_MaxPoolLengthOverride = MaxPoolLength;
	});
	AutoRTFM::PushOnAbortHandler(this, [Previous = PreviousOverride]
	{
		GPooledLargeMemoryData_MaxPoolLengthOverride = Previous;
	});
}

FPooledLargeMemoryData::FScopedMaxPoolLengthOverride::~FScopedMaxPoolLengthOverride()
{
	AutoRTFM::PopOnAbortHandler(this);
	AutoRTFM::Open([&]
	{
		GPooledLargeMemoryData_MaxPoolLengthOverride = PreviousOverride;
	});
}

FPooledLargeMemoryData::FPooledLargeMemoryData()
{
	AutoRTFM::Open([&]
	{
		// Save the override for callbacks that run after its scope ends.
		// INDEX_NONE uses the global limit at release time.
		MaxPoolLength = GPooledLargeMemoryData_MaxPoolLengthOverride;
		Data = FreeList.Pop();
		if (Data != nullptr)
		{
			--FreeListLength;
		}
		else
		{
			Data = new FLargeMemoryData();
			// The free list can retain this object until process exit.
			LSAN_IGNORE_OBJECT(Data);
		}
	});
	AutoRTFM::OnAbort([Data = this->Data, MaxPoolLength = this->MaxPoolLength] { Free(Data, MaxPoolLength); });
}

FPooledLargeMemoryData::~FPooledLargeMemoryData()
{
	// If outside of a closed transaction, immediately free the FLargeMemoryData.
	// If inside a closed transaction, then defer the free until the transaction
	// completes as writes to the memory may be undone if the transaction aborts.
	AutoRTFM::OnCommit([Data = this->Data, MaxPoolLength = this->MaxPoolLength] { Free(Data, MaxPoolLength); });
}

void FPooledLargeMemoryData::Free(FLargeMemoryData* Data, int32 MaxPoolLength)
{
	if (MaxPoolLength == INDEX_NONE)
	{
		MaxPoolLength = GPooledLargeMemoryData_MaxPoolLength;
	}
	if (Data->GetSize() > GPooledLargeMemoryData_MaxElementSize)
	{
		delete Data;
	}
	else
	{
		if (FreeListLength.fetch_add(1) >= MaxPoolLength)
		{
			// There's a chance of a race condition here if removal and addition are done at the same time.
			// The outcome of that would be unnecessary destruction of Data that could be pooled,
			// which is considered OK for the sake of simplicity.
			--FreeListLength;
			delete Data;
		}
		else
		{
			FreeList.Push(Data);
		}
	}
}

