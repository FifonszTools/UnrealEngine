// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderResource.cpp: ShaderResource implementation.
=============================================================================*/

#include "Shader.h"
#include "Compression/OodleDataCompression.h"
#include "Containers/ArrayView.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Misc/Compression.h"
#include "Misc/CoreMisc.h"
#include "Misc/StringBuilder.h"
#include "Interfaces/ITargetPlatform.h"
#include "IO/IoHash.h"
#include "Misc/MemStack.h"
#include "Misc/ScopeLock.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHIResources.h"	// Access to FRHIRayTracingShader::RayTracingPayloadType requires this
#include "ShaderCompilerCore.h"
#include "ShaderCompilerJobTypes.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCore.h"
#include "ShaderSerialization.h"
#include "UObject/RenderingObjectVersion.h"

#if WITH_EDITOR
#include "ShaderSymbolExport.h"
#endif

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
TCsvPersistentCustomStat<int>* CsvStatNumShaderMapsUsedForRendering = nullptr;
#endif

#if WITH_EDITOR
/** Logs the code that no shader of the map references, and reports it through an ensure: code is not expected to hold more than the content references. */
static void ReportUnreferencedShaderMapCode(const FShaderMapResourceCode& Code)
{
	const TSet<FShaderHash> ReferencedHashes(Code.SortedShaderHashes);
	TStringBuilder<512> Dropped;
	for (int32 Index = 0; Index < Code.ShaderHashes.Num(); ++Index)
	{
		if (ReferencedHashes.Contains(Code.ShaderHashes[Index]))
		{
			continue;
		}
		Dropped << TEXT(" ") << Code.ShaderHashes[Index].ToString();
#if WITH_EDITORONLY_DATA
		if (Code.ShaderEditorOnlyDataEntries.IsValidIndex(Index))
		{
			for (uint64 ShaderTypeHash : Code.ShaderEditorOnlyDataEntries[Index].ShaderTypeHashes)
			{
				const FShaderType* ShaderType = FindShaderTypeByName(FHashedName(ShaderTypeHash));
				Dropped << TEXT(":") << (ShaderType ? ShaderType->GetName() : TEXT("?"));
			}
		}
#endif
	}
	UE_LOGF(LogShaders, Warning, "Shader map code has %d entries, its shaders reference %d: dropping the unreferenced code%ls",
		Code.ShaderHashes.Num(), Code.SortedShaderHashes.Num(), Dropped.ToString());
	// The Warning is logged each time; the ensure only fires once per session.
	ensureMsgf(false, TEXT("Shader map code has %d entries, its shaders reference %d: dropping the unreferenced code%s"),
		Code.ShaderHashes.Num(), Code.SortedShaderHashes.Num(), Dropped.ToString());
}
#endif

FName GetShaderCompressionFormat()
{
	// We always use oodle now. This was instituted because UnrealPak recompresses the shaders and doens't have
	// access to the INIs that drive the CVars and would always use default, resulting in mismatches for non
	// default encoder selection.
	return NAME_Oodle;
}

void GetShaderCompressionOodleSettings(FOodleDataCompression::ECompressor& OutCompressor, FOodleDataCompression::ECompressionLevel& OutLevel, const FName& ShaderFormat)
{
	// support an older developer-only CVar for compatibility and make it preempt
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	// Since we always use Oodle, we make SkipCompression tell Oodle to not compress.
	static const IConsoleVariable* CVarSkipCompression = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shaders.SkipCompression"));
	static bool bSkipCompression = (CVarSkipCompression && CVarSkipCompression->GetInt() != 0);
	if (UNLIKELY(bSkipCompression))
	{
		OutCompressor = FOodleDataCompression::ECompressor::Selkie;
		OutLevel = FOodleDataCompression::ECompressionLevel::None;
		return;
	}
#endif

	// We just use mermaid/normal here since these settings get overwritten in unrealpak, so this is just for non pak'd builds.
	OutCompressor = FOodleDataCompression::ECompressor::Mermaid;
	OutLevel = FOodleDataCompression::ECompressionLevel::Normal;
}

bool FShaderMapResource::ArePlatformsCompatible(EShaderPlatform CurrentPlatform, EShaderPlatform TargetPlatform)
{
	bool bFeatureLevelCompatible = CurrentPlatform == TargetPlatform;

	if (!bFeatureLevelCompatible && IsPCPlatform(CurrentPlatform) && IsPCPlatform(TargetPlatform))
	{
		bFeatureLevelCompatible = GetMaxSupportedFeatureLevel(CurrentPlatform) >= GetMaxSupportedFeatureLevel(TargetPlatform);

		bool const bIsTargetD3D = IsD3DPlatform(TargetPlatform);

		bool const bIsCurrentPlatformD3D = IsD3DPlatform(CurrentPlatform);

		// For Metal in Editor we can switch feature-levels, but not in cooked projects when using Metal shader librariss.
		bool const bIsCurrentMetal = IsMetalPlatform(CurrentPlatform);
		bool const bIsTargetMetal = IsMetalPlatform(TargetPlatform);
		bool const bIsMetalCompatible = (bIsCurrentMetal == bIsTargetMetal)
#if !WITH_EDITOR	// Static analysis doesn't like (|| WITH_EDITOR)
			&& (!IsMetalPlatform(CurrentPlatform) || (CurrentPlatform == TargetPlatform))
#endif
			;

		bool const bIsCurrentOpenGL = IsOpenGLPlatform(CurrentPlatform);
		bool const bIsTargetOpenGL = IsOpenGLPlatform(TargetPlatform);

		bFeatureLevelCompatible = bFeatureLevelCompatible && (bIsCurrentPlatformD3D == bIsTargetD3D && bIsMetalCompatible && bIsCurrentOpenGL == bIsTargetOpenGL);
	}

	return bFeatureLevelCompatible;
}

#if RHI_RAYTRACING
class FRayTracingShaderLibrary
{
public:
	uint32 AddShader(EShaderPlatform ShaderPlatform, FRHIRayTracingShader* Shader)
	{
		const int32 PayloadIndex = FMath::CountTrailingZeros(Shader->RayTracingPayloadType);
		FScopeLock Lock(&CS);

		FShaderLibrary& ShaderLibrary = ShadersPerPlatform.FindOrAdd(ShaderPlatform);
		if (ShaderLibrary.UnusedIndicies[PayloadIndex].Num() != 0)
		{
			uint32 Index = ShaderLibrary.UnusedIndicies[PayloadIndex].Pop(EAllowShrinking::No);
			checkSlow(ShaderLibrary.Shaders[PayloadIndex][Index] == nullptr);
			ShaderLibrary.Shaders[PayloadIndex][Index] = Shader;
			return Index;
		}
		else
		{
			return ShaderLibrary.Shaders[PayloadIndex].Add(Shader);
		}
	}

	void RemoveShader(EShaderPlatform ShaderPlatform, uint32 Index, FRHIRayTracingShader* Shader)
	{
		if (Index != ~0u)
		{
			const int32 PayloadIndex = FMath::CountTrailingZeros(Shader->RayTracingPayloadType);

			FScopeLock Lock(&CS);
			FShaderLibrary* ShaderLibrary = ShadersPerPlatform.Find(ShaderPlatform);
			check(ShaderLibrary);
			checkSlow(ShaderLibrary->Shaders[PayloadIndex][Index] == Shader);
			ShaderLibrary->UnusedIndicies[PayloadIndex].Push(Index);
			ShaderLibrary->Shaders[PayloadIndex][Index] = nullptr;
		}
	}

	void GetShaders(EShaderPlatform ShaderPlatform, TArray<FRHIRayTracingShader*>& OutShaders, FRHIRayTracingShader* DefaultShader)
	{
		const int32 PayloadIndex = FMath::CountTrailingZeros(DefaultShader->RayTracingPayloadType);
		const int32 BaseOutIndex = OutShaders.Num();

		FScopeLock Lock(&CS);

		FShaderLibrary* ShaderLibrary = ShadersPerPlatform.Find(ShaderPlatform);
		if (ShaderLibrary)
		{
			OutShaders.Append(ShaderLibrary->Shaders[PayloadIndex]);

			for (uint32 Index : ShaderLibrary->UnusedIndicies[PayloadIndex])
			{
				OutShaders[BaseOutIndex + Index] = DefaultShader;
			}
		}
	}

private:
	struct FShaderLibrary
	{
		TArray<uint32> UnusedIndicies[32];
		TArray<FRHIRayTracingShader*> Shaders[32];
	};
	TMap<EShaderPlatform, FShaderLibrary> ShadersPerPlatform;
	FCriticalSection CS;
};

static FRayTracingShaderLibrary GlobalRayTracingHitGroupLibrary;
static FRayTracingShaderLibrary GlobalRayTracingCallableShaderLibrary;
static FRayTracingShaderLibrary GlobalRayTracingMissShaderLibrary;

void FShaderMapResource::GetRayTracingHitGroupLibrary(EShaderPlatform ShaderPlatform, TArray<FRHIRayTracingShader*>& RayTracingShaders, FRHIRayTracingShader* DefaultShader)
{
	GlobalRayTracingHitGroupLibrary.GetShaders(ShaderPlatform, RayTracingShaders, DefaultShader);
}

void FShaderMapResource::GetRayTracingCallableShaderLibrary(EShaderPlatform ShaderPlatform, TArray<FRHIRayTracingShader*>& RayTracingCallableShaders, FRHIRayTracingShader* DefaultShader)
{
	GlobalRayTracingCallableShaderLibrary.GetShaders(ShaderPlatform, RayTracingCallableShaders, DefaultShader);
}

void FShaderMapResource::GetRayTracingMissShaderLibrary(EShaderPlatform ShaderPlatform, TArray<FRHIRayTracingShader*>& RayTracingMissShaders, FRHIRayTracingShader* DefaultShader)
{
	GlobalRayTracingMissShaderLibrary.GetShaders(ShaderPlatform, RayTracingMissShaders, DefaultShader);
}
#endif // RHI_RAYTRACING

static void ApplyResourceStats(FShaderMapResourceCode& Resource)
{
#if STATS
	INC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, Resource.GetSizeBytes());
	for (const FShaderCodeResource& Shader : Resource.ShaderCodeResources)
	{
		// Imported shaders have no code here.
		if (!Shader.GetCodeBuffer().IsNull())
		{
			INC_DWORD_STAT_BY_FName(GetMemoryStatType(Shader.GetFrequency()).GetName(), Shader.GetCodeBuffer().GetSize());
		}
	}
#endif // STATS
}

static void RemoveResourceStats(FShaderMapResourceCode& Resource)
{
#if STATS
	DEC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, Resource.GetSizeBytes());
	for (const FShaderCodeResource& Shader : Resource.ShaderCodeResources)
	{
		if (!Shader.GetCodeBuffer().IsNull())
		{
			DEC_DWORD_STAT_BY_FName(GetMemoryStatType(Shader.GetFrequency()).GetName(), Shader.GetCodeBuffer().GetSize());
		}
	}
#endif // STATS
}

FShaderMapResourceCode::FShaderMapResourceCode(const FShaderMapResourceCode& Other)
{
	ResourceHash = Other.ResourceHash;
	ShaderHashes = Other.ShaderHashes;
	ShaderCodeResources = Other.ShaderCodeResources;

#if WITH_EDITOR
	SortedShaderHashes = Other.SortedShaderHashes;
	ImportedShaders = Other.ImportedShaders;
#endif

#if WITH_EDITORONLY_DATA
	ShaderDebugInfos = Other.ShaderDebugInfos;
	ShaderEditorOnlyDataEntries = Other.ShaderEditorOnlyDataEntries;
#endif // WITH_EDITORONLY_DATA
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
FShaderMapResourceCode::~FShaderMapResourceCode()
{
	RemoveResourceStats(*this);
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

void FShaderMapResourceCode::Finalize()
{
#if WITH_EDITOR
	SortShaderData();
#endif
	UpdateHash();
	ApplyResourceStats(*this);
}

uint32 FShaderMapResourceCode::GetSizeBytes() const
{
	uint64 Size = sizeof(*this) + ShaderHashes.GetAllocatedSize() + ShaderCodeResources.GetAllocatedSize();
	for (const FShaderCodeResource& Entry : ShaderCodeResources)
	{
		Size += Entry.GetCacheBuffer().GetSize();
	}
	check(Size <= TNumericLimits<uint32>::Max());
	return static_cast<uint32>(Size);
}

int32 FShaderMapResourceCode::FindShaderIndex(const FShaderHash& InHash) const
{
#if WITH_EDITOR
	checkf(SortedShaderHashes.Num() == 0, TEXT("FindShaderIndex() must not be called while shader resource indices are being assigned (call after Finalize)."));
#endif
	return ShaderHashes.Find(InHash);
}

int32 FShaderMapResourceCode::AssignShaderResourceIndex(const FShaderHash& InHash)
{
#if WITH_EDITOR
	const int32 Idx = SortedShaderHashes.AddUnique(InHash);
	return Idx;
#else
	checkNoEntry();
	return 0;
#endif

}

#if WITH_EDITORONLY_DATA
void FShaderMapResourceCode::FShaderEditorOnlyDataEntry::ConditionalSetSymbolFiles(TConstArrayView<FShaderSymbolFile> InSymbolFiles)
{
	if (InSymbolFiles.IsEmpty())
	{
		return;
	}

	// In normal execution, the first set of symbol files that we receive for a bytecode wins. Symbol filenames
	// are intended to be 1:1 with bytecode, but at least one platform compiler emits  non-deterministic symbol 
	// file names for the same result bytecode, so equivalent compile jobs can produce differing filename sets. 
	// Symbol file content is also allowed to vary, all are assumed to be valid for debugging any given shader
	// so it doesn't matter which we keep.
	if (SymbolFiles.IsEmpty())
	{
		SymbolFiles = TArray<FShaderSymbolFile>(InSymbolFiles);
		return;
	}

#if WITH_EDITOR
	if (FShaderSymbolExport::IsDeterministic())
	{
		// In deterministic export mode, bake a content-hash suffix into each filename, so distinct variants
		// of the same symbol files produce distinct names. Union the incoming variants into the existing
		// set so ExportSymbols writes every variant; code in the export path will coalesce to a single
		// deterministic copy at finalize time.
		for (const FShaderSymbolFile& InFile : InSymbolFiles)
		{
			const bool bAlreadyPresent = SymbolFiles.ContainsByPredicate(
				[&InFile](const FShaderSymbolFile& Existing) { return Existing.Name == InFile.Name; });
			if (!bAlreadyPresent)
			{
				SymbolFiles.Add(InFile);
			}
		}
		return;
	}
#endif
}
#endif

void FShaderMapResourceCode::AddShaderCompilerOutput(const FShaderCompilerOutput& Output, const FShaderCompileJobKey& Key, FString DebugInfo, EShaderPipelineUsageFlags PipelineUsage)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FShaderMapResourceCode::AddShaderCode);

	const FShaderHash& InHash = Output.OutputHash;
	FString DebugName = Key.ToString();
	uint64 ShaderTypeHash = Key.ShaderType->GetHashedName().GetHash();
	const FShaderCodeResource& CodeResource = Output.GetFinalizedCodeResource();

#if WITH_EDITORONLY_DATA
	TArray<FGenericShaderStat> ShaderStatsSorted(Output.ShaderStatistics);
	ShaderStatsSorted.StableSort();
#endif

	const int32 Index = ShaderHashes.Find(InHash);
	if (Index == INDEX_NONE)
	{
		ShaderHashes.Add(InHash);
#if WITH_EDITORONLY_DATA
		// Output.Errors contains warnings in the case any exist (no errors since if there were the job would have failed)
		AddEditorOnlyData(DebugName, ShaderTypeHash, CodeResource.GetSymbolFiles(), MoveTemp(ShaderStatsSorted));
		// Per-shader DebugInfo: first to be found for this hash is kept. Empty if symbols info is disabled.
		if (!DebugInfo.IsEmpty() || !ShaderDebugInfos.IsEmpty())
		{
			if (ShaderDebugInfos.Num() < ShaderHashes.Num() - 1)
			{
				ShaderDebugInfos.SetNum(ShaderHashes.Num() - 1);
			}
			ShaderDebugInfos.Add(MoveTemp(DebugInfo));
		}
#endif
		ShaderCodeResources.Add(CodeResource);
#if WITH_EDITOR
		if (!ImportedShaders.IsEmpty())
		{
			ImportedShaders.AddDefaulted();
		}
#endif
	}
#if WITH_EDITORONLY_DATA
	else
	{
		// We've already seen this bytecode; update the editor-only data entry and validate the stats match.
		UpdateEditorOnlyData(Index, DebugName, ShaderTypeHash, CodeResource.GetSymbolFiles());
		ValidateShaderStatisticsEditorOnlyData(Index, ShaderStatsSorted);
	}
#endif

	// Identical code can be produced for different usages (e.g. by several materials), so the usages are ORed.
	if (PipelineUsage != EShaderPipelineUsageFlags::None)
	{
		const int32 ShaderIndex = (Index == INDEX_NONE) ? ShaderHashes.Num() - 1 : Index;
		ShaderCodeResources[ShaderIndex].AddPipelineUsage(PipelineUsage);
	}
}

#if WITH_EDITOR
void FShaderMapResourceCode::AddImportedShader(const FShaderHash& InHash, FShaderMapResource& InResource, int32 InShaderIndex)
{
	if (ShaderHashes.Contains(InHash))
	{
		return;
	}

	ShaderHashes.Add(InHash);
	ShaderCodeResources.AddDefaulted();
#if WITH_EDITORONLY_DATA
	ShaderEditorOnlyDataEntries.AddDefaulted();
	if (!ShaderDebugInfos.IsEmpty())
	{
		ShaderDebugInfos.SetNum(ShaderHashes.Num());
	}
#endif
	ImportedShaders.SetNum(ShaderHashes.Num());
	ImportedShaders.Last() = FImportedShader{ &InResource, InShaderIndex };
}
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
void FShaderMapResourceCode::AddEditorOnlyData(const FString& DebugName, uint64 ShaderTypeHash, TConstArrayView<FShaderSymbolFile> InSymbolFiles, TArray<FGenericShaderStat>&& ShaderStatistics)
{
	FShaderEditorOnlyDataEntry& Entry = ShaderEditorOnlyDataEntries.AddDefaulted_GetRef();

	// This should be a newly created shader entry.
	check(Entry.ShaderStatistics.Num() == 0);
	Entry.ShaderStatistics = MoveTemp(ShaderStatistics);

	UpdateEditorOnlyData(ShaderEditorOnlyDataEntries.Num() - 1, DebugName, ShaderTypeHash, InSymbolFiles);
}

void FShaderMapResourceCode::UpdateEditorOnlyData(int32 Index, const FString& DebugName, uint64 ShaderTypeHash, TConstArrayView<FShaderSymbolFile> InSymbolFiles)
{
	FShaderEditorOnlyDataEntry& Entry = ShaderEditorOnlyDataEntries[Index];

	Entry.ConditionalSetSymbolFiles(InSymbolFiles);

	const int32 HashIndex = Algo::LowerBound(Entry.ShaderTypeHashes, ShaderTypeHash);
	if (HashIndex >= Entry.ShaderTypeHashes.Num() || Entry.ShaderTypeHashes[HashIndex] != ShaderTypeHash)
	{
		Entry.ShaderTypeHashes.Insert(ShaderTypeHash, HashIndex);
	}
}

void FShaderMapResourceCode::ValidateShaderStatisticsEditorOnlyData(int32 Index, const TArray<FGenericShaderStat>& ShaderStatistics)
{
	check(ShaderEditorOnlyDataEntries.IsValidIndex(Index));
	FShaderEditorOnlyDataEntry& Entry = ShaderEditorOnlyDataEntries[Index];

	auto PrintMismatchWarning = [](FShaderEditorOnlyDataEntry& Entry, const TArray<FGenericShaderStat>& ShaderStatistics)
		{
			TStringBuilder<512> WarningMessage;
			WarningMessage << TEXT("Non-determinism detected in shader statistics; existing entry contains:\n");
			WarningMessage.Join(Entry.ShaderStatistics, TEXT(", "));
			WarningMessage << TEXT("\nNew entry contains:\n");
			WarningMessage.Join(ShaderStatistics, TEXT(", "));
			WarningMessage << TEXT("\nShader statistics are assumed to be a property of the bytecode and so must match when bytecode matches.");
			UE_LOGF(LogShaders, Warning, "%ls", WarningMessage.ToString());
		};

	if (Entry.ShaderStatistics.Num() != ShaderStatistics.Num())
	{
		PrintMismatchWarning(Entry, ShaderStatistics);
		return;
	}

	for (int i = 0; i < ShaderStatistics.Num(); ++i)
	{
		const FGenericShaderStat& StatA = Entry.ShaderStatistics[i];
		const FGenericShaderStat& StatB = ShaderStatistics[i];
		if (!(StatA == StatB))
		{
			PrintMismatchWarning(Entry, ShaderStatistics);
			return;
		}
	}
}
#endif // WITH_EDITORONLY_DATA

void FShaderMapResourceCode::RemoveShader(const FShaderHash& InHash)
{
	const int32 Idx = ShaderHashes.Find(InHash);
	if (Idx == INDEX_NONE)
	{
		return;
	}

	ShaderHashes.RemoveAt(Idx);
	ShaderCodeResources.RemoveAt(Idx);
#if WITH_EDITORONLY_DATA
	ShaderEditorOnlyDataEntries.RemoveAt(Idx);
	// ShaderDebugInfos is either empty or index-parallel to ShaderHashes; keep it aligned.
	if (ShaderDebugInfos.IsValidIndex(Idx))
	{
		ShaderDebugInfos.RemoveAt(Idx);
	}
#endif

#if WITH_EDITOR
	SortedShaderHashes.Remove(InHash);
	if (ImportedShaders.IsValidIndex(Idx))
	{
		ImportedShaders.RemoveAt(Idx);
	}
#endif
}

void FShaderMapResourceCode::Empty()
{
	ShaderHashes.Empty();
	ShaderCodeResources.Empty();
#if WITH_EDITORONLY_DATA
	ShaderEditorOnlyDataEntries.Empty();
	ShaderDebugInfos.Empty();
#endif

#if WITH_EDITOR
	SortedShaderHashes.Empty();
	ImportedShaders.Empty();
#endif

}

#if WITH_EDITOR
void FShaderMapResourceCode::SortShaderData()
{
	if (SortedShaderHashes.Num() == 0)
	{
		return;
	}

	// Each shader of the content has its code here, but the code can hold more than the content references. Code that no shader
	// references gets no resource index, and is dropped below.
	if (ShaderHashes.Num() != SortedShaderHashes.Num())
	{
		ReportUnreferencedShaderMapCode(*this);
	}

	// Sort everything based on SortedShaderHashes
	TArray<FShaderCodeResource> SortedCodeResources;
	SortedCodeResources.Reserve(ShaderCodeResources.Num());
#if WITH_EDITORONLY_DATA
	TArray<FShaderMapResourceCode::FShaderEditorOnlyDataEntry> SortedShaderEditorOnlyDataEntries;
	SortedShaderEditorOnlyDataEntries.Reserve(ShaderEditorOnlyDataEntries.Num());
	const bool bHasShaderDebugInfos = !ShaderDebugInfos.IsEmpty();
	TArray<FString> SortedShaderDebugInfos;
	SortedShaderDebugInfos.Reserve(ShaderDebugInfos.Num());
#endif
	const bool bHasImportedShaders = !ImportedShaders.IsEmpty();
	TArray<FImportedShader> SortedImportedShaders;
	SortedImportedShaders.Reserve(ImportedShaders.Num());

	// Build index lookup
	TMap<FShaderHash, int32, TInlineSetAllocator<64>> HashToIndex;
	HashToIndex.Reserve(ShaderHashes.Num());
	for (int32 i = 0; i < ShaderHashes.Num(); ++i)
	{
		HashToIndex.Add(ShaderHashes[i], i);
	}

	for (const FShaderHash& Hash : SortedShaderHashes)
	{
		const int32* Idx = HashToIndex.Find(Hash);
		checkf(Idx, TEXT("Shader map code is missing the code of shader %s"), *Hash.ToString());

		SortedCodeResources.Add(ShaderCodeResources[*Idx]);
#if WITH_EDITORONLY_DATA
		SortedShaderEditorOnlyDataEntries.Add(ShaderEditorOnlyDataEntries[*Idx]);
		if (bHasShaderDebugInfos)
		{
			SortedShaderDebugInfos.Add(MoveTemp(ShaderDebugInfos[*Idx]));
		}
#endif
		if (bHasImportedShaders)
		{
			SortedImportedShaders.Add(MoveTemp(ImportedShaders[*Idx]));
		}
	}

	ShaderHashes = MoveTemp(SortedShaderHashes);
	ShaderCodeResources = MoveTemp(SortedCodeResources);
	ImportedShaders = MoveTemp(SortedImportedShaders);
#if WITH_EDITORONLY_DATA
	ShaderEditorOnlyDataEntries = MoveTemp(SortedShaderEditorOnlyDataEntries);
	ShaderDebugInfos = MoveTemp(SortedShaderDebugInfos);
#endif
}
#endif

void FShaderMapResourceCode::UpdateHash()
{
	uint64 Hash = 0;
	for (const FShaderHash& ShaderHash : ShaderHashes)
	{
		// Use Knuth's constant to make the hash order dependent
		Hash = Hash * 6364136223846793005ULL + ShaderHash.Hash;
	}
	ResourceHash.Hash = Hash;
}

void FShaderMapResourceCode::ToString(FStringBuilderBase& OutString) const
{
	OutString.Appendf(TEXT("Shaders: Num=%d\n"), ShaderHashes.Num());
	for (int32 i = 0; i < ShaderHashes.Num(); ++i)
	{
#if WITH_EDITOR
		if (IsImportedShader(i))
		{
			OutString.Appendf(TEXT("    [%d]: { Hash: %s, Imported: %d }\n"), i, *ShaderHashes[i].ToString(), ImportedShaders[i].ShaderIndex);
			continue;
		}
#endif
		const FShaderCodeResource& Res = ShaderCodeResources[i];
		OutString.Appendf(TEXT("    [%d]: { Hash: %s, Freq: %s, Size: %llu, UncompressedSize: %d, PipelineUsage: 0x%x }\n"),
			i, *ShaderHashes[i].ToString(), GetShaderFrequencyString(Res.GetFrequency()), Res.GetCodeBuffer().GetSize(), Res.GetUncompressedSize(),
			static_cast<uint32>(Res.GetPipelineUsage()));
	}
}

void FShaderMapResourceCode::Serialize(FShaderSerializeContext& Ctx)
{
	FArchive& Ar = Ctx.GetMainArchive();
#if WITH_EDITOR
	checkf(!Ar.IsSaving() || ImportedShaders.IsEmpty(), TEXT("Can't save shader code with shaders imported from another shader map."));
#endif
	Ar << ResourceHash;
	Ar << ShaderHashes;
	if (!Ctx.EnableCustomCodeSerialize())
	{
		Ar << ShaderCodeResources;
	}
	else
	{
		if (Ar.IsLoading())
		{
			ShaderCodeResources.SetNum(ShaderHashes.Num());
		}
	
		Ctx.ReserveCode(ShaderCodeResources.Num());

		for (int32 CodeIndex = 0; CodeIndex < ShaderCodeResources.Num(); ++CodeIndex)
		{
			Ctx.SerializeCode(ShaderCodeResources[CodeIndex], CodeIndex);
		}
	}
	check(ShaderCodeResources.Num() == ShaderHashes.Num());
#if WITH_EDITORONLY_DATA
	const bool bSerializeEditorOnlyData = !Ctx.bLoadingCooked && (!Ar.IsCooking() || Ar.CookingTarget()->HasEditorOnlyData());
	if (bSerializeEditorOnlyData)
	{
		Ar << ShaderEditorOnlyDataEntries;
		if (Ar.IsLoading())
		{
			// Populate editor-only symbol files from the deserialized code resources
			for (int32 CodeIndex = 0; CodeIndex < ShaderCodeResources.Num(); ++CodeIndex)
			{
				ShaderEditorOnlyDataEntries[CodeIndex].ConditionalSetSymbolFiles(ShaderCodeResources[CodeIndex].GetSymbolFiles());
			}
		}

		// Plumb ShaderDebugInfos through cache record metadata (not the binary blob). EnableCustomCodeSerialize
		// is the contract that signals a cache context, which is the only context carrying the parallel arrays.
		if (Ctx.EnableCustomCodeSerialize())
		{
			FShaderCacheSerializeContext& CacheCtx = static_cast<FShaderCacheSerializeContext&>(Ctx);
			if (Ar.IsSaving())
			{
				CacheCtx.OwnedShaderDebugInfos = ShaderDebugInfos;
				CacheCtx.ShaderDebugInfos = CacheCtx.OwnedShaderDebugInfos;
			}
			else if (Ar.IsLoading())
			{
				ShaderDebugInfos = TArray<FString>(CacheCtx.ShaderDebugInfos);
			}
		}
	}
#endif // WITH_EDITORONLY_DATA
	ApplyResourceStats(*this);
}

#if WITH_EDITORONLY_DATA
void FShaderMapResourceCode::NotifyShadersCompiled(FName FormatName)
{
#if WITH_EDITOR
	if (ShaderEditorOnlyDataEntries.Num())
	{
		// Indicate to the symbol exporter that this set of shaders is being used by a resource;
		// this will in turn potentially export symbol files and/or symbols info for the shaders.
		FShaderSymbolExport& SymbolExport = FShaderSymbolExport::GetOrCreate(FormatName);
		static const FString EmptyDebugInfo;
		for (int32 EntryIndex = 0; EntryIndex < ShaderEditorOnlyDataEntries.Num(); ++EntryIndex)
		{
			const FShaderEditorOnlyDataEntry& Entry = ShaderEditorOnlyDataEntries[EntryIndex];
			const FString& DebugInfo = ShaderDebugInfos.IsValidIndex(EntryIndex) ? ShaderDebugInfos[EntryIndex] : EmptyDebugInfo;
			SymbolExport.ExportSymbols(Entry.SymbolFiles, DebugInfo);
		}
	}
#endif // WITH_EDITOR
}
#endif // WITH_EDITORONLY_DATA

FShaderMapResource::FShaderMapResource(EShaderPlatform InPlatform, int32 NumShaders)
	: NumRHIShaders(static_cast<uint32>(NumShaders))
	, bAtLeastOneRHIShaderCreated(0)
	, Platform(InPlatform)
	, NumRefs(0)
{
	RHIShaders = MakeUnique<std::atomic<FRHIShader*>[]>(NumRHIShaders); // this MakeUnique() zero-initializes the array
#if RHI_RAYTRACING
	if (GRHISupportsRayTracing && GRHISupportsRayTracingShaders)
	{
		RayTracingLibraryIndices.AddUninitialized(NumShaders);
		FMemory::Memset(RayTracingLibraryIndices.GetData(), 0xff, NumShaders * RayTracingLibraryIndices.GetTypeSize());
	}
#endif // RHI_RAYTRACING
}

FShaderMapResource::~FShaderMapResource()
{
	ReleaseShaders();
	check(NumRefs.load(std::memory_order_relaxed) == 0);
}

void FShaderMapResource::AddRef()
{
	NumRefs.fetch_add(1, std::memory_order_relaxed);
}

uint32 FShaderMapResource::GetShaderSizeBytes(int32 ShaderIndex) const
{
	// default FShaderMapResource does not contain inline shader bytecode
	return 0;
}

void FShaderMapResource::Release()
{
	check(NumRefs.load(std::memory_order_relaxed) > 0);
	if (NumRefs.fetch_sub(1, std::memory_order_release) - 1 == 0 && TryRelease())
	{
		//check https://www.boost.org/doc/libs/1_55_0/doc/html/atomic/usage_examples.html for explanation
		std::atomic_thread_fence(std::memory_order_acquire);
		// Send a release message to the rendering thread when the shader loses its last reference.
		BeginReleaseResource(this);
		BeginCleanup(this);

		DEC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, GetSizeBytes());
	}
}

void FShaderMapResource::InitSortKeys()
{
	if (NumRHIShaders == 0)
	{
		return;
	}

	SortKeys = MakeUniqueForOverwrite<uint32[]>(NumRHIShaders);
	
	for (int32 i = 0; i < static_cast<int32>(NumRHIShaders); ++i)
	{
		uint32 Key = 0;
		FShaderHash Hash = GetShaderHash(i);
		static_assert(sizeof(Key) <= sizeof(Hash.Hash));

		// Only store a truncated hash to minimize memory overhead
		FMemory::Memcpy(&Key, &Hash.Hash, sizeof(Key));
		SortKeys[i] = Key;
	}
}

void FShaderMapResource::ReleaseShaders()
{
	// Note that this function must not reset the RHIShaders pointer nor NumRHIShaders. This will be destroyed automatically in the destructor.
	// This function could also be used by a subclass to releases its RHI shaders to allow them to be re-created after they have been moved to a new shader library when the old one was unmounted.
	FScopeLock ScopeLock(&RHIShadersCreationGuard);

	if (bAtLeastOneRHIShaderCreated)
	{
		int NumReleaseShaders = 0;

		for (uint32 Idx = 0; Idx < NumRHIShaders; ++Idx)
		{
			if (FRHIShader* Shader = ExchangeShader(Idx, nullptr))
			{
				Shader->Release();
				#if WITH_EDITOR
				if (!IsImportedShader(Idx))
				#endif
				{
					NumReleaseShaders++;
					DEC_DWORD_STAT(STAT_Shaders_NumShadersCreated);
				}
			}
		}

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
		TCsvPersistentCustomStat<int>* CsvStatNumShadersCreated = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShadersCreated"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatNumShadersCreated->Sub(NumReleaseShaders);
#endif

		{
			DEC_DWORD_STAT(STAT_Shaders_NumShaderMapsUsedForRendering);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
			if (CsvStatNumShaderMapsUsedForRendering == nullptr)
			{
				CsvStatNumShaderMapsUsedForRendering = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShaderMapsUsedForRendering"), CSV_CATEGORY_INDEX(Shaders));
			}
			CsvStatNumShaderMapsUsedForRendering->Sub(1);
#endif
		}
		bAtLeastOneRHIShaderCreated = false;
	}
}


#if RHI_RAYTRACING
void FShaderMapResource::RemoveFromRayTracingLibraries()
{
	if (GRHISupportsRayTracing && GRHISupportsRayTracingShaders)
	{
		check(NumRHIShaders == static_cast<uint32>(RayTracingLibraryIndices.Num()));

		for (uint32 Idx = 0; Idx < NumRHIShaders; ++Idx)
		{
			if (FRHIShader* Shader = RHIShaders[Idx].load(std::memory_order_acquire))
			{
				int32 IndexInLibrary = RayTracingLibraryIndices[Idx];
				switch (Shader->GetFrequency())
				{
				case SF_RayHitGroup:
					GlobalRayTracingHitGroupLibrary.RemoveShader(Platform, IndexInLibrary, static_cast<FRHIRayTracingShader*>(Shader));
					break;
				case SF_RayCallable:
					GlobalRayTracingCallableShaderLibrary.RemoveShader(Platform, IndexInLibrary, static_cast<FRHIRayTracingShader*>(Shader));
					break;
				case SF_RayMiss:
					GlobalRayTracingMissShaderLibrary.RemoveShader(Platform, IndexInLibrary, static_cast<FRHIRayTracingShader*>(Shader));
					break;
				default:
					break;
				}
			}
		}
	}
}
#endif // RHI_RAYTRACING

void FShaderMapResource::ReleaseRHI()
{
#if RHI_RAYTRACING
	RemoveFromRayTracingLibraries();
	RayTracingLibraryIndices.Empty();
#endif // RHI_RAYTRACING

	ReleaseShaders();
}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
int64 FShaderMapResource::ReleaseInactivePlatformShaderResources()
{
#if RHI_RAYTRACING
	// Keep the index storage; re-created shaders register into it again.
	RemoveFromRayTracingLibraries();
#endif // RHI_RAYTRACING

	ReleaseShaders();
	return 0;
}
#endif // WITH_RUNTIME_FEATURE_LEVEL_SWITCH

void FShaderMapResource::BeginCreateAllShaders()
{
	FShaderMapResource* Resource = this;
	ENQUEUE_RENDER_COMMAND(InitCommand)(
		[Resource](FRHICommandListImmediate& RHICmdList)
	{
		for (int32 ShaderIndex = 0; ShaderIndex < Resource->GetNumShaders(); ++ShaderIndex)
		{
			Resource->GetShader(ShaderIndex, true /*bRequired*/);
		}
	});
}

FRHIShader* FShaderMapResource::CreateShaderOrCrash(int32 ShaderIndex, bool bRequired)
{
	// Keeps ReleaseOrMoveShaderMapResources from moving this resource's library binding while the shader is created and stored.
	// Optional for bRequired false: a refusal returns null, as a preload still in flight does in FIoStoreShaderCodeArchive::VisitCreateShaderDesc.
	const UE::ShaderLibrary::FShaderWorkAdmissionScope AdmissionScope(bRequired ? UE::ShaderLibrary::EShaderWorkAdmission::Required : UE::ShaderLibrary::EShaderWorkAdmission::Optional);
	if (!AdmissionScope.IsAdmitted())
	{
		check(!bRequired);
		return nullptr;
	}

	FRHIShader* Shader = nullptr;
	// create before taking the lock. This may cause multiple creations, but it's better
	// than a potential oversubscription deadlock, since CreateShader can spawn async tasks
	FRHIShader* CreatedShader = CreateRHIShaderOrCrash(ShaderIndex, bRequired);	// guaranteed to return non-null if required is set
	if (CreatedShader == nullptr)
	{
		check(!bRequired);
		return nullptr;
	}

	{
		// Most shadermaps have <100 shaders, and less than a half of them can be created. 
		// However, if this path is often contended, you can slice this lock (but remember to take care of STAT_Shaders_NumShaderMapsUsedForRendering!)
		FScopeLock ScopeLock(&RHIShadersCreationGuard);

		Shader = RHIShaders[ShaderIndex].load(std::memory_order_relaxed);
		if (UNLIKELY(Shader == nullptr))
		{
			Shader = CreatedShader;
			CreatedShader = nullptr;

			if (!bAtLeastOneRHIShaderCreated)
			{
				INC_DWORD_STAT(STAT_Shaders_NumShaderMapsUsedForRendering);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
				if (CsvStatNumShaderMapsUsedForRendering == nullptr)
				{
					CsvStatNumShaderMapsUsedForRendering = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShaderMapsUsedForRendering"), CSV_CATEGORY_INDEX(Shaders));
				}
				CsvStatNumShaderMapsUsedForRendering->Add(1);
#endif
				bAtLeastOneRHIShaderCreated = 1;
			}

#if RHI_RAYTRACING
			// Registers RT shaders in global "libraries" that track all shaders potentially usable in a scene for adding to RTPSO
			EShaderFrequency Frequency = Shader->GetFrequency();
			if (LIKELY(GRHISupportsRayTracing && GRHISupportsRayTracingShaders))
			{
				switch (Frequency)
				{
					case SF_RayHitGroup:
						RayTracingLibraryIndices[ShaderIndex] = GlobalRayTracingHitGroupLibrary.AddShader(Platform, static_cast<FRHIRayTracingShader*>(Shader));
						break;
					case SF_RayCallable:
						RayTracingLibraryIndices[ShaderIndex] = GlobalRayTracingCallableShaderLibrary.AddShader(Platform, static_cast<FRHIRayTracingShader*>(Shader));
						break;
					case SF_RayMiss:
						RayTracingLibraryIndices[ShaderIndex] = GlobalRayTracingMissShaderLibrary.AddShader(Platform, static_cast<FRHIRayTracingShader*>(Shader));
						break;
					case SF_RayGen:
						// NOTE: we do not maintain a library for raygen shaders since the list of rayshaders we care about is usually small and consistent
						break;
					default:
						break;
				}
			}
#endif // RHI_RAYTRACING

			RHIShaders[ShaderIndex].store(Shader, std::memory_order_release);

			// When using shader library, shader code is usually preloaded during the material load. Release it
			// since we won't need it anymore for this shader.
			ReleasePreloadedShaderCode(ShaderIndex);
		}
	}

	if (LIKELY(CreatedShader))
	{
		// free redundantly created shader
		checkSlow(Shader != nullptr);
		CreatedShader->Release();
	}

	return Shader;
}

FShaderMapResource_InlineCode::FShaderMapResource_InlineCode(EShaderPlatform InPlatform, FShaderMapResourceCode* InCode) 
	: FShaderMapResource(InPlatform, InCode->ShaderCodeResources.Num()), Code(InCode)
{
	InitSortKeys();
}

FShaderHash FShaderMapResource_InlineCode::GetShaderHash(int32 ShaderIndex)
{
	return Code->ShaderHashes[ShaderIndex];
}

FRHIShader* FShaderMapResource_InlineCode::CreateRHIShaderOrCrash(int32 ShaderIndex, bool bRequired)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FShaderMapResource_InlineCode::CreateRHIShaderOrCrash);

	// we can't have this called on the wrong platform's shaders
	if (!ArePlatformsCompatible(GMaxRHIShaderPlatform, GetPlatform()))
	{
		UE_LOGF(LogShaders, Fatal, "FShaderMapResource_InlineCode::InitRHI got platform %ls but it is not compatible with %ls",
			*LegacyShaderPlatformToShaderFormat(GetPlatform()).ToString(), *LegacyShaderPlatformToShaderFormat(GMaxRHIShaderPlatform).ToString());
		// unreachable
		return nullptr;
	}

#if WITH_EDITOR
	if (Code->IsImportedShader(ShaderIndex))
	{
		// The resource holding its code creates it and keeps it; this one takes its own reference, as the contract requires.
		const FShaderMapResourceCode::FImportedShader& ImportedShader = Code->ImportedShaders[ShaderIndex];
		FRHIShader* ImportedRHIShader = ImportedShader.Resource->GetShader(ImportedShader.ShaderIndex, bRequired);
		if (ImportedRHIShader)
		{
			ImportedRHIShader->AddRef();
		}
		return ImportedRHIShader;
	}
#endif

	FMemStackBase& MemStack = FMemStack::Get();
	const FShaderCodeResource& ShaderCodeResource = Code->ShaderCodeResources[ShaderIndex];
	FSharedBuffer ShaderCode = ShaderCodeResource.GetCodeBuffer();
	TConstArrayView<uint8> ShaderCodeView = ShaderCodeResource.GetCodeView();

	FMemMark Mark(MemStack);
	int32 UncompressedSize = ShaderCodeResource.GetUncompressedSize();
	if (ShaderCode.GetSize() != UncompressedSize)
	{
		void* UncompressedCode = MemStack.Alloc(UncompressedSize, 16);
		bool bSucceed = FCompression::UncompressMemory(GetShaderCompressionFormat(), UncompressedCode, UncompressedSize, ShaderCode.GetData(), ShaderCode.GetSize());
		check(bSucceed);
		ShaderCodeView = MakeArrayView(reinterpret_cast<const uint8*>(UncompressedCode), UncompressedSize);
	}

	const FRHICreateShaderDesc CreateShaderDesc = FRHICreateShaderDesc(ShaderCodeView, nullptr, Code->GetShaderPipelineUsage(ShaderIndex));
	const EShaderFrequency Frequency = ShaderCodeResource.GetFrequency();

	TRefCountPtr<FRHIShader> RHIShader;
	switch (Frequency)
	{
	case SF_Vertex: RHIShader = RHICreateVertexShader(CreateShaderDesc); break;
	case SF_Mesh: RHIShader = RHICreateMeshShader(CreateShaderDesc); break;
	case SF_Amplification: RHIShader = RHICreateAmplificationShader(CreateShaderDesc); break;
	case SF_Pixel: RHIShader = RHICreatePixelShader(CreateShaderDesc); break;
	case SF_Geometry: RHIShader = RHICreateGeometryShader(CreateShaderDesc); break;
	case SF_Compute: RHIShader = RHICreateComputeShader(CreateShaderDesc); break;
	case SF_RayGen: case SF_RayMiss: case SF_RayHitGroup: case SF_RayCallable:
#if RHI_RAYTRACING
		if (GRHISupportsRayTracing && GRHISupportsRayTracingShaders)
		{
			RHIShader = RHICreateRayTracingShader(CreateShaderDesc, Frequency);
		}
#endif // RHI_RAYTRACING
		break;
	default:
		checkNoEntry();
		break;
	}
	const FShaderHash& ShaderHash = Code->ShaderHashes[ShaderIndex];
	if (UNLIKELY(RHIShader == nullptr))
	{
		if (bRequired)
		{
			UE_LOGF(LogShaders, Fatal, "FShaderMapResource_InlineCode::InitRHI is unable to create a shader: frequency=%d, hash=%ls.", static_cast<int32>(Frequency), *ShaderHash.ToString());
		}
		return nullptr;
	}

	INC_DWORD_STAT(STAT_Shaders_NumShadersCreated);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
	TCsvPersistentCustomStat<int>* CsvStatNumShadersCreated = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShadersCreated"), CSV_CATEGORY_INDEX(Shaders));
	CsvStatNumShadersCreated->Add(1);
#endif

	RHIShader->SetHash(ShaderHash);

	// contract of this function is to return a shader with an already held reference
	RHIShader->AddRef();
	return RHIShader;
}

uint32 FShaderMapResource_InlineCode::GetSizeBytes() const
{
	uint32 TotalSize = 0;

	if (Code)
	{
		TotalSize += Code->GetSizeBytes();
	}

	TotalSize += sizeof(FShaderMapResource_InlineCode);
	TotalSize += GetAllocatedSize();

	return TotalSize;
}

uint32 FShaderMapResource_InlineCode::GetShaderSizeBytes(int32 ShaderIndex) const
{
	if (Code)
	{
#if WITH_EDITOR
		if (Code->IsImportedShader(ShaderIndex))
		{
			const FShaderMapResourceCode::FImportedShader& ImportedShader = Code->ImportedShaders[ShaderIndex];
			return ImportedShader.Resource->GetShaderSizeBytes(ImportedShader.ShaderIndex);
		}
#endif
		return Code->ShaderCodeResources[ShaderIndex].GetUncompressedSize();
	}
	return 0u;
}

#if WITH_EDITOR
bool FShaderMapResource_InlineCode::IsImportedShader(int32 ShaderIndex) const
{
	if (Code)
	{
		return Code->IsImportedShader(ShaderIndex);
	}

	return false;
}
#endif


