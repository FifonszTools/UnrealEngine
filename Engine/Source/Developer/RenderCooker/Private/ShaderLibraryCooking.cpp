// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderCooker/ShaderLibraryCooking.h"

#include "Algo/AnyOf.h"
#include "Algo/Unique.h"
#include "Commandlets/AssetRegistryGenerator.h"
#include "CompactBinaryTCP.h"
#include "Containers/Utf8String.h"
#include "Cooker/CookDirector.h"
#include "Cooker/CookOnTheFlyServerInterface.h"
#include "Cooker/CookPackageData.h"
#include "Cooker/CookPlatformManager.h"
#include "Cooker/CookRuntimeDependencyCache.h"
#include "Cooker/CookSavePackage.h"
#include "Cooker/CookSavePackageContext.h"
#include "Cooker/CookTypes.h"
#include "Cooker/IShaderRecompileRequest.h"
#include "CookOnTheFlyNetServer.h"
#include "Cooker/PackageTracker.h"
#include "CookOnTheSide/CookLog.h"
#include "CoreGlobals.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Dom/JsonObject.h"
#include "GlobalShader.h"
#include "GlobalShaderMapCompiling.h"
#include "HAL/ConsoleManager.h"
#include "HAL/FileManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IShaderFormat.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "LayeredCookArtifactView.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Optional.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "PackageStoreWriter.h"
#include "PipelineCacheChunkDataGenerator.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderCooker/IShaderCookHost.h"
#include "RenderCooker/ShaderLibraryCookData.h"
#include "RenderCooker/ShaderLibraryCooker.h"
#include "RenderingThread.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryPackage.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Serialization/PackageStore.h"
#include "Settings/ProjectPackagingSettings.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompileJobManager.h"
#include "ShaderCompilerCore.h"
#include "ShaderGenerationUtil.h"
#include "ShaderLibraryChunkDataGenerator.h"
#include "ZenShaderLibrary.h"
#include "ZenStoreHttpClient.h"

using UE::Cook::FCookInternalsAccess;

namespace
{
// Process-cumulative decision counts; samples are emitted per library/read, not per package or shader.
TRACE_DECLARE_INT_COUNTER(ZenShaderFullSnapshotReads, TEXT("Cook/ZenShaders/FullSnapshotReads"));
TRACE_DECLARE_INT_COUNTER(ZenShaderStartupSnapshotReuses, TEXT("Cook/ZenShaders/StartupSnapshotReuses"));
TRACE_DECLARE_INT_COUNTER(ZenShaderStartupLibraryOpQueries, TEXT("Cook/ZenShaders/StartupLibraryOpQueries"));
TRACE_DECLARE_INT_COUNTER(ZenShaderStartupLibraryOpFallbacks, TEXT("Cook/ZenShaders/StartupLibraryOpFallbacks"));
TRACE_DECLARE_INT_COUNTER(ZenShaderCommittedSnapshotReads, TEXT("Cook/ZenShaders/CommittedSnapshotReads"));
TRACE_DECLARE_INT_COUNTER(ZenShaderSnapshotReadFailures, TEXT("Cook/ZenShaders/SnapshotReadFailures"));
TRACE_DECLARE_INT_COUNTER(ZenShaderAppendAttempts, TEXT("Cook/ZenShaders/AppendAttempts"));
TRACE_DECLARE_INT_COUNTER(ZenShaderAppendSucceeded, TEXT("Cook/ZenShaders/AppendSucceeded"));
TRACE_DECLARE_INT_COUNTER(ZenShaderAppendFailed, TEXT("Cook/ZenShaders/AppendFailed"));
TRACE_DECLARE_INT_COUNTER(ZenShaderPublicationInputHits, TEXT("Cook/ZenShaders/PublicationInputHits"));
TRACE_DECLARE_INT_COUNTER(ZenShaderPublicationInputMisses, TEXT("Cook/ZenShaders/PublicationInputMisses"));
TRACE_DECLARE_INT_COUNTER(ZenShaderBuildFailed, TEXT("Cook/ZenShaders/BuildFailed"));
TRACE_DECLARE_INT_COUNTER(ZenShaderRetireAttempts, TEXT("Cook/ZenShaders/RetireAttempts"));
TRACE_DECLARE_INT_COUNTER(ZenShaderRetireSucceeded, TEXT("Cook/ZenShaders/RetireSucceeded"));
TRACE_DECLARE_INT_COUNTER(ZenShaderRetireFailed, TEXT("Cook/ZenShaders/RetireFailed"));
TRACE_DECLARE_INT_COUNTER(ZenShaderLastFullSnapshotBytes, TEXT("Cook/ZenShaders/LastFullSnapshotBytes"));
TRACE_DECLARE_INT_COUNTER(ZenShaderLastCommittedSnapshotBytes, TEXT("Cook/ZenShaders/LastCommittedSnapshotBytes"));
TRACE_DECLARE_INT_COUNTER(ZenShaderPackagesWithoutDescription, TEXT("Cook/ZenShaders/PackagesWithoutDescription"));
TRACE_DECLARE_INT_COUNTER(ZenShaderDescriptionsReused, TEXT("Cook/ZenShaders/DescriptionsReused"));
TRACE_DECLARE_INT_COUNTER(ZenShaderAvailableDescriptionHashMismatches, TEXT("Cook/ZenShaders/AvailableDescriptionHashMismatches"));
TRACE_DECLARE_INT_COUNTER(ZenShaderSelectionEntries, TEXT("Cook/ZenShaders/SelectionEntries"));
TRACE_DECLARE_INT_COUNTER(ZenShaderDescriptionsQueuedForFetch, TEXT("Cook/ZenShaders/DescriptionsQueuedForFetch"));
}

// Include RHIShaderFormatDefinitions.inl only after all header includes; it defines some static variables,
// used by UpdateShaderCookingCVars.
#include "RHIShaderFormatDefinitions.inl"


bool bDisableShaderCompilationDuringCookOnTheFly = false;
static FAutoConsoleVariableRef CVarDisableShaderCompilationDuringCookOnTheFly(
	TEXT("Cook.OnTheFly.ShaderCompilationDisabled"),
	bDisableShaderCompilationDuringCookOnTheFly,
	TEXT("Controls whether shader compilation is disabled during cook on the fly\n"),
	ECVF_Default);

bool bAllowIncompleteShaderMapsDuringCookOnTheFly = false;
static FAutoConsoleVariableRef CVarAllowEmptyShaderMapsDuringCookOnTheFly(
	TEXT("Cook.OnTheFly.AllowIncompleteShadermaps"),
	bAllowIncompleteShaderMapsDuringCookOnTheFly,
	TEXT("Controls whether incomplete shader maps are processed during cook on the fly\n"),
	ECVF_Default);

static void GenerateAutogenShaderHeadersForAllShaderFormats(const TArray<ITargetPlatform*>& Platforms)
{
	for (const ITargetPlatform* Platform : Platforms)
	{
		TArray<FName> ShaderPlatformNameArray;
		Platform->GetAllTargetedShaderFormats(ShaderPlatformNameArray);

		for (const FName& ShaderPlatformName : ShaderPlatformNameArray)
		{
			FShaderCompileUtilities::GenerateBrdfHeaders(ShaderPlatformName);
		}
	}
}

static bool HasShaderFormats(const ITargetPlatform* TargetPlatform)
{
	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	return !ShaderFormats.IsEmpty();
}

static constexpr FStringView GShaderCookerName = TEXTVIEW("ShaderCooker");

UE::Cook::FShaderCooker& UE::Cook::FShaderCooker::Get(const FCookDirector& Cooker)
{
	return static_cast<FShaderCooker&>(*FCookInternalsAccess::FindArtifact(Cooker, GShaderCookerName));
}

FString UE::Cook::FShaderCooker::GetArtifactName() const
{
	return FString(GShaderCookerName);
}

bool UE::Cook::FShaderCooker::HasAsyncWork() const
{
	return GShaderCompileJobManager && GShaderCompileJobManager->IsCompiling();
}

int32 UE::Cook::FShaderCooker::GetNumRemainingAsyncJobs() const
{
	return GShaderCompileJobManager ? GShaderCompileJobManager->GetNumRemainingJobs() : 0;
}

void UE::Cook::FShaderCooker::ProcessAsyncResults(float TimeSlice)
{
	if (GShaderCompileJobManager)
	{
		GShaderCompileJobManager->ProcessAsyncResults(TimeSlice, false /* bBlockOnGlobalShaderCompletion */);
	}
}

void UE::Cook::FShaderCooker::OnMachineResourcesChanged(int32 NumCores, int32 NumCoresIncludingHyperthreads)
{
	if (GShaderCompileJobManager)
	{
		GShaderCompileJobManager->OnMachineResourcesChanged(NumCores, NumCoresIncludingHyperthreads);
	}
}

void UE::Cook::FShaderCooker::GetCookStats(FJsonObject& Stats) const
{
	if (GShaderCompileJobManager)
	{
		FShaderCompilerStats ShaderStats;
		GShaderCompileJobManager->GetLocalStats(ShaderStats);
		Stats.SetObjectField(TEXT("ShaderCompilerStats"), ShaderStats.ToJson());
	}
}

bool UE::Cook::FShaderCooker::IsMaterialShaderCompilationDisabled() const
{
	return EnumHasAnyFlags(FCookInternalsAccess::GetCookByTheBookOptions(Cooker).StartupOptions, ECookByTheBookOptions::NoMaterialShaderCompile);
}

bool UE::Cook::FShaderCooker::IsUsingShaderCodeLibrary() const
{
	const UProjectPackagingSettings* const PackagingSettings = GetDefault<UProjectPackagingSettings>();
	return Cooker.IsCoordinatorCookByTheBook() && AllowShaderCompiling() && PackagingSettings->bShareMaterialShaderCode;
}

bool UE::Cook::FShaderCooker::IsZenShaderTarget(const ITargetPlatform* TargetPlatform) const
{
	return bZenChunksShaderOutput && HasShaderFormats(TargetPlatform);
}

namespace UE::Cook
{

/** Current selected cook's shader publication state; owned by FShaderLibraryCookArtifact. */
struct FZenShaderCookState
{
	struct FTarget
	{
		TUniquePtr<UE::FZenStoreHttpClient> Client;
		TMap<FString, FCbObject> PublishedOps;
		TMap<FName, FIoHash> AcceptedPackageDescriptions;
		// Successful diagnostic saves retain the committed output, not the captured description.
		TSet<FName> PackagesRetainedByWriter;
		struct FPackageReference
		{
			EPackageReferenceType Type = EPackageReferenceType::Unreferenced;
			bool bCurrent = false;
		};
		TMap<FName, FPackageReference> PackageReferences;
		TSet<FName> FailedCurrentPackages;
		FCbObject PublishedSnapshot;
		TMap<FString, TMap<FName, FIoHash>> PublishedConsumed;
		TSet<FName> PackagesWithShaderMaps;
		TMap<FString, TArray<FShaderLibraryPublishedInput>> PrimedInputs;
		struct FAvailableDescription
		{
			FIoHash Hash;
			FShaderLibraryCaptureOutput Capture;
		};
		TMap<FName, FAvailableDescription> AvailableDescriptions;
		TMap<FName, FShaderLibraryCaptureOutput> CommittedDescriptions;
		TMap<FName, FIoHash> CommittedDescriptionHashes;
		bool bCommittedDescriptionsLoaded = false;
		bool bEarlyInputValid = false;
		bool bPopulationFailed = false;
		TSet<FString> PopulatedLibraries;
	};
	TMap<const ITargetPlatform*, FTarget> Targets;
};

FShaderLibraryCookArtifact::~FShaderLibraryCookArtifact() = default;

void FShaderLibraryCookArtifact::ResetZenShaderCookState(bool bZenShaderOutput)
{
	ZenShaderCookState.Reset();
	if (bZenShaderOutput)
	{
		ZenShaderCookState = MakeUnique<FZenShaderCookState>();
	}
}

FZenShaderCookState* FShaderLibraryCookArtifact::GetZenShaderCookState(const FCookDirector& Cooker)
{
	const FShaderLibraryCookArtifact* Artifact = FShaderCooker::Get(Cooker).ShaderLibraryArtifact;
	return Artifact ? Artifact->ZenShaderCookState.Get() : nullptr;
}

static void ApplyShaderLibraryCommitResult(FZenShaderCookState::FTarget& State,
	FName PackageName, ECookResult Result)
{
	if (Result == ECookResult::NotAttempted)
	{
		// Build-only commits have no accepted shader capture. Preserve only a prior
		// committed identity if its description/association actually survived the cook.
		State.PackageReferences.FindOrAdd(PackageName) = {};
	}
	else if (Result != ECookResult::Succeeded)
	{
		State.FailedCurrentPackages.Add(PackageName);
	}
}

static void RecordShaderLibrarySaveResult(FZenShaderCookState::FTarget& State,
	FName PackageName, const FIoHash& Expected, bool bRetainedByWriter)
{
	State.AcceptedPackageDescriptions.Remove(PackageName);
	State.PackagesRetainedByWriter.Remove(PackageName);
	if (!Expected.IsZero())
	{
		State.AcceptedPackageDescriptions.Add(PackageName, Expected);
	}
	else if (bRetainedByWriter)
	{
		State.PackagesRetainedByWriter.Add(PackageName);
	}
}

static FCbObject SerializeShaderLibraryDescription(FShaderLibraryCaptureOutput&& Capture);
static bool ParseShaderLibraryDescription(FCbObjectView Description, FShaderLibraryCaptureOutput& OutCapture);
static TArray<FShaderHash> GetShaderLibraryDescriptionMapHashes(const FShaderLibraryCaptureOutput& Capture);

static const FCbObject* FindShaderLibraryDescription(TConstArrayView<IPackageWriter::FCommitAttachmentInfo> Attachments)
{
	const FName Key(ShaderLibraryDescriptionAttachmentKey);
	const IPackageWriter::FCommitAttachmentInfo* Attachment = Attachments.FindByPredicate(
		[Key](const IPackageWriter::FCommitAttachmentInfo& Entry) { return Entry.Key == Key; });
	return Attachment ? &Attachment->Value : nullptr;
}

static void RemoveShaderLibraryDescription(TArray<IPackageWriter::FCommitAttachmentInfo, TInlineAllocator<1>>& Attachments)
{
	const FName Key(ShaderLibraryDescriptionAttachmentKey);
	Attachments.RemoveAll([Key](const IPackageWriter::FCommitAttachmentInfo& Entry) { return Entry.Key == Key; });
}

static void WriteShaderLibraryDescription(FCbWriter& Writer, FShaderLibraryCaptureOutput& Capture)
{
	TArray<FShaderLibraryCapturedMap>& Maps = Capture.Maps;
	auto LessMap = [](const FShaderLibraryCapturedMap& A, const FShaderLibraryCapturedMap& B)
	{
		const int32 LibraryCompare = A.LibraryName.Compare(B.LibraryName, ESearchCase::CaseSensitive);
		if (LibraryCompare != 0) { return LibraryCompare < 0; }
		const int32 FormatCompare = A.FormatName.ToString().Compare(B.FormatName.ToString(), ESearchCase::CaseSensitive);
		if (FormatCompare != 0) { return FormatCompare < 0; }
		if (A.ResourceHash != B.ResourceHash) { return A.ResourceHash < B.ResourceHash; }
		for (int32 Index = 0; Index < FMath::Min(A.Shaders.Num(), B.Shaders.Num()); ++Index)
		{
			const FShaderLibraryResourceDescriptor& Left = A.Shaders[Index];
			const FShaderLibraryResourceDescriptor& Right = B.Shaders[Index];
			if (Left.ShaderHash != Right.ShaderHash) { return Left.ShaderHash < Right.ShaderHash; }
			const int32 RawCompare = FMemory::Memcmp(Left.RawHash.GetBytes(), Right.RawHash.GetBytes(), 20);
			if (RawCompare != 0) { return RawCompare < 0; }
			if (Left.UncompressedSize != Right.UncompressedSize) { return Left.UncompressedSize < Right.UncompressedSize; }
			if (Left.CompressedSize != Right.CompressedSize) { return Left.CompressedSize < Right.CompressedSize; }
			if (Left.Frequency != Right.Frequency) { return Left.Frequency < Right.Frequency; }
		}
		return A.Shaders.Num() < B.Shaders.Num();
	};
	Maps.Sort(LessMap);
	Writer.BeginObject();
	Writer << "version" << uint32(1);
	TStringBuilder<256> PackageName;
	Capture.PackageName.AppendString(PackageName);
	Writer << "package" << PackageName.ToView();
	Writer.BeginArray("maps");
	const FShaderLibraryCapturedMap* Previous = nullptr;
	for (const FShaderLibraryCapturedMap& Map : Maps)
	{
		if (Previous && !LessMap(*Previous, Map) && !LessMap(Map, *Previous))
		{
			continue; // Repeated identical contributions have one canonical map row.
		}
		Previous = &Map;
		Writer.BeginObject();
		Writer << "library" << Map.LibraryName;
		Writer << "format" << Map.FormatName.ToString();
		Writer << "maphash" << Map.ResourceHash.Hash;
		Writer.BeginArray("shaders");
		for (const FShaderLibraryResourceDescriptor& Shader : Map.Shaders)
		{
			Writer.BeginObject();
			Writer << "hash" << Shader.ShaderHash.Hash;
			Writer << "rawhash" << Shader.RawHash;
			Writer << "usize" << Shader.UncompressedSize;
			Writer << "csize" << Shader.CompressedSize;
			Writer << "frequency" << Shader.Frequency;
			Writer.EndObject();
		}
		Writer.EndArray();
		Writer.EndObject();
	}
	Writer.EndArray();
	Writer.EndObject();
}

static FCbObject SerializeShaderLibraryDescription(FShaderLibraryCaptureOutput&& Capture)
{
	FCbWriter Writer;
	WriteShaderLibraryDescription(Writer, Capture);
	return Writer.Save().AsObject();
}

/**
 * The identity committed by a package that saved no shader maps. Such a package has no description: its op
 * has no description field and nothing is stored for it. The same for every package. It tells an accepted
 * save without shader maps from a save that was not accepted, and is never published.
 */
static const FIoHash& GetNoShaderLibraryDescriptionHash()
{
	static const ANSICHAR Tag[] = "meta.shaderlibrary.description: no shader maps";
	static const FIoHash NoDescriptionHash = FIoHash::HashBuffer(Tag, sizeof(Tag) - 1);
	return NoDescriptionHash;
}

/**
 * The identity a package op commits under the description key: the hash of its description, or the
 * no-description identity when it has no such field. Zero for a field that is not a description attachment.
 */
static FIoHash GetCommittedShaderLibraryDescriptionHash(FCbFieldView Field)
{
	if (!Field.HasValue())
	{
		return GetNoShaderLibraryDescriptionHash();
	}
	return Field.AsAttachment();
}

static bool ParseShaderLibraryDescription(FCbObjectView Description, FShaderLibraryCaptureOutput& OutCapture)
{
	OutCapture = FShaderLibraryCaptureOutput();
	if (Description["version"].AsUInt32() != 1)
	{
		return false;
	}
	OutCapture.PackageName = FName(FString(Description["package"].AsString()));
	FCbFieldView MapsField = Description["maps"];
	if (!MapsField.IsArray())
	{
		return false;
	}
	FCbArrayView Maps = MapsField.AsArrayView();
	for (FCbFieldView MapField : Maps)
	{
		if (!MapField.IsObject())
		{
			return false;
		}
		FCbObjectView MapObject = MapField.AsObjectView();
		FShaderLibraryCapturedMap& Map = OutCapture.Maps.AddDefaulted_GetRef();
		Map.LibraryName = FString(MapObject["library"].AsString());
		Map.FormatName = FName(FString(MapObject["format"].AsString()));
		Map.ResourceHash.Hash = MapObject["maphash"].AsUInt64();
		FCbFieldView ShadersField = MapObject["shaders"];
		if (Map.LibraryName.IsEmpty() || Map.FormatName.IsNone() || !ShadersField.IsArray())
		{
			OutCapture = FShaderLibraryCaptureOutput();
			return false;
		}
		FCbArrayView Shaders = ShadersField.AsArrayView();
		for (FCbFieldView ShaderField : Shaders)
		{
			if (!ShaderField.IsObject())
			{
				return false;
			}
			FCbObjectView ShaderObject = ShaderField.AsObjectView();
			FShaderLibraryResourceDescriptor& Shader = Map.Shaders.AddDefaulted_GetRef();
			Shader.ShaderHash.Hash = ShaderObject["hash"].AsUInt64();
			Shader.RawHash = ShaderObject["rawhash"].AsHash();
			Shader.UncompressedSize = ShaderObject["usize"].AsUInt32();
			Shader.CompressedSize = ShaderObject["csize"].AsUInt32();
			Shader.Frequency = ShaderObject["frequency"].AsUInt8();
			if (Shader.RawHash.IsZero() || Shader.CompressedSize == 0)
			{
				OutCapture = FShaderLibraryCaptureOutput();
				return false;
			}
		}
		if (Map.Shaders.IsEmpty())
		{
			OutCapture = FShaderLibraryCaptureOutput();
			return false;
		}
	}
	return true;
}

static TArray<FShaderHash> GetShaderLibraryDescriptionMapHashes(const FShaderLibraryCaptureOutput& Capture)
{
	TArray<FShaderHash> Hashes;
	Hashes.Reserve(Capture.Maps.Num());
	for (const FShaderLibraryCapturedMap& Map : Capture.Maps)
	{
		Hashes.AddUnique(Map.ResourceHash);
	}
	return Hashes;
}

static TArray<FCbObjectView> FindPublishedShaderLibraryOps(FCbArrayView Entries,
	TConstArrayView<FUtf8String> Keys)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::FindPublishedLibraryOp);
	TArray<FCbObjectView> Result;
	Result.SetNum(Keys.Num());
	if (!Keys.IsEmpty())
	{
		for (FCbFieldView EntryField : Entries)
		{
			const FCbObjectView Entry = EntryField.AsObjectView();
			const FUtf8StringView EntryKey = Entry["key"].AsString();
			for (int32 Index = 0; Index < Keys.Num(); ++Index)
			{
				if (EntryKey.Equals(Keys[Index], ESearchCase::IgnoreCase))
				{
					Result[Index] = Entry; // Preserve the last matching record, including retirement.
				}
			}
		}
	}
	return Result;
}

// Views remain owned by Responses. A missing or incomplete response cannot prove library absence.
static bool TryGetPublishedShaderLibraryOps(TConstArrayView<TIoStatusOr<FCbObject>> Responses,
	TConstArrayView<FUtf8String> Keys, TArray<FCbObjectView>& OutOps)
{
	OutOps.Reset();
	if (Responses.Num() != Keys.Num()) { return false; }
	for (int32 Index = 0; Index < Keys.Num(); ++Index)
	{
		if (!Responses[Index].IsOk()) { return false; }
		const FCbFieldView Entry = Responses[Index].ValueOrDie()["entry"];
		if (!Entry.IsObject() || !Entry["key"].AsString().Equals(Keys[Index], ESearchCase::CaseSensitive))
		{
			return false;
		}
	}
	OutOps.Reserve(Keys.Num());
	for (const TIoStatusOr<FCbObject>& Response : Responses)
	{
		OutOps.Add(Response.ValueOrDie()["entry"].AsObjectView());
	}
	return true;
}

static void CollectPublishedShaderPackagePresence(FZenShaderCookState::FTarget& State,
	TConstArrayView<FPackageStoreEntryResource> Entries)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::CollectPublishedPackageMapPresence);
	int32 NumPackagesWithShaderMaps = 0;
	for (const FPackageStoreEntryResource& Entry : Entries)
	{
		NumPackagesWithShaderMaps += !Entry.ShaderMapHashes.IsEmpty();
	}
	State.PackagesWithShaderMaps.Reset();
	State.PackagesWithShaderMaps.Reserve(NumPackagesWithShaderMaps);
	for (const FPackageStoreEntryResource& Entry : Entries)
	{
		if (!Entry.ShaderMapHashes.IsEmpty())
		{
			State.PackagesWithShaderMaps.Add(Entry.PackageName);
		}
	}
}

static bool ReadPublishedShaderLibraryInputs(FZenShaderCookState::FTarget& State,
	const ICookedPackageWriter& Writer, const FString& LibraryName, const ITargetPlatform* TargetPlatform,
	TArray<FShaderLibraryPublishedInput>& OutInputs, FString& OutError, bool bStartupRead = false)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::ReadPublishedInputs);
	OutInputs.Reset();
	OutError.Reset();
	if (!State.Client)
	{
		// Publication reads must use the same destination as the active package writer.
		ICookedPackageWriter::FCookStoreInfo Host;
		if (!Writer.GetCookStoreInfo(Host))
		{
			OutError = TEXT("Selected package writer has no external cook store");
			return false;
		}
		State.Client = MakeUnique<UE::FZenStoreHttpClient>(Host.HostName, Host.HostPort);
		if (!State.Client->TryInitializeReadOnly(Host.ProjectId, Host.OplogId).IsOk())
		{
			State.Client.Reset();
			OutError = TEXT("Cannot connect to selected shader ProjectStore");
			return false;
		}
	}
	State.bCommittedDescriptionsLoaded = false;
	State.CommittedDescriptions.Reset();
	State.CommittedDescriptionHashes.Reset();
	TArray<FName> Formats;
	TargetPlatform->GetAllTargetedShaderFormats(Formats);
	OutInputs.Reserve(Formats.Num());
	TArray<FUtf8String> Keys;
	Keys.Reserve(Formats.Num());
	for (FName ShaderFormat : Formats)
	{
		const EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(ShaderFormat);
		const FName FormatAndPlatform(FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString() +
			TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString());
		FShaderLibraryPublishedInput& Input = OutInputs.AddDefaulted_GetRef();
		Input.FormatName = FormatAndPlatform;
		Keys.Emplace(MakeZenShaderLibraryOpKey(LibraryName, FormatAndPlatform));
	}
	TArray<FCbObjectView> PublishedOps;
	TArray<TIoStatusOr<FCbObject>> Responses;
	bool bHaveTargetedOps = false;
	if (bStartupRead && !State.PublishedSnapshot)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::ReadStartupLibraryOps);
		// Publication and lookup use MakeZenShaderLibraryOpKey: fixed prefix and
		// lowercase hash of lowercased library/format names.
		TArray<FString> EntryKeys;
		EntryKeys.Reserve(Keys.Num());
		for (const FUtf8String& Key : Keys) { EntryKeys.Emplace(Key); }
		TRACE_COUNTER_ADD(ZenShaderStartupLibraryOpQueries, EntryKeys.Num());
		Responses = State.Client->GetOplogEntries({}, {}, MoveTemp(EntryKeys)).Get();
		bHaveTargetedOps = TryGetPublishedShaderLibraryOps(Responses, Keys, PublishedOps);
		if (!bHaveTargetedOps)
		{
			Responses.Empty();
			TRACE_COUNTER_INCREMENT(ZenShaderStartupLibraryOpFallbacks);
		}
	}
	if (!bHaveTargetedOps)
	{
		// A failed key lookup cannot distinguish absence from a read failure. The full read
		// remains authoritative; share any startup fallback between Global and project priming.
		if (!bStartupRead || !State.PublishedSnapshot)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::ReadFullSnapshot);
			TRACE_COUNTER_INCREMENT(ZenShaderFullSnapshotReads);
			TIoStatusOr<FCbObject> SnapshotResult = State.Client->GetOplog(false).Get();
			if (!SnapshotResult.IsOk())
			{
				TRACE_COUNTER_INCREMENT(ZenShaderSnapshotReadFailures);
				OutError = TEXT("Cannot read selected shader ProjectStore oplog");
				return false;
			}
			State.PublishedSnapshot = SnapshotResult.ConsumeValueOrDie();
			TRACE_COUNTER_SET(ZenShaderLastFullSnapshotBytes, State.PublishedSnapshot.GetSize());
		}
		else
		{
			TRACE_COUNTER_INCREMENT(ZenShaderStartupSnapshotReuses);
		}
		FCbFieldView EntriesField = State.PublishedSnapshot["entries"];
		if (EntriesField.HasValue() && !EntriesField.IsArray())
		{
			OutError = TEXT("Selected shader ProjectStore oplog has no entries array");
			return false;
		}
		PublishedOps = FindPublishedShaderLibraryOps(EntriesField.AsArrayView(), Keys);
	}
	for (int32 Index = 0; Index < OutInputs.Num(); ++Index)
	{
		FShaderLibraryPublishedInput& Input = OutInputs[Index];
		const FName FormatAndPlatform = Input.FormatName;
		const FString Key(Keys[Index]);
		FCbObject PublishedOp = PublishedOps[Index] ? FCbObject::Clone(PublishedOps[Index]) : FCbObject();
		if (!PublishedOp)
		{
			State.PublishedOps.Remove(Key);
			State.PublishedConsumed.Remove(Key);
			continue; // New library: the input remains explicitly empty.
		}
		int32 FieldCount = 0;
		for (FCbFieldView Field : PublishedOp) { ++FieldCount; }
		if (FieldCount == 1)
		{
			State.PublishedOps.Remove(Key);
			State.PublishedConsumed.Remove(Key);
			continue; // Genuine key-only retirement, not a live publication.
		}
		if (!FString(PublishedOp["type"].AsString()).Equals(TEXT("ShaderLibrary"), ESearchCase::CaseSensitive) ||
			PublishedOp["version"].AsUInt32() != 1)
		{
			OutError = FString::Printf(TEXT("Incompatible published ShaderLibrary op %s"), *Key);
			return false;
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::ReadAndParsePublishedLibraryMetadata);
		const FIoHash MetadataHash = PublishedOp["metadata"].AsAttachment();
		if (MetadataHash.IsZero())
		{
			OutError = FString::Printf(TEXT("Published ShaderLibrary %s has no metadata"), *Key);
			return false;
		}
		TIoStatusOr<FIoBuffer> MetadataResult = State.Client->ReadChunk(MetadataHash);
		if (!MetadataResult.IsOk())
		{
			OutError = FString::Printf(TEXT("Cannot read published ShaderLibrary metadata %s"), *Key);
			return false;
		}
		FIoBuffer RawMetadata = MetadataResult.ConsumeValueOrDie();
		if (FIoHash::HashBuffer(RawMetadata.GetView()) != MetadataHash)
		{
			OutError = FString::Printf(TEXT("Published ShaderLibrary metadata hash mismatch for %ls"), *Key);
			return false;
		}
		FZenShaderLibraryOutput Metadata;
		if (!LoadZenShaderLibraryMetadata(RawMetadata.GetView(), Metadata, OutError) ||
			Metadata.LibraryName != LibraryName || Metadata.FormatName != FormatAndPlatform)
		{
			if (OutError.IsEmpty()) { OutError = TEXT("Published ShaderLibrary metadata identity mismatch"); }
			return false;
		}
		State.PublishedOps.Add(Key, MoveTemp(PublishedOp));
		State.PublishedConsumed.Add(Key, MoveTemp(Metadata.ConsumedPackageRecords));
		Input.ResourceHeaderSize = Metadata.ResourceHeaderSize;
		Input.Reusable = MoveTemp(Metadata.Reusable);
		Input.StageViews = MoveTemp(Metadata.StageViews);
	}
	return true;
}

static FZenShaderLibraryOutput MovePreparedToZen(FShaderLibraryPreparedOutput&& Prepared)
{
	FZenShaderLibraryOutput Result;
	Result.LibraryName = MoveTemp(Prepared.LibraryName);
	Result.FormatName = Prepared.FormatName;
	Result.ResourceHeaderSize = Prepared.ResourceHeaderSize;
	Result.Reusable = MoveTemp(Prepared.Reusable);
	Result.RequiredRuntimeMaps = MoveTemp(Prepared.CurrentGlobalMaps);
	Result.ReadyResources = MoveTemp(Prepared.ReadyResources);
	Result.StageViews = MoveTemp(Prepared.StageViews);
	return Result;
}

static bool LoadCommittedShaderDescriptions(FZenShaderCookState::FTarget& State, FString& OutError)
{
	if (State.bCommittedDescriptionsLoaded)
	{
		return true;
	}
	if (!State.Client)
	{
		OutError = TEXT("No selected shader ProjectStore client");
		return false;
	}
	FCbFieldView EntriesField = State.PublishedSnapshot["entries"];
	if (EntriesField.HasValue() && !EntriesField.IsArray())
	{
		OutError = TEXT("Drained selected shader ProjectStore has no entries array");
		return false;
	}
	const FCbArrayView Entries = EntriesField.AsArrayView();
	State.CommittedDescriptions.Reset();
	State.CommittedDescriptions.Reserve(State.AvailableDescriptions.Num());
	State.CommittedDescriptionHashes.Reset();
	State.CommittedDescriptionHashes.Reserve(State.PackageReferences.Num());
	TMap<FIoHash, FName> PackagesByHash;
	const FIoHash& NoDescriptionHash = GetNoShaderLibraryDescriptionHash();
	[[maybe_unused]] int64 PackagesWithoutDescription = 0;
	[[maybe_unused]] int64 DescriptionsReused = 0;
	[[maybe_unused]] int64 AvailableDescriptionHashMismatches = 0;
	[[maybe_unused]] int64 SelectionEntries = 0;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::SelectCommittedDescriptions);
		for (FCbFieldView EntryField : Entries)
		{
			FCbObjectView Entry = EntryField.AsObjectView();
			// Package op keys are normalized package names. Only known package references
			// participate; the final snapshot need not carry their full packagestoreentry.
			const FName PackageName(Entry["key"].AsString());
			const FSetElementId ReferenceId = State.PackageReferences.FindId(PackageName);
			++SelectionEntries;
			if (!ReferenceId.IsValidId())
			{
				continue;
			}
			const auto& ReferencePair = State.PackageReferences.Get(ReferenceId);
			const FZenShaderCookState::FTarget::FPackageReference* Reference = &ReferencePair.Value;
			if (State.FailedCurrentPackages.Contains(PackageName))
			{
				continue;
			}
			const FIoHash Hash = GetCommittedShaderLibraryDescriptionHash(Entry[ShaderLibraryDescriptionAttachmentKey]);
			if (Reference->Type == EPackageReferenceType::Unreferenced)
			{
				// Retained inputs need only their committed identity, not another description read.
				if (!Reference->bCurrent && !Hash.IsZero())
				{
					State.CommittedDescriptionHashes.Add(PackageName, Hash);
				}
				continue;
			}
			if (const FIoHash* Expected = State.AcceptedPackageDescriptions.Find(PackageName))
			{
				if (*Expected != Hash)
				{
					OutError = FString::Printf(TEXT("Committed shader description for %ls differs from accepted save"),
						*PackageName.ToString());
					return false;
				}
			}
			if (Hash.IsZero())
			{
				if (Reference->bCurrent)
				{
					OutError = FString::Printf(TEXT("Current package %ls has an invalid committed shader description"),
						*PackageName.ToString());
					return false;
				}
				continue;
			}
			if (Hash == NoDescriptionHash)
			{
				// The package committed no shader maps, so there is no description to read.
				// Retain only its identity; previous contributors are handled without a capture below.
				State.CommittedDescriptionHashes.Add(PackageName, Hash);
				++PackagesWithoutDescription;
				continue;
			}
			if (FZenShaderCookState::FTarget::FAvailableDescription* Available = State.AvailableDescriptions.Find(PackageName))
			{
				if (Available->Hash == Hash && Available->Capture.PackageName == PackageName)
				{
					// The original description hash includes package identity. Membership is still verified below.
					State.CommittedDescriptionHashes.Add(PackageName, Hash);
					State.CommittedDescriptions.Add(PackageName, MoveTemp(Available->Capture));
					State.AvailableDescriptions.Remove(PackageName);
					++DescriptionsReused;
					continue;
				}
				AvailableDescriptionHashMismatches += Available->Hash != Hash;
			}
			if (const FName* Existing = PackagesByHash.Find(Hash))
			{
				if (*Existing != PackageName)
				{
					OutError = TEXT("Distinct packages share one package-specific shader description");
					return false;
				}
			}
			else
			{
				PackagesByHash.Add(Hash, PackageName);
			}
			State.CommittedDescriptionHashes.Add(PackageName, Hash);
		}
		for (const auto& Pair : State.PackageReferences)
		{
			if (Pair.Value.Type == EPackageReferenceType::Unreferenced || !Pair.Value.bCurrent ||
				State.FailedCurrentPackages.Contains(Pair.Key))
			{
				continue;
			}
			if (!State.AcceptedPackageDescriptions.Contains(Pair.Key) ||
				!State.CommittedDescriptionHashes.Contains(Pair.Key))
			{
				OutError = FString::Printf(TEXT("Current package %ls has no matching accepted shader record"),
					*Pair.Key.ToString());
				return false;
			}
		}
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::FetchAndParseDescriptions);
	State.CommittedDescriptions.Reserve(State.CommittedDescriptions.Num() + PackagesByHash.Num());
	TArray<FIoHash> Hashes;
	PackagesByHash.GetKeys(Hashes);
	TRACE_COUNTER_ADD(ZenShaderDescriptionsReused, DescriptionsReused);
	TRACE_COUNTER_ADD(ZenShaderAvailableDescriptionHashMismatches, AvailableDescriptionHashMismatches);
	TRACE_COUNTER_ADD(ZenShaderSelectionEntries, SelectionEntries);
	TRACE_COUNTER_ADD(ZenShaderPackagesWithoutDescription, PackagesWithoutDescription);
	TRACE_COUNTER_ADD(ZenShaderDescriptionsQueuedForFetch, Hashes.Num());
	constexpr int32 BatchSize = 128;
	for (int32 StartIndex = 0; StartIndex < Hashes.Num(); StartIndex += BatchSize)
	{
		const int32 Count = FMath::Min(BatchSize, Hashes.Num() - StartIndex);
		State.Client->ReadChunks(TConstArrayView<FIoHash>(Hashes.GetData() + StartIndex, Count),
			[&](const FIoHash& Hash, TIoStatusOr<FIoBuffer> Result)
			{
				if (!OutError.IsEmpty()) { return; }
				const FName PackageName = PackagesByHash.FindChecked(Hash);
				if (!Result.IsOk())
				{
					OutError = FString::Printf(TEXT("Cannot read committed shader description for %ls"),
						*PackageName.ToString());
					return;
				}
				FIoBuffer Body = Result.ConsumeValueOrDie();
				if (FIoHash::HashBuffer(Body.GetView()) != Hash)
				{
					OutError = FString::Printf(TEXT("Committed shader description hash mismatch for %ls"),
						*PackageName.ToString());
					return;
				}
				FShaderLibraryCaptureOutput Description;
				if (!ParseShaderLibraryDescription(FCbObjectView(Body.Data()), Description)
					|| Description.PackageName != PackageName)
				{
					OutError = FString::Printf(TEXT("Invalid committed shader description for %ls"),
						*PackageName.ToString());
					return;
				}
				State.CommittedDescriptions.Add(PackageName, MoveTemp(Description));
			});
		if (!OutError.IsEmpty())
		{
			return false;
		}
	}
	State.bCommittedDescriptionsLoaded = true;
	return true;
}

static bool ResolveShaderLibraryMembership(FZenShaderCookState::FTarget& State,
	const FString& LibraryName, FName FormatName, const FShaderLibraryMetadataState& Reusable,
	TArray<FShaderHash>& RequiredRuntimeMaps, TMap<FName, FIoHash>& ConsumedPackageRecords, FString& OutError)
{
	if (LibraryName == TEXT("Global"))
	{
		return true; // Current Global membership is already in the prepared output.
	}
	if (!LoadCommittedShaderDescriptions(State, OutError))
	{
		return false;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::VerifyMembership);
	const FString Key = MakeZenShaderLibraryOpKey(LibraryName, FormatName);
	const TMap<FName, FIoHash>* PreviousConsumed = State.PublishedConsumed.Find(Key);
	ConsumedPackageRecords.Reserve(FMath::Max(State.CommittedDescriptions.Num(), PreviousConsumed ? PreviousConsumed->Num() : 0));
	for (const auto& Pair : State.CommittedDescriptions)
	{
		const FName PackageName = Pair.Key;
		const FZenShaderCookState::FTarget::FPackageReference* Reference = State.PackageReferences.Find(PackageName);
		check(Reference);
		bool bContributes = false;
		for (const FShaderLibraryCapturedMap& Map : Pair.Value.Maps)
		{
			if (Map.LibraryName != LibraryName || Map.FormatName != FormatName)
			{
				continue;
			}
			bContributes = true;
			const FSerializedShaderArchive& Archive = Reusable.Metadata;
			const int32 EffectiveMapIndex = Archive.FindShaderMap(Map.ResourceHash);
			if (EffectiveMapIndex == INDEX_NONE ||
				!Archive.GetShaderMapAssetAssociations().FindShaderMap(Map.ResourceHash))
			{
				OutError = FString::Printf(TEXT("Committed shader map %ls is missing from effective library"),
					*Map.ResourceHash.ToString());
				return false;
			}
			const FShaderMapEntry& EffectiveMap = Archive.ShaderMapEntries[EffectiveMapIndex];
			if (EffectiveMap.NumShaders != Map.Shaders.Num() ||
				EffectiveMap.ShaderIndicesOffset > static_cast<uint32>(Archive.ShaderIndices.Num()) ||
				EffectiveMap.NumShaders > static_cast<uint32>(Archive.ShaderIndices.Num()) - EffectiveMap.ShaderIndicesOffset)
			{
				OutError = FString::Printf(TEXT("Committed shader map %ls has incompatible effective membership"),
					*Map.ResourceHash.ToString());
				return false;
			}
			for (uint32 Slot = 0; Slot < EffectiveMap.NumShaders; ++Slot)
			{
				const uint32 ShaderIndex = Archive.ShaderIndices[EffectiveMap.ShaderIndicesOffset + Slot];
				if (!Archive.ShaderHashes.IsValidIndex(ShaderIndex) ||
					Archive.ShaderHashes[ShaderIndex] != Map.Shaders[Slot].ShaderHash)
				{
					OutError = FString::Printf(TEXT("Committed shader map %ls has different ordered shader members"),
						*Map.ResourceHash.ToString());
					return false;
				}
			}
			if (Reference->Type == EPackageReferenceType::Stage)
			{
				RequiredRuntimeMaps.Add(Map.ResourceHash);
			}
		}
		if (bContributes)
		{
			ConsumedPackageRecords.Add(PackageName,
				State.CommittedDescriptionHashes.FindChecked(PackageName));
		}
	}
	if (PreviousConsumed)
	{
		for (const auto& Pair : *PreviousConsumed)
		{
			const FZenShaderCookState::FTarget::FPackageReference* Reference = State.PackageReferences.Find(Pair.Key);
			if (Reference && Reference->Type == EPackageReferenceType::Unreferenced)
			{
				const FIoHash* CommittedHash = State.CommittedDescriptionHashes.Find(Pair.Key);
				if (!Reference->bCurrent && !State.FailedCurrentPackages.Contains(Pair.Key) &&
					CommittedHash && *CommittedHash == Pair.Value &&
					Reusable.Metadata.GetShaderMapAssetAssociations().FindAsset(Pair.Key))
				{
					ConsumedPackageRecords.Add(Pair.Key, Pair.Value);
				}
			}
			else if (Reference)
			{
				const auto CommittedId = State.CommittedDescriptionHashes.FindId(Pair.Key);
				if (State.FailedCurrentPackages.Contains(Pair.Key) ||
					!CommittedId.IsValidId())
				{
					OutError = FString::Printf(TEXT("Required committed shader input %ls is missing or failed"),
						*Pair.Key.ToString());
					return false;
				}
				// Include other-library replacements using the committed op's spelling. A package that no longer
				// has shader maps has no description to consume, and leaves the records.
				const auto& Committed = State.CommittedDescriptionHashes.Get(CommittedId);
				if (Committed.Value != GetNoShaderLibraryDescriptionHash())
				{
					ConsumedPackageRecords.Add(Committed.Key, Committed.Value);
				}
			}
		}
	}
	return true;
}

static FIoHash HashShaderPublicationInputs(const FShaderLibraryPublicationSource& Source,
	TArray<FShaderHash>& RuntimeMaps, const TMap<FName, FIoHash>& Consumed,
	TConstArrayView<FString> Destinations)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::HashPublicationInputs);
	FIoHashBuilder Hash;
	auto Scalar = [&](uint64 Value)
	{
		uint8 Bytes[8];
		for (uint32 Index = 0; Index != 8; ++Index) { Bytes[Index] = uint8(Value >> (Index * 8)); }
		Hash.Update(Bytes, sizeof(Bytes));
	};
	auto String = [&](const FString& Value)
	{
		FTCHARToUTF8 Utf8(*Value);
		Scalar(Utf8.Length());
		Hash.Update(Utf8.Get(), Utf8.Length());
	};
	String(TEXT("ZenShaderLibraryPublicationInputs"));
	Scalar(ZenShaderLibraryInputRecipe);
	Hash.Update(Source.MetadataInputHash.GetBytes(), sizeof(FIoHash));
	RuntimeMaps.Sort();
	RuntimeMaps.SetNum(Algo::Unique(RuntimeMaps));
	Scalar(RuntimeMaps.Num());
	for (FShaderHash Map : RuntimeMaps) { Scalar(Map.Hash); }
	TArray<const TPair<FName, FIoHash>*> Packages;
	Packages.Reserve(Consumed.Num());
	for (const auto& Pair : Consumed) { Packages.Add(&Pair); }
	Packages.Sort([](const auto& A, const auto& B) { return A.Key.LexicalLess(B.Key); });
	Scalar(Packages.Num());
	for (const auto* Package : Packages)
	{
		String(Package->Key.ToString());
		Hash.Update(Package->Value.GetBytes(), sizeof(FIoHash));
	}
	Scalar(Destinations.Num());
	for (const FString& Destination : Destinations) { String(Destination); }
	return Hash.Finalize();
}

static void TickShaderCompilingManager(FCookDirector& Cooker, FTickStackData& StackData)
{
	UE_SCOPED_COOKTIMER_AND_DURATION(CookByTheBook_ShaderProcessAsync, DetailedCookStats::TickLoopShaderProcessAsyncResultsTimeSec);
	FShaderCooker::Get(Cooker).ProcessAsyncResults(StackData.Timer.GetActionTimeSlice());
}

} // namespace UE::Cook

void UE::Cook::FShaderCooker::TickRecompileShaderRequestsPrivate(FTickStackData& StackData)
{
	using namespace UE::Cook;

	// try to pull off a request
	FRecompileShaderRequest RecompileShaderRequest;
	bool bProcessedRequests = false;
	if (FCookInternalsAccess::GetPackageTracker(Cooker).RecompileRequests.Dequeue(&RecompileShaderRequest))
	{
		RecompileShaderRequest.Request->Recompile(FCookInternalsAccess::GetSandboxDirectory(Cooker, RecompileShaderRequest.PlatformName));
		RecompileShaderRequest.CompletionCallback(/*bCancelled*/ false);
		bProcessedRequests = true;
	}
	if (FCookInternalsAccess::GetPackageTracker(Cooker).RecompileRequests.HasItems())
	{
		RecompileRequestsPollable->Trigger(Cooker);
	}

	if (bProcessedRequests)
	{
		// Ask for GC to run again when we processed some shaders requests to ensure material get evicted and we don't keep their package open
		StackData.ResultFlags |= FCookDirector::COSR_RequiresGC | FCookDirector::COSR_RequiresGC_Periodic | FCookDirector::COSR_YieldTick;
	}
}

void UE::Cook::FShaderCooker::CancelPendingRecompileRequests(bool bInStopAcceptingNewRequests)
{
	using namespace UE::Cook;

	// Holding the accept lock across the drain guarantees nothing is enqueued between the last dequeue and the flag flip.
	FScopeLock AcceptLock(&RecompileRequestsAcceptLock);
	if (bInStopAcceptingNewRequests)
	{
		bAcceptingRecompileRequests = false;
	}

	FRecompileShaderRequest RecompileShaderRequest;
	while (FCookInternalsAccess::GetPackageTracker(Cooker).RecompileRequests.Dequeue(&RecompileShaderRequest))
	{
		RecompileShaderRequest.CompletionCallback(/*bCancelled*/ true);
	}
}


void UE::Cook::FShaderCooker::SaveGlobalShaderMapFiles(const TArrayView<const ITargetPlatform* const>& Platforms, bool bChangedOnly)
{
	LLM_SCOPE(ELLMTag::Shaders);
	check(!Cooker.IsCookingDLC()); // GlobalShaderMapFiles are not supported when cooking DLC
	check(IsInGameThread());
	for (const ITargetPlatform* TargetPlatform : Platforms)
	{
		const FString& PlatformName = TargetPlatform->PlatformName();
		UE_LOGF(LogCook, Display, "Compiling global%ls shaders for platform '%ls'",
			bChangedOnly ? TEXT(" changed") : TEXT(""), *PlatformName);
		GetShaderCookHost().RecompileGlobalShaders(PlatformName, bChangedOnly, FCookInternalsAccess::GetSandboxDirectory(Cooker, PlatformName));
	}
}

namespace UE::Cook
{

FGuid FShaderLibraryCollector::MessageType(TEXT("4DF3B36BBA2F4E04A846E894E24EB2C4"));

void FShaderLibraryCollector::ClientTick(FMPCollectorClientTickContext& Context)
{
	constexpr int32 NumLoopsPerWarning = 100;
	for (int32 NumMessages = 0; ; ++NumMessages)
	{
		// Maximum size for a message is 1GB. Caller will crash if we go over that.
		// Provide a maximum shader size of half that because CopyToCompactBinaryAndClear adds on additional
		// small amounts of data beyond the shader size limit.
		const int64 MaximumSize = UE::CompactBinaryTCP::MaxOSPacketSize / 2;

		bool bHasData;
		bool bRanOutOfRoom;
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.SetName(RootObjectID);
		FShaderLibraryCooker::CopyToCompactBinaryAndClear(Writer, bHasData, bRanOutOfRoom, MaximumSize);
		if (bHasData)
		{
			Writer.EndObject();
			Context.AddMessage(Writer.Save().AsObject());
		}
		if (!bRanOutOfRoom)
		{
			break;
		}
		if (NumMessages > 0 && NumMessages % NumLoopsPerWarning == 0)
		{
			UE_LOGF(LogCook, Warning, "FShaderLibraryCollector::ClientTick has an unexpectedly high number of loops. Infinite loop?")
		}
	}
}

void FShaderLibraryCollector::ClientTickPackage(FMPCollectorClientTickPackageContext& Context)
{
	FZenShaderCookState* ZenShaderCookState = FShaderLibraryCookArtifact::GetZenShaderCookState(Cooker);
	if (!FShaderCooker::Get(Cooker).IsUsingZenShaderOutput() || !ZenShaderCookState)
	{
		return;
	}
	for (const FMPCollectorClientTickPackageContext::FPlatformData& PlatformData : Context.GetPlatformDatas())
	{
		if (PlatformData.CookResults == ECookResult::Invalid ||
			PlatformData.CookResults == ECookResult::NotAttempted ||
			!FShaderCooker::Get(Cooker).IsZenShaderTarget(PlatformData.TargetPlatform))
		{
			continue;
		}
		FZenShaderCookState::FTarget& State = ZenShaderCookState->Targets.FindOrAdd(PlatformData.TargetPlatform);
		const FIoHash Expected = State.AcceptedPackageDescriptions.FindRef(Context.GetPackageName());
		FCbWriter Writer;
		Writer.BeginObject();
		Writer << "expected" << Expected;
		Writer << "retained" << State.PackagesRetainedByWriter.Contains(Context.GetPackageName());
		Writer.EndObject();
		Context.AddPlatformMessage(PlatformData.TargetPlatform, Writer.Save().AsObject());
		State.AcceptedPackageDescriptions.Remove(Context.GetPackageName());
		State.PackagesRetainedByWriter.Remove(Context.GetPackageName());
	}
}

void FShaderLibraryCollector::ServerReceiveMessage(FMPCollectorServerMessageContext& Context, FCbObjectView Message)
{
	if (Context.HasPackageName() && Context.HasTargetPlatform())
	{
		FZenShaderCookState* ZenShaderCookState = FShaderLibraryCookArtifact::GetZenShaderCookState(Cooker);
		if (FShaderCooker::Get(Cooker).IsZenShaderTarget(Context.GetTargetPlatform()) && ZenShaderCookState)
		{
			FZenShaderCookState::FTarget& State = ZenShaderCookState->Targets.FindOrAdd(Context.GetTargetPlatform());
			RecordShaderLibrarySaveResult(State, Context.GetPackageName(),
				Message["expected"].AsHash(), Message["retained"].AsBool());
		}
		return;
	}
	bool bSuccessful = FShaderLibraryCooker::AppendFromCompactBinary(Message[RootObjectID]);
	UE_CLOGF(!bSuccessful, LogCook, Error,
		"Corrupt message received from CookWorker when replicating ShaderLibrary. Shaders will be missing from the cook.");
}

const TCHAR* TEXT_ShaderLibrary(TEXT("ShaderLibrary"));

FShaderLibraryCookArtifact::FShaderLibraryCookArtifact(FCookDirector& InCooker)
	: Cooker(InCooker)
{
}

FString FShaderLibraryCookArtifact::GetArtifactName() const
{
	return TEXT_ShaderLibrary;
}

FConfigFile FShaderLibraryCookArtifact::CalculateCurrentSettings(ICookInfo& CookInfo, const ITargetPlatform* TargetPlatform)
{
	FConfigFile Settings;
	const bool bEnabled = FShaderCooker::Get(Cooker).IsUsingShaderCodeLibrary();
	const bool bZen = bEnabled && FShaderCooker::Get(Cooker).IsZenShaderTarget(TargetPlatform);
	Settings.SetString(TEXT("ShaderLibraryOutput"), TEXT("Mode"),
		bEnabled ? (bZen ? TEXT("ZenChunks") : TEXT("Ordinary")) : TEXT("Disabled"));
	// The runtime header format, then the revision of what package ops commit for it. A cook of another schema
	// is recooked in full, so one store never mixes the two. Revision 1: no description without shader maps.
	Settings.SetString(TEXT("ShaderLibraryOutput"), TEXT("Schema"), bZen ? TEXT("ZLH5.1") : TEXT(""));
	TArray<FName> Formats;
	if (bEnabled)
	{
		TargetPlatform->GetAllTargetedShaderFormats(Formats);
		Formats.Sort(FNameLexicalLess());
	}
	FString FormatList;
	for (FName Format : Formats)
	{
		if (!FormatList.IsEmpty()) { FormatList += TEXT(","); }
		FormatList += Format.ToString();
	}
	Settings.SetString(TEXT("ShaderLibraryOutput"), TEXT("Formats"), *FormatList);
	return Settings;
}

void FShaderLibraryCookArtifact::CompareSettings(Artifact::FCompareSettingsContext& Context)
{
	const FConfigFile& Previous = Context.GetPrevious();
	const FConfigFile& Current = Context.GetCurrent();
	FString CurrentMode = TEXT("Ordinary");
	Current.GetString(TEXT("ShaderLibraryOutput"), TEXT("Mode"), CurrentMode);
	if (Cooker.IsUsingZenStore() && CurrentMode != TEXT("Disabled")
		&& !Previous.FindSection(TEXT("ShaderLibraryOutput")))
	{
		// Pre-feature package commits have no producer hashes. An interrupted cook's
		// sidecars may omit producers, including when first resuming in ordinary mode.
		const FConfigFile PreviousGlobal = FCookInternalsAccess::LoadCookSettings(Cooker, Context.GetTargetPlatform(), TEXT("global"));
		bool bCookInProgress = false;
		if (PreviousGlobal.GetBool(TEXT("CookSettings"), TEXT("CookInProgress"), bCookInProgress) && bCookInProgress)
		{
			UE_LOGF(LogCook, Display,
				"Cook invalidated for platform %ls because the previous cook was interrupted before shader producer tracking was available. Rebuilding cooked output.",
				*Context.GetTargetPlatform()->PlatformName());
			Context.RequestFullRecook(true);
			return;
		}
	}
	// Older cooks have no output-mode record. Do not invalidate a disabled library,
	// but still detect an ordinary-to-Zen transition when enabling Zen output.
	FString PreviousMode = CurrentMode == TEXT("Disabled") ? TEXT("Disabled") : TEXT("Ordinary");
	Previous.GetString(TEXT("ShaderLibraryOutput"), TEXT("Mode"), PreviousMode);
	if (PreviousMode != CurrentMode)
	{
		const bool bOutputModeSwitch = (PreviousMode == TEXT("Ordinary") && CurrentMode == TEXT("ZenChunks"))
			|| (PreviousMode == TEXT("ZenChunks") && CurrentMode == TEXT("Ordinary"));
		Context.RequestInvalidate(bOutputModeSwitch);
		Context.RequestFullRecook(!bOutputModeSwitch);
		return;
	}
	// No shader-specific settings existed in the older cook to compare.
	if (!Previous.FindSection(TEXT("ShaderLibraryOutput")))
	{
		return;
	}
	FString PreviousSchema, CurrentSchema, PreviousFormats, CurrentFormats;
	Previous.GetString(TEXT("ShaderLibraryOutput"), TEXT("Schema"), PreviousSchema);
	Current.GetString(TEXT("ShaderLibraryOutput"), TEXT("Schema"), CurrentSchema);
	Previous.GetString(TEXT("ShaderLibraryOutput"), TEXT("Formats"), PreviousFormats);
	Current.GetString(TEXT("ShaderLibraryOutput"), TEXT("Formats"), CurrentFormats);
	if (PreviousSchema != CurrentSchema || PreviousFormats != CurrentFormats)
	{
		Context.RequestFullRecook(true);
	}
}

static TIoStatusOr<uint64> RetireCookOp(ICookedPackageWriter& Writer, const FString& Key)
{
	FCbWriter Object;
	Object.BeginObject();
	Object << "key" << Key;
	Object.EndObject();
	FCbPackage Op;
	Op.SetObject(Object.Save().AsObject());
	return Writer.AppendCookArtifact(MoveTemp(Op));
}

void FShaderLibraryCookArtifact::OnInvalidate(const ITargetPlatform* TargetPlatform)
{
	FCookSavePackageContext& SaveContext = *FCookInternalsAccess::FindSaveContext(Cooker, TargetPlatform);
	ICookedPackageWriter* Writer = SaveContext.PackageWriter;
	ICookedPackageWriter::FCookStoreInfo Host;
	UE_CLOGF(!Writer->GetCookStoreInfo(Host), LogCook, Fatal, "Switching shader output requires an external cook store");
	ICookArtifactView& Reader = *SaveContext.ArtifactReader;
	const FString Root = FCookInternalsAccess::GetSandboxDirectory(Cooker, TargetPlatform->PlatformName());
	TSet<FName> Owners;
	TSet<FString> ShaderFiles;
	struct FShaderOutputVisitor : IPlatformFile::FDirectoryVisitor
	{
		ICookArtifactView& Reader;
		TSet<FName>& Owners;
		TSet<FString>& Files;
		FShaderOutputVisitor(ICookArtifactView& InReader, TSet<FName>& InOwners, TSet<FString>& InFiles)
			: Reader(InReader), Owners(InOwners), Files(InFiles) {}
		virtual bool Visit(const TCHAR* Filename, bool bIsDirectory) override
		{
			if (bIsDirectory) { return true; }
			const FString Name = FPaths::GetCleanFilename(Filename);
			const bool bAssetInfo = (Name.StartsWith(TEXT("ShaderAssetInfo-")) || Name.StartsWith(TEXT("ShaderAssetInfo_CookCache-")))
				&& Name.EndsWith(TEXT(".assetinfo.json"));
			// EndCook can still list a loose sidecar removed by an interrupted invalidation.
			if (bAssetInfo && Reader.FileExists(Filename))
			{
				// Completed older ordinary cooks identify producers in these existing Stage/CookCache sidecars.
				TUniquePtr<FArchive> Input(Reader.CreateFileReader(Filename));
				FSerializedShaderArchive Metadata;
				const bool bReadOwners = Input && Metadata.LoadAssetInfo(Input.Get(), ShaderCodeArchive::ECookShaderLibrarySource::PreviousIncremental);
				UE_CLOGF(!bReadOwners, LogCook, Fatal, "Cannot read shader ownership for output-mode switch: %ls", Filename);
				for (const auto& Pair : Metadata.GetShaderMapAssetAssociations().ViewAssets())
				{
					if (!Pair.Key.IsNone() && !Pair.Value.ShaderMaps.IsEmpty()) { Owners.Add(Pair.Key); }
				}
			}
			const bool bCodeArchive = (Name.StartsWith(TEXT("ShaderArchive")) || Name.StartsWith(TEXT("ShaderCode")))
				&& (Name.EndsWith(TEXT(".ushaderbytecode")) || Name.EndsWith(TEXT(".ucacheshaderbytecode")));
			const bool bTypeInfo = Name.StartsWith(TEXT("ShaderTypeInfo")) && Name.EndsWith(TEXT(".stinfo"));
			if (bAssetInfo || bCodeArchive || bTypeInfo)
			{
				Files.Add(Filename);
			}
			return true;
		}
	} Visitor(Reader, Owners, ShaderFiles);
	const bool bScannedOutputs = Reader.IterateDirectoryRecursively(*Root, Visitor);
	UE_CLOGF(!bScannedOutputs, LogCook, Fatal, "Cannot enumerate shader ownership for output-mode switch under %ls", *Root);

	TArray<FName> Packages;
	Writer->GetEntries([&](TArrayView<const FPackageStoreEntryResource> Entries, TArrayView<const IPackageStoreWriter::FOplogCookInfo>)
	{
		for (const FPackageStoreEntryResource& Entry : Entries)
		{
			if (!Entry.ShaderMapHashes.IsEmpty() || Owners.Contains(Entry.PackageName))
			{
				Packages.Add(Entry.PackageName);
			}
		}
	});
	TUniquePtr<UE::FZenStoreHttpClient> Client = MakeUnique<UE::FZenStoreHttpClient>(Host.HostName, Host.HostPort);
	Client->InitializeReadOnly(Host.ProjectId, Host.OplogId);
	TIoStatusOr<FCbObject> Snapshot = Client->GetOplog(false, TEXTVIEW("key,type")).Get();
	UE_CLOGF(!Snapshot.IsOk(), LogCook, Fatal, "Cannot read selected oplog for shader output-mode switch");

	// Retire package outputs before removing their ownership metadata or advancing CookSettings.
	// A stopped cook then retries through normal missing-output handling, with no transition journal.
	for (FName PackageName : Packages)
	{
		const TIoStatusOr<uint64> Result = RetireCookOp(*Writer, PackageName.ToString().ToLower());
		UE_CLOGF(!Result.IsOk(), LogCook, Fatal, "Cannot invalidate shader-producing package %ls: %ls",
			*PackageName.ToString(), *Result.Status().ToString());
	}
	Writer->RemoveCookedPackages(Packages);
	for (FName PackageName : Packages)
	{
		if (FPackageData* Package = FCookInternalsAccess::GetPackageDatas(Cooker).FindPackageDataByPackageName(PackageName))
		{
			Package->ClearCookResults(TargetPlatform);
			if (FRuntimeDependencyCache* Cache = FCookInternalsAccess::GetRuntimeDependencyCache(Cooker)) { Cache->RemoveEntry(Package, TargetPlatform); }
		}
	}
	for (FCbFieldView Entry : Snapshot.ValueOrDie()["entries"].AsArrayView())
	{
		if (Entry["type"].AsString() == UTF8TEXTVIEW("ShaderLibrary"))
		{
			const FString Key(Entry["key"].AsString());
			const TIoStatusOr<uint64> Result = RetireCookOp(*Writer, Key);
			UE_CLOGF(!Result.IsOk(), LogCook, Fatal, "Cannot invalidate shader library %ls: %ls", *Key, *Result.Status().ToString());
		}
	}
	for (const FString& Filename : ShaderFiles)
	{
		Reader.Delete(*Filename);
		UE_CLOGF(Reader.FileExists(*Filename), LogCook, Fatal, "Cannot remove invalidated shader output %ls", *Filename);
	}
	CleanIntermediateFiles(TargetPlatform);
	UE_LOGF(LogCook, Display, "Shader output mode changed: invalidated %d shader-producing packages; unrelated package outputs retained",
		Packages.Num());
}

void FShaderLibraryCookArtifact::OnFullRecook(const ITargetPlatform* TargetPlatform)
{
	CleanIntermediateFiles(TargetPlatform);
}

void FShaderLibraryCookArtifact::CleanIntermediateFiles(const ITargetPlatform* TargetPlatform)
{
	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	if (ShaderFormats.Num() > 0)
	{
		FShaderLibraryCooker::CleanDirectories(ShaderFormats);
	}
}

void FShaderLibraryCookArtifact::UpdateOplogPackages(Artifact::FUpdateOplogPackagesContext& Context)
{
	const bool bZenShaderTarget = FShaderCooker::Get(Cooker).IsZenShaderTarget(Context.GetTargetPlatform());
	if (bZenShaderTarget && ZenShaderCookState
		&& ZenShaderCookState->Targets.FindOrAdd(Context.GetTargetPlatform()).bPopulationFailed)
	{
		// Population already reported a cook error. No effective metadata is available
		// for dependent reference tracking, pruning, or publication on this target.
		return;
	}
	if (FShaderLibraryCooker::IsShaderLibraryEnabled())
	{
		FShaderLibraryCooker::UpdateOplogPackages(Context);
	}
	if (bZenShaderTarget && ZenShaderCookState)
	{
		FZenShaderCookState::FTarget& State = ZenShaderCookState->Targets.FindOrAdd(Context.GetTargetPlatform());
		State.PackageReferences.Reset();
		State.PackageReferences.Reserve(Context.GetOplogPackages().Num());
		for (const auto& Pair : Context.GetOplogPackages())
		{
			// A package cooked in another session, such as the base game of a DLC cook, counts as cooked here but was not
			// saved by this session, so it has no shader capture to accept.
			bool bCurrent = Pair.Value.WasIncrementallyCooked() && !State.PackagesRetainedByWriter.Contains(Pair.Key);
			if (bCurrent)
			{
				const FPackageData* Package = FCookInternalsAccess::GetPackageDatas(Cooker).FindPackageDataByPackageName(Pair.Key);
				const FPackagePlatformData* PlatformData = Package ? Package->FindPlatformData(Context.GetTargetPlatform()) : nullptr;
				bCurrent = !PlatformData || PlatformData->GetWhereCooked() == EWhereCooked::ThisSession;
			}
			State.PackageReferences.Add(Pair.Key, FZenShaderCookState::FTarget::FPackageReference
				{ Pair.Value.GetReferenceType(), bCurrent });
		}
		TArray<FPackageData*> Successful;
		TArray<FPackageData*> Failed;
		FCookInternalsAccess::GetPackageDatas(Cooker).GetCommittedPackagesForPlatform(Context.GetTargetPlatform(), Successful, Failed);
		State.FailedCurrentPackages.Reset();
		State.FailedCurrentPackages.Reserve(Failed.Num());
		for (FPackageData* Package : Failed)
		{
			ApplyShaderLibraryCommitResult(State, Package->GetPackageName(),
				Package->GetCookResults(Context.GetTargetPlatform()));
		}
	}
}

} // namespace UE::Cook

void UE::Cook::FShaderCooker::RegisterShaderLibraryIncrementalCookArtifact(FBeginCookContext& BeginContext)
{
	UE_SCOPED_COOKTIMER(RegisterShaderLibraryIncrementalCookArtifact);
	if (!ShaderLibraryArtifact)
	{
		ShaderLibraryArtifact = new FShaderLibraryCookArtifact(Cooker);
		TRefCountPtr<ICookArtifact> RefCounter(ShaderLibraryArtifact);
		Cooker.RegisterArtifact(ShaderLibraryArtifact);
		// We keep a raw pointer and rely on RegisterArtifact holding the reference.
		check(RefCounter.GetRefCount() > 1);
	}
	ShaderLibraryArtifact->ResetZenShaderCookState(IsUsingZenShaderOutput());
}

void UE::Cook::FShaderCooker::ResolveShaderLibraryOutputMode(FBeginCookContext& BeginContext)
{
	bZenChunksShaderOutput = false;
	const bool bForced = FParse::Param(FCommandLine::Get(), TEXT("cook.ZenShaderLibraries"))
		|| FParse::Param(FCommandLine::Get(), TEXT("ZenShaderLibraries")); // Compatibility alias.
	TArray<const ITargetPlatform*> RequestedTargets;
	TArray<const ITargetPlatform*> UnrequestedTargets;
	for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
	{
		bool bPlatformRequested = false;
		FConfigCacheIni* PlatformConfig = FConfigCacheIni::ForPlatform(FName(TargetPlatform->IniPlatformName()));
		if (PlatformConfig)
		{
			PlatformConfig->GetBool(TEXT("DevOptions.Shaders"), TEXT("ZenShaderLibraries"), bPlatformRequested, GEngineIni);
		}
		if (bPlatformRequested || bForced)
		{
			RequestedTargets.Add(TargetPlatform);
		}
		else
		{
			UnrequestedTargets.Add(TargetPlatform);
		}
	}
	TArray<const ITargetPlatform*> ZenTargets;
	TArray<FString> RequestedWithoutShaderFormats;
	for (const ITargetPlatform* TargetPlatform : RequestedTargets)
	{
		if (HasShaderFormats(TargetPlatform))
		{
			ZenTargets.Add(TargetPlatform);
		}
		else
		{
			RequestedWithoutShaderFormats.Add(TargetPlatform->PlatformName());
		}
	}
	if (!RequestedWithoutShaderFormats.IsEmpty() && !Cooker.IsCookWorkerMode())
	{
		UE_LOGF(LogCook, Display, "ZenShaderLibraries is not used for targets without shader formats: %ls",
			*FString::Join(RequestedWithoutShaderFormats, TEXT(", ")));
	}
	if (ZenTargets.IsEmpty())
	{
		return;
	}
	if (Algo::AnyOf(UnrequestedTargets, &HasShaderFormats))
	{
		UE_LOGF(LogCook, Fatal, "ZenShaderLibraries shader output must be selected consistently for every target in one cook");
	}
	if (!Cooker.IsCoordinatorCookByTheBook() || !IsUsingShaderCodeLibrary() || !FCookInternalsAccess::IsDependencyTrackingEnabled(Cooker)
		|| FCookInternalsAccess::IsSkippingSave(Cooker) || GetDefault<UProjectPackagingSettings>()->bSharedMaterialNativeLibraries)
	{
		UE_LOGF(LogCook, Fatal, "ZenShaderLibraries requires writable cook-by-the-book saves, shader sharing, incremental dependencies, and nonnative shader libraries");
	}
	for (const ITargetPlatform* TargetPlatform : ZenTargets)
	{
		FCookSavePackageContext& SaveContext = FCookInternalsAccess::FindOrCreateSaveContext(Cooker, TargetPlatform);
		ICookedPackageWriter::FCookStoreInfo StoreInfo;
		// A read-only cook is allowed: it publishes nothing, so it does not need write access.
		if (!SaveContext.PackageWriterCapabilities.bShaderMapDependencies
			|| !SaveContext.PackageWriter->GetCookStoreInfo(StoreInfo))
		{
			UE_LOGF(LogCook, Fatal, "ZenShaderLibraries requires a Zen package writer for target %ls", *TargetPlatform->PlatformName());
		}
	}
	bZenChunksShaderOutput = true;
}

void UE::Cook::FShaderCooker::BeginCookStartShaderCodeLibrary(FBeginCookContext& BeginContext)
{
	UE_SCOPED_COOKTIMER(BeginCookStartShaderCodeLibrary);
	const UProjectPackagingSettings* const PackagingSettings = GetDefault<UProjectPackagingSettings>();
	if (IsUsingShaderCodeLibrary())
	{
		if (IsUsingZenShaderOutput())
		{
			InitShaderLibraryCookingWithoutCodeFiles(FCookInternalsAccess::GetAllContextArtifactReader(Cooker));
		}
		else
		{
			FShaderLibraryCooker::InitForCooking(PackagingSettings->bSharedMaterialNativeLibraries, FCookInternalsAccess::GetAllContextArtifactReader(Cooker));
		}

		bool bAllPlatformsNeedStableKeys = false;
		// support setting without Hungarian prefix for the compatibility, but allow newer one to override
		GConfig->GetBool(TEXT("DevOptions.Shaders"), TEXT("NeedsShaderStableKeys"), bAllPlatformsNeedStableKeys, GEngineIni);
		GConfig->GetBool(TEXT("DevOptions.Shaders"), TEXT("bNeedsShaderStableKeys"), bAllPlatformsNeedStableKeys, GEngineIni);

		// See if we desire stable keys in DLC, PSO manual cache in DLC is not supported, so they are disabled by default
		// They have other uses so allow them to be optionally enabled
		bool bAllowShaderStableKeysInDLC = false;
		GConfig->GetBool(TEXT("DevOptions.Shaders"), TEXT("bAllowShaderStableKeysInDLC"), bAllowShaderStableKeysInDLC, GEngineIni);
		bAllPlatformsNeedStableKeys = bAllPlatformsNeedStableKeys && (!Cooker.IsCookingDLC() || bAllowShaderStableKeysInDLC);

		for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
		{
			// Find out if this platform requires stable shader keys, by reading the platform setting file.
			// Stable shader keys are needed if we are going to create a PSO cache.
			bool bNeedShaderStableKeys = bAllPlatformsNeedStableKeys;
			FConfigFile PlatformIniFile;
			FConfigCacheIni::LoadLocalIniFile(PlatformIniFile, TEXT("Engine"), true, *TargetPlatform->IniPlatformName());
			PlatformIniFile.GetBool(TEXT("DevOptions.Shaders"), TEXT("NeedsShaderStableKeys"), bNeedShaderStableKeys);
			PlatformIniFile.GetBool(TEXT("DevOptions.Shaders"), TEXT("bNeedsShaderStableKeys"), bNeedShaderStableKeys);

			bool bNeedsDeterministicOrder = PackagingSettings->bDeterministicShaderCodeOrder;
			FConfigFile PlatformGameIniFile;
			FConfigCacheIni::LoadLocalIniFile(PlatformGameIniFile, TEXT("Game"), true, *TargetPlatform->IniPlatformName());
			PlatformGameIniFile.GetBool(TEXT("/Script/UnrealEd.ProjectPackagingSettings"), TEXT("bDeterministicShaderCodeOrder"), bNeedsDeterministicOrder);

			TArray<FName> ShaderFormats;
			TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
			TArray<FShaderLibraryCooker::FShaderFormatDescriptor> ShaderFormatsWithStableKeys;
			for (FName& Format : ShaderFormats)
			{
				FShaderLibraryCooker::FShaderFormatDescriptor NewDesc;
				NewDesc.ShaderFormat = Format;
				NewDesc.bNeedsStableKeys = bNeedShaderStableKeys;
				NewDesc.bNeedsDeterministicOrder = bNeedsDeterministicOrder;
				ShaderFormatsWithStableKeys.Push(NewDesc);
			}

			if (ShaderFormats.Num() > 0)
			{
				FShaderLibraryCooker::CookShaderFormats(ShaderFormatsWithStableKeys);
			}
		}

		Cooker.RegisterCollector(new FShaderLibraryCollector(Cooker));
	}

	const EProcessType ProcessType = Cooker.GetProcessType();
	if (ProcessType != EProcessType::SingleProcess)
	{
		if (IMPCollector* Collector = GetShaderCookHost().CreateShaderStatsCollector(ProcessType == EProcessType::Coordinator))
		{
			Cooker.RegisterCollector(Collector);
		}
	}
}

void UE::Cook::FShaderCooker::BeginCookFinishShaderCodeLibrary(FBeginCookContext& BeginContext)
{
	UE_SCOPED_COOKTIMER(BeginCookFinishShaderCodeLibrary);
	check(Cooker.IsCoordinatorCookByTheBook()); // CookByTheBook only for now

	// Generate the AutogenShaderHeaders.usd files for every shader platforms we are about to cook. Those files can be hashed and used
	// in dependencies so they need to be present. Only do this for the coordinator.
	bool bIsCookWorker = Cooker.IsCookWorkerMode();
	if (!bIsCookWorker && AllowShaderCompiling())
	{
		GenerateAutogenShaderHeadersForAllShaderFormats(BeginContext.TargetPlatforms);
	}

	// Saving the global shader library writes to the cooked output, which a read-only cook must not modify.
	const bool bAnyReadOnly = Algo::AnyOf(BeginContext.TargetPlatforms, [this](const ITargetPlatform* TargetPlatform)
		{
			return FCookInternalsAccess::FindOrCreateSaveContext(Cooker, TargetPlatform).PackageWriterCapabilities.bReadOnly;
		});

	// don't resave the global shader map files in dlc
	if (!bIsCookWorker && !Cooker.IsCookingDLC() && !bAnyReadOnly
		&& !EnumHasAnyFlags(FCookInternalsAccess::GetCookByTheBookOptions(Cooker).StartupOptions, ECookByTheBookOptions::ForceDisableSaveGlobalShaders))
	{
		OpenGlobalShaderLibrary();

		// make sure global shaders are up to date!
		SaveGlobalShaderMapFiles(BeginContext.TargetPlatforms, /*bChangedOnly*/ true);

		SaveAndCloseGlobalShaderLibrary();
	}

	// Open the shader code library for the current project or the current DLC pack, depending on which we are cooking
	FString LibraryName = GetProjectShaderLibraryName();
	check(!LibraryName.IsEmpty());
	OpenShaderLibrary(LibraryName);
}

void UE::Cook::FShaderCooker::RegisterShaderChunkDataGenerator()
{
	check(!Cooker.IsCookWorkerMode());
	// add shader library and PSO cache chunkers
	FString LibraryName = GetProjectShaderLibraryName();
	for (const ITargetPlatform* TargetPlatform : FCookInternalsAccess::GetPlatformManager(Cooker).GetSessionPlatforms())
	{
		FAssetRegistryGenerator& RegistryGenerator = *(FCookInternalsAccess::GetPlatformManager(Cooker).GetPlatformData(TargetPlatform)->RegistryGenerator);
		RegistryGenerator.RegisterChunkDataGenerator(MakeShared<FShaderLibraryChunkDataGenerator>(Cooker, TargetPlatform));
		RegistryGenerator.RegisterChunkDataGenerator(MakeShared<FPipelineCacheChunkDataGenerator>(TargetPlatform, LibraryName));
	}
}

FString UE::Cook::FShaderCooker::GetProjectShaderLibraryName() const
{
	static FString ShaderLibraryName = [this]()
		{
			FString OverrideShaderLibraryName;
			if (FParse::Value(FCommandLine::Get(), TEXT("OverrideShaderLibraryName="), OverrideShaderLibraryName))
			{
				return OverrideShaderLibraryName;
			}

			if (!Cooker.IsCookingDLC())
			{
				FString Result = FApp::GetProjectName();
				if (Result.IsEmpty())
				{
					Result = TEXT("UnrealGame");
				}
				return Result;
			}
			else
			{
				return FCookInternalsAccess::GetCookByTheBookOptions(Cooker).DlcName;
			}
		}();
	return ShaderLibraryName;
}

void UE::Cook::FShaderCooker::PrimeZenShaderIncrementalState(FBeginCookContext& BeginContext)
{
	FZenShaderCookState* ZenShaderCookState = FShaderLibraryCookArtifact::GetZenShaderCookState(Cooker);
	if (!IsUsingZenShaderOutput() || Cooker.IsCookWorkerMode() || !ZenShaderCookState)
	{
		return;
	}
	const FString LibraryName = GetProjectShaderLibraryName();
	for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
	{
		// Primed state serves only incremental reuse decisions, and FinishPopulateShaderLibrary reads the oplog
		// itself when nothing was primed.
		if (!IsZenShaderTarget(TargetPlatform)
			|| !FCookInternalsAccess::GetPlatformManager(Cooker).GetPlatformData(TargetPlatform)->bAllowIncrementalResults)
		{
			continue;
		}
		FZenShaderCookState::FTarget& State = ZenShaderCookState->Targets.FindOrAdd(TargetPlatform);
		ICookedPackageWriter* Writer = &FCookInternalsAccess::FindOrCreatePackageWriter(Cooker, TargetPlatform);
		FString Error;
		TArray<FShaderLibraryPublishedInput> Inputs;
		// Reuse any full-read fallback from Global. Otherwise query only the project library;
		// the writer already loaded package records before Global population and priming.
		State.bEarlyInputValid = ReadPublishedShaderLibraryInputs(State,
			*Writer, LibraryName, TargetPlatform, Inputs, Error, true /* bStartupRead */);
		if (!State.bEarlyInputValid)
		{
			LogCookerMessage(FString::Printf(TEXT("Cannot load prior Zen shader input for %ls: %ls"),
				*TargetPlatform->PlatformName(), *Error), EMessageSeverity::Error);
		}
		else
		{
			Writer->GetEntries([&](TArrayView<const FPackageStoreEntryResource> Entries,
				TArrayView<const IPackageStoreWriter::FOplogCookInfo> /*CookInfos*/)
			{
				CollectPublishedShaderPackagePresence(State, Entries);
			});
			State.PrimedInputs.Add(LibraryName, MoveTemp(Inputs));
			// A capacity hint only; early validation still proves package identity.
			State.AvailableDescriptions.Reserve(State.PackagesWithShaderMaps.Num());
		}
		// Primed inputs and selected ops own their data. Final selection reads a fresh post-commit snapshot.
		State.PublishedSnapshot = FCbObject();
	}
}

bool UE::Cook::FShaderCooker::IsZenShaderDescriptionReusable(const ITargetPlatform* TargetPlatform,
	FName PackageName, const FIncrementalCookAttachments& Attachments) const
{
	if (!IsZenShaderTarget(TargetPlatform))
	{
		return true;
	}
	FZenShaderCookState* ZenShaderCookState = FShaderLibraryCookArtifact::GetZenShaderCookState(Cooker);
	FZenShaderCookState::FTarget* State = ZenShaderCookState
		? ZenShaderCookState->Targets.Find(TargetPlatform) : nullptr;
	if (!State || !State->bEarlyInputValid)
	{
		return false;
	}
	const FCbObject* Description = FindShaderLibraryDescription(Attachments.AdditionalAttachments);
	if (!Description)
	{
		if (State->PackagesWithShaderMaps.Contains(PackageName)) { return false; }
		for (const auto& Pair : State->PublishedConsumed)
		{
			if (Pair.Value.Contains(PackageName)) { return false; }
		}
		return true; // A package that saved no shader maps commits no description.
	}
	FShaderLibraryCaptureOutput Captured;
	// A description always has shader maps: a save without any commits none.
	if (!ParseShaderLibraryDescription(Description->AsView(), Captured)
		|| Captured.PackageName != PackageName || Captured.Maps.IsEmpty())
	{
		return false;
	}
	const FIoHash RecordHash = Description->GetHash();
	for (const FShaderLibraryCapturedMap& Map : Captured.Maps)
	{
		const FString Key = MakeZenShaderLibraryOpKey(Map.LibraryName, Map.FormatName);
		const TMap<FName, FIoHash>* Consumed = State->PublishedConsumed.Find(Key);
		if (!Consumed || Consumed->FindRef(PackageName) != RecordHash)
		{
			return false;
		}
	}
	for (const auto& Pair : State->PublishedConsumed)
	{
		if (const FIoHash* PriorHash = Pair.Value.Find(PackageName))
		{
			if (*PriorHash != RecordHash)
			{
				return false; // Another library consumed a different description of this package.
			}
		}
	}
	State->AvailableDescriptions.Add(PackageName, {RecordHash, MoveTemp(Captured)});
	return true;
}

void UE::Cook::FShaderCooker::OpenGlobalShaderLibrary()
{
	const bool bCacheShaderLibraries = IsUsingShaderCodeLibrary();
	if (bCacheShaderLibraries)
	{
		const TCHAR* GlobalShaderLibName = TEXT("Global");

		// The shader code library directory doesn't matter while cooking
		FShaderLibraryCooker::BeginCookingLibrary(GlobalShaderLibName);
	}
}

void UE::Cook::FShaderCooker::OpenShaderLibrary(FString const& Name)
{
	const bool bCacheShaderLibraries = IsUsingShaderCodeLibrary();
	if (bCacheShaderLibraries)
	{
		// The shader code library directory doesn't matter while cooking
		FShaderLibraryCooker::BeginCookingLibrary(Name);
	}
}

void UE::Cook::FShaderCooker::CreatePipelineCache(const ITargetPlatform* TargetPlatform, const FString& LibraryName)
{
	// make sure we have a registry generated for all the platforms 
	const FString TargetPlatformName = TargetPlatform->PlatformName();
	TArray<FString>* SCLCSVPaths = OutSCLCSVPaths.Find(FName(TargetPlatformName));
	if (SCLCSVPaths && SCLCSVPaths->Num())
	{
		TArray<FName> ShaderFormats;
		TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
		for (FName ShaderFormat : ShaderFormats)
		{
			const FString StablePCDir = FPaths::ProjectDir() / TEXT("Build") / TargetPlatform->IniPlatformName() / TEXT("PipelineCaches");
			// look for the new binary format for stable pipeline cache - spc
			const FString StablePCBinary = StablePCDir / FString::Printf(TEXT("*%s_%s.spc"), *LibraryName, *ShaderFormat.ToString());

			bool bBinaryStablePipelineCacheFilesFound = [&StablePCBinary]()
				{
					TArray<FString> ExpandedFiles;
					IFileManager::Get().FindFilesRecursive(ExpandedFiles, *FPaths::GetPath(StablePCBinary), *FPaths::GetCleanFilename(StablePCBinary), true, false, false);
					return ExpandedFiles.Num() > 0;
				}();

			// for now, also look for the older *stablepc.csv or *stablepc.csv.compressed
			const FString StablePCTextual = StablePCDir / FString::Printf(TEXT("*%s_%s.stablepc.csv"), *LibraryName, *ShaderFormat.ToString());
			const FString StablePCTextualCompressed = StablePCTextual + TEXT(".compressed");

			bool bTextualStablePipelineCacheFilesFound = [&StablePCTextual, &StablePCTextualCompressed]()
				{
					TArray<FString> ExpandedFiles;
					IFileManager::Get().FindFilesRecursive(ExpandedFiles, *FPaths::GetPath(StablePCTextual), *FPaths::GetCleanFilename(StablePCTextual), true, false, false);
					IFileManager::Get().FindFilesRecursive(ExpandedFiles, *FPaths::GetPath(StablePCTextualCompressed), *FPaths::GetCleanFilename(StablePCTextualCompressed), true, false, false);
					return ExpandedFiles.Num() > 0;
				}();

			// because of the compute shaders that are cached directly from stable shader keys files, we need to run this also if we have stable keys (which is pretty much always)
			static const IConsoleVariable* CVarIncludeComputePSOsDuringCook = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ShaderPipelineCacheTools.IncludeComputePSODuringCook"));
			const bool bIncludeComputePSOsDuringCook = CVarIncludeComputePSOsDuringCook && CVarIncludeComputePSOsDuringCook->GetInt() >= 1;
			if (!bBinaryStablePipelineCacheFilesFound && !bTextualStablePipelineCacheFilesFound && !bIncludeComputePSOsDuringCook)
			{
				UE_LOGF(LogCook, Display, "---- NOT Running UShaderPipelineCacheToolsCommandlet for platform %ls  shader format %ls, no files found at %ls, and either no stable keys or not including compute PSOs during the cook", *TargetPlatformName, *ShaderFormat.ToString(), *StablePCDir);
			}
			else
			{
				UE_LOGF(LogCook, Display, "---- Running UShaderPipelineCacheToolsCommandlet for platform %ls  shader format %ls", *TargetPlatformName, *ShaderFormat.ToString());

				const FString OutFilename = FString::Printf(TEXT("%s_%s.stable.upipelinecache"), *LibraryName, *ShaderFormat.ToString());
				const FString PCUncookedPath = FPaths::ProjectDir() / TEXT("Content") / TEXT("PipelineCaches") / TargetPlatform->IniPlatformName() / OutFilename;

				if (IFileManager::Get().FileExists(*PCUncookedPath))
				{
					UE_LOGF(LogCook, Warning, "Deleting %ls, cooked data doesn't belong here.", *PCUncookedPath);
					IFileManager::Get().Delete(*PCUncookedPath, false, true);
				}

				const FString PCCookedPath = FCookInternalsAccess::ConvertToFullSandboxPath(Cooker, *PCUncookedPath, true);
				const FString PCPath = PCCookedPath.Replace(TEXT("[Platform]"), *TargetPlatformName);


				FString Args(TEXT("build "));
				if (bBinaryStablePipelineCacheFilesFound)
				{
					Args += TEXT("\"");
					Args += StablePCBinary;
					Args += TEXT("\" ");
				}
				if (bTextualStablePipelineCacheFilesFound)
				{
					Args += TEXT("\"");
					Args += StablePCTextual;
					Args += TEXT("\" ");
				}

				int32 NumMatched = 0;
				for (int32 Index = 0; Index < SCLCSVPaths->Num(); Index++)
				{
					if (!(*SCLCSVPaths)[Index].Contains(ShaderFormat.ToString()))
					{
						continue;
					}
					NumMatched++;
					Args += TEXT(" ");
					Args += TEXT("\"");
					Args += (*SCLCSVPaths)[Index];
					Args += TEXT("\"");
				}
				if (!NumMatched)
				{
					UE_LOGF(LogCook, Warning, "Shader format %ls for platform %ls had stable pipeline cache files, but no stable keys files.", *ShaderFormat.ToString(), *TargetPlatformName);
					for (int32 Index = 0; Index < SCLCSVPaths->Num(); Index++)
					{
						UE_LOGF(LogCook, Warning, "    stable keys file: %ls", *((*SCLCSVPaths)[Index]));
					}
					continue;
				}

				Args += TEXT(" -chunkinfodir=\"");
				Args += FCookInternalsAccess::ConvertToFullSandboxPath(Cooker, FPaths::ProjectDir() / TEXT("Content"), true).Replace(TEXT("[Platform]"), *TargetPlatformName);
				Args += TEXT("\" ");
				Args += TEXT(" -library=");
				Args += LibraryName;
				Args += TEXT(" ");
				Args += TEXT(" -platform=");
				Args += TargetPlatformName;
				Args += TEXT(" ");
				Args += TEXT("\"");
				Args += PCPath;
				Args += TEXT("\"");
				UE_LOGF(LogCook, Display, "  With Args: %ls", *Args);

				int32 Result = GetShaderCookHost().RunShaderPipelineCacheTools(Args);

				if (Result)
				{
					LogCookerMessage(FString::Printf(TEXT("UShaderPipelineCacheToolsCommandlet failed %d"), Result), EMessageSeverity::Error);
				}
				else
				{
					UE_LOGF(LogCook, Display, "---- Done running UShaderPipelineCacheToolsCommandlet for platform %ls", *TargetPlatformName);

					// copy the resulting file to metadata for easier examination later
					if (IFileManager::Get().FileExists(*PCPath))
					{
						const FString RootPipelineCacheMetadataPath = FCookInternalsAccess::GetMetadataDirectory(Cooker) / TEXT("PipelineCaches");
						const FString PipelineCacheMetadataPathSB = FCookInternalsAccess::ConvertToFullSandboxPath(Cooker, *RootPipelineCacheMetadataPath, true);
						const FString PipelineCacheMetadataPath = PipelineCacheMetadataPathSB.Replace(TEXT("[Platform]"), *TargetPlatform->PlatformName());
						const FString PipelineCacheMetadataFileName = PipelineCacheMetadataPath / OutFilename;

						UE_LOGF(LogCook, Display, "Copying the binary PSO cache file %ls to %ls.", *PCPath, *PipelineCacheMetadataFileName);
						if (IFileManager::Get().Copy(*PipelineCacheMetadataFileName, *PCPath) != COPY_OK)
						{
							UE_LOGF(LogCook, Warning, "Failed to copy the binary PSO cache file %ls to %ls.", *PCPath, *PipelineCacheMetadataFileName);
						}
					}
				}
			}
		}
	}
}

void UE::Cook::FShaderCooker::SaveAndCloseGlobalShaderLibrary()
{
	const bool bCacheShaderLibraries = IsUsingShaderCodeLibrary();
	if (bCacheShaderLibraries)
	{
		const TCHAR* GlobalShaderLibName = TEXT("Global");

		// Save shader code map - cleaning directories is deliberately a separate loop here as we open the cache once per shader platform and we don't assume that they can't be shared across target platforms.
		for (const ITargetPlatform* TargetPlatform : FCookInternalsAccess::GetPlatformManager(Cooker).GetSessionPlatforms())
		{
			FinishPopulateShaderLibrary(TargetPlatform, GlobalShaderLibName, false /* bInitializeReferenceTracking */);
			SaveShaderLibrary(TargetPlatform, GlobalShaderLibName);
		}

		FShaderLibraryCooker::EndCookingLibrary(GlobalShaderLibName);
	}
}

void UE::Cook::FShaderCooker::GetShaderLibraryPaths(const ITargetPlatform* TargetPlatform,
	FString& OutShaderCodeDir, FString& OutMetaDataPath, bool bUseProjectDirForDLC)
{
	// TODO: Saving ShaderChunks into the DLC directory currently does not work, so we have the bUseProjectDirForDLC arg to save to Project
	const FString BasePath = (!Cooker.IsCookingDLC() || bUseProjectDirForDLC) ? FPaths::ProjectContentDir() : FCookInternalsAccess::GetContentDirectoryForDLC(Cooker);
	OutShaderCodeDir = FCookInternalsAccess::ConvertToFullSandboxPath(Cooker, *BasePath, true, TargetPlatform->PlatformName());

	const FString RootMetaDataPath = FCookInternalsAccess::GetMetadataDirectory(Cooker) / TEXT("PipelineCaches");
	OutMetaDataPath = FCookInternalsAccess::ConvertToFullSandboxPath(Cooker, *RootMetaDataPath, true, *TargetPlatform->PlatformName());
}

void UE::Cook::FShaderCooker::FinishPopulateShaderLibrary(const ITargetPlatform* TargetPlatform, const FString& Name, bool bInitializeReferenceTracking)
{
	FString ShaderCodeDir;
	FString MetaDataPath;
	GetShaderLibraryPaths(TargetPlatform, ShaderCodeDir, MetaDataPath);

	if (IsUsingZenShaderOutput())
	{
		if (!IsZenShaderTarget(TargetPlatform))
		{
			return; // Without shader formats the target has no library to populate.
		}
		ICookedPackageWriter* Writer = &FCookInternalsAccess::FindOrCreatePackageWriter(Cooker, TargetPlatform);
		FString Error;
		TArray<FShaderLibraryPublishedInput> Inputs;
		FZenShaderCookState* ZenShaderCookState = FShaderLibraryCookArtifact::GetZenShaderCookState(Cooker);
		if (ZenShaderCookState)
		{
			ZenShaderCookState->Targets.FindOrAdd(TargetPlatform).PopulatedLibraries.Remove(Name);
		}
		bool bLoaded = !!ZenShaderCookState;
		if (bLoaded)
		{
			FZenShaderCookState::FTarget& State = ZenShaderCookState->Targets.FindOrAdd(TargetPlatform);
			if (TArray<FShaderLibraryPublishedInput>* Primed = State.PrimedInputs.Find(Name))
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::RefreshCommittedSnapshot);
				TRACE_COUNTER_INCREMENT(ZenShaderCommittedSnapshotReads);
				// Current package commits have drained. Refresh their actual op identities,
				// while consuming the one prior library metadata read from early reuse.
				TIoStatusOr<FCbObject> Snapshot = State.Client->GetOplog(false,
					WriteToString<128>(TEXT("key,"), ShaderLibraryDescriptionAttachmentKey)).Get();
				if (Snapshot.IsOk())
				{
					State.PublishedSnapshot = Snapshot.ConsumeValueOrDie();
					TRACE_COUNTER_SET(ZenShaderLastCommittedSnapshotBytes, State.PublishedSnapshot.GetSize());
					State.bCommittedDescriptionsLoaded = false;
					State.CommittedDescriptions.Reset();
					State.CommittedDescriptionHashes.Reset();
					Inputs = MoveTemp(*Primed);
					State.PrimedInputs.Remove(Name);
				}
				else
				{
					TRACE_COUNTER_INCREMENT(ZenShaderSnapshotReadFailures);
					Error = TEXT("Cannot refresh drained selected shader ProjectStore oplog");
					bLoaded = false;
				}
			}
			else
			{
				bLoaded = ReadPublishedShaderLibraryInputs(State,
					*Writer, Name, TargetPlatform, Inputs, Error, Name == TEXT("Global") /* bStartupRead */);
			}
		}
		bool bPopulated = false;
		if (bLoaded)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::PopulateRetainedMetadata);
			bPopulated = FinishPopulateShaderLibraryFromMetadata(TargetPlatform, Name, MetaDataPath,
				bInitializeReferenceTracking, MoveTemp(Inputs));
		}
		if (!bPopulated)
		{
			if (ZenShaderCookState)
			{
				ZenShaderCookState->Targets.FindOrAdd(TargetPlatform).bPopulationFailed = true;
			}
			LogCookerMessage(FString::Printf(TEXT("Cannot populate Zen shader library %s: %s"), *Name, *Error),
				EMessageSeverity::Error);
		}
		else
		{
			ZenShaderCookState->Targets.FindChecked(TargetPlatform).PopulatedLibraries.Add(Name);
		}
	}
	else
	{
		if (!FShaderLibraryCooker::FinishPopulateShaderLibrary(TargetPlatform, Name, ShaderCodeDir, MetaDataPath, bInitializeReferenceTracking))
		{
			LogCookerMessage(FString::Printf(TEXT("Failed to load the previously cooked shader library %s for platform %s. Shaders for packages that were not recooked in this incremental cook are missing from the cooked output."), *Name, *TargetPlatform->PlatformName()), EMessageSeverity::Error);
		}
	}
}

void UE::Cook::FShaderCooker::PruneShaderLibrary(const ITargetPlatform* TargetPlatform, const FString& Name)
{
	FZenShaderCookState* ZenShaderCookState = FShaderLibraryCookArtifact::GetZenShaderCookState(Cooker);
	if (IsZenShaderTarget(TargetPlatform) && ZenShaderCookState
		&& ZenShaderCookState->Targets.FindOrAdd(TargetPlatform).bPopulationFailed)
	{
		return;
	}
	FShaderLibraryCooker::PruneShaderLibrary(TargetPlatform, Name);
}

void UE::Cook::FShaderCooker::SaveShaderLibrary(const ITargetPlatform* TargetPlatform, const FString& Name)
{
	FString ShaderCodeDir;
	FString MetaDataPath;
	GetShaderLibraryPaths(TargetPlatform, ShaderCodeDir, MetaDataPath);

	if (IsUsingZenShaderOutput())
	{
		if (!IsZenShaderTarget(TargetPlatform))
		{
			return; // Without shader formats the target has no library to publish.
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::SaveLibrary);
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*Name);
		ICookedPackageWriter* Writer = &FCookInternalsAccess::FindOrCreatePackageWriter(Cooker, TargetPlatform);
		FZenShaderCookState* ZenShaderCookState = FShaderLibraryCookArtifact::GetZenShaderCookState(Cooker);
		FZenShaderCookState::FTarget* State = ZenShaderCookState
			? ZenShaderCookState->Targets.Find(TargetPlatform) : nullptr;
		if (!State || State->bPopulationFailed || !State->PopulatedLibraries.Contains(Name))
		{
			LogCookerMessage(TEXT("Zen shader publication has no successfully populated library"),
				EMessageSeverity::Error);
			return;
		}
		TArray<FString>& PlatformSCLCSVPaths = OutSCLCSVPaths.FindOrAdd(FName(TargetPlatform->PlatformName()));
		FString ErrorString;
		TArray<FShaderLibraryPublicationSource> Sources;
		const EPackagingSystem PackagingSystem = Cooker.IsUsingIoStore()
			? EPackagingSystem::IoStore : EPackagingSystem::Loose;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::PrepareLibrarySources);
			if (!PrepareShaderLibraryPublicationSources(TargetPlatform, Name,
				ShaderCodeDir, MetaDataPath, PackagingSystem, PlatformSCLCSVPaths, Sources, ErrorString))
			{
				LogCookerMessage(ErrorString, EMessageSeverity::Error);
				return;
			}
		}
		TArray<FName> Formats;
		TargetPlatform->GetAllTargetedShaderFormats(Formats);
		if (Sources.Num() != Formats.Num())
		{
			LogCookerMessage(TEXT("Missing effective shader publication metadata for a targeted format"), EMessageSeverity::Error);
			return;
		}
		for (const FShaderLibraryPublicationSource& Source : Sources)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*Source.FormatName.ToString());
			const FString Key = MakeZenShaderLibraryOpKey(Source.LibraryName, Source.FormatName);
			TArray<FShaderHash> RuntimeMaps;
			RuntimeMaps.Append(Source.CurrentGlobalMaps);
			TMap<FName, FIoHash> Consumed;
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::ResolveMembership);
				if (!ResolveShaderLibraryMembership(*State, Source.LibraryName, Source.FormatName,
					*Source.Reusable, RuntimeMaps, Consumed, ErrorString))
				{
					LogCookerMessage(FString::Printf(TEXT("Cannot publish shader library %ls: %ls"),
						*Key, *ErrorString), EMessageSeverity::Error);
					continue;
				}
			}
			// Stage names are selectors. Derive their pak-relative destinations from the
			// actual cooked content directories, including the DLC Plugins subpath.
			FString ChunkCodeDir, ChunkMetaDataPath;
			GetShaderLibraryPaths(TargetPlatform, ChunkCodeDir, ChunkMetaDataPath,
				true /* bUseProjectDirForDLC */);
			const FString CookRoot = FPaths::ConvertRelativePathToFull(
				FCookInternalsAccess::GetSandboxDirectory(Cooker, TargetPlatform->PlatformName()));
			bool bValidDestinations = true;
			TArray<FString> Destinations;
			Destinations.Reserve(Source.StageViews.Num());
			for (const FShaderLibraryStageMetadata& Stage : Source.StageViews)
			{
				FString RelativePath = FPaths::ConvertRelativePathToFull(
					(Stage.ChunkId == INDEX_NONE ? ShaderCodeDir : ChunkCodeDir) / Stage.Name);
				if (Stage.Name.IsEmpty() || FPaths::GetCleanFilename(Stage.Name) != Stage.Name ||
					!FPaths::MakePathRelativeTo(RelativePath, *CookRoot) ||
					RelativePath.StartsWith(TEXT("..")))
				{
					bValidDestinations = false;
					break;
				}
				RelativePath.ReplaceInline(TEXT("\\"), TEXT("/"));
				Destinations.Add(TEXT("../../../") + RelativePath);
			}
			if (!bValidDestinations)
			{
				LogCookerMessage(FString::Printf(TEXT("Invalid cooked shader Stage destination for %ls/%ls"),
					*Name, *Source.FormatName.ToString()), EMessageSeverity::Error);
				continue;
			}
			const FIoHash InputHash = HashShaderPublicationInputs(Source, RuntimeMaps, Consumed, Destinations);
			const FCbObject* PublishedOp = State->PublishedOps.Find(Key);
			if (PublishedOp && (*PublishedOp)["build"]["recipe"].AsUInt32() == ZenShaderLibraryInputRecipe &&
				(*PublishedOp)["build"]["inputs"].AsHash() == InputHash)
			{
				TRACE_COUNTER_INCREMENT(ZenShaderPublicationInputHits);
				continue;
			}
			TRACE_COUNTER_INCREMENT(ZenShaderPublicationInputMisses);
			FShaderLibraryPreparedOutput Prepared;
			if (!PrepareShaderLibraryPublication(TargetPlatform, Name, Source.FormatName, Prepared, ErrorString))
			{
				LogCookerMessage(ErrorString, EMessageSeverity::Error);
				continue;
			}
			for (int32 Index = 0; Index < Prepared.StageViews.Num(); ++Index)
			{
				Prepared.StageViews[Index].Destination = MoveTemp(Destinations[Index]);
			}
			FZenShaderLibraryOutput Output = MovePreparedToZen(MoveTemp(Prepared));
			Output.InputHash = InputHash;
			Output.RequiredRuntimeMaps = MoveTemp(RuntimeMaps);
			Output.ConsumedPackageRecords = MoveTemp(Consumed);
			const bool bRetire = Output.RequiredRuntimeMaps.IsEmpty() &&
				Output.Reusable.Metadata.GetNumShaderMaps() == 0 &&
				Output.Reusable.Metadata.GetNumShaders() == 0 && Output.StageViews.IsEmpty();
			if (bRetire)
			{
				if (State->PublishedOps.Contains(Key))
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::RetireLibrary);
					TRACE_COUNTER_INCREMENT(ZenShaderRetireAttempts);
					const TIoStatusOr<uint64> Result = RetireCookOp(*Writer, Key);
					if (Result.IsOk())
					{
						TRACE_COUNTER_INCREMENT(ZenShaderRetireSucceeded);
						State->PublishedOps.Remove(Key);
						State->PublishedConsumed.Remove(Key);
					}
					else { TRACE_COUNTER_INCREMENT(ZenShaderRetireFailed); }
					if (!Result.IsOk())
					{
						LogCookerMessage(FString::Printf(TEXT("Cannot retire shader library %ls: %ls"), *Key, *Result.Status().ToString()),
							EMessageSeverity::Error);
					}
				}
				continue;
			}
			FCbPackage Operation;
			bool bUnchanged = false;
			if (!BuildZenShaderLibraryOp(Output, PublishedOp, Operation, bUnchanged, ErrorString))
			{
				TRACE_COUNTER_INCREMENT(ZenShaderBuildFailed);
				LogCookerMessage(FString::Printf(TEXT("Cannot build shader library %ls: %ls"),
					*Key, *ErrorString), EMessageSeverity::Error);
				continue;
			}
			if (!bUnchanged)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::AppendLibraryOp);
				TRACE_COUNTER_INCREMENT(ZenShaderAppendAttempts);
				const FCbObject PublishedBody = Operation.GetObject();
				const TIoStatusOr<uint64> Result = Writer->AppendCookArtifact(MoveTemp(Operation));
				if (Result.IsOk())
				{
					TRACE_COUNTER_INCREMENT(ZenShaderAppendSucceeded);
					State->PublishedOps.Add(Key, PublishedBody);
					State->PublishedConsumed.Add(Key, MoveTemp(Output.ConsumedPackageRecords));
				}
				else { TRACE_COUNTER_INCREMENT(ZenShaderAppendFailed); }
				if (!Result.IsOk())
				{
					LogCookerMessage(FString::Printf(TEXT("Cannot append shader library %ls: %ls"), *Key, *Result.Status().ToString()),
						EMessageSeverity::Error);
				}
			}
		}
		for (const FString& Item : PlatformSCLCSVPaths)
		{
			UE_LOGF(LogCook, Display, "Saved scl.csv %ls for platform %ls, %lld bytes", *Item,
				*TargetPlatform->PlatformName(), IFileManager::Get().FileSize(*Item));
		}
		return;
	}

	TArray<FString>& PlatformSCLCSVPaths = OutSCLCSVPaths.FindOrAdd(FName(TargetPlatform->PlatformName()));
	FString ErrorString;
	bool bHasData;
	EPackagingSystem PackagingSystem = Cooker.IsUsingIoStore() ? EPackagingSystem::IoStore
		: EPackagingSystem::Loose;
	if (!FShaderLibraryCooker::SaveShaderLibraryWithoutChunking(TargetPlatform, Name, ShaderCodeDir, MetaDataPath,
		PlatformSCLCSVPaths, PackagingSystem, ErrorString, bHasData))
	{
		// This is fatal - In this case we should cancel any launch on device operation or package write but we don't want to assert and crash the editor
		LogCookerMessage(FString::Printf(TEXT("%s"), *ErrorString), EMessageSeverity::Error);
	}
	else if (bHasData)
	{
		for (const FString& Item : PlatformSCLCSVPaths)
		{
			UE_LOGF(LogCook, Display, "Saved scl.csv %ls for platform %ls, %lld bytes", *Item, *TargetPlatform->PlatformName(),
				IFileManager::Get().FileSize(*Item));
		}
	}
}

void UE::Cook::FShaderCooker::ShutdownShaderLibraryCookerAndCompilers(const FString& ProjectShaderLibraryName)
{
	FShaderLibraryCooker::EndCookingLibrary(ProjectShaderLibraryName);
	FShaderLibraryCooker::Shutdown();
	if (ShaderLibraryArtifact)
	{
		ShaderLibraryArtifact->ResetZenShaderCookState(false /* bZenShaderOutput */);
	}

	TConstArrayView<const ITargetPlatform*> SessionPlatforms = FCookInternalsAccess::GetPlatformManager(Cooker).GetSessionPlatforms();
	const FString MetadataDirectory = FCookInternalsAccess::GetMetadataDirectory(Cooker);
	TArray<FString> PlatformMetadataDirs;
	PlatformMetadataDirs.Reserve(SessionPlatforms.Num());
	for (const ITargetPlatform* TargetPlatform : SessionPlatforms)
	{
		PlatformMetadataDirs.Add(FCookInternalsAccess::ConvertToFullSandboxPath(Cooker, MetadataDirectory, true, TargetPlatform->PlatformName()));
	}
	GetShaderCookHost().ShutdownShaderCompilers(SessionPlatforms, PlatformMetadataDirs);
}

void UE::Cook::FShaderCooker::DumpShaderTypeStats(const ITargetPlatform* TargetPlatform, const FString& PlatformNameString)
{
	using namespace UE::Cook;

	auto GetCookStatus = [this, TargetPlatform]
	(FName AssetName, bool& bOutImplemented, bool& bOutReferenced, bool& bOutRecooked)
		{
			bOutImplemented = true;
			bOutReferenced = false;
			bOutRecooked = false;

			FPackageData* PackageData = FCookInternalsAccess::GetPackageDatas(Cooker).FindPackageDataByPackageName(AssetName);
			if (!PackageData)
			{
				return;
			}
			FPackagePlatformData& PlatformData = PackageData->FindOrAddPlatformData(TargetPlatform);
			bOutReferenced = PlatformData.IsCookSucceeded();
			bOutRecooked = !PlatformData.IsIncrementallySkipped();
		};
	FShaderLibraryCooker::DumpShaderTypeStats(
		GShaderCompileJobManager->GetAbsoluteShaderDebugInfoDirectory(),
		FCookInternalsAccess::ConvertToFullSandboxPath(Cooker, FCookInternalsAccess::GetMetadataDirectory(Cooker), true, PlatformNameString),
		GetCookStatus);
}

bool UE::Cook::FShaderCooker::RecompileChangedShaders(const TArray<const ITargetPlatform*>& TargetPlatforms)
{
	bool bShadersRecompiled = false;
	for (const ITargetPlatform* TargetPlatform : TargetPlatforms)
	{
		bShadersRecompiled |= GetShaderCookHost().RecompileChangedShaders(TargetPlatform->PlatformName());
	}
	return bShadersRecompiled;
}

namespace UE::Cook
{

static FAutoCookArtifact GShaderCookerArtifact(
	[](FCookDirector& Cooker) -> TRefCountPtr<ICookArtifact> { return new FShaderCooker(Cooker); });

void FShaderCooker::OnSessionPlatformsSelected(FBeginCookContext& BeginContext)
{
	ResolveShaderLibraryOutputMode(BeginContext);
	// Registered here so that the cook compares its settings with the previous cook's when it loads them.
	if (!Cooker.IsCookWorkerMode() || Cooker.IsCoordinatorCookByTheBook())
	{
		RegisterShaderLibraryIncrementalCookArtifact(BeginContext);
	}
}

void FShaderCooker::OnBeginCookSettingsLoaded(FBeginCookContext& BeginContext)
{
	if (!Cooker.IsCookWorkerMode())
	{
		GetShaderCookHost().SkipShaderCompilation(IsMaterialShaderCompilationDisabled());
		return;
	}
	if (Cooker.IsCoordinatorCookOnTheFly())
	{
		GetShaderCookHost().SkipShaderCompilation(bDisableShaderCompilationDuringCookOnTheFly);
		GetShaderCookHost().SetAllowForIncompleteShaderMaps(bAllowIncompleteShaderMapsDuringCookOnTheFly);
	}
	if (IsMaterialShaderCompilationDisabled())
	{
		GetShaderCookHost().SkipShaderCompilation(true);
	}
}

void FShaderCooker::OnBeginCookStartAsyncWork(FBeginCookContext& BeginContext)
{
	if (!Cooker.IsCookWorkerMode() || Cooker.IsCoordinatorCookByTheBook())
	{
		// start shader code library cooking asynchronously; we block on it later
		BeginCookStartShaderCodeLibrary(BeginContext);
	}
}

void FShaderCooker::OnBeginCookSandboxReady(FBeginCookContext& BeginContext)
{
	if (!Cooker.IsCookWorkerMode() || Cooker.IsCoordinatorCookByTheBook())
	{
		BeginCookFinishShaderCodeLibrary(BeginContext);
	}
}

void FShaderCooker::OnBeginCookPackageWritersReady(FBeginCookContext& BeginContext)
{
	PrimeZenShaderIncrementalState(BeginContext);
}

// SkipSaveAssetRegistry also skips the shader libraries, which need the asset registry and the cooker open order.
bool FShaderCooker::SavesShaderLibraries() const
{
	return IsUsingShaderCodeLibrary() && !FParse::Param(FCommandLine::Get(), TEXT("SkipSaveAssetRegistry"));
}

void FShaderCooker::OnEndCookRegisterChunkDataGenerators()
{
	if (SavesShaderLibraries())
	{
		RegisterShaderChunkDataGenerator();
	}
}

// Loads the previous version of the shader libraries for all platforms. The cook then reports which assets each
// platform still references, and OnEndCookAfterCollect removes the shaders that are no longer referenced. All
// platforms report before any is pruned because platforms can share shader formats.
void FShaderCooker::OnEndCookBeforeCollect()
{
	if (SavesShaderLibraries())
	{
		const FString LibraryName = GetProjectShaderLibraryName();
		const bool bInitializeReferenceTracking = FCookInternalsAccess::IsDependencyTrackingEnabled(Cooker);
		for (const ITargetPlatform* TargetPlatform : FCookInternalsAccess::GetPlatformManager(Cooker).GetSessionPlatforms())
		{
			UE_SCOPED_HIERARCHICAL_COOKTIMER(FinishPopulateShaderLibrary);
			FinishPopulateShaderLibrary(TargetPlatform, LibraryName, bInitializeReferenceTracking);
		}
	}
}

void FShaderCooker::OnEndCookAfterCollect()
{
	if (FCookInternalsAccess::IsDependencyTrackingEnabled(Cooker) && SavesShaderLibraries())
	{
		UE_SCOPED_HIERARCHICAL_COOKTIMER(PruneShaderLibrary);

		const FString LibraryName = GetProjectShaderLibraryName();
		for (const ITargetPlatform* TargetPlatform : FCookInternalsAccess::GetPlatformManager(Cooker).GetSessionPlatforms())
		{
			if (!FCookInternalsAccess::FindOrCreateSaveContext(Cooker, TargetPlatform).PackageWriterCapabilities.bReadOnly)
			{
				PruneShaderLibrary(TargetPlatform, LibraryName);
			}
		}
	}
}

// With the asset registry and cooker open order written there is enough information to split the shader library
// into parts for each chunk and (possibly) lay out the code in accordance with the file order.
void FShaderCooker::OnEndCookSavePlatform(const ITargetPlatform* TargetPlatform)
{
	if (SavesShaderLibraries())
	{
		const FString LibraryName = GetProjectShaderLibraryName();
		SaveShaderLibrary(TargetPlatform, LibraryName);
		CreatePipelineCache(TargetPlatform, LibraryName);
		DumpShaderTypeStats(TargetPlatform, TargetPlatform->PlatformName());
	}
}

void FShaderCooker::OnEndCookShutdown()
{
	UE_LOGF(LogCookStatus, Display, "Shutting down shader library cooker & shader compilers");
	const FString LibraryName = GetProjectShaderLibraryName();
	check(!LibraryName.IsEmpty());
	ShutdownShaderLibraryCookerAndCompilers(LibraryName);
}

void FShaderCooker::OnShutdownCookByTheBook()
{
	if (IsMaterialShaderCompilationDisabled())
	{
		GetShaderCookHost().SkipShaderCompilation(false);
	}
}

void FShaderCooker::OnFinishCookWorker()
{
	ShutdownShaderLibraryCookerAndCompilers(GetProjectShaderLibraryName());
}

void FShaderCooker::OnShutdownCookWorker()
{
	if (Cooker.IsCoordinatorCookOnTheFly())
	{
		OnShutdownCookOnTheFly();
	}
	OnShutdownCookByTheBook();
}

void FShaderCooker::AddPollables()
{
	using FPollable = FCookInternalsAccess::FPollable;
	FCookInternalsAccess::AddPollable(Cooker, new FPollable(TEXT("ShaderCompilingManager"), 60.f, 5.f, [this](FTickStackData& StackData)
	{
		TickShaderCompilingManager(Cooker, StackData);
	}));
	if (Cooker.IsCookOnTheFlyMode())
	{
		RecompileRequestsPollable = new FPollable(TEXT("RecompileShaderRequests"), FPollable::EManualTrigger(),
			[this](FTickStackData& StackData) { TickRecompileShaderRequestsPrivate(StackData); });
		FCookInternalsAccess::AddPollable(Cooker, RecompileRequestsPollable);
	}
	// Releases the RHI resources of shaders and shader maps, and deletes pending cleanup objects.
	FCookInternalsAccess::AddPollable(Cooker, new FPollable(TEXT("FlushRenderingCommands"), 60.f, 5.f, [](FTickStackData&)
	{
		UE_SCOPED_COOKTIMER_AND_DURATION(CookByTheBook_TickCommandletStats, DetailedCookStats::TickLoopFlushRenderingCommandsTimeSec);
		FlushRenderingCommands();
	}));
}

void FShaderCooker::OnStartCookOnTheFly()
{
	GetShaderCookHost().SkipShaderCompilation(bDisableShaderCompilationDuringCookOnTheFly);
	GetShaderCookHost().SetAllowForIncompleteShaderMaps(bAllowIncompleteShaderMapsDuringCookOnTheFly);
}

#if WITH_COTF
static bool RecompileShaders(FShaderCooker& ShaderCooker, ICookOnTheFlyClientConnection& Connection, const FCookOnTheFlyRequest& Request)
{
	FCookDirector& Cooker = ShaderCooker.Cooker;
	FCookOnTheFlyResponse Response(Request);

	if (!Connection.GetTargetPlatform())
	{
		UE_LOGF(LogCook, Warning, "RecompileShadersRequest from editor client");
		Response.SetStatus(ECookOnTheFlyMessageStatus::Error);
	}
	else
	{
		const FString PlatformName = Connection.GetTargetPlatform()->PlatformName();
		const TUniquePtr<IShaderRecompileRequest> RecompileRequest = GetShaderCookHost().ReadShaderRecompileRequest(PlatformName, *Request.ReadBody());

		FEventRef RecompileCompletedEvent;
		bool bRequestCancelled = false;
		FRecompileShaderCompletedCallback RecompileCompleted = [&RecompileCompletedEvent, &bRequestCancelled](bool bCancelled)
		{
			bRequestCancelled = bCancelled;
			RecompileCompletedEvent->Trigger();
		};

		// The callback captures this thread's stack, so the request must either be queued and waited on, or never queued at all.
		bool bRequestQueued = false;
		{
			FScopeLock AcceptLock(&ShaderCooker.RecompileRequestsAcceptLock);
			if (RecompileRequest && ShaderCooker.bAcceptingRecompileRequests)
			{
				FCookInternalsAccess::GetPackageTracker(Cooker).RecompileRequests.Enqueue({ RecompileRequest.Get(), PlatformName, MoveTemp(RecompileCompleted) });
				bRequestQueued = true;
			}
		}

		if (bRequestQueued)
		{
			ShaderCooker.RecompileRequestsPollable->Trigger(Cooker);
			RecompileCompletedEvent->Wait();
		}
		else
		{
			bRequestCancelled = true;
		}

		if (bRequestCancelled)
		{
			UE_LOGF(LogCook, Display, "RecompileShaders request cancelled because the cook on the fly server is shutting down or clearing its cooked data");
			Response.SetStatus(ECookOnTheFlyMessageStatus::Error);
		}
		else
		{
			RecompileRequest->WriteResult(*Response.WriteBody());
		}
	}
	return Connection.SendMessage(Response);
}
#endif

void FShaderCooker::OnCookOnTheFlyNetworkServerCreated()
{
#if WITH_COTF
	FCookInternalsAccess::GetCookOnTheFlyNetworkServer(Cooker).OnRequest(ECookOnTheFlyMessage::RecompileShaders).BindLambda(
		[this](ICookOnTheFlyClientConnection& Connection, const FCookOnTheFlyRequest& Request)
		{
			return RecompileShaders(*this, Connection, Request);
		});
#endif
}

void FShaderCooker::OnBeginCookOnTheFly(FBeginCookContext& BeginContext)
{
	UE_LOGF(LogCook, Display, "Initializing shaders for cook-on-the-fly");
	SaveGlobalShaderMapFiles(BeginContext.TargetPlatforms, /*bChangedOnly*/ false);
}

void FShaderCooker::OnStopCookOnTheFlyRequests()
{
	CancelPendingRecompileRequests(/*bInStopAcceptingNewRequests*/ true);
}

void FShaderCooker::OnShutdownCookOnTheFly()
{
	if (bDisableShaderCompilationDuringCookOnTheFly)
	{
		GetShaderCookHost().SkipShaderCompilation(false);
	}
	if (bAllowIncompleteShaderMapsDuringCookOnTheFly)
	{
		GetShaderCookHost().SetAllowForIncompleteShaderMaps(false);
	}
}

// The cvars of a shader platform are those of the platform it is cooked for.
void FShaderCooker::RegisterPlatformCVarMappings(const ITargetPlatform* TargetPlatform)
{
	if (TargetPlatform == GetTargetPlatformManager()->GetRunningTargetPlatform())
	{
		return;
	}
	const FName PlatformName(*TargetPlatform->IniPlatformName());
	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	for (FName ShaderFormat : ShaderFormats)
	{
		ConsoleVariablePlatformMapping::RegisterShaderPlatformToPlatformMapping((int)ShaderFormatNameToShaderPlatform(ShaderFormat), PlatformName);
	}
}

// Stats are aggregated on the coordinator, so only the coordinator, or a single process cook, writes them.
void FShaderCooker::PrintDetailedCookStats()
{
	if (!Cooker.IsCookWorkerMode())
	{
		GetShaderCookHost().WriteShaderStats();
	}
}

void FShaderCooker::BeginPackageSave(FCookPackageSave& Save)
{
	// Both output modes record producers so an interrupted cook can later switch
	// modes without invalidating unrelated packages. Only Zen output stores descriptions.
	if (!IsUsingShaderCodeLibrary() || !Save.PackageWriter.GetCookCapabilities().bShaderMapDependencies)
	{
		return;
	}
	TArray<FName> ShaderFormats;
	Save.TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	Save.ShaderMapHashes.Emplace();
	BeginShaderLibraryCapture(Save.ArchiveCookContext, Save.PackageName, Save.TargetPlatform, ShaderFormats);
}

void FShaderCooker::EndPackageSave(FCookPackageSave& Save)
{
	if (!Save.ShaderMapHashes.IsSet())
	{
		return;
	}
	FShaderLibraryCaptureOutput Capture;
	if (TakeShaderLibraryCapture(Save.ArchiveCookContext, Capture))
	{
		check(Capture.PackageName == Save.PackageName);
		Save.ShaderMapHashes = GetShaderLibraryDescriptionMapHashes(Capture);
		if (IsZenShaderTarget(Save.TargetPlatform))
		{
			RemoveShaderLibraryDescription(Save.Attachments);
			// A package without shader maps commits no description.
			if (!Capture.Maps.IsEmpty())
			{
				Save.Attachments.Add({ FName(ShaderLibraryDescriptionAttachmentKey),
					SerializeShaderLibraryDescription(MoveTemp(Capture)), Artifact::Attachment });
			}
		}
	}
	else if (IsZenShaderTarget(Save.TargetPlatform))
	{
		// The save has no capture to commit. Set hashes are what tells ValidatePackageSave and
		// CommitPackageSave that a capture was taken: one without shader maps leaves no description.
		Save.ShaderMapHashes.Reset();
	}
}

bool FShaderCooker::ValidatePackageSave(const FCookPackageSave& Save)
{
	if (!IsZenShaderTarget(Save.TargetPlatform) || Save.ShaderMapHashes.IsSet())
	{
		return true;
	}
	UE_LOGF(LogCook, Error, "Successful save of %ls had no authoritative Zen shader capture",
		*Save.PackageName.ToString());
	return false;
}

void FShaderCooker::CommitPackageSave(FCookPackageSave& Save, bool bSuccessful)
{
	const bool bRecorded = Save.ShaderMapHashes.IsSet() && Save.PackageWriter.SetPackageShaderMapHashes(Save.PackageName,
		bSuccessful ? MoveTemp(Save.ShaderMapHashes.GetValue()) : TArray<FShaderHash>());
	if (!IsZenShaderTarget(Save.TargetPlatform))
	{
		return;
	}
	FZenShaderCookState::FTarget& ShaderState =
		FShaderLibraryCookArtifact::GetZenShaderCookState(Save.Cooker)->Targets.FindOrAdd(Save.TargetPlatform);
	FIoHash Expected;
	if (!bSuccessful)
	{
		RemoveShaderLibraryDescription(Save.Attachments);
	}
	else if (bRecorded)
	{
		const FCbObject* Description = FindShaderLibraryDescription(Save.Attachments);
		Expected = Description ? Description->GetHash() : GetNoShaderLibraryDescriptionHash();
	}
	RecordShaderLibrarySaveResult(ShaderState, Save.PackageName, Expected,
		bSuccessful && Save.ShaderMapHashes.IsSet() && !bRecorded);
}

void FShaderCooker::GetIncrementalAttachmentKeys(TArray<FUtf8StringView>& OutKeys) const
{
	if (IsUsingZenShaderOutput())
	{
		OutKeys.Add(ShaderLibraryDescriptionAttachmentKey);
	}
}

bool FShaderCooker::CanReuseCommittedPackage(const ITargetPlatform* TargetPlatform, FName PackageName,
	const FIncrementalCookAttachments& Attachments) const
{
	if (IsZenShaderDescriptionReusable(TargetPlatform, PackageName, Attachments))
	{
		return true;
	}
	UE_LOGF(LogCook, Display,
		"Recooking %ls for %ls because its committed shader description is missing or unconsumed",
		*PackageName.ToString(), *TargetPlatform->PlatformName());
	return false;
}

} // namespace UE::Cook

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "UObject/ArchiveCookContext.h"

static bool TestShaderCookDescription(FAutomationTestBase& Test)
{
	auto Descriptor = [](uint64 ShaderHash, uint8 Byte)
	{
		FShaderLibraryResourceDescriptor Result;
		Result.ShaderHash.Hash = ShaderHash;
		uint8 Bytes[16];
		FMemory::Memset(Bytes, Byte, sizeof(Bytes));
		Result.RawHash = FIoHash::HashBuffer(Bytes, sizeof(Bytes));
		Result.UncompressedSize = 4;
		Result.CompressedSize = 4;
		Result.Frequency = SF_Vertex;
		return Result;
	};
	auto Map = [](const FString& LibraryName, uint64 MapHash,
		TArray<FShaderLibraryResourceDescriptor> Shaders)
	{
		FShaderLibraryCapturedMap Result;
		Result.LibraryName = LibraryName;
		Result.FormatName = FName(TEXT("PCD3D_SM6-PCD3D_SM6"));
		Result.ResourceHash.Hash = MapHash;
		Result.Shaders = MoveTemp(Shaders);
		return Result;
	};
	FShaderLibraryCaptureOutput Captured;
	Captured.PackageName = FName(TEXT("/Game/ZenCookDescriptionFixture"));
	Captured.Maps.Add(Map(TEXT("Lyra"), 200, {Descriptor(30, 0x31), Descriptor(10, 0x11)}));
	Captured.Maps.Add(Map(TEXT("Global"), 100, {Descriptor(20, 0x21)}));
	const FShaderLibraryCapturedMap DuplicateContribution = Captured.Maps[0];
	Captured.Maps.Add(DuplicateContribution); // Repeated identical contribution is one published row.
	const FCbObject Encoded = UE::Cook::SerializeShaderLibraryDescription(FShaderLibraryCaptureOutput(Captured));
	FShaderLibraryCaptureOutput Reordered = Captured;
	Reordered.Maps.Swap(0, 1);
	Test.TestTrue(TEXT("Description hash is canonical across map arrival order"),
		Encoded.GetHash() == UE::Cook::SerializeShaderLibraryDescription(MoveTemp(Reordered)).GetHash());
	FShaderLibraryCaptureOutput Parsed;
	if (!Test.TestTrue(TEXT("Production description parser accepts producer output"),
		UE::Cook::ParseShaderLibraryDescription(Encoded, Parsed)))
	{
		return false;
	}
	Test.TestTrue(TEXT("Package identity roundtrips"), Parsed.PackageName == Captured.PackageName);
	Test.TestEqual(TEXT("Duplicate identical map contribution is canonicalized"), Parsed.Maps.Num(), 2);
	if (Parsed.Maps.Num() == 2)
	{
		Test.TestTrue(TEXT("First canonical map is Global"), Parsed.Maps[0].LibraryName == TEXT("Global"));
		Test.TestTrue(TEXT("Second canonical map is Lyra"), Parsed.Maps[1].LibraryName == TEXT("Lyra"));
		Test.TestEqual(TEXT("Semantic shader slot order is not sorted by hash"), Parsed.Maps[1].Shaders[0].ShaderHash.Hash, uint64(30));
		Test.TestEqual(TEXT("Second semantic shader slot follows first"), Parsed.Maps[1].Shaders[1].ShaderHash.Hash, uint64(10));
		Test.TestTrue(TEXT("Selected original resource identity roundtrips"),
			Parsed.Maps[1].Shaders[0].RawHash == Captured.Maps[0].Shaders[0].RawHash);
	}
	Test.TestEqual(TEXT("Map hash projection uses canonical unique rows"),
		UE::Cook::GetShaderLibraryDescriptionMapHashes(Parsed).Num(), 2);
	FShaderLibraryCaptureOutput ChangedRaw = Parsed;
	ChangedRaw.Maps[1].Shaders[0].RawHash = Descriptor(30, 0x41).RawHash;
	const FCbObject ChangedRawDescription = UE::Cook::SerializeShaderLibraryDescription(FShaderLibraryCaptureOutput(ChangedRaw));
	Test.TestTrue(TEXT("Same logical map and shader hashes detect changed original resource bytes"),
		ChangedRawDescription.GetHash() != Encoded.GetHash());
	FShaderLibraryCaptureOutput ParsedChangedRaw;
	if (Test.TestTrue(TEXT("Byte-only changed description parses"),
		UE::Cook::ParseShaderLibraryDescription(ChangedRawDescription, ParsedChangedRaw)))
	{
		Test.TestEqual(TEXT("Byte-only edit keeps the logical map identity"),
			ParsedChangedRaw.Maps[1].ResourceHash.Hash, Parsed.Maps[1].ResourceHash.Hash);
		Test.TestTrue(TEXT("Byte-only edit retains its exact selected RawHash"),
			ParsedChangedRaw.Maps[1].Shaders[0].RawHash == ChangedRaw.Maps[1].Shaders[0].RawHash);
	}
	const FIoHash NoDescriptionHash = UE::Cook::GetNoShaderLibraryDescriptionHash();
	Test.TestTrue(TEXT("No-description identity is distinct from a description's"),
		!NoDescriptionHash.IsZero() && NoDescriptionHash != Encoded.GetHash());
	{
		FCbWriter Op;
		Op.BeginObject();
		Op.AddBinaryAttachment("description", Encoded.GetHash());
		Op.AddObject("inlinedescription", Encoded);
		Op.EndObject();
		const FCbObject OpObject = Op.Save().AsObject();
		Test.TestTrue(TEXT("Op without the field commits the no-description identity"),
			UE::Cook::GetCommittedShaderLibraryDescriptionHash(OpObject["absent"]) == NoDescriptionHash);
		Test.TestTrue(TEXT("Attachment in an op commits the description it names"),
			UE::Cook::GetCommittedShaderLibraryDescriptionHash(OpObject["description"]) == Encoded.GetHash());
		Test.TestTrue(TEXT("Field that is not an attachment commits nothing"),
			UE::Cook::GetCommittedShaderLibraryDescriptionHash(OpObject["inlinedescription"]).IsZero());
	}
	FCbWriter InvalidVersion;
	InvalidVersion.BeginObject();
	InvalidVersion << "version" << uint32(99);
	InvalidVersion << "package" << Captured.PackageName.ToString();
	InvalidVersion.BeginArray("maps"); InvalidVersion.EndArray();
	InvalidVersion.EndObject();
	Test.TestFalse(TEXT("Unsupported description schema is rejected"),
		UE::Cook::ParseShaderLibraryDescription(InvalidVersion.Save().AsObject(), Parsed));

	// The begin/take handoff is keyed by the actual cook context and clears on take.
	ITargetPlatform* Platform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	if (!Test.TestTrue(TEXT("Running target platform is required for capture lifecycle checks"), Platform != nullptr))
	{
		return false;
	}
	FArchiveCookContext Context(nullptr, UE::Cook::ECookType::ByTheBook,
		UE::Cook::ECookingDLC::No, Platform, nullptr);
	TArray<FName> Formats = {FName(TEXT("PCD3D_SM6"))};
	BeginShaderLibraryCapture(&Context, Captured.PackageName, Platform, Formats);
	FShaderLibraryCaptureOutput EmptyCapture;
	Test.TestTrue(TEXT("Registered first-save capture can be taken"), TakeShaderLibraryCapture(&Context, EmptyCapture));
	Test.TestTrue(TEXT("Empty but registered capture preserves package identity"), EmptyCapture.PackageName == Captured.PackageName);
	Test.TestEqual(TEXT("No contribution remains explicitly empty"), EmptyCapture.Maps.Num(), 0);
	Test.TestFalse(TEXT("Capture is removed by the first take"), TakeShaderLibraryCapture(&Context, EmptyCapture));
	return true;
}


static bool TestRetainedShaderConsumption(FAutomationTestBase& Test)
{
	using namespace UE::Cook;
	const FName PackageName(TEXT("/Game/RetainedShaderProducer"));
	FShaderHash MapHash;
	MapHash.Hash = 123;
	const uint8 OldByte = 1, NewByte = 2;
	const FIoHash PublishedHash = FIoHash::HashBuffer(&OldByte, sizeof(OldByte));
	const FIoHash ChangedHash = FIoHash::HashBuffer(&NewByte, sizeof(NewByte));
	FZenShaderCookState::FTarget State;
	RecordShaderLibrarySaveResult(State, PackageName, FIoHash(), true);
	Test.TestTrue(TEXT("Diagnostic save explicitly retains the committed output"),
		State.PackagesRetainedByWriter.Contains(PackageName));
	Test.TestFalse(TEXT("Diagnostic capture is not accepted as written"),
		State.AcceptedPackageDescriptions.Contains(PackageName));
	RecordShaderLibrarySaveResult(State, PackageName, PublishedHash, false);
	Test.TestFalse(TEXT("Writing retry clears the retained-output state"),
		State.PackagesRetainedByWriter.Contains(PackageName));
	Test.TestTrue(TEXT("Writing retry records its accepted description"),
		State.AcceptedPackageDescriptions.FindRef(PackageName) == PublishedHash);
	RecordShaderLibrarySaveResult(State, PackageName, FIoHash(), true);
	Test.TestFalse(TEXT("Later diagnostic save clears the prior accepted description"),
		State.AcceptedPackageDescriptions.Contains(PackageName));
	RecordShaderLibrarySaveResult(State, PackageName, FIoHash(), false);
	Test.TestFalse(TEXT("Failure or missing capture clears the retained-output state"),
		State.PackagesRetainedByWriter.Contains(PackageName));
	Test.TestFalse(TEXT("Missing capture is not an accepted save"),
		State.AcceptedPackageDescriptions.Contains(PackageName));
	// No description/body requests should be issued for an unreferenced package.
	State.Client = MakeUnique<UE::FZenStoreHttpClient>(TEXT("127.0.0.1"), 1);
	FZenShaderLibraryOutput Output;
	Output.LibraryName = TEXT("RetainedLibrary");
	Output.FormatName = FName(TEXT("PCD3D_SM6-PCD3D_SM6"));
	const FString Key = MakeZenShaderLibraryOpKey(Output.LibraryName, Output.FormatName);
	State.PublishedConsumed.FindOrAdd(Key).Add(PackageName, PublishedHash);
	State.PackageReferences.Add(PackageName, {});
	Output.Reusable.Metadata.GetShaderMapAssetAssociations().FindOrAddAsset(PackageName, MapHash);

	const FIoHash NoDescriptionHash = GetNoShaderLibraryDescriptionHash();
	const auto Resolve = [&](const FIoHash& CommittedHash, bool bExpectNoDescription = false)
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.BeginArray("entries");
		Writer.BeginObject();
		Writer << "key" << PackageName.ToString().ToLower();
		// A package that committed no shader maps has no description field.
		if (!CommittedHash.IsZero() && CommittedHash != NoDescriptionHash)
		{
			Writer.AddBinaryAttachment(ShaderLibraryDescriptionAttachmentKey, CommittedHash);
		}
		Writer.EndObject();
		Writer.BeginObject();
		Writer << "key" << "endcook";
		Writer.AddBinaryAttachment(ShaderLibraryDescriptionAttachmentKey, CommittedHash);
		Writer.EndObject();
		Writer.EndArray();
		Writer.EndObject();
		State.PublishedSnapshot = Writer.Save().AsObject();
		State.bCommittedDescriptionsLoaded = false;
		Output.ConsumedPackageRecords.Reset();
		FString Error;
		Test.TestTrue(TEXT("Retained publication resolves"), ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, Error));
		if (!Error.IsEmpty()) { Test.AddError(Error); }
		if (bExpectNoDescription)
		{
			Test.TestTrue(TEXT("Package without shader maps has no stored capture"), State.CommittedDescriptions.IsEmpty());
			Test.TestTrue(TEXT("Op without a description commits the no-description identity"),
				State.CommittedDescriptionHashes.FindRef(PackageName) == CommittedHash);
			Test.TestTrue(TEXT("Package without shader maps is not a consumed input"), Output.ConsumedPackageRecords.IsEmpty());
		}
		else
		{
			Test.TestTrue(TEXT("No retained description was fetched"), State.CommittedDescriptions.IsEmpty());
		}
	};
	Resolve(PublishedHash);
	Test.TestTrue(TEXT("Partial cook preserves the consumed version needed by the next cook"),
		Output.ConsumedPackageRecords.FindRef(PackageName) == PublishedHash);
	Test.TestTrue(TEXT("Unreferenced package adds no runtime membership"), Output.RequiredRuntimeMaps.IsEmpty());
	State.PublishedConsumed.FindChecked(Key) = Output.ConsumedPackageRecords;
	Resolve(PublishedHash);
	Test.TestTrue(TEXT("Repeated partial cooks preserve the same version"),
		Output.ConsumedPackageRecords.FindRef(PackageName) == PublishedHash);

	State.PackageReferences.FindChecked(PackageName) = {EPackageReferenceType::Cook, true};
	ApplyShaderLibraryCommitResult(State, PackageName, ECookResult::NotAttempted);
	Test.TestTrue(TEXT("Build-only commit is not a required shader reference"),
		State.PackageReferences.FindChecked(PackageName).Type == EPackageReferenceType::Unreferenced);
	Test.TestFalse(TEXT("Build-only commit has no current accepted shader save"),
		State.PackageReferences.FindChecked(PackageName).bCurrent);
	Test.TestFalse(TEXT("Build-only commit is not a failed shader save"), State.FailedCurrentPackages.Contains(PackageName));
	Resolve(PublishedHash);
	Test.TestTrue(TEXT("Skipped build-only input preserves a surviving committed shader identity"),
		Output.ConsumedPackageRecords.FindRef(PackageName) == PublishedHash);
	Resolve(FIoHash());
	Test.TestTrue(TEXT("Build-only empty op replacement drops the previous consumed identity"), Output.ConsumedPackageRecords.IsEmpty());
	State.PublishedConsumed.FindChecked(Key).Reset();
	Resolve(FIoHash());
	Test.TestTrue(TEXT("New build-only empty op is not required to provide a shader description"), Output.ConsumedPackageRecords.IsEmpty());
	State.PublishedConsumed.FindChecked(Key).Add(PackageName, PublishedHash);

	Resolve(ChangedHash);
	Test.TestTrue(TEXT("Newer but unincorporated description is not certified"), Output.ConsumedPackageRecords.IsEmpty());
	Resolve(FIoHash());
	Test.TestTrue(TEXT("Missing description is not certified"), Output.ConsumedPackageRecords.IsEmpty());
	ApplyShaderLibraryCommitResult(State, PackageName, ECookResult::Failed);
	Test.TestTrue(TEXT("Actual failed shader save remains rejected"), State.FailedCurrentPackages.Contains(PackageName));
	Resolve(PublishedHash);
	Test.TestTrue(TEXT("Failed replacement does not retain consumption"), Output.ConsumedPackageRecords.IsEmpty());
	State.FailedCurrentPackages.Reset();
	State.PackageReferences.FindChecked(PackageName).bCurrent = true;
	Resolve(PublishedHash);
	Test.TestTrue(TEXT("Current replacement must use the accepted-save path"), Output.ConsumedPackageRecords.IsEmpty());
	State.PackageReferences.FindChecked(PackageName).bCurrent = false;
	State.PackageReferences.Remove(PackageName);
	Resolve(PublishedHash);
	Test.TestTrue(TEXT("Removed package does not retain consumption"), Output.ConsumedPackageRecords.IsEmpty());
	State.PackageReferences.Add(PackageName, {});
	Output.Reusable.Metadata.GetShaderMapAssetAssociations().RemoveAsset(PackageName);
	Resolve(PublishedHash);
	Test.TestTrue(TEXT("Pruned contribution does not retain consumption"), Output.ConsumedPackageRecords.IsEmpty());

	State.PackageReferences.FindChecked(PackageName) = {EPackageReferenceType::Stage, false};
	Resolve(NoDescriptionHash, true);
	Test.TestTrue(TEXT("Retained package that lost its shader maps adds no runtime maps"), Output.RequiredRuntimeMaps.IsEmpty());
	State.PackageReferences.FindChecked(PackageName).Type = EPackageReferenceType::Cook;
	Resolve(NoDescriptionHash, true);
	State.PublishedConsumed.FindChecked(Key).Reset();
	Resolve(NoDescriptionHash, true);
	Test.TestTrue(TEXT("New package without shader maps does not become a library contributor"), Output.ConsumedPackageRecords.IsEmpty());
	State.PublishedConsumed.FindChecked(Key).Add(PackageName, PublishedHash);
	State.PackageReferences.FindChecked(PackageName).Type = EPackageReferenceType::Stage;
	State.PackageReferences.FindChecked(PackageName).bCurrent = true;
	State.AcceptedPackageDescriptions.Add(PackageName, NoDescriptionHash);
	Resolve(NoDescriptionHash, true);
	State.PackageReferences.FindChecked(PackageName) = {EPackageReferenceType::Cook, true};
	ApplyShaderLibraryCommitResult(State, PackageName, ECookResult::Succeeded);
	Test.TestTrue(TEXT("Succeeded cook-only demotion remains a required shader reference"),
		State.PackageReferences.FindChecked(PackageName).Type == EPackageReferenceType::Cook
		&& State.PackageReferences.FindChecked(PackageName).bCurrent);
	Resolve(NoDescriptionHash, true);
	Test.TestTrue(TEXT("Succeeded cook-only demotion adds no runtime shader maps"), Output.RequiredRuntimeMaps.IsEmpty());
	State.AcceptedPackageDescriptions.Remove(PackageName);
	State.bCommittedDescriptionsLoaded = false;
	FString MissingCookRecordError;
	Test.TestFalse(TEXT("Succeeded cook-only demotion still requires an accepted shader record"),
		LoadCommittedShaderDescriptions(State, MissingCookRecordError));
	State.AcceptedPackageDescriptions.Add(PackageName, NoDescriptionHash);
	State.FailedCurrentPackages.Add(PackageName);
	State.bCommittedDescriptionsLoaded = false;
	Output.ConsumedPackageRecords.Reset();
	FString FailedSaveError;
	Test.TestFalse(TEXT("Failed save that lost its shader maps is rejected"),
		ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, FailedSaveError));
	Test.TestTrue(TEXT("Failed save has no stored capture"), State.CommittedDescriptions.IsEmpty());
	Test.TestTrue(TEXT("Failed save does not retain consumption"), Output.ConsumedPackageRecords.IsEmpty());
	State.FailedCurrentPackages.Reset();

	// Projected records must still prove that the current accepted save reached the oplog.
	State.PackageReferences.FindChecked(PackageName) = {EPackageReferenceType::Stage, true};
	State.AcceptedPackageDescriptions.Add(PackageName, ChangedHash);
	State.bCommittedDescriptionsLoaded = false;
	FString Error;
	Test.TestFalse(TEXT("Projected record rejects a mismatching accepted save"), LoadCommittedShaderDescriptions(State, Error));
	Test.TestTrue(TEXT("Mismatch identifies the accepted-save failure"), Error.Contains(TEXT("differs from accepted save")));
	State.PublishedSnapshot = FCbObject();
	State.bCommittedDescriptionsLoaded = false;
	Error.Reset();
	Test.TestFalse(TEXT("Absent projected record rejects a current save"), LoadCommittedShaderDescriptions(State, Error));
	Test.TestTrue(TEXT("Absent record identifies missing commitment"), Error.Contains(TEXT("no matching accepted shader record")));
	return true;
}

static bool TestAvailableShaderDescriptions(FAutomationTestBase& Test)
{
	using namespace UE::Cook;
	const FName Package(TEXT("/Game/AvailableShaderProducer"));
	FShaderLibraryCaptureOutput Capture;
	Capture.PackageName = Package;
	FShaderLibraryCapturedMap& Map = Capture.Maps.AddDefaulted_GetRef();
	Map.LibraryName = TEXT("AvailableLibrary");
	Map.FormatName = FName(TEXT("PCD3D_SM6-PCD3D_SM6"));
	Map.ResourceHash.Hash = 123;
	for (uint64 Hash : {uint64(30), uint64(10)})
	{
		FShaderLibraryResourceDescriptor& Shader = Map.Shaders.AddDefaulted_GetRef();
		Shader.ShaderHash.Hash = Hash;
		Shader.RawHash = FIoHash::HashBuffer(&Hash, sizeof(Hash));
		Shader.CompressedSize = Shader.UncompressedSize = 4;
		Shader.Frequency = SF_Vertex;
	}
	const FCbObject Encoded = SerializeShaderLibraryDescription(FShaderLibraryCaptureOutput(Capture));
	const FIoHash Hash = Encoded.GetHash();
	FShaderLibraryCaptureOutput Parsed;
	if (!Test.TestTrue(TEXT("Available: candidate is a valid parsed description"), ParseShaderLibraryDescription(Encoded, Parsed)))
	{
		return false;
	}
	const FIoHash NoDescriptionHash = GetNoShaderLibraryDescriptionHash();
	Test.AddExpectedMessagePlain(TEXT("Zen project 'UnavailableShaderDescriptionFixture' creation FAILED:"),
		ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	const auto MakeUnavailableClient = [&Test]()
	{
		auto Client = MakeUnique<UE::FZenStoreHttpClient>(TEXT("127.0.0.1"), 1);
		// Establish the request paths even though the endpoint is unavailable. A bare client has no RPC route.
		Test.TestFalse(TEXT("Available: fixture endpoint is unavailable"),
			Client->TryCreateProject(TEXT("UnavailableShaderDescriptionFixture"), TEXT(""), TEXT("Fixture"),
				TEXT(""), TEXT(""), TEXT(""), TEXT("")));
		return Client;
	};
	FZenShaderCookState::FTarget State;
	State.Client = MakeUnavailableClient();
	FZenShaderLibraryOutput Output;
	Output.LibraryName = Map.LibraryName;
	Output.FormatName = Map.FormatName;
	const FString Key = MakeZenShaderLibraryOpKey(Output.LibraryName, Output.FormatName);
	FSerializedShaderArchive& Archive = Output.Reusable.Metadata;
	for (const FShaderLibraryResourceDescriptor& Shader : Map.Shaders)
	{
		int32 Index = INDEX_NONE;
		Archive.FindOrAddShader(Shader.ShaderHash, Index);
	}
	Archive.ShaderMapHashes.Add(Map.ResourceHash);
	Archive.ShaderMapHashTable.Add(GetTypeHash(Map.ResourceHash), 0);
	FShaderMapEntry& Entry = Archive.ShaderMapEntries.AddDefaulted_GetRef();
	Entry.ShaderIndicesOffset = 0;
	Entry.NumShaders = 2;
	Archive.ShaderIndices = {0, 1};
	Archive.GetShaderMapAssetAssociations().FindOrAddAsset(Package, Map.ResourceHash);
	Archive.Finalize();
	State.PublishedConsumed.FindOrAdd(Key).Add(Package, Hash);
	const auto Prepare = [&](EPackageReferenceType Type, bool bCurrent, const FIoHash& CommittedHash)
	{
		State.PackageReferences.Reset();
		State.PackageReferences.Add(Package, {Type, bCurrent});
		State.AcceptedPackageDescriptions.Reset();
		if (bCurrent) { State.AcceptedPackageDescriptions.Add(Package, CommittedHash); }
		State.FailedCurrentPackages.Reset();
		State.AvailableDescriptions.Reset();
		State.AvailableDescriptions.Add(Package, {Hash, FShaderLibraryCaptureOutput(Parsed)});
		State.bCommittedDescriptionsLoaded = false;
		Output.RequiredRuntimeMaps.Reset();
		Output.ConsumedPackageRecords.Reset();
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.BeginArray("entries");
		Writer.BeginObject();
		Writer << "key" << Package.ToString().ToLower();
		if (!CommittedHash.IsZero() && CommittedHash != NoDescriptionHash) { Writer.AddBinaryAttachment(ShaderLibraryDescriptionAttachmentKey, CommittedHash); }
		Writer.EndObject(); Writer.EndArray(); Writer.EndObject();
		State.PublishedSnapshot = Writer.Save().AsObject();
	};
	// Both reference transitions and a same-description current save retain the full membership guard.
	for (EPackageReferenceType Type : {EPackageReferenceType::Stage, EPackageReferenceType::Cook, EPackageReferenceType::Stage})
	{
		for (bool bCurrent : {false, true})
		{
			Prepare(Type, bCurrent, Hash);
			const FShaderLibraryCapturedMap* OriginalMaps = State.AvailableDescriptions.FindChecked(Package).Capture.Maps.GetData();
			FString Error;
			Test.TestTrue(TEXT("Available: exact retained/current body resolves without HTTP"), ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, Error));
			Test.TestTrue(TEXT("Available: consumed candidate is removed"), State.AvailableDescriptions.IsEmpty());
			Test.TestEqual(TEXT("Available: runtime requirement follows reference type"), Output.RequiredRuntimeMaps.Num(), Type == EPackageReferenceType::Stage ? 1 : 0);
			Test.TestTrue(TEXT("Available: exact description is consumed"), Output.ConsumedPackageRecords.FindRef(Package) == Hash);
			if (const FShaderLibraryCaptureOutput* Committed = State.CommittedDescriptions.Find(Package))
			{
				Test.TestTrue(TEXT("Available: parsed map storage is moved, not copied"), Committed->Maps.GetData() == OriginalMaps);
				Test.TestEqual(TEXT("Available: capture preserves original spelling"), Committed->PackageName.ToString(), Package.ToString());
			}
			else { Test.AddError(TEXT("Available: committed description missing")); }
			for (const auto& Pair : Output.ConsumedPackageRecords)
			{
				Test.TestEqual(TEXT("Available: consumed key remains normalized"), Pair.Key.ToString(), Package.ToString().ToLower());
			}
		}
	}
	const FName PeerPackage(TEXT("/Game/AvailableShaderPeer"));
	FShaderLibraryCaptureOutput PeerCapture = Parsed;
	PeerCapture.PackageName = PeerPackage;
	const FIoHash PeerHash = SerializeShaderLibraryDescription(FShaderLibraryCaptureOutput(PeerCapture)).GetHash();
	Archive.GetShaderMapAssetAssociations().FindOrAddAsset(PeerPackage, Map.ResourceHash);
	for (bool bRemoveFirstOwner : {false, true})
	{
		Prepare(EPackageReferenceType::Stage, false, Hash);
		State.PackageReferences.Add(PeerPackage, {EPackageReferenceType::Stage, false});
		State.AvailableDescriptions.Add(PeerPackage, {PeerHash, FShaderLibraryCaptureOutput(PeerCapture)});
		if (bRemoveFirstOwner) { State.PackageReferences.Remove(Package); }
		FCbWriter Writer;
		Writer.BeginObject(); Writer.BeginArray("entries");
		for (FName Owner : {Package, PeerPackage})
		{
			Writer.BeginObject();
			Writer << "key" << Owner.ToString().ToLower();
			Writer.AddBinaryAttachment(ShaderLibraryDescriptionAttachmentKey, Owner == Package ? Hash : PeerHash);
			Writer.EndObject();
		}
		Writer.EndArray(); Writer.EndObject();
		State.PublishedSnapshot = Writer.Save().AsObject();
		FString Error;
		Test.TestTrue(TEXT("Available: shared map survives removal of one owner"), ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, Error));
		Test.TestEqual(TEXT("Available: shared runtime membership retains each referenced contribution"),
			Output.RequiredRuntimeMaps.Num(), bRemoveFirstOwner ? 1 : 2);
		Test.TestTrue(TEXT("Available: remaining owner still requires the shared map"), Output.RequiredRuntimeMaps.Contains(Map.ResourceHash));
		Test.TestEqual(TEXT("Available: only referenced owners are consumed"), Output.ConsumedPackageRecords.Num(), bRemoveFirstOwner ? 1 : 2);
	}
	Prepare(EPackageReferenceType::Stage, false, Hash);
	Archive.ShaderIndices.Swap(0, 1);
	FString Error;
	Test.TestFalse(TEXT("Available: reuse does not bypass ordered membership"), ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, Error));
	Test.TestTrue(TEXT("Available: ordered membership reports the failure"), Error.Contains(TEXT("different ordered shader members")));
	Archive.ShaderIndices.Swap(0, 1);
	for (bool bRemove : {false, true})
	{
		Prepare(EPackageReferenceType::Unreferenced, false, Hash);
		if (bRemove) { State.PackageReferences.Reset(); }
		Error.Reset();
		Test.TestTrue(TEXT("Available: removed/unreferenced package resolves"), ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, Error));
		Test.TestTrue(TEXT("Available: no resurrected description or runtime maps"), State.CommittedDescriptions.IsEmpty() && Output.RequiredRuntimeMaps.IsEmpty());
		Test.TestEqual(TEXT("Available: unneeded candidate remains provisional"), State.AvailableDescriptions.Num(), 1);
	}
	Prepare(EPackageReferenceType::Stage, true, NoDescriptionHash);
	Error.Reset();
	Test.TestTrue(TEXT("Available: package that lost its shader maps resolves without a description"), ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, Error));
	Test.TestTrue(TEXT("Available: package that lost its shader maps leaves the consumed records"), Output.ConsumedPackageRecords.IsEmpty() && Output.RequiredRuntimeMaps.IsEmpty());
	for (int32 Failure = 0; Failure < 5; ++Failure)
	{
		Prepare(EPackageReferenceType::Stage, true, Failure == 1 ? FIoHash() : Hash);
		if (Failure == 0) { State.AcceptedPackageDescriptions[Package] = NoDescriptionHash; }
		if (Failure == 2) { State.FailedCurrentPackages.Add(Package); }
		if (Failure == 3) { State.AcceptedPackageDescriptions.Reset(); }
		if (Failure == 4) { State.PublishedSnapshot = FCbObject(); }
		Error.Reset();
		Test.TestFalse(TEXT("Available: candidate cannot rescue failed or mismatching commitment"), ResolveShaderLibraryMembership(State, Output.LibraryName, Output.FormatName, Output.Reusable,
			Output.RequiredRuntimeMaps, Output.ConsumedPackageRecords, Error));
		Test.TestEqual(TEXT("Available: only final accepted-record check can fail after moving candidate"),
			State.AvailableDescriptions.Num(), Failure == 3 ? 0 : 1);
	}
	// A candidate mismatch, wrong package identity or absent candidate must take the real fallback.
	for (int32 Fallback = 0; Fallback < 3; ++Fallback)
	{
		FShaderLibraryCaptureOutput Changed = Parsed;
		Changed.Maps[0].Shaders[0].RawHash = NoDescriptionHash;
		const FIoHash ChangedHash = SerializeShaderLibraryDescription(MoveTemp(Changed)).GetHash();
		Prepare(EPackageReferenceType::Stage, false, Fallback == 0 ? ChangedHash : Hash);
		if (Fallback == 1) { State.AvailableDescriptions[Package].Capture.PackageName = FName(TEXT("/Game/OtherProducer")); }
		if (Fallback == 2) { State.AvailableDescriptions.Reset(); }
		Error.Reset();
		Test.TestFalse(TEXT("Available: nonmatching candidate falls back to unreachable server"), LoadCommittedShaderDescriptions(State, Error));
		Test.TestTrue(TEXT("Available: fallback reports read failure"), Error.Contains(TEXT("Cannot read committed shader description")));
		Test.TestTrue(TEXT("Available: fallback did not install stale capture"), State.CommittedDescriptions.IsEmpty());
	}
	Prepare(EPackageReferenceType::Stage, false, Hash);
	FZenShaderCookState::FTarget OtherTarget;
	OtherTarget.Client = MakeUnavailableClient();
	OtherTarget.PackageReferences = State.PackageReferences;
	OtherTarget.PublishedSnapshot = State.PublishedSnapshot;
	Error.Reset();
	Test.TestFalse(TEXT("Available: another target cannot consume this target's candidate"), LoadCommittedShaderDescriptions(OtherTarget, Error));
	Test.TestTrue(TEXT("Available: another target uses its own fallback"), Error.Contains(TEXT("Cannot read committed shader description")));
	Test.TestEqual(TEXT("Available: peer read leaves original candidate untouched"), State.AvailableDescriptions.Num(), 1);
	return true;
}


static bool TestShaderPublicationInputs(FAutomationTestBase& Test)
{
	FShaderLibraryPublicationSource Source;
	Source.MetadataInputHash = FIoHash::HashBuffer("metadata", 8);
	FShaderHash A, B;
	A.Hash = 10;
	B.Hash = 20;
	TArray<FShaderHash> Maps{A, B};
	TMap<FName, FIoHash> Consumed;
	Consumed.Add(FName(TEXT("/Game/Producer")), FIoHash::HashBuffer("description", 11));
	TArray<FString> Destinations{TEXT("../../../Project/Content/ShaderArchive-Test")};
	const FIoHash Baseline = UE::Cook::HashShaderPublicationInputs(Source, Maps, Consumed, Destinations);
	Maps = {B, A, A};
	Test.TestTrue(TEXT("Runtime map duplicates and order do not change publication inputs"),
		UE::Cook::HashShaderPublicationInputs(Source, Maps, Consumed, Destinations) == Baseline);
	Maps = {A};
	Test.TestTrue(TEXT("Runtime membership changes publication inputs"),
		UE::Cook::HashShaderPublicationInputs(Source, Maps, Consumed, Destinations) != Baseline);
	Maps = {A, B};
	Destinations[0] += TEXT("-moved");
	Test.TestTrue(TEXT("Destination changes publication inputs"),
		UE::Cook::HashShaderPublicationInputs(Source, Maps, Consumed, Destinations) != Baseline);
	Destinations[0].LeftChopInline(6);
	Consumed.Remove(FName(TEXT("/Game/Producer")));
	Test.TestTrue(TEXT("Package leaving the consumed records changes publication inputs"),
		UE::Cook::HashShaderPublicationInputs(Source, Maps, Consumed, Destinations) != Baseline);
	return true;
}

static bool TestStartupShaderLibraryInputs(FAutomationTestBase& Test)
{
	const TArray<FUtf8String> Keys{FUtf8String(TEXT("ShaderLibrary-A")), FUtf8String(TEXT("ShaderLibrary-B"))};
	auto MakeResponse = [](FUtf8StringView Key, bool bRetired)
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.BeginObject("entry");
		Writer << "key" << Key;
		if (!bRetired)
		{
			Writer << "type" << "ShaderLibrary";
			Writer << "version" << uint32(1);
			Writer.AddBinaryAttachment("metadata", FIoHash::HashBuffer("metadata", 8));
			Writer.BeginObject("build");
			Writer << "recipe" << uint32(1);
			Writer << "inputs" << FIoHash::HashBuffer("inputs", 6);
			Writer.EndObject();
		}
		Writer.EndObject();
		Writer.EndObject();
		return Writer.Save().AsObject();
	};
	const FCbObject Live = MakeResponse(Keys[0], false);
	const FCbObject Retired = MakeResponse(Keys[1], true);
	TArray<TIoStatusOr<FCbObject>> Responses{Live, Retired};
	TArray<FCbObjectView> Ops;
	Test.TestTrue(TEXT("Complete startup responses bypass the full snapshot"),
		UE::Cook::TryGetPublishedShaderLibraryOps(Responses, Keys, Ops));
	Test.TestEqual(TEXT("Startup responses retain all requested formats"), Ops.Num(), Keys.Num());
	if (Ops.Num() == Keys.Num())
	{
		Test.TestTrue(TEXT("Live response retains complete publication metadata and fingerprints"),
			Ops[0].GetHash() == Live["entry"].AsObjectView().GetHash());
		Test.TestTrue(TEXT("Retirement is a present key-only record, not a failed lookup"),
			Ops[1].GetHash() == Retired["entry"].AsObjectView().GetHash());
	}
	for (int32 Failure = 0; Failure < 7; ++Failure)
	{
		Test.PushContext(FString::Printf(TEXT("IncompleteResponse%d"), Failure));
		Responses = {Live, Retired};
		switch (Failure)
		{
		case 0: Responses.RemoveAt(1); break;
		case 1: Responses[1] = FIoStatus(EIoErrorCode::NotFound); break;
		case 2: Responses[1] = FIoStatus(EIoErrorCode::HttpReadError); break;
		case 3:
		case 4:
		case 5:
			{
				FCbWriter Writer;
				Writer.BeginObject();
				// Empty oplog response, non-object entry, or object without a key.
				if (Failure == 4) { Writer << "entry" << uint32(1); }
				if (Failure == 5) { Writer.BeginObject("entry"); Writer.EndObject(); }
				Writer.EndObject();
				Responses[1] = Writer.Save().AsObject();
				break;
			}
		case 6: Responses[1] = MakeResponse(UTF8TEXTVIEW("ShaderLibrary-Other"), false); break;
		}
		Ops = {Live["entry"].AsObjectView()};
		Test.TestFalse(TEXT("Inconclusive lookup requires the authoritative snapshot"),
			UE::Cook::TryGetPublishedShaderLibraryOps(Responses, Keys, Ops));
		Test.TestTrue(TEXT("No stale or partial response escapes on fallback"), Ops.IsEmpty());
		Test.PopContext();
	}
	// Presence is separate from validity: the common metadata parser must see malformed live records.
	FCbWriter Malformed;
	Malformed.BeginObject();
	Malformed.BeginObject("entry");
	Malformed << "key" << Keys[1];
	Malformed << "unexpected" << true;
	Malformed.EndObject();
	Malformed.EndObject();
	Responses = {Live, Malformed.Save().AsObject()};
	Test.TestTrue(TEXT("Malformed live op is passed to validation, not treated as absent"),
		UE::Cook::TryGetPublishedShaderLibraryOps(Responses, Keys, Ops));

	UE::Cook::FZenShaderCookState::FTarget State;
	TArray<FPackageStoreEntryResource> Entries;
	Entries.SetNum(2);
	Entries[0].PackageName = FName(TEXT("/Game/Producer"));
	Entries[0].ShaderMapHashes.AddDefaulted();
	Entries[1].PackageName = FName(TEXT("/Game/ShaderFree"));
	UE::Cook::CollectPublishedShaderPackagePresence(State, Entries);
	Test.TestEqual(TEXT("Only shader producers enter the presence set"), State.PackagesWithShaderMaps.Num(), 1);
	Test.TestTrue(TEXT("Producer identity comes from the writer entry"), State.PackagesWithShaderMaps.Contains(Entries[0].PackageName));
	Entries[0].ShaderMapHashes.Reset();
	UE::Cook::CollectPublishedShaderPackagePresence(State, Entries);
	Test.TestTrue(TEXT("Recollection clears old shader presence"), State.PackagesWithShaderMaps.IsEmpty());
	Entries[0].ShaderMapHashes.AddDefaulted();
	UE::Cook::CollectPublishedShaderPackagePresence(State, Entries);
	UE::Cook::CollectPublishedShaderPackagePresence(State, {});
	Test.TestTrue(TEXT("Empty writer leaves no shader presence"), State.PackagesWithShaderMaps.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShaderLibraryZenCookStateTest,
	"System.Editor.UnrealEd.Shaders.ZenCookState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FShaderLibraryZenCookStateTest::RunTest(const FString& Parameters)
{
	bool bOk = true;
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.BeginArray("entries");
		for (const ANSICHAR* Key : {"shaderlibrary-b", "/Game/Unrelated", "ShaderLibrary-A", "SHADERLIBRARY-A"})
		{
			Writer.BeginObject();
			Writer << "key" << Key;
			if (FCStringAnsi::Strcmp(Key, "SHADERLIBRARY-A") != 0) { Writer << "version" << uint32(1); }
			Writer.EndObject();
		}
		Writer.EndArray();
		Writer.EndObject();
		const FCbObject Snapshot = Writer.Save().AsObject();
		const TArray<FUtf8String> Keys = {FUtf8String(TEXT("ShaderLibrary-A")),
			FUtf8String(TEXT("ShaderLibrary-B")), FUtf8String(TEXT("ShaderLibrary-Missing"))};
		const TArray<FCbObjectView> Found = UE::Cook::FindPublishedShaderLibraryOps(Snapshot["entries"].AsArrayView(), Keys);
		TestEqual(TEXT("Lookup preserves requested format order and missing slots"), Found.Num(), Keys.Num());
		TestTrue(TEXT("Last case-insensitive match preserves key-only retirement"),
			Found[0]["key"].AsString() == UTF8TEXTVIEW("SHADERLIBRARY-A") && !Found[0]["version"].HasValue());
		TestEqual(TEXT("Lookup retains the complete other format op"), Found[1]["version"].AsUInt32(), uint32(1));
		TestFalse(TEXT("Absent library remains absent"), bool(Found[2]));
	}

	PushContext(TEXT("StartupInputs"));
	bOk &= TestStartupShaderLibraryInputs(*this);
	PopContext();
	PushContext(TEXT("PublicationInputs"));
	bOk &= TestShaderPublicationInputs(*this);
	PopContext();
	PushContext(TEXT("ShaderCookDescription"));
	bOk &= TestShaderCookDescription(*this);
	PopContext();
	PushContext(TEXT("RetainedShaderConsumption"));
	bOk &= TestRetainedShaderConsumption(*this);
	PopContext();
	PushContext(TEXT("AvailableShaderDescriptions"));
	bOk &= TestAvailableShaderDescriptions(*this);
	PopContext();
	return bOk;
}

#endif // WITH_DEV_AUTOMATION_TESTS
