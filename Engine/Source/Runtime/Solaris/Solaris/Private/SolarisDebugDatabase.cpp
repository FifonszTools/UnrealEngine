// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "SolarisDebugDatabase.h"
#include "VerseDebugData.h"
#include "ISolarisModule.h"
#include "SolarisDebugSnapshot.h"
#include "SolarisRuntime.h"
#include "HAL/IConsoleManager.h"
#include "Hash/CityHash.h"
#include "Misc/CoreMisc.h"
#include "Misc/PackageName.h"
#include "UObject/Class.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "VerseStats.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackageName.h"

#if WITH_VERSE_BPVM
#include "VerseTask.h"
#endif // WITH_VERSE_BPVM

DECLARE_CYCLE_STAT(TEXT("Verse Diagnostic Callstack Generation Time"), STAT_VerseDiagnosticCallstackGenerationTime, STATGROUP_Verse);

static int32 bVerseGetDebugCallstackShouldDumpTimeTaken = 0;
static FAutoConsoleVariableRef CVarVerseGetDebugCallstackShouldDumpTimeTaken(TEXT("Verse.Diagnostics.GetDebugCallstackShouldDumpTimeTaken"), bVerseGetDebugCallstackShouldDumpTimeTaken, TEXT("If true, log the time GetDebugCallstack takes"));

DEFINE_LOG_CATEGORY_STATIC(LogSolarisDebugDatabase, Log, All);

static bool ShouldUseCompactDebugData(const UVerseDebugData* Package)
{
	return Package->ClientDebugData.IsValid();
}

/* FSolarisClientDebugData
 *****************************************************************************/

uint64 FSolarisClientDebugData::GetFunctionPathNameHash(FStringView FunctionPathName)
{
	const uint32 NumBytes = IntCastChecked<uint32>(FunctionPathName.NumBytes());
	return CityHash64(reinterpret_cast<const char*>(FunctionPathName.GetData()), NumBytes);
}

FSolarisClientDebugData::FSmallTracepoint::FSmallTracepoint(const FTracepoint& Tracepoint)
	: ByteCodeOffset(static_cast<uint16>(Tracepoint.ByteCodeOffset))
	, SnippetIndex(static_cast<uint16>(Tracepoint.SnippetIndex))
	, Row(static_cast<uint16>(Tracepoint.Locus._Row))
	, Column(static_cast<uint16>(Tracepoint.Locus._Column))
{
}

bool FSolarisClientDebugData::FSmallTracepoint::CanRepresent(const FTracepoint& Tracepoint)
{
	return Tracepoint.ByteCodeOffset <= TNumericLimits<decltype(FSmallTracepoint::ByteCodeOffset)>::Max()
		&& Tracepoint.SnippetIndex >= 0
		&& Tracepoint.SnippetIndex <= TNumericLimits<decltype(FSmallTracepoint::SnippetIndex)>::Max()
		&& Tracepoint.Locus._Row <= TNumericLimits<decltype(FSmallTracepoint::Row)>::Max()
		&& Tracepoint.Locus._Column <= TNumericLimits<decltype(FSmallTracepoint::Column)>::Max();
}

int32 FSolarisClientDebugData::EncodeTracepointRef(int32 TracepointIndex, bool bLargeTracepoint)
{
	check(TracepointIndex >= 0);
	return (TracepointIndex << 1) | (bLargeTracepoint ? 1 : 0);
}

int32 FSolarisClientDebugData::DecodeTracepointIndex(int32 TracepointRef)
{
	return TracepointRef >> 1;
}

bool FSolarisClientDebugData::IsLargeTracepointRef(int32 TracepointRef)
{
	return (TracepointRef & 1) != 0;
}

void FSolarisClientDebugData::SerializeFromPackageDebugDataArchive(FArchive& Ar, const TCHAR* OwnerPath)
{
	// nb: this function expects the input bitstream (`Ar`) to be that of `FSolarisPackageDebugData`

	FunctionLookup.Reset();
	CollisionLookup.Reset();
	SnippetPaths.Reset();
	Functions.Reset();
	SmallTracepoints.Reset();
	LargeTracepoints.Reset();

	int32 NumSnippets = 0;
	Ar << NumSnippets;

	SnippetPaths.Reserve(NumSnippets);
	for (int32 SnippetIndex = 0; SnippetIndex < NumSnippets; ++SnippetIndex)
	{
		FSolarisPackageDebugData::FSnippet Snippet;
		Ar << Snippet;
		SnippetPaths.Add(MoveTemp(Snippet.Path));
	}

	TMap<uint64, int64> FunctionPathNameOffsets;
	int32 NumFunctions = 0;
	Ar << NumFunctions;

	Functions.Reserve(NumFunctions);
	FunctionLookup.Reserve(NumFunctions);
	FunctionPathNameOffsets.Reserve(NumFunctions);
	for (int32 FunctionIndex = 0; FunctionIndex < NumFunctions; ++FunctionIndex)
	{
		const int64 FunctionPathNameOffset = Ar.Tell();
		FString FunctionPathName;
		Ar << FunctionPathName;
		const uint64 FunctionPathHash = GetFunctionPathNameHash(FunctionPathName);

		int32 NumFunctionTracepoints = 0;
		Ar << NumFunctionTracepoints;

		TArray<FTracepoint> FunctionTracepoints;
		FunctionTracepoints.Reserve(NumFunctionTracepoints);
		bool bLargeTracepoints = false;
		for (int32 TracepointIndex = 0; TracepointIndex < NumFunctionTracepoints; ++TracepointIndex)
		{
			FTracepoint& Tracepoint = FunctionTracepoints.AddDefaulted_GetRef();
			Ar << Tracepoint;
			bLargeTracepoints = bLargeTracepoints || !FSmallTracepoint::CanRepresent(Tracepoint);
		}

		const int32 FirstTracepointIndex = bLargeTracepoints ? LargeTracepoints.Num() : SmallTracepoints.Num();
		if (bLargeTracepoints)
		{
			LargeTracepoints.Append(MoveTemp(FunctionTracepoints));
		}
		else
		{
			for (const FTracepoint& Tracepoint : FunctionTracepoints)
			{
				SmallTracepoints.Emplace(Tracepoint);
			}
		}

		Functions.Add({EncodeTracepointRef(FirstTracepointIndex, bLargeTracepoints), NumFunctionTracepoints});

		int32* ExistingFunctionIndex = FunctionLookup.Find(FunctionPathHash);
		if (!ExistingFunctionIndex)
		{
			FunctionLookup.Add(FunctionPathHash, FunctionIndex);
			FunctionPathNameOffsets.Add(FunctionPathHash, FunctionPathNameOffset);
			continue;
		}

		if (*ExistingFunctionIndex == INDEX_NONE)
		{
			CollisionLookup.Add(FunctionPathName, FunctionIndex);
			continue;
		}

		FString ExistingFunctionPathName;
		const int64* ExistingFunctionPathNameOffset = FunctionPathNameOffsets.Find(FunctionPathHash);
		check(ExistingFunctionPathNameOffset);

		const int64 CurrentOffset = Ar.Tell();
		Ar.Seek(*ExistingFunctionPathNameOffset);
		Ar << ExistingFunctionPathName;
		Ar.Seek(CurrentOffset);

		CollisionLookup.Add(ExistingFunctionPathName, *ExistingFunctionIndex);
		CollisionLookup.Add(FunctionPathName, FunctionIndex);
		*ExistingFunctionIndex = INDEX_NONE;
		FunctionPathNameOffsets.Remove(FunctionPathHash);
	}

	if (UE_LOG_ACTIVE(LogSolarisDebugDatabase, Verbose))
	{
		LogMemoryStats(OwnerPath);
	}
}

void FSolarisClientDebugData::SerializeFromPackageDebugData(const FSolarisPackageDebugData& PackageDebugData, const TCHAR* OwnerPath, TFunctionRef<bool(const FString& FunctionPathName)> ShouldKeepFunction)
{
	FunctionLookup.Reset();
	CollisionLookup.Reset();
	SnippetPaths.Reset();
	Functions.Reset();
	SmallTracepoints.Reset();
	LargeTracepoints.Reset();

	TArray<const FSolarisPackageDebugData::FFunctionDebugInfo*> KeptFunctions;
	KeptFunctions.Reserve(PackageDebugData.Functions.Num());
	TArray<int32> SnippetRemap;
	SnippetRemap.Init(INDEX_NONE, PackageDebugData.Snippets.Num());
	for (const FSolarisPackageDebugData::FFunctionDebugInfo& FunctionInfo : PackageDebugData.Functions)
	{
		if (ShouldKeepFunction(FunctionInfo.FunctionPathName))
		{
			KeptFunctions.Add(&FunctionInfo);
			for (const FTracepoint& Tracepoint : FunctionInfo.Tracepoints)
			{
				SnippetRemap[Tracepoint.SnippetIndex] = 0;
			}
		}
	}

	for (int32 SnippetIndex = 0; SnippetIndex < SnippetRemap.Num(); ++SnippetIndex)
	{
		if (SnippetRemap[SnippetIndex] != INDEX_NONE)
		{
			SnippetRemap[SnippetIndex] = SnippetPaths.Add(PackageDebugData.Snippets[SnippetIndex].Path);
		}
	}

	Functions.Reserve(KeptFunctions.Num());
	FunctionLookup.Reserve(KeptFunctions.Num());
	for (const FSolarisPackageDebugData::FFunctionDebugInfo* FunctionInfo : KeptFunctions)
	{
		const int32 FunctionIndex = Functions.Num();
		const FString& FunctionPathName = FunctionInfo->FunctionPathName;
		const uint64 FunctionPathHash = GetFunctionPathNameHash(FunctionPathName);
		TArray<FTracepoint> FunctionTracepoints = FunctionInfo->Tracepoints;
		for (FTracepoint& Tracepoint : FunctionTracepoints)
		{
			Tracepoint.SnippetIndex = SnippetRemap[Tracepoint.SnippetIndex];
		}

		bool bLargeTracepoints = false;
		for (const FTracepoint& Tracepoint : FunctionTracepoints)
		{
			if (!FSmallTracepoint::CanRepresent(Tracepoint))
			{
				bLargeTracepoints = true;
				break;
			}
		}

		const int32 FirstTracepointIndex = bLargeTracepoints ? LargeTracepoints.Num() : SmallTracepoints.Num();
		if (bLargeTracepoints)
		{
			LargeTracepoints.Append(FunctionTracepoints);
		}
		else
		{
			SmallTracepoints.Reserve(SmallTracepoints.Num() + FunctionTracepoints.Num());
			for (const FTracepoint& Tracepoint : FunctionTracepoints)
			{
				SmallTracepoints.Emplace(Tracepoint);
			}
		}

		Functions.Add({EncodeTracepointRef(FirstTracepointIndex, bLargeTracepoints), FunctionTracepoints.Num()});

		int32* ExistingFunctionIndex = FunctionLookup.Find(FunctionPathHash);
		if (!ExistingFunctionIndex)
		{
			FunctionLookup.Add(FunctionPathHash, FunctionIndex);
			continue;
		}

		if (*ExistingFunctionIndex == INDEX_NONE)
		{
			CollisionLookup.Add(FunctionPathName, FunctionIndex);
			continue;
		}

		// First collision on this hash. Unlike the archive-based path, the previously-seen function's path name is
		// just an index away, so there is no need to track offsets and seek back for it.
		CollisionLookup.Add(KeptFunctions[*ExistingFunctionIndex]->FunctionPathName, *ExistingFunctionIndex);
		CollisionLookup.Add(FunctionPathName, FunctionIndex);
		*ExistingFunctionIndex = INDEX_NONE;
	}

	if (UE_LOG_ACTIVE(LogSolarisDebugDatabase, Verbose))
	{
		LogMemoryStats(OwnerPath);
	}
}

FArchive& operator<<(FArchive& Ar, FSolarisClientDebugData& DebugData)
{
	int32 NumSnippetPaths = DebugData.SnippetPaths.Num();
	Ar << NumSnippetPaths;
	if (Ar.IsLoading())
	{
		DebugData.SnippetPaths.SetNum(NumSnippetPaths);
	}
	for (uLang::CUTF8String& SnippetPath : DebugData.SnippetPaths)
	{
		int32 Length = SnippetPath.ByteLen();
		Ar << Length;
		if (Ar.IsLoading())
		{
			SnippetPath = uLang::CUTF8String(Length, [&Ar, Length](uLang::UTF8Char* Memory) { Ar.Serialize(Memory, Length); });
		}
		else
		{
			Ar.Serialize(const_cast<uLang::UTF8Char*>(SnippetPath.AsUTF8()), Length);
		}
	}

	int32 NumFunctions = DebugData.Functions.Num();
	Ar << NumFunctions;
	if (Ar.IsLoading())
	{
		DebugData.Functions.SetNum(NumFunctions);
	}
	for (FSolarisClientDebugData::FFunction& Function : DebugData.Functions)
	{
		Ar << Function.FirstTracepointRef;
		Ar << Function.NumTracepoints;
	}

	int32 NumSmallTracepoints = DebugData.SmallTracepoints.Num();
	Ar << NumSmallTracepoints;
	if (Ar.IsLoading())
	{
		DebugData.SmallTracepoints.SetNum(NumSmallTracepoints);
	}
	for (FSolarisClientDebugData::FSmallTracepoint& SmallTracepoint : DebugData.SmallTracepoints)
	{
		Ar << SmallTracepoint.ByteCodeOffset;
		Ar << SmallTracepoint.SnippetIndex;
		Ar << SmallTracepoint.Row;
		Ar << SmallTracepoint.Column;
	}

	Ar << DebugData.LargeTracepoints;

	Ar << DebugData.FunctionLookup;
	Ar << DebugData.CollisionLookup;

	return Ar;
}

int32 FSolarisClientDebugData::FindFunction(const FString& FunctionPathName) const
{
	const uint64 FunctionPathHash = GetFunctionPathNameHash(FunctionPathName);
	const int32* FunctionIndex = FunctionLookup.Find(FunctionPathHash);
	if (!FunctionIndex)
	{
		return INDEX_NONE;
	}

	if (*FunctionIndex != INDEX_NONE)
	{
		return *FunctionIndex;
	}

	if (const int32* CollisionFunctionIndex = CollisionLookup.Find(FunctionPathName))
	{
		return *CollisionFunctionIndex;
	}
	return INDEX_NONE;
}

int32 FSolarisClientDebugData::GetNumTracepoints(int32 FunctionIndex) const
{
	return Functions.IsValidIndex(FunctionIndex) ? Functions[FunctionIndex].NumTracepoints : 0;
}

bool FSolarisClientDebugData::GetTracepoint(int32 FunctionIndex, int32 TracepointIndex, FTracepoint& OutTracepoint) const
{
	if (!Functions.IsValidIndex(FunctionIndex))
	{
		return false;
	}
	const FFunction& Function = Functions[FunctionIndex];
	if (TracepointIndex < 0 || TracepointIndex >= Function.NumTracepoints)
	{
		return false;
	}

	const int32 FirstTracepointIndex = DecodeTracepointIndex(Function.FirstTracepointRef);
	if (IsLargeTracepointRef(Function.FirstTracepointRef))
	{
		const int32 LargeTracepointIndex = FirstTracepointIndex + TracepointIndex;
		if (!LargeTracepoints.IsValidIndex(LargeTracepointIndex))
		{
			return false;
		}
		OutTracepoint = LargeTracepoints[LargeTracepointIndex];
		return true;
	}

	const int32 SmallTracepointIndex = FirstTracepointIndex + TracepointIndex;
	if (!SmallTracepoints.IsValidIndex(SmallTracepointIndex))
	{
		return false;
	}
	const FSmallTracepoint& SmallTracepoint = SmallTracepoints[SmallTracepointIndex];
	OutTracepoint = {
		SmallTracepoint.ByteCodeOffset,
		SmallTracepoint.SnippetIndex,
		{SmallTracepoint.Row, SmallTracepoint.Column}};
	return true;
}

const uLang::CUTF8String& FSolarisClientDebugData::GetSnippetPath(int32 SnippetIndex) const
{
	return SnippetPaths.IsValidIndex(SnippetIndex) ? SnippetPaths[SnippetIndex] : uLang::CUTF8String::GetEmpty();
}

void FSolarisClientDebugData::LogMemoryStats(const TCHAR* OwnerPath) const
{
	struct FMemoryStats
	{
		SIZE_T ClientBytes = 0;
		SIZE_T SnippetPathsBytes = 0;
		SIZE_T SnippetPathTextBytes = 0;
		SIZE_T CollisionLookupBytes = 0;
		SIZE_T CollisionFunctionNameTextBytes = 0;
		SIZE_T FunctionsBytes = 0;
		SIZE_T SmallTracepointsBytes = 0;
		SIZE_T LargeTracepointsBytes = 0;
		SIZE_T FunctionLookupBytes = 0;
		int32 NumSnippets = 0;
		int32 NumFunctions = 0;
		int32 NumSmallTracepoints = 0;
		int32 NumLargeTracepoints = 0;
		int32 NumCollisionFunctions = 0;
		uint32 MaxByteCodeOffset = 0;
		uint32 MaxSnippetIndex = 0;
		uint32 MaxRow = 0;
		uint32 MaxColumn = 0;

		SIZE_T GetTotalBytes() const
		{
			return ClientBytes
				+ SnippetPathsBytes
				+ SnippetPathTextBytes
				+ CollisionLookupBytes
				+ CollisionFunctionNameTextBytes
				+ FunctionsBytes
				+ SmallTracepointsBytes
				+ LargeTracepointsBytes
				+ FunctionLookupBytes;
		}
	};

	auto&& GetUTF8StringAllocatedSize = [](const uLang::CUTF8String& String) -> SIZE_T
	{
		return String.IsFilled() ? static_cast<SIZE_T>(String.ByteLen()) + 1 : 0;
	};

	FMemoryStats Stats;
	Stats.ClientBytes = sizeof(FSolarisClientDebugData);
	Stats.SnippetPathsBytes = SnippetPaths.GetAllocatedSize();
	Stats.NumSnippets = SnippetPaths.Num();
	for (const uLang::CUTF8String& SnippetPath : SnippetPaths)
	{
		Stats.SnippetPathTextBytes += GetUTF8StringAllocatedSize(SnippetPath);
	}

	Stats.CollisionLookupBytes = CollisionLookup.GetAllocatedSize();
	Stats.NumCollisionFunctions = CollisionLookup.Num();
	for (const TPair<FString, int32>& Pair : CollisionLookup)
	{
		Stats.CollisionFunctionNameTextBytes += Pair.Key.GetAllocatedSize();
	}

	Stats.FunctionsBytes = Functions.GetAllocatedSize();
	Stats.NumFunctions = Functions.Num();

	Stats.SmallTracepointsBytes = SmallTracepoints.GetAllocatedSize();
	Stats.LargeTracepointsBytes = LargeTracepoints.GetAllocatedSize();
	Stats.NumSmallTracepoints = SmallTracepoints.Num();
	Stats.NumLargeTracepoints = LargeTracepoints.Num();
	for (const FSmallTracepoint& Tracepoint : SmallTracepoints)
	{
		Stats.MaxByteCodeOffset = FMath::Max(Stats.MaxByteCodeOffset, static_cast<uint32>(Tracepoint.ByteCodeOffset));
		Stats.MaxSnippetIndex = FMath::Max(Stats.MaxSnippetIndex, static_cast<uint32>(Tracepoint.SnippetIndex));
		Stats.MaxRow = FMath::Max(Stats.MaxRow, static_cast<uint32>(Tracepoint.Row));
		Stats.MaxColumn = FMath::Max(Stats.MaxColumn, static_cast<uint32>(Tracepoint.Column));
	}
	for (const FTracepoint& Tracepoint : LargeTracepoints)
	{
		Stats.MaxByteCodeOffset = FMath::Max(Stats.MaxByteCodeOffset, static_cast<uint32>(Tracepoint.ByteCodeOffset));
		Stats.MaxSnippetIndex = FMath::Max(Stats.MaxSnippetIndex, static_cast<uint32>(Tracepoint.SnippetIndex));
		Stats.MaxRow = FMath::Max(Stats.MaxRow, Tracepoint.Locus._Row);
		Stats.MaxColumn = FMath::Max(Stats.MaxColumn, Tracepoint.Locus._Column);
	}

	Stats.FunctionLookupBytes = FunctionLookup.GetAllocatedSize();
	UE_LOGF(
		LogSolarisDebugDatabase,
		Verbose,
		"VerseDebugDataClientBreakdown\t%ls\tTotal=%" SIZE_T_FMT "\tClient=%" SIZE_T_FMT
		"\tSnippetPaths=%" SIZE_T_FMT "\tSnippetPathText=%" SIZE_T_FMT
		"\tCollisionLookup=%" SIZE_T_FMT "\tCollisionFunctionNameText=%" SIZE_T_FMT
		"\tFunctions=%" SIZE_T_FMT
		"\tSmallTracepoints=%" SIZE_T_FMT "\tLargeTracepoints=%" SIZE_T_FMT
		"\tFunctionLookup=%" SIZE_T_FMT
		"\tNumSnippets=%d\tNumFunctions=%d"
		"\tNumSmallTracepoints=%d\tNumLargeTracepoints=%d\tNumCollisionFunctions=%d"
		"\tMaxByteCodeOffset=%u\tMaxSnippetIndex=%u\tMaxRow=%u\tMaxColumn=%u",
		OwnerPath ? OwnerPath : TEXT(""),
		Stats.GetTotalBytes(),
		Stats.ClientBytes,
		Stats.SnippetPathsBytes,
		Stats.SnippetPathTextBytes,
		Stats.CollisionLookupBytes,
		Stats.CollisionFunctionNameTextBytes,
		Stats.FunctionsBytes,
		Stats.SmallTracepointsBytes,
		Stats.LargeTracepointsBytes,
		Stats.FunctionLookupBytes,
		Stats.NumSnippets,
		Stats.NumFunctions,
		Stats.NumSmallTracepoints,
		Stats.NumLargeTracepoints,
		Stats.NumCollisionFunctions,
		Stats.MaxByteCodeOffset,
		Stats.MaxSnippetIndex,
		Stats.MaxRow,
		Stats.MaxColumn);
}

/* FSolarisPackageDebugData
 *****************************************************************************/

FSolarisPackageDebugData::FFunctionDebugInfo::FFunctionDebugInfo(UFunction* InFunction /*= nullptr*/)
	: FunctionPathName(InFunction ? InFunction->GetPathName() : FString())
	, Function(InFunction)
{
}

FArchive& operator<<(FArchive& Ar, FSolarisPackageDebugData& DebugData)
{
	Ar << DebugData.Snippets;
	Ar << DebugData.Functions;

	if (Ar.IsLoading())
	{
		// Regenerate function lookup index
		DebugData.FunctionLookup.Reset();
		DebugData.FunctionLookup.Reserve(DebugData.Functions.Num());
		for (int32 FunctionIndex = 0; FunctionIndex < DebugData.Functions.Num(); ++FunctionIndex)
		{
			DebugData.FunctionLookup.Add(DebugData.Functions[FunctionIndex].FunctionPathName, FunctionIndex);
		}

		// Regenerate snippet lookup index
		DebugData.SnippetLookup.Reset();
		DebugData.SnippetLookup.Reserve(DebugData.Snippets.Num());
		for (int32 SnippetIndex = 0; SnippetIndex < DebugData.Snippets.Num(); ++SnippetIndex)
		{
			const uLang::CUTF8String& Path = DebugData.Snippets[SnippetIndex].Path;
			if (ensure(Path.ByteLen()))
			{
				DebugData.SnippetLookup.Add(Path, SnippetIndex);
			}
		}
	}

	return Ar;
}

FArchive& operator<<(FArchive& Ar, FSolarisPackageDebugData::FFunctionTracepoint& Tracepoint)
{
	Ar << Tracepoint.ByteCodeOffset;
	Ar << Tracepoint.SnippetIndex;
	Ar << Tracepoint.Locus._Row;
	Ar << Tracepoint.Locus._Column;
	return Ar;
}

FArchive& operator<<(FArchive& Ar, FSolarisPackageDebugData::FFunctionDebugInfo& DebugInfo)
{
	Ar << DebugInfo.FunctionPathName;
	Ar << DebugInfo.Tracepoints;
	return Ar;
}

FArchive& operator<<(FArchive& Ar, FSolarisPackageDebugData::FSnippet& Snippet)
{
	int32 Length = Snippet.Path.ByteLen();
	Ar << Length;
	if (Ar.IsLoading())
	{
		Snippet.Path = uLang::CUTF8String(Length, [&Ar, Length](uLang::UTF8Char* Memory) { Ar.Serialize(Memory, Length); });
	}
	else
	{
		Ar.Serialize((void*)Snippet.Path.AsUTF8(), Length);
	}
	return Ar;
}

int32 FSolarisPackageDebugData::FindOrAddSnippet(const uLang::CUTF8StringView& SnippetPath)
{
	int32& SnippetIndex = SnippetLookup.FindOrAdd(SnippetPath, INDEX_NONE);
	if (SnippetIndex == INDEX_NONE)
	{
		SnippetIndex = Snippets.Num();
		Snippets.Add({ SnippetPath });
	}
	return SnippetIndex;
}

int32 FSolarisPackageDebugData::AddFunction(UFunction* Function)
{
	int32 NewFunctionIndex = Functions.Num();
	Functions.Emplace(Function);
	FunctionLookup.Add(Functions[NewFunctionIndex].FunctionPathName, NewFunctionIndex);
	return NewFunctionIndex;
}

int32 FSolarisPackageDebugData::AddTracepoint(int32 SnippetIndex, const uLang::STextPosition& Locus, int32 FunctionIndex, CodeSkipSizeType ByteCodeOffset)
{
    FSolarisPackageDebugData::FFunctionDebugInfo& FunctionInfo = Functions[FunctionIndex];

	TArray<FFunctionTracepoint>& TracepointsArray = FunctionInfo.Tracepoints;
	int32 NewTracepointIndex = TracepointsArray.Num();
	TracepointsArray.Add({ ByteCodeOffset, SnippetIndex, Locus });
	return NewTracepointIndex;
}

/* FSolarisDebugDatabase
 *****************************************************************************/

FSolarisDebugDatabase::FSolarisDebugDatabase(FSolarisDebugDataFactory&& InDebugDataFactory) 
    : PostGCHandle(FCoreUObjectDelegates::GetPostGarbageCollect().AddRaw(this, &FSolarisDebugDatabase::OnPostGarbageCollect))
    , DebugDataFactory(MoveTemp(InDebugDataFactory)) 
{
}

FSolarisDebugDatabase::~FSolarisDebugDatabase()
{
    FCoreUObjectDelegates::GetPostGarbageCollect().Remove(PostGCHandle);
}

void FSolarisDebugDatabase::OnPostGarbageCollect()
{
    for (typename FunctionCacheType::TIterator MapIt(FunctionCache); MapIt; ++MapIt)
    {
        if (!MapIt.Key().ResolveObjectPtr())
        {
            MapIt.RemoveCurrent();
        }
    }
}

TOptional<FSolarisDebugDatabase::FTracepoint> FSolarisDebugDatabase::GetTracepoint(ETracepointId Id) const
{
	if (Id == ETracepointId::Unspecified)
	{
		return TOptional<FTracepoint>();
	}

	int32 PackageIndex = GetPackageIndexFromId(Id);
	UVerseDebugData* Package = Packages[PackageIndex];
	if (!Package || !Package->IsValidLowLevel())
	{
		return TOptional<FTracepoint>();
	}

	const int32 FunctionIndex = GetFunctionIndexFromId(Id);
	const int32 TracepointIndex = GetTracepointIndexFromId(Id);
	if (ShouldUseCompactDebugData(Package))
	{
		FSolarisClientDebugData* ClientDebugData = Package->ClientDebugData.Get();
		if (!ClientDebugData)
		{
			return TOptional<FTracepoint>();
		}

		FSolarisClientDebugData::FTracepoint ClientTracepoint;
		if (ClientDebugData->GetTracepoint(FunctionIndex, TracepointIndex, ClientTracepoint))
		{
			return TOptional<FTracepoint>({
				MakeSnippetId(MakePackageId(PackageIndex), ClientTracepoint.SnippetIndex),
				ClientTracepoint.Locus});
		}
		return TOptional<FTracepoint>();
	}

	if (!Package->DebugData.IsValid())
	{
		return TOptional<FTracepoint>();
	}

	FSolarisPackageDebugData::FFunctionDebugInfo& FunctionInfo = Package->DebugData->Functions[FunctionIndex];
	if (!FunctionInfo.Function.IsValid())
	{
		FunctionInfo.Function = FindObject<UFunction>(nullptr, *FunctionInfo.FunctionPathName, EFindObjectFlags::ExactClass);
		if (!FunctionInfo.Function.IsValid())
		{
			return TOptional<FTracepoint>();
		}
	}

	const FSolarisPackageDebugData::FFunctionTracepoint& Tracepoint = FunctionInfo.Tracepoints[TracepointIndex];
	return TOptional<FTracepoint>({ MakeSnippetId(MakePackageId(PackageIndex), Tracepoint.SnippetIndex), Tracepoint.Locus });
}

const uLang::CUTF8String& FSolarisDebugDatabase::GetSnippetPath(ESnippetId Id) const
{
	UVerseDebugData* Package = Packages[GetPackageIndexFromId(Id)];
	if (!ensure(Package))
	{
		return uLang::CUTF8String::GetEmpty();
	}

	if (ShouldUseCompactDebugData(Package))
	{
		FSolarisClientDebugData* ClientDebugData = Package->ClientDebugData.Get();
		if (!ClientDebugData)
		{
			return uLang::CUTF8String::GetEmpty();
		}
		return ClientDebugData->GetSnippetPath(GetSnippetIndexFromId(Id));
	}

	if (!Package->DebugData.IsValid())
	{
		return uLang::CUTF8String::GetEmpty();
	}
	return Package->DebugData->Snippets[GetSnippetIndexFromId(Id)].Path;
}

FSolarisDebugDatabase::ETracepointId FSolarisDebugDatabase::FindLastTracepointBeforeByteCodeOffset(EFunctionId FunctionId, CodeSkipSizeType ByteCodeOffset) const
{
	if (FunctionId == EFunctionId::Unspecified)
	{
		return ETracepointId::Unspecified;
	}

	UVerseDebugData* Package = Packages[GetPackageIndexFromId(FunctionId)];
	if (!Package)
	{
		return ETracepointId::Unspecified;
	}

	if (ShouldUseCompactDebugData(Package))
	{
		FSolarisClientDebugData* ClientDebugData = Package->ClientDebugData.Get();
		if (!ClientDebugData)
		{
			return ETracepointId::Unspecified;
		}

		int32 MinDiff = MAX_int32;
		ETracepointId ClosestMatch = ETracepointId::Unspecified;
		const int32 FunctionIndex = GetFunctionIndexFromId(FunctionId);
		const int32 NumTracepoints = ClientDebugData->GetNumTracepoints(FunctionIndex);
		for (int32 TracepointIndex = 0; TracepointIndex < NumTracepoints; ++TracepointIndex)
		{
			FSolarisClientDebugData::FTracepoint Tracepoint;
			if (!ClientDebugData->GetTracepoint(FunctionIndex, TracepointIndex, Tracepoint))
			{
				continue;
			}
			int32 Diff = int32(ByteCodeOffset) - int32(Tracepoint.ByteCodeOffset);
			if (Diff >= 0 && Diff < MinDiff)
			{
				MinDiff = Diff;
				ClosestMatch = MakeTracepointId(FunctionId, TracepointIndex);
			}
		}
		return ClosestMatch;
	}

	if (!ensure(Package->DebugData.IsValid()))
	{
		return ETracepointId::Unspecified;
	}

	const FSolarisPackageDebugData::FFunctionDebugInfo& FunctionInfo =
		Package->DebugData->Functions[GetFunctionIndexFromId(FunctionId)];
	const TArray<FSolarisPackageDebugData::FFunctionTracepoint>& TracepointsArray = FunctionInfo.Tracepoints;

	int32 MinDiff = MAX_int32;
	ETracepointId ClosestMatch = ETracepointId::Unspecified;
	for (int32 TracepointIndex = 0; TracepointIndex < TracepointsArray.Num(); ++TracepointIndex)
	{
		const FSolarisPackageDebugData::FFunctionTracepoint& Tracepoint = TracepointsArray[TracepointIndex];
		int32 Diff = int32(ByteCodeOffset) - int32(Tracepoint.ByteCodeOffset);
		if (Diff >= 0 && Diff < MinDiff)
		{
			MinDiff = Diff;
			ClosestMatch = MakeTracepointId(FunctionId, TracepointIndex);
		}
	}

	return ClosestMatch;
}

FSolarisDebugDatabase::ESnippetId FSolarisDebugDatabase::FindOrAddSnippet(EPackageId PackageId, const uLang::CUTF8StringView& SnippetPath)
{
	UVerseDebugData* Package = Packages[GetPackageIndexFromId(PackageId)];
	if (!ensure(Package && Package->DebugData))
	{
		return ESnippetId::Unspecified;
	}

	return MakeSnippetId(PackageId, Package->DebugData->FindOrAddSnippet(SnippetPath));
}

FSolarisDebugDatabase::FFoundFunction FSolarisDebugDatabase::FindFunction(UFunction* Function) const
{
	if (!Function)
	{
		return { };
	}

    auto&& MakeCacheEntry = [this, Function]() -> FFoundFunction
    {
        FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(Function->GetOutermost()->GetFName());
        const int32* PackageIndex = PackageLookup.Find(VersePackageName);
        if (!PackageIndex)
        {
            return { };
        }

        UVerseDebugData* Package = Packages[*PackageIndex];
        if (!Package)
        {
            return { };
        }

        int32 FunctionIndex = INDEX_NONE;
        if (ShouldUseCompactDebugData(Package))
        {
            FSolarisClientDebugData* ClientDebugData = Package->ClientDebugData.Get();
            if (!ClientDebugData)
            {
                return { };
            }

            FunctionIndex = ClientDebugData->FindFunction(Function->GetPathName());
        }
        else
        {
            if (!Package->DebugData.IsValid())
            {
                return { };
            }

            if (const int32* LookupFunctionIndex = Package->DebugData->FunctionLookup.Find(Function->GetPathName()))
            {
                FunctionIndex = *LookupFunctionIndex;
            }

            if (FunctionIndex != INDEX_NONE)
            {
                Package->DebugData->Functions[FunctionIndex].Function = Function;
            }
        }

        if (FunctionIndex == INDEX_NONE)
        {
            return { };
        }

        EFunctionId FunctionId = MakeFunctionId(MakePackageId(*PackageIndex), FunctionIndex);
        uLang::CUTF8String FunctionName;
#if WITH_VERSE_BPVM // Temp hack pending a proper refactor of this system for the new VM
		if (Function->GetOwnerClass()->IsChildOf(verse::task::StaticClass()))
        {
            FunctionName = DemangleTaskName(Function->GetOwnerClass()->GetName());
        }
        else
#endif
        {
            FunctionName = DemangleFunctionName(Function->GetName());
        }

        return FFoundFunction { FunctionId, FunctionName };
    };

    FObjectKey FunctionKey { Function };
    if (auto* Result = FunctionCache.Find(FunctionKey))
    {
#if DO_GUARD_SLOW
        ULANG_ASSERT(*Result == MakeCacheEntry());
#endif
        return *Result;
    }

    FFoundFunction Result = MakeCacheEntry();
    FunctionCache.Add(FunctionKey, Result);
    return Result;
}

FSolarisDebugDatabase::EFunctionId FSolarisDebugDatabase::FindOrAddFunction(EPackageId PackageId, UFunction* Function)
{
	if (PackageId == EPackageId::Unspecified)
	{
		return EFunctionId::Unspecified;
	}

	UVerseDebugData* Package = Packages[GetPackageIndexFromId(PackageId)];
	if (!Package || !ensure(Package->DebugData.IsValid()))
	{
		return EFunctionId::Unspecified;
	}

	const int32* FunctionIndex = Package->DebugData->FunctionLookup.Find(Function->GetPathName());
	if (FunctionIndex)
	{
		return MakeFunctionId(PackageId, *FunctionIndex);
	}

	int32 NewFunctionIndex = Package->DebugData->AddFunction(Function);
	if (!ensure(NewFunctionIndex < (1 << IdFunctionBits)))
	{
		return EFunctionId::Unspecified;
	}

	return MakeFunctionId(PackageId, NewFunctionIndex);
}

FSolarisDebugDatabase::EPackageId FSolarisDebugDatabase::FindOrAddPackage(FName VersePackageName)
{
	int32 NewPackageIndex = GetNewPackageIndex();
	if (!ensure(NewPackageIndex < (1 << IdPackageBits))) // Increase IdPackageBits if this fires
	{
		return EPackageId::Unspecified;
	}
	int32& LookedupPackageIndex = PackageLookup.FindOrAdd(VersePackageName, NewPackageIndex);
	if (LookedupPackageIndex == NewPackageIndex)
	{
		UVerseDebugData* DebugData = DebugDataFactory(VersePackageName);
		if (LookedupPackageIndex == Packages.Num())
		{
			Packages.Add(DebugData);
		}
		else
		{
			Packages[LookedupPackageIndex] = DebugData;
		}
	}
	return MakePackageId(LookedupPackageIndex);
}

FSolarisDebugDatabase::EPackageId FSolarisDebugDatabase::SetOrAddPackage(FName VersePackageName, UVerseDebugData* DebugData)
{
	if (DebugData)
	{
		int32 NewPackageIndex = GetNewPackageIndex();
		if (!ensure(NewPackageIndex < (1 << IdPackageBits))) // Increase IdPackageBits if this fires
		{
			return EPackageId::Unspecified;
		}

		int32& LookedupPackageIndex = PackageLookup.FindOrAdd(VersePackageName, NewPackageIndex);
		if (LookedupPackageIndex == Packages.Num())
		{
			Packages.Add(DebugData);
		}
		else
		{
			Packages[LookedupPackageIndex] = DebugData;
		}

		return MakePackageId(LookedupPackageIndex);
	}

	const int32* LookedupPackageIndex = PackageLookup.Find(VersePackageName);
	if (LookedupPackageIndex)
	{
		Packages[*LookedupPackageIndex] = nullptr;
		PackageLookup.Remove(VersePackageName);
	}

	return EPackageId::Unspecified;
}

UObject* FSolarisDebugDatabase::GetDebugDataForPackage(FName VersePackageName) const
{
	const int32* LookedupPackageIndex = PackageLookup.Find(VersePackageName);
	if (LookedupPackageIndex)
	{
		return Packages[*LookedupPackageIndex];
	}
	return nullptr;
}

void FSolarisDebugDatabase::ReleasePackage(FName VersePackageName)
{
	SetOrAddPackage(VersePackageName, nullptr);
}

FSolarisDebugDatabase::ETracepointId FSolarisDebugDatabase::AddTracepoint(ESnippetId SnippetId, const uLang::STextPosition& Locus, EFunctionId FunctionId, CodeSkipSizeType ByteCodeOffset)
{
	if (FunctionId == EFunctionId::Unspecified)
	{
		return ETracepointId::Unspecified;
	}

	UVerseDebugData* Package = Packages[GetPackageIndexFromId(FunctionId)];
	if (!Package || !ensure(Package->DebugData.IsValid()))
	{
		return ETracepointId::Unspecified;
	}

	int32 TracepointIndex = Package->DebugData->AddTracepoint(GetSnippetIndexFromId(SnippetId), Locus, GetFunctionIndexFromId(FunctionId), ByteCodeOffset);
	if (!ensure(TracepointIndex < (1 << IdTracepointBits)))
	{
		return ETracepointId::Unspecified;
	}
	return MakeTracepointId(FunctionId, TracepointIndex);
}

bool FSolarisDebugDatabase::GetDebugCallstack(const FFrame* Frame, FSolarisMapPathToClient&& MapPathToClient, Verse::ECallstackOptions Options, Verse::FAddDiagnosticEntry&& AddDiagnosticEntry)
{
	SCOPE_CYCLE_COUNTER(STAT_VerseDiagnosticCallstackGenerationTime);

	FSolarisDebugSnapshot Snapshot(Frame->Object, *Frame);

	double StartTime = 0;
	if (bVerseGetDebugCallstackShouldDumpTimeTaken)
	{
		StartTime = FPlatformTime::Seconds();
	}

	int Depth = 0;
	for (const FSolarisStackFrame& SolarisFrame : Snapshot.StackFrames)
	{
		if (EnumHasAnyFlags(Options, Verse::ECallstackOptions::TruncateStack) && Depth >= Verse::CVarTruncatedCallstackMaxDepth.GetValueOnAnyThread())
		{
			break;
		}

		// Figure out the source locus of this stack frame
		TOptional<FSolarisDebugDatabase::FTracepoint> Tracepoint;
		FFoundFunction FoundFunction = FindFunction(SolarisFrame.Scope);
		if (FoundFunction)
		{
			FSolarisDebugDatabase::ETracepointId TracepointId = FindLastTracepointBeforeByteCodeOffset(FoundFunction.Id, SolarisFrame.ByteCodeOffset);
			if (TracepointId != FSolarisDebugDatabase::ETracepointId::Unspecified)
			{
				Tracepoint = GetTracepoint(TracepointId);
			}
		}

		FSolMethodDiagnosticLocus DiagnosticEntry;
		if (Tracepoint)
		{
			const uLang::CUTF8String& SnippetPath = GetSnippetPath(Tracepoint->SnippetId);
			FName VersePackageName = GetVersePackageName(Tracepoint->SnippetId);
			uLang::CUTF8String ClientPath;
			if (EnumHasAnyFlags(Options, Verse::ECallstackOptions::UseRelativeSourcePaths))
			{
				ClientPath = SnippetPath;
			}
			else
			{
				ClientPath = MapPathToClient(VersePackageName, SnippetPath);
			}
			DiagnosticEntry.Location.FilePath = (ClientPath.IsFilled() ? &ClientPath : &SnippetPath)->AsCString();
			DiagnosticEntry.FunctionName = FULangConversionUtils::ULangStrToFString(FoundFunction.Name);
			checkf(!DiagnosticEntry.FunctionName.IsEmpty(), TEXT("Encountered an empty function name!"));
			// Tracepoint->Locus is a uLang::STextPosition; these have row and column values starting from zero.
			// DiagnosticEntry.Location is a FSolDiagnosticLocus, which are numbered starting from one.
			DiagnosticEntry.Location.RowSpan = FIntPoint(Tracepoint->Locus._Row + 1, Tracepoint->Locus._Row + 2);
			DiagnosticEntry.Location.ColSpan = FIntPoint(Tracepoint->Locus._Column + 1, Tracepoint->Locus._Column + 2);
		}
		else
		{
			DiagnosticEntry.Location.FilePath = TEXT("Unknown");
			if (FoundFunction)
			{
				DiagnosticEntry.FunctionName = FULangConversionUtils::ULangStrToFString(FoundFunction.Name);
			}
			else if (SolarisFrame.Scope)
			{
				DiagnosticEntry.FunctionName = SolarisFrame.Scope->GetFullGroupName(false);
			}
			else
			{
				DiagnosticEntry.FunctionName = TEXT("Unknown");
			}
		}

		Verse::EAddDiagnosticResult PushResult = AddDiagnosticEntry(MoveTemp(DiagnosticEntry));
		if (PushResult == Verse::EAddDiagnosticResult::Terminate)
		{
			break;
		}
		else if (PushResult == Verse::EAddDiagnosticResult::Continue)
		{
			++Depth;
		}
	}

	if (bVerseGetDebugCallstackShouldDumpTimeTaken)
	{
		const double ElapsedMilliseconds = (FPlatformTime::Seconds() - StartTime) * 1000;
		UE_LOGF(LogSolarisDebugDatabase, Log, "FSolarisDebugDatabase::GetDebugCallstack took %.1f ms", ElapsedMilliseconds);
	}

	return true;
}

uLang::CUTF8String FSolarisDebugDatabase::DemangleTaskName(const FString& PotentiallyMangledName)
{
	if (PotentiallyMangledName.StartsWith(Verse::FPackageName::TaskUClassPrefix))
	{
		FString WithoutPrefix = PotentiallyMangledName.RightChop(8);
		FString ClassName;
		FString MangledFunctionName;
		if (!WithoutPrefix.Split(TEXT("$"), &ClassName, &MangledFunctionName, ESearchCase::CaseSensitive))
		{
			return DemangleFunctionName(WithoutPrefix);
		}
		else
		{
			return DemangleFunctionName(MangledFunctionName);
		}
	}
	else
	{
		return FULangConversionUtils::FStringToULangStr(PotentiallyMangledName);
	}
}

uLang::CUTF8String FSolarisDebugDatabase::DemangleFunctionName(const FString& MangledName)
{
	FString VerseName = Verse::Names::UEFuncToVerseName(MangledName);
	return FULangConversionUtils::FStringToULangStr(VerseName);
}

int32 FSolarisDebugDatabase::GetNewPackageIndex() const
{
	int32 SlotIndex = Packages.IndexOfByKey(nullptr);
	if (SlotIndex == INDEX_NONE)
	{
		SlotIndex = Packages.Num();
	}
	return SlotIndex;
}

FName FSolarisDebugDatabase::GetVersePackageNameByPackageIndex(int32 PackageIndex) const
{
	return Verse::FPackageName::GetVersePackageNameFromUPackagePath(Packages[PackageIndex]->GetOutermost()->GetFName());
}

void FSolarisDebugDatabase::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObjects(Packages);
}
