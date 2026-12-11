// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MoverCVDDataWrappers.h"

#include "Logging/LogMacros.h"
#include UE_INLINE_GENERATED_CPP_BY_NAME(MoverCVDDataWrappers)

DEFINE_LOG_CATEGORY_STATIC(LogMoverCVDData, Log, All);

FStringView FMoverCVDSimDataWrapper::WrapperTypeName = TEXT("FMoverCVDSimDataWrapper");

namespace UE::MoverCVDData::Private
{
	/** A byte array whose size, when loading, can't claim more than the bytes left. TArray would allocate any size it reads. */
	static void SerializeBytes(FArchive& Ar, TArray<uint8>& Bytes)
	{
		if (!Ar.IsLoading())
		{
			Ar << Bytes;
			return;
		}

		int32 NumBytes = 0;
		Ar << NumBytes;
		if (Ar.IsError() || NumBytes < 0 || NumBytes > Ar.TotalSize() - Ar.Tell())
		{
			Ar.SetError();
			return;
		}
		Bytes.SetNumUninitialized(NumBytes);
		Ar.Serialize(Bytes.GetData(), NumBytes);
	}
}

bool FMoverCVDSimDataWrapper::Serialize(FArchive& Ar)
{
	Ar << bHasValidData;

	if (!bHasValidData)
	{
		return !Ar.IsError();
	}

	Ar << SolverID;
	Ar << ParticleID;
	using UE::MoverCVDData::Private::SerializeBytes;
	SerializeBytes(Ar, SyncStateBytes);
	SerializeBytes(Ar, SyncStateDataCollectionBytes);
	SerializeBytes(Ar, InputCmdBytes);
	SerializeBytes(Ar, InputMoverDataCollectionBytes);

	// Serialize named sections individually so section keys (FNames) are tracked by the CVD name table
	// when the outer archive is an FChaosVDMemoryWriter/Reader.
	int32 NumSections = LocalSimDataSections.Num();
	Ar << NumSections;
	if (Ar.IsLoading())
	{
		// A single particle's local sim data will only ever have a small number of named sections
		// (e.g. LocalSimInput, InternalSimData, DebugSimData). Guard against corrupt/malicious data
		// that could cause a huge or negative allocation.
		constexpr int32 MaxExpectedSections = 256;
		if (NumSections < 0 || NumSections > MaxExpectedSections)
		{
			UE_LOGF(LogMoverCVDData, Warning, "FMoverCVDSimDataWrapper::Serialize - Invalid NumSections (%d), expected 0..%d. Data may be corrupt.", NumSections, MaxExpectedSections);
			Ar.SetError();
			return false;
		}
		LocalSimDataSections.SetNum(NumSections);
	}
	for (TPair<FName, TArray<uint8>>& Section : LocalSimDataSections)
	{
		Ar << Section.Key;
		SerializeBytes(Ar, Section.Value);
	}

	return !Ar.IsError();
}
