// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IoStoreShaderLibraryProcessor.h"

#include "Async/ParallelFor.h"
#include "HAL/IConsoleManager.h"
#include "IO/IoStore.h"
#include "IoStoreUtilitiesCore.h"
#include "IoStoreWriter.h"
#include "IShaderRuntime.h"
#include "IShaderRuntimeMaterializer.h"
#include "Misc/ChunkDependencyInfo.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "RHIStrings.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/LargeMemoryReader.h"
#include "Serialization/LargeMemoryWriter.h"
#include "Serialization/MemoryReader.h"
#include "ShaderCodeArchive.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompilerCore.h"
#include "ShaderGroupDictionary.h"
#include "ShaderLibrary/DXIL/ShaderColumnLayoutDXIL.h"
#include "ShaderLibrary/DXIL/ShaderMaterializerBuilderDXIL.h"
#include "ShaderLibrary/DXIL/ShaderRuntimeGroupCompressionDXIL.h"
#include "ShaderLibrary/EditorShaderCodeArchive.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "ShaderLibrary/ShaderMaterializationTableRegistry.h"
#include "ShaderLibraryArchiveBuffer.h"
#include "ShaderLibraryMaterialization.h"
#include "ShaderRuntimeCommon.h"
#include "ShaderRuntimeRegistry.h"

#define IOSTORE_CPU_SCOPE(NAME) TRACE_CPUPROFILER_EVENT_SCOPE(IoStore##NAME);
#define IOSTORE_CPU_SCOPE_DATA(NAME, DATA) TRACE_CPUPROFILER_EVENT_SCOPE(IoStore##NAME);

namespace UE::IoStore::Private
{

static TAutoConsoleVariable<bool> CVarShaderRuntimeMaterializationEnabled(
	TEXT("r.ShaderRuntime.Materialization.Enabled"),
	false,
	TEXT("If true, enables de-materialization of io-store shaders for reduced shader sizes")
);

static TAutoConsoleVariable<bool> CVarShaderLibraryPakChunkOverride(
	TEXT("r.ShaderCodeLibrary.PakChunkOverride"),
	false,
	TEXT("If true, shader library chunks are re-assigned with their asset-associations during packaging. Disabled by default.")
);

static TAutoConsoleVariable<bool> CVarShaderLibraryPakChunkOverrideDumpDebugInfo(
	TEXT("r.ShaderCodeLibrary.PakChunkOverride.DumpDebugInfo"),
	true, // @lh-todo - Keep this debug information on initially until the chunk override has been tested enough
	TEXT("If true, dumps a debug file for each pakchunk with information what shaders have been moved to a different pakchunk.\n")
	TEXT("Also requires `r.ShaderCodeLibrary.PakChunkOverride=true` or command line argument `-OverrideShaderChunks`.")
);

static TAutoConsoleVariable<bool> CVarShaderLibraryUploadCanonicalTableArtifacts(
	TEXT("r.ShaderCodeLibrary.UploadCanonicalTableArtifacts"),
	true,
	TEXT("If true, uploads the canonical materialization table as a build artifact for later freezing.")
);

static TAutoConsoleVariable<bool> CVarShaderLibraryWriteLibraryAssignment(
	TEXT("r.ShaderCodeLibrary.WriteLibraryAssignment"),
	false,
	TEXT("If true, writes ShaderLibraryAssignment-<FormatAndPlatform>.json listing the shader maps and shaders each staged shader library ended up with,\n")
	TEXT("after chunk override, parent dedup and IAD promotion. Written to <CookedDir>/<Project>/Metadata/ChunkManifest. Not written for DLC containers.\n")
	TEXT("Can also be enabled with command line argument `-WriteShaderLibraryAssignment`.")
);

// 2: adds the shader groups of each library
static constexpr int32 ShaderLibraryAssignmentVersion = 2;

static TAutoConsoleVariable<float> CVarShaderLibraryFrozenCanonicalTableStaleRatio(
	TEXT("r.ShaderCodeLibrary.FrozenCanonicalTableStaleRatio"),
	1.5f,
	TEXT("The actual/ideal ratio threshold for which the canonical table is considered stale")
);

static TAutoConsoleVariable<int32> CVarShaderLibraryDictionarySize(
	TEXT("r.ShaderCodeLibrary.Dictionary.SizeMB"),
	0,
	TEXT("Megabytes of repeated group content kept as the shared group dictionary, 0 for none")
);

static TAutoConsoleVariable<int32> CVarShaderLibraryDictionaryTrain(
	TEXT("r.ShaderCodeLibrary.Dictionary.TrainMB"),
	64,
	TEXT("Megabytes of laid out engine groups to train the group dictionary from")
);

static TAutoConsoleVariable<int32> CVarShaderLibraryDematerialization(
	TEXT("r.ShaderCodeLibrary.Dematerialization"),
	2,
	TEXT("Which shader libraries are dematerialized when packaging\n")
	TEXT(" 0: None\n")
	TEXT(" 1: Libraries listed under [ShaderCodeLibrary.Dematerialization] Archives\n")
	TEXT(" 2: All")
);

static TAutoConsoleVariable<int32> CVarShaderLibraryFallback(
	TEXT("r.ShaderCodeLibrary.Fallback"),
	0,
	TEXT("Which dematerialized shader libraries also ship an untouched fallback twin\n")
	TEXT(" 0: None\n")
	TEXT(" 1: Libraries listed under [ShaderCodeLibrary.Fallback] Archives\n")
	TEXT(" 2: All dematerialized libraries")
);

static const TCHAR* GProjectPackagingSettingConfigSection = TEXT("/Script/UnrealEd.ProjectPackagingSettings");

// Returns false if the pak's `-platform=` matches an entry under
// [ShaderCodeLibrary.PakChunkOverride]:+IADShaderAssignmentDisabledPlatforms in GEngineIni; true otherwise.
// A `*` entry matches every platform.
// [ShaderCodeLibrary.PakChunkOverride]
// +IADShaderAssignmentDisabledPlatforms=Windows
static bool IsIADShaderAssignmentAllowed()
{
	FString TargetPlatformName;
	if (!FParse::Value(FCommandLine::Get(), TEXT("platform="), TargetPlatformName, false))
	{
		// No -platform= on the command line: nothing to match against, default allowed.
		return true;
	}

	TArray<FString> DisabledPlatforms;
	GConfig->GetArray(TEXT("ShaderCodeLibrary.PakChunkOverride"),
		TEXT("IADShaderAssignmentDisabledPlatforms"), DisabledPlatforms, GEngineIni);

	for (FString Platform : DisabledPlatforms)
	{
		Platform.TrimStartAndEndInline();
		if (Platform == TEXT("*") || Platform.Equals(TargetPlatformName, ESearchCase::IgnoreCase))
		{
			return false;
		}
	}
	return true;
}

// Returns true if the project being packaged is meant to generate chunks for the specified platform.
// Without chunks being generated, there is nothing to re-assign shader chunks to.
// This might even fail if attempting to re-assign shaders to a single large (> 4 GB) consecutive buffer.
static bool IsGenerateChunksEnabled(const FString& ProjectDir)
{
	FString PlatformIniName;
	if (!ProjectDir.IsEmpty() && FParse::Value(FCommandLine::Get(), TEXT("platform="), PlatformIniName, false))
	{
		FConfigFile PlatformIniFile;
		FConfigCacheIni::LoadExternalIniFile(PlatformIniFile, TEXT("Game"),
			*FPaths::EngineConfigDir(),
			*FPaths::Combine(ProjectDir, TEXT("Config/")),
			true, *PlatformIniName);
		bool bGenerateChunks = false;
		if (PlatformIniFile.GetBool(GProjectPackagingSettingConfigSection, TEXT("bGenerateChunks"), bGenerateChunks))
		{
			return bGenerateChunks;
		}
	}
	return false;
}

// Returns the configured container name to be used for on-demand shader library TOCs.
static FString GetPrimaryContainerForOnDemandShaderLibTOC()
{
	FString PrimaryContainerName;
	GConfig->GetString(TEXT("ShaderCodeLibrary.PakChunkOverride"), TEXT("PrimaryContainerForOnDemandShaderLibTOC"), PrimaryContainerName, GEngineIni);
	return PrimaryContainerName;
}

// Returns the configured container name to receive shader code redirected away from IAD containers
// Empty when not configured -- callers fall back to the chunk0 container.
static FString GetPrimaryContainerForIADShaderCodeRedirect()
{
	FString PrimaryContainerName;
	GConfig->GetString(TEXT("ShaderCodeLibrary.PakChunkOverride"), TEXT("PrimaryContainerForIADShaderCodeRedirect"), PrimaryContainerName, GEngineIni);
	return PrimaryContainerName;
}

// Returns true if shader code chunk override is enabled, via CVar `r.ShaderCodeLibrary.PakChunkOverride` or commandline `-OverrideShaderChunks`.
// This also requires that the project being packaged is configured to generate chunks, i.e. `[/Script/UnrealEd.ProjectPackagingSettings]:bGenerateChunks=True`.
// DLC is excluded via checking -CreateDLCContainer=<plugin> commandline option.
// -NoOverrideShaderChunks is an explicit opt-out for flows the override pipeline does not support.
static bool IsChunkOverrideEnabled(const FString& ProjectDir)
{
	FString DLCPluginPath;
	if (FParse::Value(FCommandLine::Get(), TEXT("CreateDLCContainer="), DLCPluginPath, false)
		|| FParse::Param(FCommandLine::Get(), TEXT("NoOverrideShaderChunks")))
	{
		return false;
	}
	if (IsGenerateChunksEnabled(ProjectDir))
	{
		const bool bIsChunkOverrideEnabledByCmdLine = FParse::Param(FCommandLine::Get(), TEXT("OverrideShaderChunks"));
		return bIsChunkOverrideEnabledByCmdLine || CVarShaderLibraryPakChunkOverride.GetValueOnAnyThread();
	}
	return false;
}

// Returns true if the shader library assignment is written, via CVar `r.ShaderCodeLibrary.WriteLibraryAssignment` or commandline `-WriteShaderLibraryAssignment`.
static bool IsLibraryAssignmentEnabled()
{
	return FParse::Param(FCommandLine::Get(), TEXT("WriteShaderLibraryAssignment")) || CVarShaderLibraryWriteLibraryAssignment.GetValueOnAnyThread();
}

static bool IsChunkOverrideDebugEnabled()
{
	return CVarShaderLibraryPakChunkOverrideDumpDebugInfo.GetValueOnAnyThread();
}

// Returns whether shader group compression is enabled for the specified container target chunk.
// Defaults to true, but some platforms only allow it for selected chunks.
static bool ShouldCompressShaderGroups(FStringView ContainerTargetChunkName, const FString& InProjectDir)
{
	struct FShaderGroupCompressionConfig
	{
		FShaderGroupCompressionConfig(const FString& ProjectDir)
		{
			FString PlatformIniName;
			if (!ProjectDir.IsEmpty() && FParse::Value(FCommandLine::Get(), TEXT("platform="), PlatformIniName, false))
			{
				FConfigFile PlatformIniFile;
				FConfigCacheIni::LoadExternalIniFile(PlatformIniFile, TEXT("Game"),
					*FPaths::EngineConfigDir(),
					*FPaths::Combine(ProjectDir, TEXT("Config/")),
					true, *PlatformIniName);
				if (PlatformIniFile.GetBool(GProjectPackagingSettingConfigSection, TEXT("bFilterShaderGroupCompression"), bIsFiltered) && bIsFiltered)
				{
					PlatformIniFile.GetArray(GProjectPackagingSettingConfigSection, TEXT("FilteredShaderGroupCompressionContainers"), FilteredContainerNames);
				}
			}
		}

		bool bIsFiltered = false;
		TArray<FString> FilteredContainerNames;
	};

	// Compress shader groups if filtering is disabled or if the container chunk name is included in the list of filtered containers
	static FShaderGroupCompressionConfig ShaderGroupCompressionConfig(InProjectDir);
	return !ShaderGroupCompressionConfig.bIsFiltered || ShaderGroupCompressionConfig.FilteredContainerNames.Contains(ContainerTargetChunkName);
}

enum class EShaderLibrarySelection
{
	None,
	Select,
	All
};

struct FShaderLibrarySelectionConfig
{
	FShaderLibrarySelectionConfig(const TAutoConsoleVariable<int32>& CVar, const TCHAR* Section)
	{
		Mode = static_cast<EShaderLibrarySelection>(FMath::Clamp(CVar.GetValueOnAnyThread(), 0, 2));
		GConfig->GetArray(Section, TEXT("Archives"), Archives, GEngineIni);

		if (Mode == EShaderLibrarySelection::Select && Archives.IsEmpty())
		{
			UE_LOGF(LogIoStore, Warning, "[%ls] selects archives but its Archives list is empty, nothing is selected", Section);
		}
	}

	bool Selects(const FString& ArchiveName) const
	{
		switch (Mode)
		{
		case EShaderLibrarySelection::Select:
			return Matches(ShaderCodeArchive::GetBaseLibraryName(ArchiveName));
		case EShaderLibrarySelection::All:
			return true;
		default:
			return false;
		}
	}

	bool Matches(const FString& ArchiveName) const
	{
		for (const FString& Pattern : Archives)
		{
			if (ArchiveName.MatchesWildcard(Pattern, ESearchCase::IgnoreCase))
			{
				return true;
			}
		}

		return false;
	}

	/** Which archives are selected */
	EShaderLibrarySelection Mode = EShaderLibrarySelection::None;

	/** Archive name patterns selected under Select */
	TArray<FString> Archives;
};

static const FShaderLibrarySelectionConfig& GetShaderLibraryDematerializationConfig()
{
	static FShaderLibrarySelectionConfig Config(CVarShaderLibraryDematerialization, TEXT("ShaderCodeLibrary.Dematerialization"));

	return Config;
}

static const FShaderLibrarySelectionConfig& GetShaderLibraryFallbackConfig()
{
	static FShaderLibrarySelectionConfig Config(CVarShaderLibraryFallback, TEXT("ShaderCodeLibrary.Fallback"));

	return Config;
}

static bool ShouldDematerializeArchive(const FString& ArchiveName)
{
	return GetShaderLibraryDematerializationConfig().Selects(ArchiveName);
}

// Loads an *.assetinfo.json text file either from local file system or Zen store.
static bool LoadShaderAssetInfo(const FString& Filename, FCookedPackageStore* PackageStore, FShaderMapAssetAssociations& OutShaderCodeToAssets)
{
	FString JsonText;
	if (PackageStore && PackageStore->HasZenStoreClient())
	{
		FIoChunkId ChunkId = PackageStore->GetChunkIdFromFileName(Filename);
		if (!ChunkId.IsValid())
		{
			return false;
		}
		TIoStatusOr<FIoBuffer> Buffer = PackageStore->ReadChunk(ChunkId);
		if (!Buffer.IsOk())
		{
			return false;
		}
		FFileHelper::BufferToString(JsonText, Buffer.ValueOrDie().GetData(), (int32)Buffer.ValueOrDie().GetSize());
	}
	else
	{
		if (!FFileHelper::LoadFileToString(JsonText, *Filename))
		{
			return false;
		}
	}

	TSharedPtr<FJsonObject> JsonObject;
	TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(JsonText);

	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		return false;
	}

	TSharedPtr<FJsonValue> AssetInfoArrayValue = JsonObject->GetFieldUntyped(FStringView(TEXT("ShaderCodeToAssets")));
	if (!AssetInfoArrayValue.IsValid())
	{
		return false;
	}

	TArray<TSharedPtr<FJsonValue>> AssetInfoArray = AssetInfoArrayValue->AsArray();
	for (int32 IdxPair = 0, NumPairs = AssetInfoArray.Num(); IdxPair < NumPairs; ++IdxPair)
	{
		TSharedPtr<FJsonObject> Pair = AssetInfoArray[IdxPair]->AsObject();
		if (Pair.IsValid())
		{
			TSharedPtr<FJsonValue> ShaderMapHashJson = Pair->GetFieldUntyped(FStringView(TEXT("ShaderMapHash")));
			if (!ShaderMapHashJson.IsValid())
			{
				continue;
			}
			FShaderHash ShaderMapHash;
			ShaderMapHash.FromString(ShaderMapHashJson->AsString());

			TSharedPtr<FJsonValue> AssetPathsArrayValue = Pair->GetFieldUntyped(FStringView(TEXT("Assets")));
			if (!AssetPathsArrayValue.IsValid())
			{
				continue;
			}

			TArray<TSharedPtr<FJsonValue>> AssetPathsArray = AssetPathsArrayValue->AsArray();
			for (int32 IdxAsset = 0, NumAssets = AssetPathsArray.Num(); IdxAsset < NumAssets; ++IdxAsset)
			{
				const FName AssetName = FName(*AssetPathsArray[IdxAsset]->AsString());
				OutShaderCodeToAssets.FindOrAddAsset(AssetName, ShaderMapHash);
			}
		}
	}
	return true;
}

#if WITH_EDITORONLY_DATA

// Loads a *.stinfo binary file either from local file system or Zen store.
static bool LoadShaderTypeInfo(const FString& Filename, FCookedPackageStore* PackageStore, TArray<FSerializedShaderArchive::FShaderTypeHashes>& OutShaderTypes)
{
	TArray<uint8> FileData;
	if (PackageStore && PackageStore->HasZenStoreClient())
	{
		FIoChunkId ChunkId = PackageStore->GetChunkIdFromFileName(Filename);
		if (!ChunkId.IsValid())
		{
			return false;
		}
		TIoStatusOr<FIoBuffer> Buffer = PackageStore->ReadChunk(ChunkId);
		if (!Buffer.IsOk())
		{
			return false;
		}
		FileData.Append(Buffer.ValueOrDie().GetData(), (int32)Buffer.ValueOrDie().GetSize());
	}
	else
	{
		if (!FFileHelper::LoadFileToArray(FileData, *Filename))
		{
			return false;
		}
	}

	FMemoryReaderView MemoryReader(FMemoryView(FileData.GetData(), FileData.NumBytes()));
	MemoryReader << OutShaderTypes;

	return true;
}

#endif // WITH_EDITORONLY_DATA

static void ValidateAndLogShaderGroupStats(
	const FShaderLibraryNameInfo& LibraryNameInfo, const FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader, const FSerializedShaderArchive& SerializedShaders)
{
	int64 TotalUncompressedSizeViaGroups = 0; // calculate total uncompressed size twice for a sanity check
	int64 TotalUncompressedSizeViaShaders = 0;
	int64 TotalIndividuallyCompressedSize = 0;
	int64 TotalGroupCompressedSize = 0;

	for (int32 IdxGroup = 0, NumGroups = IoStoreLibraryHeader.ShaderGroupEntries.Num(); IdxGroup < NumGroups; ++IdxGroup)
	{
		const FIoStoreShaderGroupEntry& Group = IoStoreLibraryHeader.ShaderGroupEntries[IdxGroup];
		TotalGroupCompressedSize += Group.CompressedSize;

		// Column groups have no per shader sizes to agree with
		if (!Group.IsColumnGroup())
		{
			TotalUncompressedSizeViaGroups += Group.UncompressedSize;
		}

		// now go via shaders
		for (uint32 IdxShaderInGroup = 0; IdxShaderInGroup < Group.NumShaders; ++IdxShaderInGroup)
		{
			int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShaderInGroup];
			const FShaderCodeEntry& IndividuallyCompressedShader = SerializedShaders.ShaderEntries[ShaderIndex];

			TotalIndividuallyCompressedSize += IndividuallyCompressedShader.Size;
			TotalUncompressedSizeViaShaders += IoStoreLibraryHeader.GetShaderUncompressedSize(ShaderIndex);
		}
	}

	checkf(TotalUncompressedSizeViaGroups == TotalUncompressedSizeViaShaders,
		TEXT("Sanity check failure: total uncompressed shader size differs if calculated via shader groups (%lld) or individual shaders (%lld)"),
		TotalUncompressedSizeViaGroups, TotalUncompressedSizeViaShaders
	);

	UE_LOGF(LogIoStore, Display,
		"%ls(%ls): Recompressed %d shaders as %d groups. Library size changed from %lld KB (%.2f : 1 ratio) to %lld KB (%.2f : 1 ratio), %.2f%% of previous.",
		*LibraryNameInfo.GetLibraryName(),
		*LibraryNameInfo.ShaderPlatformName.ToString(),
		SerializedShaders.ShaderEntries.Num(),
		IoStoreLibraryHeader.ShaderGroupEntries.Num(),
		TotalIndividuallyCompressedSize / 1024,
		TotalIndividuallyCompressedSize > 0 ? static_cast<double>(TotalUncompressedSizeViaShaders) / static_cast<double>(TotalIndividuallyCompressedSize) : 0.0,
		TotalGroupCompressedSize / 1024,
		TotalGroupCompressedSize > 0 ? static_cast<double>(TotalUncompressedSizeViaShaders) / static_cast<double>(TotalGroupCompressedSize) : 0.0,
		TotalIndividuallyCompressedSize > 0 ? 100.0 * static_cast<double>(TotalGroupCompressedSize) / static_cast<double>(TotalIndividuallyCompressedSize) : 0.0
	);

	// Group size spread, what one shader creation decodes
	TArray<uint32> Uncompressed;
	TArray<uint32> Compressed;
	Uncompressed.Reserve(IoStoreLibraryHeader.ShaderGroupEntries.Num());
	Compressed.Reserve(IoStoreLibraryHeader.ShaderGroupEntries.Num());
	for (const FIoStoreShaderGroupEntry& Group : IoStoreLibraryHeader.ShaderGroupEntries)
	{
		Uncompressed.Add(Group.UncompressedSize);
		Compressed.Add(Group.CompressedSize);
	}

	Uncompressed.Sort();
	Compressed.Sort();
	if (Uncompressed.Num() > 0)
	{
		const int32 Median = Uncompressed.Num() / 2;
		const int32 Ninety = FMath::Min(Uncompressed.Num() - 1, (Uncompressed.Num() * 9) / 10);
		UE_LOGF(LogIoStore, Display,
			"%ls(%ls): Group bytes uncompressed min %u median %u p90 %u max %u, compressed min %u median %u p90 %u max %u",
			*LibraryNameInfo.GetLibraryName(), *LibraryNameInfo.ShaderPlatformName.ToString(),
			Uncompressed[0], Uncompressed[Median], Uncompressed[Ninety], Uncompressed.Last(),
			Compressed[0], Compressed[Median], Compressed[Ninety], Compressed.Last()
		);
	}
}

static bool ParseIoStoreShaderLibraryName(FShaderLibraryNameInfo& OutLibraryNameInfo, const TCHAR* InFilename)
{
	if (!OutLibraryNameInfo.ParseFromFilename(InFilename))
	{
		UE_LOGF(LogIoStore, Error, "Invalid shader code library filename '%ls'.", InFilename);
		return false;
	}
	return true;
}

FIoStoreShaderLibraryProcessor::FIoStoreShaderLibraryProcessor()
{
	// Explicit default constructor to ensure AllMonolithicShaderArchives and AllAssignedSerializedShaders need their full type declaration only in this file
}

FIoStoreShaderLibraryProcessor::~FIoStoreShaderLibraryProcessor()
{
	// Explicit default destructor to ensure AllMonolithicShaderArchives and AllAssignedSerializedShaders need their full type declaration only in this file
}

bool FIoStoreShaderLibraryProcessor::LoadSerializedShaders(
	const FContainerTargetFile& TargetFile, FSerializedShaderArchiveBuffer& OutSerializedShaders, bool bIncludeTypeInfo, FShaderLibraryNameInfo* OutNameInfo)
{
	const TCHAR* InFilename = *TargetFile.NormalizedSourcePath;

	// Convert shader format and platform name from *.ushaderbytecode filename
	FShaderLibraryNameInfo LibraryNameInfo;
	if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, InFilename))
	{
		return false;
	}

	if (OutNameInfo)
	{
		*OutNameInfo = LibraryNameInfo;
	}

	// If this is a proxy target file, don't load anything and just return the output library name
	const bool bIsProxyTargetFile = FPathViews::GetPath(InFilename).IsEmpty()
		&& FPaths::GetExtension(InFilename).IsEmpty();
	if (bIsProxyTargetFile)
	{
		return true;
	}

	// Exact logical selector names are resolved before any filesystem or sidecar access.
	if (ShaderLibraryInputs)
	{
		if (const TUniquePtr<IShaderLibraryInput>* SelectedInput = ShaderLibraryInputs->Find(TargetFile.NormalizedSourcePath))
		{
			if (!OutSerializedShaders.LoadFromPreparedInput(**SelectedInput, &TargetFile))
			{
				UE_LOGF(LogIoStore, Fatal, "Failed preparing selected ShaderLibrary Stage '%ls'", InFilename);
				return false;
			}
			return true;
		}
		UE_LOGF(LogIoStore, Error, "Shader library '%ls' is not a selected Stage of this Zen cook", InFilename);
		return false;
	}

	// Load serialized shaders from *.ushaderbytecode file
	FCookedPackageStore* CurrentPackageStore = PackageStore;
	if (!OutSerializedShaders.LoadFromTargetFile(InFilename, &TargetFile, CurrentPackageStore))
	{
		return false;
	}

	if (CurrentPackageStore && !TargetFile.ChunkId.IsValid())
	{
		CurrentPackageStore = nullptr;
	}

	// Load *.assetinfo.json file for the specified input shader library and store its content in the ShaderMapAssetAssociations container
	{
		const FString AssetInfoFilename = FPaths::GetPath(InFilename) / LibraryNameInfo.GetAssetInfoFilename();
		if (!LoadShaderAssetInfo(AssetInfoFilename, CurrentPackageStore, OutSerializedShaders.GetShaderMapAssetAssociations()))
		{
			UE_LOGF(LogIoStore, Error, "Failed loading shader asset info file '%ls'", *AssetInfoFilename);
			return false;
		}
	}

#if WITH_EDITORONLY_DATA
	// Load *.stinfo file for the specified input shader library
	if (bIncludeTypeInfo)
	{
		const FString TypeInfoFilename = FPaths::GetPath(InFilename) / LibraryNameInfo.GetTypeInfoFilename();
		if (!LoadShaderTypeInfo(TypeInfoFilename, CurrentPackageStore, OutSerializedShaders.ShaderTypes))
		{
			UE_LOGF(LogIoStore, Error, "Failed loading shader type info file '%ls'", *TypeInfoFilename);
			return false;
		}
	}
#endif

	return true;
}

bool FIoStoreShaderLibraryProcessor::ConvertToIoStoreShaderLibrary(FContainerTargetFile& TargetFile, const FSerializedShaderArchiveBuffer& SourceSerializedShaders, const FString& ProjectDir, const FString* FallbackOfChunkName)
{
	const TCHAR* InFilename = *TargetFile.NormalizedSourcePath;

	// Convert shader format and platform name from *.ushaderbytecode filename
	FShaderLibraryNameInfo LibraryNameInfo;
	if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, InFilename))
	{
		return false;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*LibraryNameInfo.GetLibraryName());

	const EShaderPlatform LibraryPlatform = ShaderFormatToLegacyShaderPlatform(LibraryNameInfo.ShaderFormatName);

	// Dematerialize all tables against its canonical table, if any. Fallback twins and unselected archives ship as cooked
	FSerializedShaderArchiveBuffer SerializedShaders;
	const FSharedMaterializationContext* Ctx = nullptr;
	if (!FallbackOfChunkName && ShouldDematerializeArchive(LibraryNameInfo.ChunkName))
	{
		Ctx = SharedCanonicalTables.Find(LibraryPlatform);
	}
	if (Ctx)
	{
		const int32 NumShaders = SourceSerializedShaders.ShaderEntries.Num();
		const int64 OriginalSize = SourceSerializedShaders.GetTotalShaderCodeSize();
		
		UE_LOGF(LogIoStore, Display, "Dematerializing %d shaders for '%ls'", NumShaders, *LibraryNameInfo.GetLibraryName());
		
		// Demat against shipping table (frozen or local)
		DematerializeArchiveShaders(Ctx->Materializer, Ctx->Builder.Get(), Ctx->CanonicalTable, SourceSerializedShaders, SerializedShaders);
		const int64 ShippingSize = SerializedShaders.GetTotalShaderCodeSize();
		
		// If using frozen table, also demat against local for comparison
		if (Ctx->bUsingFrozenTable && Ctx->LocalCanonicalTable)
		{
			FSerializedShaderArchiveBuffer LocalDemat;
			DematerializeArchiveShaders(Ctx->Materializer, Ctx->Builder.Get(), Ctx->LocalCanonicalTable, SourceSerializedShaders, LocalDemat);
			const int64 LocalSize = LocalDemat.GetTotalShaderCodeSize();
			
			const float FrozenRatio = OriginalSize > 0 ? 100.0f * static_cast<float>(ShippingSize) / OriginalSize : 100.0f;
			const float LocalRatio  = OriginalSize > 0 ? 100.0f * static_cast<float>(LocalSize) / OriginalSize : 100.0f;
			const float Staleness   = LocalSize > 0 ? static_cast<float>(ShippingSize) / LocalSize : 1.0f;
			
			UE_LOGF(
				LogIoStore, Display, "  '%ls' Comparison: Original=%lldKB, Frozen=%lldKB (%.1f%%), Local=%lldKB (%.1f%%)",
				*LibraryNameInfo.GetLibraryName(),
				OriginalSize / 1024, 
				ShippingSize / 1024, 
				FrozenRatio, 
				LocalSize / 1024,
				LocalRatio
			);
			
			if (Staleness > CVarShaderLibraryFrozenCanonicalTableStaleRatio->GetFloat())
			{
				UE_LOGF(
					LogIoStore, Warning, "  Frozen canonical table is stale for '%ls', frozen is %.1f%% larger than local survey & dematerialization. Consider regenerating.",
					*LibraryNameInfo.GetLibraryName(), (Staleness - 1.0f) * 100.0f
				);
			}
		}
		else
		{
			const float Ratio = OriginalSize > 0 ? 100.0f * static_cast<float>(ShippingSize) / OriginalSize : 100.0f;
			UE_LOGF(
				LogIoStore, Display, "  '%ls' Comparison: Original=%lldKB, Dematerialized=%lldKB (%.1f%%)",
				*LibraryNameInfo.GetLibraryName(), OriginalSize / 1024, ShippingSize / 1024, Ratio
			);
		}
	}
	else
	{
		// TODO: Avoid copy
		SerializedShaders = SourceSerializedShaders;
	}

	// Create IoStore code archived for all serialized shaders. This will organize the shaders into groups.
	FIoStoreShaderCodeArchiveHeader IoStoreLibraryHeader;
	FIoStoreShaderCodeArchive::CreateIoStoreShaderCodeArchiveHeader(LibraryNameInfo.ShaderPlatformName, SerializedShaders, IoStoreLibraryHeader);
	if (Ctx)
	{
		IoStoreLibraryHeader.Flags |= EIoStoreShaderCodeArchiveFlags::Dematerialized;
	}
	checkf(SerializedShaders.ShaderEntries.Num() == IoStoreLibraryHeader.ShaderEntries.Num(), TEXT("IoStore header has different number of shaders (%d) than the original library (%d)"),
		IoStoreLibraryHeader.ShaderEntries.Num(), SerializedShaders.ShaderEntries.Num());
	checkf(SerializedShaders.ShaderMapEntries.Num() == IoStoreLibraryHeader.ShaderMapEntries.Num(), TEXT("IoStore header has different number of shadermaps (%d) than the original library (%d)"),
		IoStoreLibraryHeader.ShaderMapEntries.Num(), SerializedShaders.ShaderMapEntries.Num());

	// Load all the shaders, decompress them and recompress into groups. Each code chunk is shader group chunk now.
	// This also updates group's compressed size, the only value left to calculate.
	const int32 GroupCount = IoStoreLibraryHeader.ShaderGroupEntries.Num();
	CodeIoChunks.SetNum(GroupCount);
	
	// Is shader group compression for this container target file enabled? A twin follows the library it shadows
	const bool bCompressShaderGroup = ShouldCompressShaderGroups(FallbackOfChunkName ? *FallbackOfChunkName : LibraryNameInfo.ChunkName, ProjectDir);

	// Compute the library's own ChunkId once so it can be captured by the parallel lambda below.
	// This is the same value that will be assigned to TargetFile.ChunkId after the ParallelFor.
	const FIoChunkId LibraryChunkId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(LibraryNameInfo.ChunkName, FName(LibraryNameInfo.GetFormatAndPlatformName()));

	// Runtime compression is optional, and only materialization undoes it. A materialization context means the
	// D3D shader runtime, whose shaders are DXIL.
	const bool bRuntimeGroupCompression = Ctx && FShaderRuntimeGroupCompressionDXIL::IsEnabled();
	if (bRuntimeGroupCompression)
	{
		UE_LOGF(LogIoStore, Display, "Shader runtime group compression enabled");
	}
	
	// Column groups need the exact layout
	const bool bColumnGroups = Ctx != nullptr && IsShaderRuntimeBitExactEnabled() && FShaderColumnLayoutDXIL::IsEnabled();

	// Dematerialized groups compress against the shared dictionary when there is one
	const TArray<uint8>* Dictionary = Ctx != nullptr && !Ctx->Dictionary.IsEmpty() ? &Ctx->Dictionary : nullptr;

	FShaderRuntimeRuntimeGroupCompressionStats RuntimeStats;

	std::atomic<bool> bAnyContainerHashFailed{false};

	ParallelFor(CodeIoChunks.Num(),
		[this, &IoStoreLibraryHeader, bRuntimeGroupCompression, &SerializedShaders, &RuntimeStats, bCompressShaderGroup, &LibraryChunkId, Ctx, bColumnGroups, Dictionary, &bAnyContainerHashFailed](int32 GroupIndex)
		{
			FIoStoreShaderGroupEntry& Group = IoStoreLibraryHeader.ShaderGroupEntries[GroupIndex];

			// Decompress all individual shaders of the current group
			int32 SmallestShaderInGroupByOrdinal = MAX_int32;
			TArray<uint8> UncompressedGroupMemory = DecompressGroupedShaders(IoStoreLibraryHeader, Group, SerializedShaders, SmallestShaderInGroupByOrdinal);
		
			// If supported, compress shader runtimes
			if (bRuntimeGroupCompression)
			{
				CompressShaderGroupRuntimes(IoStoreLibraryHeader, Group, RuntimeStats, UncompressedGroupMemory);
			}

			// Clustering follows RGC so the expanded records can take the group's abbreviations
			if (Ctx != nullptr)
			{
				ClusterShaderGroup(Ctx->Builder.Get(), Ctx->CanonicalTable, IoStoreLibraryHeader, Group, RuntimeStats, UncompressedGroupMemory);
			}

			// Precompute the container hashes, after RGC and clustering to stay compliant
			if (Ctx != nullptr && !PrecomputeShaderGroupContainerHashes(Ctx->Builder.Get(), Ctx->CanonicalTable, IoStoreLibraryHeader, Group, UncompressedGroupMemory))
			{
				bAnyContainerHashFailed = true;
			}

			// The hashed shaders become one column group
			if (Ctx != nullptr && bColumnGroups)
			{
				LayoutShaderGroupColumns(Ctx->Materializer, Ctx->CanonicalTable, IoStoreLibraryHeader, Group, RuntimeStats, UncompressedGroupMemory);
			}

			TArray<uint8> CompressedGroupMemory;
			uint32 CompressedGroupMemorySize = 0;
			if (bCompressShaderGroup)
			{
				// Now compress the whole group
				CompressedGroupMemory = Dictionary
					? CompressShaderGroupWithDictionary(UncompressedGroupMemory, *Dictionary, this->ShaderOodleLevel)
					: CompressShaderGroup(UncompressedGroupMemory.GetData(), Group, this->ShaderOodleCompressor, this->ShaderOodleLevel);
				CompressedGroupMemorySize = static_cast<uint32>(CompressedGroupMemory.Num());
			}

			// Write out IoChunk for current shader group
			{
				FShaderGroupIoChunk& OutCodeIoChunk = this->CodeIoChunks[GroupIndex];
				// Fuse the content-based group hash with the library's ChunkId so that the same
				// shader group present in two different libraries produces distinct ChunkIds,
				// preventing collisions in the IoStore container. Both the code chunk and the
				// serialized header entry must use the same scoped id so the runtime can resolve them.
				const FIoChunkId ScopedChunkId = ShaderCodeArchive::GetLibraryScopedShaderGroupChunkId(IoStoreLibraryHeader.ShaderGroupIoHashes[GroupIndex], LibraryChunkId);
				OutCodeIoChunk.ChunkId = ScopedChunkId;
				IoStoreLibraryHeader.ShaderGroupIoHashes[GroupIndex] = ScopedChunkId;
				// This value is the load order factor for the group (the smaller, the more likely), that IoStore will use to sort the chunks.
				// We calculate it as the smallest shader index in the group, which shouldn't be bad. Arguably a better way would be to get the lowest-numbered shadermap that references _any_ shader in the group, 
				// but it's much, much slower to calculate and the resulting order would be likely the same/similar most of the time
				checkf(SmallestShaderInGroupByOrdinal >= 0 && SmallestShaderInGroupByOrdinal < IoStoreLibraryHeader.ShaderEntries.Num(), TEXT("SmallestShaderInGroupByOrdinal has an invalid value of %d (not within [0, %d) range as expected)"),
					SmallestShaderInGroupByOrdinal, IoStoreLibraryHeader.ShaderEntries.Num());
				OutCodeIoChunk.LoadOrderFactor = static_cast<uint32>(SmallestShaderInGroupByOrdinal);


				// Copy shader group payload into IoBuffer
				if (bCompressShaderGroup && CompressedGroupMemorySize < Group.UncompressedSize)
				{
					OutCodeIoChunk.CodeIoBuffer = FIoBuffer(CompressedGroupMemorySize);
					FMemory::Memcpy(OutCodeIoChunk.CodeIoBuffer.GetData(), CompressedGroupMemory.GetData(), CompressedGroupMemorySize);
					Group.CompressedSize = CompressedGroupMemorySize;
				}
				else
				{
					// store uncompressed (unlikely, but happens for a 200-byte sized shader that happens to get its own group)
					OutCodeIoChunk.CodeIoBuffer = FIoBuffer(Group.UncompressedSize);
					FMemory::Memcpy(OutCodeIoChunk.CodeIoBuffer.GetData(), UncompressedGroupMemory.GetData(), Group.UncompressedSize);
					Group.CompressedSize = Group.UncompressedSize;
				}
			}
		},
		EParallelForFlags::Unbalanced
	);
	
	// Debug stats
	if (bRuntimeGroupCompression)
	{
		UE_LOGF(
			LogIoStore, Display,
			"Shader runtime group compression: %llu -> %llu bytes (%.1f%%)",
			RuntimeStats.AccumulatedOriginal.load(), RuntimeStats.AccumulatedRGC.load(),
			static_cast<float>(RuntimeStats.AccumulatedRGC.load()) / static_cast<float>(RuntimeStats.AccumulatedOriginal.load()) * 100.0f
		);
	}

	// Clustering figures, only when it changed anything
	if (RuntimeStats.AccumulatedClustered.load() != RuntimeStats.AccumulatedUnclustered.load())
	{
		UE_LOGF(
			LogIoStore, Display,
			"Shader runtime clustering: %llu -> %llu bytes (%.1f%%)",
			RuntimeStats.AccumulatedUnclustered.load(), RuntimeStats.AccumulatedClustered.load(),
			static_cast<float>(RuntimeStats.AccumulatedClustered.load()) / static_cast<float>(RuntimeStats.AccumulatedUnclustered.load()) * 100.0f
		);
	}

	// Column figures, only when the layout ran
	if (RuntimeStats.AccumulatedRows.load() > 0)
	{
		UE_LOGF(
			LogIoStore, Display,
			"Shader runtime column groups: %llu -> %llu bytes (%.1f%%), %llu groups declined",
			RuntimeStats.AccumulatedRows.load(), RuntimeStats.AccumulatedColumns.load(),
			static_cast<float>(RuntimeStats.AccumulatedColumns.load()) / static_cast<float>(RuntimeStats.AccumulatedRows.load()) * 100.0f,
			RuntimeStats.ColumnGroupsDeclined.load()
		);
	}

	// Failure to sign is a total failure
	if (bAnyContainerHashFailed)
	{
		UE_LOGF(LogIoStore, Fatal, "Precomputed container hash failed for '%ls'", *LibraryNameInfo.GetLibraryName());
	}

	// Calculate and log stats
	ValidateAndLogShaderGroupStats(LibraryNameInfo, IoStoreLibraryHeader, SerializedShaders);

	// Override IoChunk for shader library header.
	// The old ChunkId was for serialized shaders, but now we store FIoStoreShaderCodeArchive for this target file, so use a new ChunkId.
	// The name that generates the ChunkId (a hash rather) needs to match an exact name pattern that is later reconstructed when the pakchunk is mounted.
	// See FNamedShaderLibrary::OnPakFileMounted()
	{
		FLargeMemoryWriter IoStoreLibraryAr(0, true);
		FIoStoreShaderCodeArchive::SaveIoStoreShaderCodeArchive(IoStoreLibraryHeader, IoStoreLibraryAr);
		TargetFile.ChunkId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(LibraryNameInfo.ChunkName, FName(LibraryNameInfo.GetFormatAndPlatformName()));
		TargetFile.SourceSize = static_cast<uint64>(IoStoreLibraryAr.TotalSize());
		TargetFile.SourceBuffer.Emplace(FIoBuffer(FIoBuffer::AssumeOwnership, IoStoreLibraryAr.ReleaseOwnership(), TargetFile.SourceSize));

		// Log the shader code archive name with its ChunkId, target filename, and the container it lands in
		UE_LOGF(LogIoStore, Display, "Save IoStoreShaderCodeArchive '%ls-%ls' with ChunkId '%ls' into container '%ls' for target file '%ls'",
			*LibraryNameInfo.ChunkName, *LibraryNameInfo.GetFormatAndPlatformName(), *LexToString(TargetFile.ChunkId),
			TargetFile.ContainerTarget ? *TargetFile.ContainerTarget->Name.ToString() : TEXT("<null>"),
			*TargetFile.NormalizedSourcePath);
	}

	// Return shadermaps: own hash and array of shader group IoChunk Ids
	{
		const int32 ShaderMapCount = IoStoreLibraryHeader.ShaderMapHashes.Num();
		CodeIoChunkMaps.SetNum(ShaderMapCount);
		ParallelFor(CodeIoChunkMaps.Num(),
			[this, &IoStoreLibraryHeader](int32 ShaderMapIndex)
			{
				FShaderGroupIoChunkMap& OutShaderMap = this->CodeIoChunkMaps[ShaderMapIndex];
				OutShaderMap.ShaderMapHash = IoStoreLibraryHeader.ShaderMapHashes[ShaderMapIndex];
				const FIoStoreShaderMapEntry& ShaderMapEntry = IoStoreLibraryHeader.ShaderMapEntries[ShaderMapIndex];
				int32 LookupIndexEnd = ShaderMapEntry.ShaderIndicesOffset + ShaderMapEntry.NumShaders;
				OutShaderMap.ShaderGroupChunkIds.Reserve(ShaderMapEntry.NumShaders); // worst-case, 1 group == 1 shader
				for (int32 ShaderLookupIndex = ShaderMapEntry.ShaderIndicesOffset; ShaderLookupIndex < LookupIndexEnd; ++ShaderLookupIndex)
				{
					int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[ShaderLookupIndex];
					int32 GroupIndex = IoStoreLibraryHeader.ShaderEntries[ShaderIndex].ShaderGroupIndex;
					OutShaderMap.ShaderGroupChunkIds.AddUnique(IoStoreLibraryHeader.ShaderGroupIoHashes[GroupIndex]); 
				}
			},
			EParallelForFlags::Unbalanced
		);
	}
	
	// A fallback twin holds the same shaders as the library it shadows
	if (!FallbackOfChunkName)
	{
		RecordShaderLibraryAssignment(TargetFile, LibraryNameInfo, IoStoreLibraryHeader);
	}

	return true;
}

/**
 * Helper class to iterate over each target file of a specific chunk type in all container targets.
 * For a container with thousands of target files, there might only be a handful of ShaderCodeLibrary target files and we need to iterate through them in several passes.
 * So this class caches them and optionally sorts them to speed up iteration later on.
 */
class FContainerTargetFileIterator
{
	TArray<FContainerTargetFile*> CachedTargetFiles;

	/**
	 * Builds a map that maps from ChunkID to its depth in the chunk dependency tree.
	 * The depth of the root's ChunkID is 0. The depth of an arbitrary ChunkID in the tree is the number of links to traverse to travel from the root to the ChunkID.
	 */
	static void BuildChunkdIdToDependencyTreeDepthMap(const FChunkDependencyTreeNode& TreeNode, TMap<int32, int32>& OutChunkIdToTreeDepthMap, int32 TreeDepth = 0)
	{
		OutChunkIdToTreeDepthMap.Add(TreeNode.ChunkID) = TreeDepth;
		for (const FChunkDependencyTreeNode& ChildTreeNode : TreeNode.ChildNodes)
		{
			FContainerTargetFileIterator::BuildChunkdIdToDependencyTreeDepthMap(ChildTreeNode, OutChunkIdToTreeDepthMap, TreeDepth + 1);
		}
	}

public:
	FContainerTargetFileIterator() = default;

	FContainerTargetFileIterator(TConstArrayView<TUniquePtr<FContainerTargetSpec>> InContainerTargets, EContainerChunkType InChunkType)
	{
		ResetCache(InContainerTargets, InChunkType);
	}

	void ResetCache(TConstArrayView<TUniquePtr<FContainerTargetSpec>> InContainerTargets, EContainerChunkType InChunkType)
	{
		// Cache all target files for the input chunk type.
		CachedTargetFiles.Reset(CachedTargetFiles.Num());
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : InContainerTargets)
		{
			for (FContainerTargetFile& TargetFile : ContainerTarget->TargetFiles)
			{
				if (TargetFile.ChunkType == InChunkType)
				{
					CachedTargetFiles.Add(&TargetFile);
				}
			}
		}
	}

	/**
	 * Sorts this->CachedTargetFiles based on the dependency tree information in InContainerTargetToChunkDependencies.
	 * Each CachedTargetFile is sorted by its container's depth in the dependency tree, from root (depth 0) to leaf.
	 * When traversing the CachedTargetFiles in this order, we are therefore guaranteed to process the CachedTargetFiles
	 * in the container of a parent AssetManager Chunk before processing any in the container of a child AssetManager
	 * Chunk. Parent chunks are always loaded whenever child chunks are loaded. This allows us to remove shaders from
	 * child chunks based on the full knowledge of what shaders exist in their parent chunks.
	 */
	void SortByChunkDependency(const TMap<const FContainerTargetSpec*, FContainerChunkDependency>& InContainerTargetToChunkDependencies)
	{
		auto PrintCachedTargetFiles = [this]() -> FString
			{
				TStringBuilder<1024> OutString;
				for (const FContainerTargetFile* TargetFile : CachedTargetFiles)
				{
					OutString.Appendf(TEXT("\n  %s"), *TargetFile->NormalizedSourcePath);
				}
				return FString(OutString);
			};

		UE_LOGF(LogIoStore, Verbose, "SortByChunkDependency: Target files *before* sorting:%ls", *PrintCachedTargetFiles());

		if (UChunkDependencyInfo* DependencyInfo = GetMutableDefault<UChunkDependencyInfo>())
		{
			// Get chunk dependency tree to sort target files by their level in the tree hiearchy
			if (const FChunkDependencyTreeNode* ChunkDepTreeNode = DependencyInfo->GetOrBuildChunkDependencyGraph())
			{
				TMap<int32, int32> ChunkIdToTreeDepthMap;
				FContainerTargetFileIterator::BuildChunkdIdToDependencyTreeDepthMap(*ChunkDepTreeNode, ChunkIdToTreeDepthMap);

				auto FindChunkIdTreeDepthForTargetFile = [&InContainerTargetToChunkDependencies, &ChunkIdToTreeDepthMap](const FContainerTargetFile& TargetFile) -> int32
					{
						// TargetFiles that are not in a container (should be impossible, but not important to this algorithm)
						// or that are in a container which is not part of the AssetManager's chunk dependency tree (could be possible, depending on the project's config data)
						// can be processed in any order since they don't have parents. We arbitrarily process them first by setting their level to INDEX_NONE.
						int32 TreeDepth = INDEX_NONE;
						if (const FContainerChunkDependency* ContainerChunkDependency = InContainerTargetToChunkDependencies.Find(TargetFile.ContainerTarget))
						{
							if (const int32* OwnTreeDepth = ChunkIdToTreeDepthMap.Find(ContainerChunkDependency->ChunkId))
							{
								TreeDepth = *OwnTreeDepth;
							}
							// A container sorts below every chunk it dedups against. For tree members that is its own depth; for an IAD container it also
							// places it below the base BuildIADSplitPromotions added, whether the base shares its chunk id or sits deeper in the tree.
							for (int32 ChunkDependencyId : ContainerChunkDependency->ChunkDependencies)
							{
								if (const int32* ParentTreeDepth = ChunkIdToTreeDepthMap.Find(ChunkDependencyId))
								{
									TreeDepth = FMath::Max(TreeDepth, *ParentTreeDepth + 1);
								}
							}
						}
						return TreeDepth;
					};

				auto IsExternalTargetFile = [&InContainerTargetToChunkDependencies](const FContainerTargetFile& TargetFile) -> bool
					{
						const FContainerChunkDependency* ContainerChunkDependency = InContainerTargetToChunkDependencies.Find(TargetFile.ContainerTarget);
						return ContainerChunkDependency && ContainerChunkDependency->bIsExternalContainer;
					};

				// Use StableSort to prevent indeterminism during staging. At equal depth a resident container assigns before an
				// external one sharing its chunk id (pakchunk40 before pakchunk40iadshared), since the external one dedups against it.
				CachedTargetFiles.StableSort([&FindChunkIdTreeDepthForTargetFile, &IsExternalTargetFile](FContainerTargetFile& Lhs, FContainerTargetFile& Rhs) -> bool {
					const int32 LhsTreeDepth = FindChunkIdTreeDepthForTargetFile(Lhs);
					const int32 RhsTreeDepth = FindChunkIdTreeDepthForTargetFile(Rhs);
					if (LhsTreeDepth != RhsTreeDepth)
					{
						return LhsTreeDepth < RhsTreeDepth;
					}
					return !IsExternalTargetFile(Lhs) && IsExternalTargetFile(Rhs);
				});

				UE_LOGF(LogIoStore, Verbose, "SortByChunkDependency: Target files *after* sorting:%ls", *PrintCachedTargetFiles());
			}
		}
	}

	void ForEachTargetFile(const TFunction<void(FContainerTargetFile&)>& TargetFileCallback)
	{
		for (FContainerTargetFile* TargetFile : CachedTargetFiles)
		{
			TargetFileCallback(*TargetFile);
		}
	}
};

// Returns true if the specified target file refers to a Global shadermap library
static bool IsGlobalShaderLibraryPath(FStringView Path)
{
	return FPathViews::GetCleanFilename(Path).StartsWith(TEXT("ShaderArchive-Global-"));
}

static bool IsTargetFileGlobalShaderLibrary(const FContainerTargetFile& TargetFile)
{
	return IsGlobalShaderLibraryPath(TargetFile.NormalizedSourcePath);
}

// Generate shader chunk name from pakchunk.
// This needs to match the shader library name that will be loaded through IoStore when pakchunks are mounted at runtime.
// Format is "ShaderArchive-<PROJECT>_Chunk<ID>[<SUFFIX>]-<SHADERFORMAT>-<SHADERPLATFORM>", e.g. "ShaderArchive_Lyra_Chunk0-SF_VULKAN_SM6-VULKAN_SM6".
// ResolvedChunkId seeds the ID for named (non-numeric) pakchunks; the runtime seeds the same way from the pak chunk index.
static FString GetShaderChunkNameFromPakChunk(const FStringView& PakChunkName, const TCHAR* ProjectName, const TCHAR* InFormatAndPlatformName, int32 ResolvedChunkId = INDEX_NONE)
{
	int32 ChunkId = ResolvedChunkId;
	FString ChunkIdSuffix;
	if (!FShaderLibraryNameInfo::ParsePakChunkId(PakChunkName, ChunkId, ChunkIdSuffix) && ChunkId == INDEX_NONE)
	{
		ChunkId = 0;
	}
	else if (ResolvedChunkId != INDEX_NONE && ChunkId != ResolvedChunkId)
	{
		// The number in the name wins so the library name matches the runtime, which derives the pak chunk index from the same digits; the assigner id is still what stage uses elsewhere
		UE_LOGF(LogIoStore, Warning, "Container '%.*ls' parses to chunk id %d but the chunk assigner stamped %d; the library is named from %d", PakChunkName.Len(), PakChunkName.GetData(), ChunkId, ResolvedChunkId, ChunkId);
	}
	return FString::Printf(TEXT("ShaderArchive-%s_Chunk%d%s-%s"), ProjectName, ChunkId, *ChunkIdSuffix, InFormatAndPlatformName);
}

// Returns true if the chunk assigner flagged this container as Individual Asset Download (IAD) content.
// The flag is authored by the chunk assigner (ContainerChunk.IsIAD) and plumbed through the oplog / command
// line onto FContainerTargetSpec::bIsIAD.
static bool IsIADContainer(const FContainerTargetSpec& ContainerTarget)
{
	return ContainerTarget.bIsIAD;
}

// Returns true if the container is not guaranteed to be installed when the game runs, i.e. it is either
// flagged IAD by the assigner or carries the OnDemand container flag (which the assigner also drives, via
// ContainerChunk.IsOnDemand). Such containers have their shader library TOCs relocated into an installed
// container (see MoveShaderLibraryTOCsToInstalledContainers).
static bool IsOnDemandContainer(const FContainerTargetSpec& ContainerTarget)
{
	return ContainerTarget.bIsIAD || EnumHasAnyFlags(ContainerTarget.ContainerFlags, EIoContainerFlags::OnDemand);
}

// Returns true if the container is not guaranteed to be installed alongside its dependent chunks, so it must
// not act as a parent source during shadermap dedup. This covers on-demand/IAD containers plus "optional"
// containers. "optional" has no dedicated assigner flag yet, so it is still derived from the pakchunk name.
static bool IsExternalContainer(const FContainerTargetSpec& ContainerTarget)
{
	if (IsOnDemandContainer(ContainerTarget))
	{
		return true;
	}
	return ContainerTarget.Name.ToString().Contains(TEXT("optional"), ESearchCase::IgnoreCase);
}

// Returns true if the container's name doesn't parse to a numeric "pakchunk<N>" form.
static bool IsNonNumericPakChunkContainer(const FContainerTargetSpec& ContainerTarget)
{
	int32 ChunkId = INDEX_NONE;
	FString ChunkIdSuffix;
	return !FShaderLibraryNameInfo::ParsePakChunkId(ContainerTarget.Name.ToString(), ChunkId, ChunkIdSuffix);
}

// Returns the container's chunk ID as set by the chunk-assignment input, or INDEX_NONE if none was set.
// For non-numeric named pakchunks (e.g. "pakchunkFoo-..."), this is the only way to get a chunk ID
static int32 GetContainerChunkId(const FContainerTargetSpec& ContainerTarget)
{
	return ContainerTarget.ContainerChunkId != MAX_uint32 ? static_cast<int32>(ContainerTarget.ContainerChunkId) : INDEX_NONE;
}

// Returns true if cook emitted a ShaderCodeLibrary TargetFile destined for this container. False for monolithic cooks
static bool HasAnyShaderLibraryTargetFile(const FContainerTargetSpec& ContainerTarget)
{
	for (const FContainerTargetFile& TargetFile : ContainerTarget.TargetFiles)
	{
		if (TargetFile.ChunkType == EContainerChunkType::ShaderCodeLibrary)
		{
			return true;
		}
	}
	return false;
}

// Returns the chunk ID for a container if its on-demand-ness matches bOnDemandOnly, else INDEX_NONE.
// Chunk ID is preferred from the "pakchunk<N>" name; named pakchunks (e.g. pakchunkFooIad) don't
// have a parseable numeric id in the name, so fall back to the assigner-stamped ContainerChunkId.
static int32 GetConditionalChunkId(const FContainerTargetSpec& InContainerTarget, bool bOnDemandOnly)
{
	int32 ChunkId = INDEX_NONE;
	FString ChunkIdSuffix;
	if (!FShaderLibraryNameInfo::ParsePakChunkId(InContainerTarget.Name.ToString(), ChunkId, ChunkIdSuffix))
	{
		ChunkId = GetContainerChunkId(InContainerTarget);
	}
	const bool bIsOnDemandChunk = IsOnDemandContainer(InContainerTarget);
	return bIsOnDemandChunk == bOnDemandOnly ? ChunkId : INDEX_NONE;
}

// Matches a configured container reference (e.g. "pakchunk1") against a real container name (e.g. "pakchunk1-WindowsClient")
// with platform-suffix tolerance but no prefix ambiguity. Specifically:
//   "pakchunk1"  matches "pakchunk1" and "pakchunk1-WindowsClient" but NOT "pakchunk10" / "pakchunk100" / "pakchunk1optional".
// The configured name must equal the container name OR be followed by a '-' platform separator. Prevents the silent
// misconfiguration where a substring match would route shaders to "pakchunk10" when the user wrote "pakchunk1".
static bool DoesContainerNameMatchSpec(FStringView ContainerName, FStringView Spec)
{
	if (!ContainerName.StartsWith(Spec))
	{
		return false;
	}
	return ContainerName.Len() == Spec.Len() || ContainerName[Spec.Len()] == TEXT('-');
}

// Resolves the configured [ShaderCodeLibrary.PakChunkOverride]:PrimaryContainerForOnDemandShaderLibTOC name against the active container target list
// Returns nullptr when no primary is configured or the configured name doesn't resolve.
static FContainerTargetSpec* FindPrimaryContainerForOnDemandShaderLibTOC(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets)
{
	const FString PrimaryContainerName = GetPrimaryContainerForOnDemandShaderLibTOC();
	if (!PrimaryContainerName.IsEmpty())
	{
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			if (DoesContainerNameMatchSpec(ContainerTarget->Name.ToString(), PrimaryContainerName))
			{
				return ContainerTarget.Get();
			}
		}
	}
	return nullptr;
}

// Finds a non-IAD destination container for an IAD container's shader content. Order of preference:
//   1. The configured PrimaryContainerForOnDemandShaderLibTOC, if any (pre-resolved by caller).
//   2. A non-IAD container sharing the same chunk ID (e.g. pakchunk100 for pakchunk100iad).
//   3. The container with chunk ID 0 (always installed).
// Returns nullptr when none of the above exists. Shared by MoveShaderLibraryTOCsToInstalledContainers
// (TOC move) and BuildShaderAssignmentRedirects (code redirect) so both passes pick the same destination.
static FContainerTargetSpec* FindNonOnDemandContainerTarget(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets,
	FContainerTargetSpec* PrimaryContainerForOnDemandShaderLibTOC, int32 InChunkId)
{
	if (PrimaryContainerForOnDemandShaderLibTOC)
	{
		return PrimaryContainerForOnDemandShaderLibTOC;
	}

	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		if (GetConditionalChunkId(*ContainerTarget, false) == InChunkId)
		{
			return ContainerTarget.Get();
		}
	}

	constexpr int32 kAlwaysInstalledChunkId = 0;
	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		if (GetConditionalChunkId(*ContainerTarget, false) == kAlwaysInstalledChunkId)
		{
			return ContainerTarget.Get();
		}
	}

	return nullptr;
}

// Finds the always-installed chunk0 container. Used as the unconditional destination for the named-pakchunk
// safety-net redirect and as the IAD-redirect fallback when no PrimaryContainerForIADShaderCodeRedirect is configured.
static FContainerTargetSpec* FindAlwaysInstalledContainer(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets)
{
	constexpr int32 kAlwaysInstalledChunkId = 0;
	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		if (GetConditionalChunkId(*ContainerTarget, false) == kAlwaysInstalledChunkId)
		{
			return ContainerTarget.Get();
		}
	}
	return nullptr;
}

// Resolves the destination container for packages redirected out of IAD containers when IAD shader
// assignment is disabled. Preference order:
//   1. [ShaderCodeLibrary.PakChunkOverride]:PrimaryContainerForIADShaderCodeRedirect
//   2. The container with chunk ID 0
// Returns nullptr if neither resolves.
static FContainerTargetSpec* FindIADShaderRedirectDestination(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets)
{
	const FString ConfiguredName = GetPrimaryContainerForIADShaderCodeRedirect();
	if (!ConfiguredName.IsEmpty())
	{
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			if (DoesContainerNameMatchSpec(ContainerTarget->Name.ToString(), ConfiguredName))
			{
				// Reject external (IAD/Optional/OnDemand) destinations: they themselves get redirected away from
				// shader assignment, which would silently drop the shadermaps routed to them.
				if (IsExternalContainer(*ContainerTarget))
				{
					UE_LOGF(LogIoStore, Error,
						"Configured PrimaryContainerForIADShaderCodeRedirect '%ls' resolves to external container '%ls' "
						"External containers cannot be the destination. Falling back to chunk0.",
						*ConfiguredName, *ContainerTarget->Name.ToString());
					break;
				}
				return ContainerTarget.Get();
			}
		}

		// Proceed with the chunk0
		UE_LOGF(LogIoStore, Display,
			"Configured PrimaryContainerForIADShaderCodeRedirect '%ls' does not match any non-external container; falling back to chunk0.",
			*ConfiguredName);
	}

	return FindAlwaysInstalledContainer(ContainerTargets);
}

// Resolves the per-container FContainerTargetSpec::IADShaderRedirectContainer set by the chunk assigner to the resident base
// of a split IAD container, e.g. pakchunk40 for pakchunk40iadshared. Returns nullptr when no hint is set or it doesn't resolve to a non-external container.
static FContainerTargetSpec* FindIADShaderRedirectBase(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets, const FContainerTargetSpec& IADContainer)
{
	const FString& HintName = IADContainer.IADShaderRedirectContainer;
	if (HintName.IsEmpty())
	{
		return nullptr;
	}

	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		if (DoesContainerNameMatchSpec(ContainerTarget->Name.ToString(), HintName))
		{
			return IsExternalContainer(*ContainerTarget) ? nullptr : ContainerTarget.Get();
		}
	}
	return nullptr;
}

// Name of the resident base for an on-demand container without a redirect hint: its own name without the marker suffix, e.g. pakchunk100 for pakchunk100fatiad
// or pakchunkFoo for pakchunkFooiad. Empty when the name has no marker suffix. The chunk id is seeded from the assigner so named pakchunks parse too.
static FString GetResidentBaseName(const FContainerTargetSpec& OnDemandContainer)
{
	const FString ContainerName = OnDemandContainer.Name.ToString();
	int32 ChunkId = GetContainerChunkId(OnDemandContainer);
	FString ChunkIdSuffix;
	if (!FShaderLibraryNameInfo::ParsePakChunkId(ContainerName, ChunkId, ChunkIdSuffix) || ChunkIdSuffix.IsEmpty())
	{
		return FString();
	}
	int32 DashIndex = INDEX_NONE;
	const FString Token = ContainerName.FindChar(TEXT('-'), DashIndex) ? ContainerName.Left(DashIndex) : ContainerName;
	return Token.LeftChop(ChunkIdSuffix.Len());
}

// Resolves a container name (redirect hint or derived base name) to a non-external container. Returns nullptr when the name is empty, unknown or external.
static FContainerTargetSpec* FindResidentContainerByName(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets, const FString& ContainerName)
{
	if (ContainerName.IsEmpty())
	{
		return nullptr;
	}
	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		if (DoesContainerNameMatchSpec(ContainerTarget->Name.ToString(), ContainerName))
		{
			return IsExternalContainer(*ContainerTarget) ? nullptr : ContainerTarget.Get();
		}
	}
	return nullptr;
}

// Redirect destination for an IAD container: its hinted base, else DefaultDestination (the global redirect container).
static FContainerTargetSpec* FindIADShaderRedirectDestinationForContainer(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets,
	const FContainerTargetSpec& IADContainer, FContainerTargetSpec* DefaultDestination)
{
	if (IADContainer.IADShaderRedirectContainer.IsEmpty())
	{
		return DefaultDestination;
	}
	if (FContainerTargetSpec* Base = FindIADShaderRedirectBase(ContainerTargets, IADContainer))
	{
		return Base;
	}

	UE_LOGF(LogIoStore, Error,
		"IAD shader redirect container '%ls' for '%ls' does not match any non-external container; falling back to '%ls'.",
		*IADContainer.IADShaderRedirectContainer, *IADContainer.Name.ToString(), DefaultDestination ? *DefaultDestination->Name.ToString() : TEXT("<none>"));
	return DefaultDestination;
}

// Returns true if the target file's basename (filename without directory or extension) matches the canonical proxy name
// for the given container and format -- that is, "ShaderArchive-<Project>_Chunk<ContainerId>[Suffix]-<Format>" as produced
// by AddShaderLibraryHeaderToContainerTarget. Used by the override pipeline to distinguish a container's OWN canonical
// shader library entry from foreign sources that may have been redirected into the container by DefaultPakFileRules
static bool DoesTargetFileMatchCanonicalProxyName(const FContainerTargetFile& TargetFile, const FContainerTargetSpec& Container, const TCHAR* ProjectName, const FString& FormatAndPlatformName)
{
	const FString ExpectedProxyName = GetShaderChunkNameFromPakChunk(Container.Name.ToString(), ProjectName, *FormatAndPlatformName, GetContainerChunkId(Container));
	return FPathViews::GetBaseFilename(TargetFile.NormalizedSourcePath) == ExpectedProxyName;
}

// Adds a new container target file that acts as a proxy for shader libraries that are re-assigned to a new container target.
static FContainerTargetFile* AddShaderLibraryHeaderToContainerTarget(FContainerTargetSpec* ContainerTarget, const FStringView& PakChunkName, const TCHAR* ProjectName, const TCHAR* InFormatAndPlatformName)
{
	check(ContainerTarget);
	FContainerTargetFile& ShaderLibraryTargetFile = ContainerTarget->TargetFiles.AddDefaulted_GetRef();
	ShaderLibraryTargetFile.ContainerTarget = ContainerTarget;
	ShaderLibraryTargetFile.NormalizedSourcePath = GetShaderChunkNameFromPakChunk(PakChunkName, ProjectName, InFormatAndPlatformName, GetContainerChunkId(*ContainerTarget));
	ShaderLibraryTargetFile.ChunkType = EContainerChunkType::ShaderCodeLibrary;
	ShaderLibraryTargetFile.SourceSize = 0llu;
	ShaderLibraryTargetFile.ChunkId = FIoChunkId::InvalidChunkId;
	return &ShaderLibraryTargetFile;
}

// Returns true if the container target has any shader library target file of the specified format.
static bool HasContainerShaderLibraryFormat(const FContainerTargetSpec& InContainerTarget, FStringView InFormatAndPlatformName)
{
	for (const FContainerTargetFile& TargetFile : InContainerTarget.TargetFiles)
	{
		if (TargetFile.ChunkType == EContainerChunkType::ShaderCodeLibrary &&
			TargetFile.NormalizedSourcePath.Contains(InFormatAndPlatformName))
		{
			return true;
		}
	}
	return false;
}

// Returns the name of the project that is being packaged and all target shader-platform formats.
static bool GetPackagedProjectNameAndTargetFormats(TConstArrayView<TUniquePtr<FContainerTargetSpec>> InContainerTargets, FString& OutProjectName, FString& OutProjectDir, TArray<FString>& OutFormatAndPlatformNames)
{
	OutProjectName.Empty();
	OutProjectDir.Empty();
	OutFormatAndPlatformNames.Empty();

	// Read project name from command line, since FApp::GetProjectName() returns "UnrealPak" instead of the project that is being packaged and `-ProjectName=` is not a required command line argument.
	// The first command line argument is always the *.uproject filename.
	{
		FString ProjectFilename;
		const TCHAR* CmdLine = FCommandLine::GetOriginal();
		if (FParse::Token(CmdLine, ProjectFilename, false, TEXT(' ')))
		{
			OutProjectName = FPaths::GetBaseFilename(ProjectFilename);
			OutProjectDir = FPaths::GetPath(ProjectFilename);
		}
		else
		{
			return false;
		}
	}

	// Heuristic to find all shader formats relevant for the container targets.
	FContainerTargetFileIterator{ InContainerTargets, EContainerChunkType::ShaderCodeLibrary }
		.ForEachTargetFile([&OutProjectName, &OutFormatAndPlatformNames](FContainerTargetFile& TargetFile) -> void {
			FShaderLibraryNameInfo LibraryNameInfo;
			LibraryNameInfo.ParseFromFilename(*TargetFile.NormalizedSourcePath);
			OutFormatAndPlatformNames.AddUnique(LibraryNameInfo.GetFormatAndPlatformName());
		});

	return !OutProjectName.IsEmpty() && !OutFormatAndPlatformNames.IsEmpty();
}

void FIoStoreShaderLibraryProcessor::BuildSharedMaterializationCanonicalTables(FContainerTargetFileIterator& TargetFileIterator, const FString& CookedDir, const FString& OutputDir)
{
	// Early out
	if (!CVarShaderRuntimeMaterializationEnabled.GetValueOnAnyThread() || GetShaderLibraryDematerializationConfig().Mode == EShaderLibrarySelection::None)
	{
		return;
	}

	// Aggregate all valid platforms
	TSet<TPair<FName, EShaderPlatform>> Platforms;
	TargetFileIterator.ForEachTargetFile([&](FContainerTargetFile& TargetFile)
	{
		// Try to parse name, append if valid
		if (FShaderLibraryNameInfo NameInfo; ParseIoStoreShaderLibraryName(NameInfo, *TargetFile.NormalizedSourcePath))
		{
			if (const EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(NameInfo.ShaderFormatName); Platform != SP_NumPlatforms && ShouldDematerializeArchive(NameInfo.ChunkName))
			{
				Platforms.Emplace(InPlace, NameInfo.ShaderFormatName, Platform);
			}
		}
	});

	// Just default to the core count
	const int32 NumWorkers = FMath::Max(1, FPlatformMisc::NumberOfCores());

	// Build canonical table per platform
	for (auto&& [PlatformName, Platform] : Platforms)
	{
		// Platform may not have a runtime, that's fine
		IShaderRuntime* Runtime = FShaderRuntimeRegistry::Get().GetRuntime(Platform);
		if (!Runtime)
		{
			continue;
		}
		
		// May not have materialization, also fine
		IShaderRuntimeMaterializer* Materializer = Runtime->GetMaterializer();
		if (!Materializer)
		{
			continue;
		}

		TUniquePtr<IShaderMaterializerBuilderDXIL> OwnedBuilder = IShaderMaterializerBuilderDXIL::Create(*Materializer);
		IShaderMaterializerBuilderDXIL* Builder = OwnedBuilder.Get();

		UE_LOGF(LogIoStore, Display, "Surveying all archives for platform %d with %d workers", static_cast<int32>(Platform), NumWorkers);
		
		TArray<FShaderRuntimeCanonicalTable*> WorkerTables;
		WorkerTables.SetNum(NumWorkers);
		
		// Create a table per worker
		for (int32 i = 0; i < NumWorkers; i++)
		{
			WorkerTables[i] = Materializer->CreateCanonicalTable();
		}

		// Survey archives matching this platform
		TargetFileIterator.ForEachTargetFile([&](FContainerTargetFile& TargetFile) 
		{
			FShaderLibraryNameInfo LibraryNameInfo;
			if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, *TargetFile.NormalizedSourcePath))
			{
				return;
			}
				
			// Skip irrelevant archives
			if (ShaderFormatToLegacyShaderPlatform(LibraryNameInfo.ShaderFormatName) != Platform)
			{
				return;
			}

			// Unselected archives ship as cooked and stay out of the table
			if (!ShouldDematerializeArchive(LibraryNameInfo.ChunkName))
			{
				return;
			}

			// Dematerialize all assigned shaders
#if WITH_EDITORONLY_DATA
			if (TUniquePtr<FSerializedShaderArchiveBuffer> const* Assigned = AllAssignedSerializedShaders.Find(&TargetFile))
			{
				UE_LOGF(LogIoStore, Display, "  Surveying pre-assigned '%ls': %d shaders", *TargetFile.NormalizedSourcePath, (*Assigned)->ShaderEntries.Num());
				DematerializeSurveyArchive(Builder, **Assigned, WorkerTables, NumWorkers);
				return;
			}
#endif
				
			// Dematerialize all pending shaders
			FShaderLibraryNameInfo FileNameInfo;
			FSerializedShaderArchiveBuffer SerializedShaders;
			if (LoadSerializedShaders(TargetFile, SerializedShaders, false, &FileNameInfo))
			{
				UE_LOGF(LogIoStore, Display, "  Surveying '%ls': %d shaders", *TargetFile.NormalizedSourcePath, SerializedShaders.ShaderEntries.Num());
				DematerializeSurveyArchive(Builder, SerializedShaders, WorkerTables, NumWorkers);
			}
		});

		// Merge the worker tables
		FShaderRuntimeCanonicalTable* SurveyTable = Materializer->CreateCanonicalTable();
		Builder->Merge(SurveyTable, WorkerTables);

		// Prune the merged table to the budget at hand
		FShaderRuntimeCanonicalTable* CanonicalTable = Materializer->CreateCanonicalTable();
		Builder->Prune(CanonicalTable, SurveyTable);
		Builder->Commit(CanonicalTable);
		
		// Cleanup
		Builder->Discard(SurveyTable);
		for (FShaderRuntimeCanonicalTable* Table : WorkerTables)
		{
			Builder->Discard(Table);
		}
		
		// Setup context
		FSharedMaterializationContext& Context = SharedCanonicalTables.Add(Platform);
		Context.Materializer = Materializer;
		Context.Builder = MoveTemp(OwnedBuilder);
		Context.LocalCanonicalTable = CanonicalTable;
		
		// Try to load a frozen canonical table
		FString FrozenTablePath = FPaths::Combine(FPaths::ProjectDir(), TEXT("Build"), TEXT("ShaderMaterialization"),
			FString::Printf(TEXT("FrozenCanonicalTable-%s.bin"), *PlatformName.ToString()));
		
		// The frozen chunk holds the table and the group dictionary, a bare table is the older layout
		TArray<uint8> FrozenChunk;
		TConstArrayView<uint8> FrozenTableData;
		TConstArrayView<uint8> FrozenDictionaryData;
		if (IFileManager::Get().FileExists(*FrozenTablePath))
		{
			// A frozen table that can't be read would ship a table the shipped archives don't match
			if (!FFileHelper::LoadFileToArray(FrozenChunk, *FrozenTablePath) || !ShaderMaterializationChunk::Read(FrozenChunk, FrozenTableData, FrozenDictionaryData))
			{
				UE_LOGF(LogIoStore, Fatal, "Frozen canonical table '%ls' could not be read, it is truncated or from another chunk version. Regenerate the frozen table (see the canonical table artifact of a fresh staging run) and check it in, or remove it to ship the local table", *FrozenTablePath);
			}

			TUniquePtr<FArchive> FrozenAr = MakeUnique<FMemoryReaderView>(FrozenTableData);
			if (FrozenAr)
			{
				FShaderRuntimeCanonicalTable* FrozenTable = Materializer->CreateCanonicalTable();
				Materializer->Serialize(FrozenTable, *FrozenAr);

				// A frozen table from another engine revision can't be used
				if (FrozenAr->IsError())
				{
					UE_LOGF(LogIoStore, Fatal, "Frozen canonical table '%ls' failed to deserialize, the canonical table format changed since it was frozen. A format change must check in a regenerated frozen table (see the canonical table artifact of a fresh staging run) in the same change, or remove it to ship the local table", *FrozenTablePath);
				}
				else
				{
					Builder->BuildDematerializationTree(FrozenTable);
					Builder->Commit(FrozenTable);

					Context.CanonicalTable = FrozenTable;
					Context.bUsingFrozenTable = true;
					Context.Dictionary.Append(FrozenDictionaryData.GetData(), FrozenDictionaryData.Num());

					UE_LOGF(LogIoStore, Display, "Loaded frozen canonical table from '%ls', %d dictionary bytes", *FrozenTablePath, FrozenDictionaryData.Num());
				}
			}
		}

		if (!Context.bUsingFrozenTable)
		{
			Context.CanonicalTable = CanonicalTable;
			UE_LOGF(LogIoStore, Display, "No frozen canonical table found at '%ls', using local", *FrozenTablePath);
		}

		// Shape census against the shipping table, two strided sample passes, unless it already carries shapes
		if (IShaderMaterializerBuilderDXIL::IsClusteringEnabled() && !Builder->HasShapeTable(Context.CanonicalTable))
		{
			int32 ArchiveCount = 0;
			TargetFileIterator.ForEachTargetFile([&](FContainerTargetFile& TargetFile)
			{
				FShaderLibraryNameInfo LibraryNameInfo;
				if (ParseIoStoreShaderLibraryName(LibraryNameInfo, *TargetFile.NormalizedSourcePath) && ShaderFormatToLegacyShaderPlatform(LibraryNameInfo.ShaderFormatName) == Platform && ShouldDematerializeArchive(LibraryNameInfo.ChunkName))
				{
					ArchiveCount++;
				}
			});

			UE_LOGF(LogIoStore, Display, "Shape census for platform %d: every shader of %d archives, %d workers", static_cast<int32>(Platform), ArchiveCount, NumWorkers);

			TArray<FShaderRuntimeCanonicalTable*> ShapeWorkers;
			ShapeWorkers.SetNum(NumWorkers);

			// One pass over every dematerialized archive into fresh worker tables
			auto SurveyPass = [&](const char* Name)
			{
				for (int32 i = 0; i < NumWorkers; i++)
				{
					ShapeWorkers[i] = Materializer->CreateCanonicalTable();
				}

				const double PassStart = FPlatformTime::Seconds();

				TargetFileIterator.ForEachTargetFile([&](FContainerTargetFile& TargetFile)
				{
					// Only the archives that are dematerialized feed the shape census
					FShaderLibraryNameInfo LibraryNameInfo;
					if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, *TargetFile.NormalizedSourcePath) || ShaderFormatToLegacyShaderPlatform(LibraryNameInfo.ShaderFormatName) != Platform || !ShouldDematerializeArchive(LibraryNameInfo.ChunkName))
					{
						return;
					}

#if WITH_EDITORONLY_DATA
					if (TUniquePtr<FSerializedShaderArchiveBuffer> const* Assigned = AllAssignedSerializedShaders.Find(&TargetFile))
					{
						SurveyClusterShapesArchive(Builder, Context.CanonicalTable, **Assigned, ShapeWorkers, NumWorkers);
						return;
					}
#endif

					FShaderLibraryNameInfo FileNameInfo;
					FSerializedShaderArchiveBuffer SerializedShaders;
					if (LoadSerializedShaders(TargetFile, SerializedShaders, false, &FileNameInfo))
					{
						SurveyClusterShapesArchive(Builder, Context.CanonicalTable, SerializedShaders, ShapeWorkers, NumWorkers);
					}
				});

				UE_LOGF(LogIoStore, Display, "Shape census %s took %.1fs", Name, FPlatformTime::Seconds() - PassStart);
			};

			auto DiscardWorkers = [&]()
			{
				for (FShaderRuntimeCanonicalTable* Worker : ShapeWorkers)
				{
					Builder->Discard(Worker);
				}
			};

			// Pass one counts the windows, Prune selects the shapes
			SurveyPass("Train Pass");
			FShaderRuntimeCanonicalTable* CensusTable = Materializer->CreateCanonicalTable();
			Builder->Merge(CensusTable, ShapeWorkers);
			Builder->Prune(Context.CanonicalTable, CensusTable);
			Builder->Discard(CensusTable);
			DiscardWorkers();

			// Pass two tiles with the selected shapes and learns the predictors, Commit seals the section
			SurveyPass("Predictor Pass");
			Builder->Merge(Context.CanonicalTable, ShapeWorkers);
			Builder->Commit(Context.CanonicalTable);
			DiscardWorkers();
		}

		// Group dictionary, the frozen one or trained on groups laid out from every archive
		const int64 DictionaryBytes = static_cast<int64>(CVarShaderLibraryDictionarySize.GetValueOnAnyThread()) * 1024 * 1024;
		if (DictionaryBytes > 0 && !Context.bUsingFrozenTable)
		{
			const double TrainStart = FPlatformTime::Seconds();
			const bool bColumnGroups = IsShaderRuntimeBitExactEnabled() && FShaderColumnLayoutDXIL::IsEnabled();
			const int64 TrainBytes = FMath::Max<int64>(1, static_cast<int64>(CVarShaderLibraryDictionaryTrain.GetValueOnAnyThread()) * 1024 * 1024);

			// The engine groups of every archive, their counts share out the training budget
			TMap<const FContainerTargetFile*, FIoStoreShaderCodeArchiveHeader> Headers;
			int64 TotalGroups = 0;
			TargetFileIterator.ForEachTargetFile([&](FContainerTargetFile& TargetFile)
			{
				FShaderLibraryNameInfo LibraryNameInfo;
				if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, *TargetFile.NormalizedSourcePath) || ShaderFormatToLegacyShaderPlatform(LibraryNameInfo.ShaderFormatName) != Platform || !ShouldDematerializeArchive(LibraryNameInfo.ChunkName))
				{
					return;
				}

				FSerializedShaderArchiveBuffer Loaded;
				const FSerializedShaderArchiveBuffer* Archive = nullptr;
#if WITH_EDITORONLY_DATA
				if (TUniquePtr<FSerializedShaderArchiveBuffer> const* Assigned = AllAssignedSerializedShaders.Find(&TargetFile))
				{
					Archive = Assigned->Get();
				}
#endif
				if (!Archive && LoadSerializedShaders(TargetFile, Loaded, false, nullptr))
				{
					Archive = &Loaded;
				}

				if (Archive)
				{
					FIoStoreShaderCodeArchiveHeader& Header = Headers.Add(&TargetFile);
					FIoStoreShaderCodeArchive::CreateIoStoreShaderCodeArchiveHeader(LibraryNameInfo.ShaderPlatformName, *Archive, Header);
					TotalGroups += Header.ShaderGroupEntries.Num();
				}
			});

			TArray<TArray<uint8>> Samples;
			TargetFileIterator.ForEachTargetFile([&](FContainerTargetFile& TargetFile)
			{
				FShaderLibraryNameInfo LibraryNameInfo;
				if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, *TargetFile.NormalizedSourcePath) || ShaderFormatToLegacyShaderPlatform(LibraryNameInfo.ShaderFormatName) != Platform || !ShouldDematerializeArchive(LibraryNameInfo.ChunkName))
				{
					return;
				}

				FSerializedShaderArchiveBuffer Loaded;
				const FSerializedShaderArchiveBuffer* Archive = nullptr;
#if WITH_EDITORONLY_DATA
				if (TUniquePtr<FSerializedShaderArchiveBuffer> const* Assigned = AllAssignedSerializedShaders.Find(&TargetFile))
				{
					Archive = Assigned->Get();
				}
#endif
				if (!Archive && LoadSerializedShaders(TargetFile, Loaded, false, nullptr))
				{
					Archive = &Loaded;
				}

				const FIoStoreShaderCodeArchiveHeader* Header = Headers.Find(&TargetFile);
				if (Archive && Header && TotalGroups > 0)
				{
					const int64 TargetBytes = TrainBytes * Header->ShaderGroupEntries.Num() / TotalGroups;
					GatherDictionarySamples(Context, *Archive, *Header, TargetBytes, bColumnGroups, Samples);
				}
			});

			int64 SampleBytes = 0;
			for (const TArray<uint8>& Sample : Samples)
			{
				SampleBytes += Sample.Num();
			}

			TrainShaderGroupDictionary(Samples, DictionaryBytes, Context.Dictionary);
			if (!Context.Dictionary.IsEmpty())
			{
				ShaderMaterializationChunk::PadDictionary(Context.Dictionary);
			}

			UE_LOGF(
				LogIoStore, Display,
				"Group dictionary for platform %d: %d sampled groups, %lld KB laid out, %d KB dictionary in %.1fs",
				static_cast<int32>(Platform), Samples.Num(), SampleBytes / 1024, Context.Dictionary.Num() / 1024, FPlatformTime::Seconds() - TrainStart
			);
		}

		// Serialize the shipping table (frozen or local)
		TArray<uint8> TableData;
		FMemoryWriter TableAr(TableData);
		Materializer->Serialize(Context.CanonicalTable, TableAr);

		// The registry's chunk carries the table and the group dictionary
		TArray<uint8> ChunkData;
		ShaderMaterializationChunk::Write(TableData, Context.Dictionary, ChunkData);

		// Create io-chunk, save it as MaterializationCanonical-[SP]
		Context.TableChunk.ChunkId = ShaderCodeArchive::GetCanonicalTableChunkId(PlatformName);
		Context.TableChunk.CodeIoBuffer = FIoBuffer(FIoBuffer::Clone, ChunkData.GetData(), ChunkData.Num());
		Context.TableChunk.LoadOrderFactor = 0;

		// Diagnostic
		UE_LOGF(
			LogIoStore, Display,
			"Canonical table for platform %d packaged as IoChunk '%ls' (%ls, %d bytes, %d dictionary bytes)",
			static_cast<int32>(Platform), *LexToString(Context.TableChunk.ChunkId), *PlatformName.ToString(), TableData.Num(), Context.Dictionary.Num()
		);

		// Upload canonical table as build artifact if enabled
		if (CVarShaderLibraryUploadCanonicalTableArtifacts.GetValueOnAnyThread())
		{
			const FString BaseOutputPath = GIsBuildMachine ? GetBuildMachineArtifactBasePath() : FPaths::ProjectSavedDir();
			
			FString ArtifactPath = FPaths::Combine(BaseOutputPath, TEXT("ShaderMaterialization"), FString::Printf(TEXT("FrozenCanonicalTable-%s.bin"), *PlatformName.ToString()));
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(ArtifactPath), true);
			
			TUniquePtr<FArchive> ArtifactAr(IFileManager::Get().CreateFileWriter(*ArtifactPath));
			if (ArtifactAr)
			{
				ArtifactAr->Serialize(ChunkData.GetData(), ChunkData.Num());
				UE_LOGF(LogIoStore, Display, "Canonical table artifact written to '%ls'", *ArtifactPath);
			}
		}
	}
}

void FIoStoreShaderLibraryProcessor::RecordShaderLibraryAssignment(const FContainerTargetFile& TargetFile, const FShaderLibraryNameInfo& LibraryNameInfo, FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader)
{
	if (!bWriteLibraryAssignment)
	{
		return;
	}

	FShaderLibraryAssignment& Assignment = ShaderLibraryAssignments.AddDefaulted_GetRef();
	Assignment.LibraryName = LibraryNameInfo.ChunkName;
	Assignment.FormatAndPlatformName = LibraryNameInfo.GetFormatAndPlatformName();
	Assignment.bIsGlobal = IsTargetFileGlobalShaderLibrary(TargetFile);
	if (const FContainerTargetSpec* ContainerTarget = TargetFile.ContainerTarget)
	{
		Assignment.CodeContainerName = ContainerTarget->Name;
		Assignment.bIsIAD = ContainerTarget->bIsIAD;
		Assignment.bIsOnDemand = IsOnDemandContainer(*ContainerTarget);
		// Containers encrypted with the default key have an invalid key guid
		Assignment.bIsEncrypted = EnumHasAnyFlags(ContainerTarget->ContainerFlags, EIoContainerFlags::Encrypted);
		Assignment.EncryptionKeyGuid = ContainerTarget->EncryptionKeyGuid;
	}
	// Group chunk ids are final here (library-scoped when scoping is on), so they are the ids the runtime installs
	Assignment.ShaderGroups.Reserve(IoStoreLibraryHeader.ShaderGroupIoHashes.Num());
	for (int32 GroupIndex = 0; GroupIndex < IoStoreLibraryHeader.ShaderGroupIoHashes.Num(); ++GroupIndex)
	{
		FShaderLibraryAssignment::FShaderGroup& Group = Assignment.ShaderGroups.AddDefaulted_GetRef();
		Group.ChunkId = IoStoreLibraryHeader.ShaderGroupIoHashes[GroupIndex];
		IoStoreLibraryHeader.ForEachShaderInGroup(GroupIndex, [&Group](int32 ShaderIndex)
		{
			Group.ShaderIndices.Add(ShaderIndex);
		});
	}
	// The header is what ships and is no longer needed once the library is converted
	Assignment.ShaderMapHashes = MoveTemp(IoStoreLibraryHeader.ShaderMapHashes);
	Assignment.ShaderHashes = MoveTemp(IoStoreLibraryHeader.ShaderHashes);
}

void FIoStoreShaderLibraryProcessor::WriteShaderLibraryAssignment() const
{
	TMap<FString, TArray<const FShaderLibraryAssignment*>> AssignmentsByFormat;
	for (const FShaderLibraryAssignment& Assignment : ShaderLibraryAssignments)
	{
		AssignmentsByFormat.FindOrAdd(Assignment.FormatAndPlatformName).Add(&Assignment);
	}

	for (const TPair<FString, TArray<const FShaderLibraryAssignment*>>& Pair : AssignmentsByFormat)
	{
		// Condensed, the hash lists dominate the file size
		FString JsonText;
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&JsonText);
		Writer->WriteObjectStart();
		Writer->WriteValue(TEXT("Version"), ShaderLibraryAssignmentVersion);
		Writer->WriteValue(TEXT("FormatAndPlatform"), Pair.Key);
		Writer->WriteArrayStart(TEXT("Libraries"));
		TMap<FString, const FShaderLibraryAssignment*> FirstAssignmentByName;
		int32 NumWrittenLibraries = 0;
		for (const FShaderLibraryAssignment* Assignment : Pair.Value)
		{
			const FShaderLibraryAssignment*& FirstAssignment = FirstAssignmentByName.FindOrAdd(Assignment->LibraryName, Assignment);
			if (FirstAssignment != Assignment)
			{
				// A library staged into several containers (Global goes into pakChunkEarly and pakchunk0) is the same library
				if (FirstAssignment->ShaderMapHashes == Assignment->ShaderMapHashes && FirstAssignment->ShaderHashes == Assignment->ShaderHashes
					&& FirstAssignment->ShaderGroups == Assignment->ShaderGroups)
				{
					UE_LOGF(LogIoStore, Display, "Shader library '%ls' (%ls) is staged in '%ls' and '%ls' with the same shaders; recording it once", *Assignment->LibraryName, *Pair.Key, *FirstAssignment->CodeContainerName.ToString(), *Assignment->CodeContainerName.ToString());
					continue;
				}
				// Consumers key libraries by name and reject the whole file, so fail here where the cause is
				UE_LOGF(LogIoStore, Error, "Shader library '%ls' (%ls) is assigned more than once with different shaders; consumers keyed by library name cannot use this assignment", *Assignment->LibraryName, *Pair.Key);
			}
			++NumWrittenLibraries;

			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("Library"), Assignment->LibraryName);
			Writer->WriteValue(TEXT("CodeContainer"), Assignment->CodeContainerName.ToString());
			Writer->WriteValue(TEXT("IsGlobal"), Assignment->bIsGlobal);
			Writer->WriteValue(TEXT("IsIAD"), Assignment->bIsIAD);
			Writer->WriteValue(TEXT("IsOnDemand"), Assignment->bIsOnDemand);
			Writer->WriteValue(TEXT("IsEncrypted"), Assignment->bIsEncrypted);
			if (Assignment->EncryptionKeyGuid.IsValid())
			{
				Writer->WriteValue(TEXT("EncryptionKeyGuid"), Assignment->EncryptionKeyGuid.ToString());
			}
			Writer->WriteArrayStart(TEXT("ShaderMaps"));
			for (const FShaderHash& Hash : Assignment->ShaderMapHashes)
			{
				Writer->WriteValue(Hash.ToString());
			}
			Writer->WriteArrayEnd();
			Writer->WriteArrayStart(TEXT("Shaders"));
			for (const FShaderHash& Hash : Assignment->ShaderHashes)
			{
				Writer->WriteValue(Hash.ToString());
			}
			Writer->WriteArrayEnd();
			// Shaders are indices into the library's Shaders, which keeps the file small
			Writer->WriteArrayStart(TEXT("Groups"));
			for (const FShaderLibraryAssignment::FShaderGroup& Group : Assignment->ShaderGroups)
			{
				Writer->WriteObjectStart();
				Writer->WriteValue(TEXT("ChunkId"), LexToString(Group.ChunkId));
				Writer->WriteArrayStart(TEXT("Shaders"));
				for (const int32 ShaderIndex : Group.ShaderIndices)
				{
					Writer->WriteValue(ShaderIndex);
				}
				Writer->WriteArrayEnd();
				Writer->WriteObjectEnd();
			}
			Writer->WriteArrayEnd();
			Writer->WriteObjectEnd();
		}
		Writer->WriteArrayEnd();
		Writer->WriteObjectEnd();
		Writer->Close();

		const FString ArtifactPath = FPaths::Combine(LibraryAssignmentDir, FString::Printf(TEXT("ShaderLibraryAssignment-%s.json"), *Pair.Key));
		if (FFileHelper::SaveStringToFile(JsonText, *ArtifactPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOGF(LogIoStore, Display, "Shader library assignment for %d libraries written to '%ls'", NumWrittenLibraries, *ArtifactPath);
		}
		else
		{
			UE_LOGF(LogIoStore, Error, "Failed to write shader library assignment '%ls'", *ArtifactPath);
		}
	}
}

void FIoStoreShaderLibraryProcessor::ProcessShaderLibraries(const FIoStoreArguments& Arguments, TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets, FIoStoreShaderLibraryOutput& Output, IIoStoreWriter* GlobalIoStoreWriter)
{
	IOSTORE_CPU_SCOPE(ProcessShaderLibraries);

	const double LibraryStart = FPlatformTime::Seconds();
	TArray<FString> FormatAndPlatformNames;
	FString ProjectName;
	FString ProjectDir;

	// Cache input arguments
	PackageStore = Arguments.PackageStore.Get();
	ShaderLibraryInputs = Arguments.bHasSelectedShaderLibraryInputs ? &Arguments.ShaderLibraryInputs : nullptr;
	ShaderOodleCompressor = Arguments.ShaderOodleCompressor;
	ShaderOodleLevel = Arguments.ShaderOodleLevel;

	// Resolve the packaged project name and directory from the .uproject path on the command line.
	// FApp::GetProjectName() returns "UnrealPak" in this context, so we must derive it from the command line.
	GetPackagedProjectNameAndTargetFormats(ContainerTargets, ProjectName, ProjectDir, FormatAndPlatformNames);

	// A DLC pass only sees its own libraries and would overwrite the assignment of the base game
	bWriteLibraryAssignment = IsLibraryAssignmentEnabled() && !Arguments.IsDLC();
	if (bWriteLibraryAssignment)
	{
		if (Arguments.CookedDir.IsEmpty() || ProjectName.IsEmpty())
		{
			UE_LOGF(LogIoStore, Error, "Shader library assignment requested but the cooked directory or project name is unknown, not writing it");
			bWriteLibraryAssignment = false;
		}
		else
		{
			LibraryAssignmentDir = FPaths::Combine(Arguments.CookedDir, ProjectName, TEXT("Metadata"), TEXT("ChunkManifest"));
		}
	}

	FContainerTargetFileIterator TargetFileIterator;

	if (IsChunkOverrideEnabled(ProjectDir))
	{
#if WITH_EDITORONLY_DATA
		UE_LOGF(LogIoStore, Display, "Shader library chunk override is enabled");

		// Resolve [ShaderCodeLibrary.PakChunkOverride] +FormatTargetContainer entries before proxy generation, so the
		// subsequent proxy/drop/assign passes can consult FormatToOverrideContainer. Pass the cook's format list so
		// the resolver can drop rules whose format isn't produced (catches typos and cross-platform misconfiguration).
		ResolveFormatTargetContainerOverrides(ContainerTargets, FormatAndPlatformNames);

		// Mark containers for exclusion and route their packages to the destination so the override pipeline's
		// remaining passes skip them. Runs after ResolveFormatTargetContainerOverrides so format-target overrides win.
		BuildShaderAssignmentRedirects(ContainerTargets);

		//@lh-todo:
		//  We need to generate all target files for ShaderCodeLibrary chunks. The shader library headers for both IAD and non-IAD
		//  must be put into non-IAD containers, so they are always mounted and immediately installed.
		//  We shouldn't put those headers into the IAD containers just to move them back out into non-IAD containers.
		//  Clean up this code so that ProcessShaderLibraryFromTargetFile() can emplace shader library headers
		//  and shader code entries into separate containers; Also see 'MoveShaderLibraryTOCsToInstalledContainers' below.
		// Proxy shader library targets
		{
			IOSTORE_CPU_SCOPE(ProxyShaderLibraryTargets);

			if (!ProjectName.IsEmpty() && !FormatAndPlatformNames.IsEmpty())
			{
				// Add proxy target files for all containers that don't contain a shader library yet.
				// This provides the shader library targets for pakchunks that were overridden but didn't have an assigned shader library previously.
				//
				// When a format is listed in [ShaderCodeLibrary.PakChunkOverride] +FormatTargetContainer, only its override
				// container gets a proxy. All other containers are skipped for that format because their shaders will be
				// redirected into the override container during AssignShaderArchives, and any pre-existing source target
				// files for that format in other containers will be dropped post-preload.
				for (const FString& FormatAndPlatformName : FormatAndPlatformNames)
				{
					if (FContainerTargetSpec* const* OverrideTarget = FormatToOverrideContainer.Find(FormatAndPlatformName))
					{
						FContainerTargetSpec* OverrideContainer = *OverrideTarget;
						// The override container can legitimately contain other shader libraries that don't satisfy the
						// "this container has its canonical library" question.
						// Those foreign sources get dropped by the drop pass below; here we only care whether the canonical
						// proxy already exists. If it doesn't, add it -- the proxy is what AssignShaderArchives runs against
						// to produce the consolidated override library.
						bool bHasCanonicalProxy = false;
						for (const FContainerTargetFile& ExistingTargetFile : OverrideContainer->TargetFiles)
						{
							if (ExistingTargetFile.ChunkType == EContainerChunkType::ShaderCodeLibrary &&
								DoesTargetFileMatchCanonicalProxyName(ExistingTargetFile, *OverrideContainer, *ProjectName, FormatAndPlatformName))
							{
								bHasCanonicalProxy = true;
								break;
							}
						}
						if (!bHasCanonicalProxy)
						{
							FContainerTargetFile* ProxyTargetFile = AddShaderLibraryHeaderToContainerTarget(OverrideContainer, OverrideContainer->Name.ToString(), *ProjectName, *FormatAndPlatformName);
							UE_LOGF(LogIoStore, Display, "Add shader library proxy target file '%ls' to override container '%ls' (format '%ls')",
								*ProxyTargetFile->NormalizedSourcePath, *OverrideContainer->Name.ToString(), *FormatAndPlatformName);
						}
					}
					else
					{
						for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
						{
							// Redirected containers don't get a proxy; the destination's proxy/source picks up their shaders.
							if (ContainersRedirectedFromAssignment.Contains(ContainerTarget.Get()))
							{
								continue;
							}

							// prevent duplicate shader library created in ondemand containers.
							if (EnumHasAnyFlags(ContainerTarget->ContainerFlags, EIoContainerFlags::OnDemand))
							{
								UE_LOGF(LogIoStore, Display, "Skipping shader library proxy for ondemand twin container '%ls' (shaders stay in its installed base container)", *ContainerTarget->Name.ToString());
								continue;
							}
							if (!HasContainerShaderLibraryFormat(*ContainerTarget, FormatAndPlatformName))
							{
								// Add new proxy target file for shader library, since it doesn't have one in the current container target for this format.
								FContainerTargetFile* ProxyTargetFile = AddShaderLibraryHeaderToContainerTarget(ContainerTarget.Get(), ContainerTarget->Name.ToString(), *ProjectName, *FormatAndPlatformName);
								UE_LOGF(LogIoStore, Display, "Add shader library proxy target file '%ls' to container '%ls'", *ProxyTargetFile->NormalizedSourcePath, *ContainerTarget->Name.ToString());
							}
						}
					}
				}
			}
			else
			{
				// If no other container had any shader libraries we could obtain the shader formats from,
				// skip creating proxy targets as there is nothing to re-assign shaders to (e.g. when packaging a Server).
				UE_LOGF(LogIoStore, Display, "Skipped shader library proxy targets due to missing shader format information from other containers (%d total)", ContainerTargets.Num());
			}
		}

		// Cache all target files and sort them by chunk dependency to ensure we deduplicate redundant shadermaps as tight as possible. 
		{
			for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
			{
				BuildContainerTargetChunkDependencies(ContainerTarget.Get());
			}

			TargetFileIterator.ResetCache(ContainerTargets, EContainerChunkType::ShaderCodeLibrary);
			TargetFileIterator.SortByChunkDependency(ContainerTargetToChunkDependencies);
		}

		// Preload all shader archives, so we can re-assign shaders to their targets from monolithic libraries
		{
			IOSTORE_CPU_SCOPE(PreloadShaderLibraries);
			TargetFileIterator.ForEachTargetFile([this, &Arguments, &Output](FContainerTargetFile& TargetFile) -> void {
				if (!IsTargetFileExcludedFromChunkReassignment(TargetFile) && !PreloadShaderArchive(TargetFile))
				{
					UE_LOGF(LogIoStore, Warning, "Failed preloading shader library '%ls'", *TargetFile.NormalizedSourcePath);
				}
			});
		}

		// Normalize monolithic shader library source target files to the per-pakchunk "_Chunk<N>" naming form.
		// When the cooker emits a single shared shader library per format (e.g. "ShaderArchive-<Project>-PCD3D_SM6-PCD3D_SM6")
		// instead of pre-chunked libraries, the source target file's name lacks the "_Chunk<N>" suffix that the runtime uses
		// to look up a shader library on pakchunk mount (see FNamedShaderLibrary::OnPakFileMounted). Rewrite the source path
		// here, after preload has finished reading from it, so that AssignShaderArchives and ConvertToIoStoreShaderLibrary
		// produce ChunkIds that match the runtime's expected name pattern for the container the library lives in.
		{
			IOSTORE_CPU_SCOPE(NormalizeMonolithicShaderLibraryNames);
			static constexpr FStringView ChunkNameToken = TEXTVIEW("_Chunk");
			TargetFileIterator.ForEachTargetFile([this, &ProjectName](FContainerTargetFile& TargetFile) -> void {
				if (IsTargetFileExcludedFromChunkReassignment(TargetFile))
				{
					return;
				}
				FShaderLibraryNameInfo LibraryNameInfo;
				if (!LibraryNameInfo.ParseFromFilename(*TargetFile.NormalizedSourcePath))
				{
					return;
				}
				// Detect the "_Chunk<N>" suffix produced by AddShaderLibraryHeaderToContainerTarget. If absent, the file is
				// a monolithic source library that needs to be remapped onto its container's pakchunk identity.
				const int32 ChunkSuffixPos = LibraryNameInfo.ChunkName.Find(ChunkNameToken, ESearchCase::CaseSensitive, ESearchDir::FromEnd);
				const int32 DigitPosAfterChunkToken = ChunkSuffixPos + ChunkNameToken.Len();
				const bool bAlreadyChunked = ChunkSuffixPos != INDEX_NONE
					&& DigitPosAfterChunkToken < LibraryNameInfo.ChunkName.Len()
					&& FChar::IsDigit(LibraryNameInfo.ChunkName[DigitPosAfterChunkToken]);
				if (bAlreadyChunked)
				{
					return;
				}
				check(TargetFile.ContainerTarget);

				// If the container name doesn't parse as "pakchunk<N>" and the chunk assigner didn't supply a chunk ID, renaming would silently alias chunk 0. 
				// Keep the cook-emitted name instead; such a library can still be loaded by opening it explicitly by name
				{
					int32 ParsedChunkId = INDEX_NONE;
					FString ParsedChunkIdSuffix;
					const FString ContainerName = TargetFile.ContainerTarget->Name.ToString();
					if (!FShaderLibraryNameInfo::ParsePakChunkId(ContainerName, ParsedChunkId, ParsedChunkIdSuffix)
						&& GetContainerChunkId(*TargetFile.ContainerTarget) == INDEX_NONE)
					{
						UE_LOGF(LogIoStore, Display,
							"Skipping pakchunk normalization of monolithic shader library '%ls': container '%ls' does not parse as pakchunk<N> and has no assigner-supplied chunk ID. "
							"The library keeps its cooked name and will not be found via pakchunk mount lookup; open it explicitly by name if it must be loaded.",
							*TargetFile.NormalizedSourcePath, *ContainerName);
						return;
					}
				}

				const FString OldName = TargetFile.NormalizedSourcePath;
				TargetFile.NormalizedSourcePath = GetShaderChunkNameFromPakChunk(
					TargetFile.ContainerTarget->Name.ToString(),
					*ProjectName,
					*LibraryNameInfo.GetFormatAndPlatformName(),
					GetContainerChunkId(*TargetFile.ContainerTarget));
				TargetFile.ChunkId = FIoChunkId::InvalidChunkId;

				// Mirror the normalized base name into DestinationPath so the .utoc directory index reflects the same library name as the IoChunkId
				// This is mainly cosmetic as the library is loaded by IoChunkId
				if (!TargetFile.DestinationPath.IsEmpty())
				{
					const FString OldDestinationPath = TargetFile.DestinationPath;
					const FString DestDir = FPaths::GetPath(TargetFile.DestinationPath);
					const FString DestExt = FPaths::GetExtension(TargetFile.DestinationPath, /*bIncludeDot=*/true);
					TargetFile.DestinationPath = DestDir.IsEmpty()
						? TargetFile.NormalizedSourcePath + DestExt
						: DestDir / (TargetFile.NormalizedSourcePath + DestExt);

					UE_LOGF(LogIoStore, Display,
						"Renamed monolithic shader library DestinationPath '%ls' to '%ls' for container '%ls'",
						*OldDestinationPath, *TargetFile.DestinationPath, *TargetFile.ContainerTarget->Name.ToString());
				}

				UE_LOGF(LogIoStore, Display,
					"Normalized monolithic shader library source '%ls' to '%ls' for container '%ls'",
					*OldName, *TargetFile.NormalizedSourcePath, *TargetFile.ContainerTarget->Name.ToString());
			});
		}

		// Normalization can map several source libraries in one container onto the same name, e.g. the base game library and
		// each embedded plugin's library in pakchunk0 all become "<Project>_Chunk0". The shader library ChunkId is derived from
		// that name alone, so keep one target file per name. The dropped files' shaders were already pooled during preload and
		// the survivor is rebuilt from that pool in AssignShaderArchives.
		{
			IOSTORE_CPU_SCOPE(DropDuplicateNormalizedShaderLibraries);
			bool bDroppedAny = false;
			for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
			{
				TSet<FString> SeenLibraryNames;
				for (auto Iter = ContainerTarget->TargetFiles.CreateIterator(); Iter; ++Iter)
				{
					if (Iter->ChunkType != EContainerChunkType::ShaderCodeLibrary)
					{
						continue;
					}
					if (IsTargetFileExcludedFromChunkReassignment(*Iter))
					{
						continue;
					}
					bool bAlreadySeen = false;
					SeenLibraryNames.Add(FPaths::GetCleanFilename(Iter->NormalizedSourcePath), &bAlreadySeen);
					if (bAlreadySeen)
					{
						UE_LOGF(LogIoStore, Display,
							"Dropping duplicate shader library target '%ls' (destination '%ls') from container '%ls'; another target file already produces this library",
							*Iter->NormalizedSourcePath, *Iter->DestinationPath, *ContainerTarget->Name.ToString());
						Iter.RemoveCurrent();
						bDroppedAny = true;
					}
				}
			}

			// TArray::RemoveCurrent invalidates the iterator's cached FContainerTargetFile pointers.
			if (bDroppedAny)
			{
				TargetFileIterator.ResetCache(ContainerTargets, EContainerChunkType::ShaderCodeLibrary);
				TargetFileIterator.SortByChunkDependency(ContainerTargetToChunkDependencies);
			}
		}

		// Drop shader library source target files for overridden formats from any container that is NOT the override target.
		// Their shaders were already pooled into AllMonolithicShaderArchives during preload, and the override container
		// will receive every shader for that format in AssignShaderArchives. Leaving these files in place would produce
		// stale empty target files in the wrong containers, and the iterator would still try to convert them.
		if (FormatToOverrideContainer.Num() > 0)
		{
			IOSTORE_CPU_SCOPE(DropOverriddenFormatSourceFiles);
			bool bDroppedAny = false;
			for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
			{
				for (auto Iter = ContainerTarget->TargetFiles.CreateIterator(); Iter; ++Iter)
				{
					if (Iter->ChunkType != EContainerChunkType::ShaderCodeLibrary)
					{
						continue;
					}
					if (IsTargetFileExcludedFromChunkReassignment(*Iter))
					{
						continue;
					}
					FShaderLibraryNameInfo LibraryNameInfo;
					if (!LibraryNameInfo.ParseFromFilename(*Iter->NormalizedSourcePath))
					{
						continue;
					}
					const FString FormatAndPlatformName = LibraryNameInfo.GetFormatAndPlatformName();
					if (FContainerTargetSpec* const* OverrideTarget = FormatToOverrideContainer.Find(FormatAndPlatformName))
					{
						const bool bIsInOverrideContainer = (*OverrideTarget == ContainerTarget.Get());
						// Drop unless this target file is the override container's canonical proxy.
						const bool bIsCanonicalProxy = bIsInOverrideContainer &&
							DoesTargetFileMatchCanonicalProxyName(*Iter, *ContainerTarget, *ProjectName, FormatAndPlatformName);
						if (!bIsCanonicalProxy)
						{
							UE_LOGF(LogIoStore, Display,
								"Dropping shader library target '%ls' from container '%ls'; format '%ls' is overridden to container '%ls'",
								*Iter->NormalizedSourcePath, *ContainerTarget->Name.ToString(), *FormatAndPlatformName, *(*OverrideTarget)->Name.ToString());
							Iter.RemoveCurrent();
							bDroppedAny = true;
						}
					}
				}
			}

			// TArray::RemoveCurrent invalidates the iterator's cached FContainerTargetFile pointers.
			// Rebuild the iterator before the assign pass uses it again.
			if (bDroppedAny)
			{
				TargetFileIterator.ResetCache(ContainerTargets, EContainerChunkType::ShaderCodeLibrary);
				TargetFileIterator.SortByChunkDependency(ContainerTargetToChunkDependencies);
			}
		}

		// On-demand containers: shadermaps shared with resident containers outside their dependency chain go to the common ancestor.
		BuildIADSplitPromotions(ContainerTargets);
		// Every on-demand container with a base now depends on it, whether or not anything was promoted, so re-sort to assign each base and ancestor first.
		TargetFileIterator.SortByChunkDependency(ContainerTargetToChunkDependencies);

		// Now assign shader archives to their final target files
		{
			IOSTORE_CPU_SCOPE(AssignShaderArchives);
			TargetFileIterator.ForEachTargetFile([this, &Arguments, &Output](FContainerTargetFile& TargetFile) -> void {
				if (!IsTargetFileExcludedFromChunkReassignment(TargetFile) && !AssignShaderArchives(TargetFile))
				{
					UE_LOGF(LogIoStore, Warning, "Failed assigning shader archives for target library '%ls'", *TargetFile.NormalizedSourcePath);
				}
			});
		}

		// Report what the redirect cost each destination (no-op when no redirects fired).
		LogShaderRedirectStats();
#else
		UE_LOGF(LogIoStore, Warning, "Shader library chunk override is enabled, but not supported (WITH_EDITORONLY_DATA=0)");
#endif // WITH_EDITORONLY_DATA
	}
	else
	{
		UE_LOGF(LogIoStore, Display, "Shader library chunk override is disabled");

		TargetFileIterator.ResetCache(ContainerTargets, EContainerChunkType::ShaderCodeLibrary);
	}

	// Build all canonical tables, only a pass that ships the global container ships the table its libraries need
	if (GlobalIoStoreWriter)
	{
		BuildSharedMaterializationCanonicalTables(TargetFileIterator, Arguments.CookedDir, FPaths::GetPath(Arguments.GlobalContainerPath));
	}

	{
		IOSTORE_CPU_SCOPE(ConvertShaderLibraries);
		TargetFileIterator.ForEachTargetFile([this, &Arguments, &Output, &ProjectDir](FContainerTargetFile& TargetFile) -> void {
			if (!ProcessShaderLibraryFromTargetFile(Arguments, TargetFile, Output, ProjectDir))
			{
				UE_LOGF(LogIoStore, Warning, "Failed converting shader library '%ls'", *TargetFile.NormalizedSourcePath);
			}
		});
	}

	// Fallback twins are appended to their containers only now, the iterator above holds pointers into the target file arrays
	for (FContainerTargetFile& FallbackTargetFile : PendingFallbackTargetFiles)
	{
		FContainerTargetSpec* FallbackContainerTarget = FallbackTargetFile.ContainerTarget;
		FallbackContainerTarget->TargetFiles.Add(MoveTemp(FallbackTargetFile));
	}
	PendingFallbackTargetFiles.Empty();

	// Append canonical table chunks directly to global.utoc and discard tables
	for (auto& [Platform, Ctx] : SharedCanonicalTables)
	{
		if (GlobalIoStoreWriter && Ctx.TableChunk.CodeIoBuffer.DataSize() > 0)
		{
			FIoWriteOptions WriteOptions;
			WriteOptions.DebugName = TEXT("MaterializationCanonicalTable");
			GlobalIoStoreWriter->Append(Ctx.TableChunk.ChunkId, MoveTemp(Ctx.TableChunk.CodeIoBuffer), WriteOptions);
			UE_LOGF(LogIoStore, Display, "Appended canonical table IoChunk '%ls' to global container", *LexToString(Ctx.TableChunk.ChunkId));
		}

		// Discard local table (if separate from shipping table)
		if (Ctx.LocalCanonicalTable && Ctx.LocalCanonicalTable != Ctx.CanonicalTable)
		{
			Ctx.Builder->Discard(Ctx.LocalCanonicalTable);
			Ctx.LocalCanonicalTable = nullptr;
		}
		// Discard shipping table (frozen or local)
		if (Ctx.CanonicalTable)
		{
			Ctx.Builder->Discard(Ctx.CanonicalTable);
			Ctx.CanonicalTable = nullptr;
		}
	}

	{
		IOSTORE_CPU_SCOPE(UpdatePackageStoreShaders);
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			for (FCookedPackage* Package : ContainerTarget->Packages)
			{
				UpdatePackageStoreShaders(Package, ContainerTarget->Name);
			}
		}
	}

	// Transfer ownership of shader information (all previously allocated FShaderInfo entries) to the container targets
	{
		IOSTORE_CPU_SCOPE(AddShaderCodeToContainer);
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			AddAllReferencedShadersToContainerTarget(ContainerTarget.Get(), Output);
		}
	}

	// Finally, move all shader library header chunks from OnDemand containers back into their equivalent standard containers.
	// This ensures the header (or table-of-content rather) is installed before any shaders are loaded on-demand.
	// The alternative would be to install the header from the OnDemand container as soon as its mounted,
	// but that eliminates the purpose of OnDemand data and would unnecessarily increase download sizes.
	if (IsChunkOverrideEnabled(ProjectDir))
	{
		IOSTORE_CPU_SCOPE(MoveShaderLibraryTOCsToInstalledContainers);

		FContainerTargetSpec* PrimaryContainerForOnDemandShaderLibTOC = FindPrimaryContainerForOnDemandShaderLibTOC(ContainerTargets);

		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			if (const int32 ChunkId = GetConditionalChunkId(*ContainerTarget, true); ChunkId != INDEX_NONE)
			{
				for (auto Iter = ContainerTarget->TargetFiles.CreateIterator(); Iter; ++Iter)
				{
					if (Iter->ChunkType == EContainerChunkType::ShaderCodeLibrary)
					{
						// We found a shader code library chunk in an OnDemand container.
						if (FContainerTargetSpec* NewContainerTarget = FindNonOnDemandContainerTarget(ContainerTargets, PrimaryContainerForOnDemandShaderLibTOC, ChunkId))
						{
							// Move the target file into the regular container.
							UE_LOGF(LogIoStore, Display, "Moved ShaderCodeLibrary header '%ls' (ChunkId='%ls') out of OnDemand container '%ls' into regular container '%ls'",
								*Iter->NormalizedSourcePath, *LexToString(Iter->ChunkId), *ContainerTarget->Name.ToString(), *NewContainerTarget->Name.ToString());
							NewContainerTarget->TargetFiles.Add(MoveTemp(*Iter));
							Iter.RemoveCurrent();
						}
						else
						{
							UE_LOGF(LogIoStore, Error, "Failed to move ShaderCodeLibrary header '%ls' (ChunkId='%ls') out of OnDemand container '%ls'",
								*Iter->NormalizedSourcePath, *LexToString(Iter->ChunkId), *ContainerTarget->Name.ToString());
						}
					}
				}
			}
		}
	}

#if WITH_EDITORONLY_DATA
	// Dump shader chunk re-assignment to text file if debug information is enabled
	if (IsChunkOverrideEnabled(ProjectDir) && IsChunkOverrideDebugEnabled())
	{
		for (const FString& FormatAndPlatformName : FormatAndPlatformNames)
		{
			LogChunkOverrideStats(FName(FormatAndPlatformName));

			const FString DebugLibFolder = FSerializedShaderArchive::MakeDebugDirectory();
			IFileManager::Get().MakeDirectory(*DebugLibFolder, true);
			const FString DebugFilename = DebugLibFolder / FString::Printf(TEXT("ShaderChunkOverride-%s.txt"), *FormatAndPlatformName);
			if (TUniquePtr<FArchive> DebugFileWriter = TUniquePtr<FArchive>(IFileManager::Get().CreateFileWriter(*DebugFilename)))
			{
				if (!DumpChunkOverrideDebugInfo(FName(FormatAndPlatformName), *DebugFileWriter))
				{
					UE_LOGF(LogIoStore, Warning, "Failed to save debug output: '%ls'", *DebugFilename);
				}
			}
		}
	}
#endif

	if (bWriteLibraryAssignment)
	{
		WriteShaderLibraryAssignment();
	}

	const double LibraryEnd = FPlatformTime::Seconds();
	UE_LOGF(LogIoStore, Display, "Shaders processed in %.2f seconds", LibraryEnd - LibraryStart);
}

bool FIoStoreShaderLibraryProcessor::ProcessShaderLibraryFromTargetFile(const FIoStoreArguments& Arguments, FContainerTargetFile& TargetFile, FIoStoreShaderLibraryOutput& Output, const FString& ProjectDir)
{
	IOSTORE_CPU_SCOPE(ConvertShaderLibrary);

	FContainerTargetSpec* ContainerTarget = TargetFile.ContainerTarget;
	checkf(ContainerTarget, TEXT("Target file for shader library '%s' is missing its parent node (ContainerTarget is null)"), *TargetFile.NormalizedSourcePath);

	FSerializedShaderArchiveBuffer LoadedSerializedShaders;
	const FSerializedShaderArchiveBuffer* FallbackSerializedShaders = nullptr;

	if (IsChunkOverrideEnabled(ProjectDir) && !IsTargetFileExcludedFromChunkReassignment(TargetFile))
	{
#if WITH_EDITORONLY_DATA
		// Find shader archive that was assigned to the current target file and convert it into an IoStore shader library
		if (TUniquePtr<FSerializedShaderArchiveBuffer> const* SerializedShaders = AllAssignedSerializedShaders.Find(&TargetFile))
		{
			if (!ConvertToIoStoreShaderLibrary(TargetFile, **SerializedShaders, ProjectDir, nullptr))
			{
				return false;
			}

			FShaderLibraryNameInfo LibraryNameInfo;
			if (ParseIoStoreShaderLibraryName(LibraryNameInfo, *TargetFile.NormalizedSourcePath) && WantsFallbackArchive(LibraryNameInfo))
			{
				FallbackSerializedShaders = SerializedShaders->Get();
			}
		}
		else
		{
			return true; // Ok, no shader library assigned to this targe file
		}
#else
		ensureMsgf(false, TEXT("Cannot re-assign shader archives, because WITH_EDITORONLY_DATA=0"));
		return false;
#endif // WITH_EDITORONLY_DATA
	}
	else
	{
		// Without chunk override, convert shader library directly from archive chunk to pakchunk
		FShaderLibraryNameInfo LibraryNameInfo;
		if (!LoadSerializedShaders(TargetFile, LoadedSerializedShaders, false, &LibraryNameInfo))
		{
			return false;
		}
		ShaderMapAssetAssociations.Append(LoadedSerializedShaders.GetShaderMapAssetAssociations());

		// Keep track of old and new pakchunks if debug information is enabled (also for non-chunked targets)
		if (IsChunkOverrideDebugEnabled())
		{
			AddShaderMapsToPakChunkDebugInfo(TargetFile, LoadedSerializedShaders, FName(LibraryNameInfo.GetFormatAndPlatformName()), ChunkAssignment_Old | ChunkAssignment_New);
		}

		if (!ConvertToIoStoreShaderLibrary(TargetFile, LoadedSerializedShaders, ProjectDir, nullptr))
		{
			return false;
		}

		if (WantsFallbackArchive(LibraryNameInfo))
		{
			FallbackSerializedShaders = &LoadedSerializedShaders;
		}
	}

	const bool bIsGlobalShaderLibrary = IsTargetFileGlobalShaderLibrary(TargetFile);
	const FShaderInfo::EShaderType ShaderType = bIsGlobalShaderLibrary ? FShaderInfo::Global : FShaderInfo::Normal;
	FlushCodeIoChunks(ContainerTarget, Output, ShaderType, true);

	// The twin reuses the conversion scratch, so it follows the flush
	if (FallbackSerializedShaders)
	{
		ConvertFallbackShaderLibrary(ContainerTarget, TargetFile.NormalizedSourcePath, *FallbackSerializedShaders, Output, ProjectDir);
	}

	return true;
}

bool FIoStoreShaderLibraryProcessor::WantsFallbackArchive(const FShaderLibraryNameInfo& LibraryNameInfo) const
{
	if (!GetShaderLibraryFallbackConfig().Selects(LibraryNameInfo.ChunkName))
	{
		return false;
	}

	// A twin of a library that keeps its original form is just a duplicate
	if (!ShouldDematerializeArchive(LibraryNameInfo.ChunkName))
	{
		if (GetShaderLibraryFallbackConfig().Mode == EShaderLibrarySelection::Select)
		{
			UE_LOGF(LogIoStore, Warning, "Shader library '%ls' is selected for a fallback twin but is not dematerialized, no twin is shipped", *LibraryNameInfo.GetLibraryName());
		}
		return false;
	}
	return SharedCanonicalTables.Contains(ShaderFormatToLegacyShaderPlatform(LibraryNameInfo.ShaderFormatName));
}

void FIoStoreShaderLibraryProcessor::ConvertFallbackShaderLibrary(FContainerTargetSpec* ContainerTarget, const FString& SourcePath, const FSerializedShaderArchiveBuffer& SerializedShaders, FIoStoreShaderLibraryOutput& Output, const FString& ProjectDir)
{
	FShaderLibraryNameInfo LibraryNameInfo;
	if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, *SourcePath))
	{
		return;
	}

	// The runtime opens the twin by this name next to the dematerialized library
	const FString FallbackFilename = FString::Printf(TEXT("ShaderArchive-%s-%s.ushaderbytecode"), *ShaderCodeArchive::GetFallbackLibraryName(LibraryNameInfo.ChunkName), *LibraryNameInfo.GetFormatAndPlatformName());
	FContainerTargetFile FallbackTargetFile;
	FallbackTargetFile.ContainerTarget = ContainerTarget;
	FallbackTargetFile.NormalizedSourcePath = FPaths::GetPath(SourcePath) / FallbackFilename;
	FallbackTargetFile.ChunkType = EContainerChunkType::ShaderCodeLibrary;
	FallbackTargetFile.ChunkId = FIoChunkId::InvalidChunkId;

	UE_LOGF(LogIoStore, Display, "Converting fallback shader library '%ls' for '%ls'", *FallbackTargetFile.NormalizedSourcePath, *LibraryNameInfo.GetLibraryName());
	if (!ConvertToIoStoreShaderLibrary(FallbackTargetFile, SerializedShaders, ProjectDir, &LibraryNameInfo.ChunkName))
	{
		UE_LOGF(LogIoStore, Warning, "Failed converting fallback shader library '%ls'", *FallbackTargetFile.NormalizedSourcePath);
		return;
	}

	// Global when the library it shadows is, and kept off the shadermaps so packages only link the primary copy
	const FShaderInfo::EShaderType ShaderType = IsGlobalShaderLibraryPath(SourcePath) ? FShaderInfo::Global : FShaderInfo::Normal;
	FlushCodeIoChunks(ContainerTarget, Output, ShaderType, false);

	PendingFallbackTargetFiles.Add(MoveTemp(FallbackTargetFile));
}

#if WITH_EDITORONLY_DATA

// Print the set of chunk dependency IDs to string for logging, e.g. "None", "0", "0, 1" etc.
static FString PrintChunkDependenciesToString(const TSet<int32>& InChunkDependencies)
{
	TStringBuilder<1024> OutString;
	if (InChunkDependencies.IsEmpty())
	{
		OutString.Append(TEXT("None"));
	}
	else
	{
		for (int32 ChunkId : InChunkDependencies)
		{
			if (OutString.Len() > 0)
			{
				OutString.Append(TEXT(", "));
			}
			OutString.Appendf(TEXT("%d"), ChunkId);
		}
	}
	return FString(OutString);
}

// Reads +FormatTargetContainer entries from [ShaderCodeLibrary.PakChunkOverride] in GEngineIni and resolves each one
// against the active container target list. Populates FormatToOverrideContainer for use by subsequent passes.
//
// Accepted ini schema:
//   [ShaderCodeLibrary.PakChunkOverride]
//   +FormatTargetContainer=(Format="PCD3D_SM5-PCD3D_SM5",Container="pakchunk0")
//   ...
//
// Format must match the full <ShaderFormat>-<ShaderPlatform> string parsed from a *.ushaderbytecode filename.
// Container is matched by boundary-aware comparison against FContainerTargetSpec::Name (see DoesContainerNameMatchSpec):
// the configured value must equal the container name exactly OR be the same name minus its '-<Platform>' suffix.
// So "pakchunk0" resolves to "pakchunk0-WindowsClient" or "pakchunk0-Windows", but NOT to "pakchunk00" or
// "pakchunk0optional". To target a suffix-bearing container, write its name in full (e.g. "pakchunk0optional").
void FIoStoreShaderLibraryProcessor::ResolveFormatTargetContainerOverrides(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets, TArrayView<const FString> InFormatAndPlatformNames)
{
	FormatToOverrideContainer.Empty();
	AllPackagesAcrossContainers.Empty();

	TArray<FString> ConfigEntries;
	GConfig->GetArray(TEXT("ShaderCodeLibrary.PakChunkOverride"), TEXT("FormatTargetContainer"), ConfigEntries, GEngineIni);

	for (const FString& Entry : ConfigEntries)
	{
		FString Format;
		FString Container;
		const TCHAR* Stream = *Entry;
		if (!FParse::Value(Stream, TEXT("Format="), Format) || !FParse::Value(Stream, TEXT("Container="), Container))
		{
			UE_LOGF(LogIoStore, Display,
				"Malformed [ShaderCodeLibrary.PakChunkOverride] +FormatTargetContainer entry '%ls' ignored. Expected '(Format=\"...\",Container=\"...\")'.",
				*Entry);
			continue;
		}

		// Validate the configured format actually appears in this cook. Catches typos and stray cross-platform config
		// (e.g. a PCD3D_SM5 rule running on a Console cook). Skipped if the cook produced no formats at all -- that case
		// is already reported elsewhere as "Skipped shader library proxy targets due to missing shader format information".
		if (InFormatAndPlatformNames.Num() > 0 && !InFormatAndPlatformNames.Contains(Format))
		{
			UE_LOGF(LogIoStore, Log,
				"FormatTargetContainer override for format '%ls' has no matching shader library in this cook; ignoring rule. "
				"Check spelling, or scope this config to platforms that produce the format.",
				*Format);
			continue;
		}

		// Resolve container by boundary-aware match against ContainerTarget->Name. The configured value must equal the
		// container name exactly, or be the same name minus its '-<Platform>' suffix. So "pakchunk32" matches
		// "pakchunk32-WindowsClient" but NOT "pakchunk320" or "pakchunk32optional". Plain substring matching would
		// silently mis-route shaders to a similarly-prefixed container.
		FContainerTargetSpec* ResolvedContainer = nullptr;
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			if (DoesContainerNameMatchSpec(ContainerTarget->Name.ToString(), Container))
			{
				ResolvedContainer = ContainerTarget.Get();
				break;
			}
		}
		if (!ResolvedContainer)
		{
			UE_LOGF(LogIoStore, Log,
				"FormatTargetContainer override for format '%ls' references container '%ls' which does not exist; ignoring rule.",
				*Format, *Container);
			continue;
		}

		// If the resolved target is an on-demand/IAD container, the existing TOC-move pass will still relocate the
		// shader library header out of it. Inform the user so the configuration's effect is unsurprising.
		if (IsOnDemandContainer(*ResolvedContainer))
		{
			UE_LOGF(LogIoStore, Display,
				"FormatTargetContainer override for format '%ls' targets IAD container '%ls'; "
				"shader code will land in this container, but the shader library TOC will still relocate per OnDemand rules.",
				*Format, *ResolvedContainer->Name.ToString());
		}

		if (FContainerTargetSpec** ExistingEntry = FormatToOverrideContainer.Find(Format))
		{
			UE_LOGF(LogIoStore, Error,
				"FormatTargetContainer override for format '%ls' is specified more than once; keeping the first mapping ('%ls') and ignoring the duplicate ('%ls').",
				*Format, *(*ExistingEntry)->Name.ToString(), *ResolvedContainer->Name.ToString());
			continue;
		}

		UE_LOGF(LogIoStore, Display,
			"FormatTargetContainer override active: format '%ls' -> container '%ls'",
			*Format, *ResolvedContainer->Name.ToString());
		FormatToOverrideContainer.Add(Format, ResolvedContainer);
	}

	// Populate AllPackagesAcrossContainers iff at least one override resolved. The override-target assignment path uses
	// this set as a permissive package filter for FEditorShaderCodeArchive::CreateNamedChunk -- effectively "include
	// every shadermap referenced by any package," which is the intended semantics for a format-redirect override.
	if (FormatToOverrideContainer.Num() > 0)
	{
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			for (const FCookedPackage* CookedPackage : ContainerTarget->Packages)
			{
				AllPackagesAcrossContainers.Add(CookedPackage->PackageName);
			}
		}
	}
}

bool FIoStoreShaderLibraryProcessor::IsTargetFileExcludedFromChunkReassignment(const FContainerTargetFile& TargetFile) const
{
	if (IsTargetFileGlobalShaderLibrary(TargetFile))
	{
		return true;
	}
#if WITH_EDITORONLY_DATA
	// Redirected containers take the non-override path; the destination picks up their shaders via
	// AdditionalAssignmentPackages.
	if (TargetFile.ContainerTarget != nullptr
		&& ContainersRedirectedFromAssignment.Contains(TargetFile.ContainerTarget))
	{
		return true;
	}
#endif
	return false;
}

void FIoStoreShaderLibraryProcessor::BuildShaderAssignmentRedirects(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets)
{
	ContainersRedirectedFromAssignment.Empty();
	AdditionalAssignmentPackages.Empty();

	const bool bRedirectIAD = !IsIADShaderAssignmentAllowed();

	// IAD redirect honors PrimaryContainerForIADShaderCodeRedirect (opt-in, with chunk0 fallback).
	// Named-pakchunk safety net always goes to chunk0 (kicks in when pak can't resolve the container's chunk ID).
	FContainerTargetSpec* IADDestination = bRedirectIAD ? FindIADShaderRedirectDestination(ContainerTargets) : nullptr;
	FContainerTargetSpec* NamedDestination = FindAlwaysInstalledContainer(ContainerTargets);

	bool bAnyIADRedirectHint = false;
	if (bRedirectIAD)
	{
		for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
		{
			if (IsIADContainer(*ContainerTarget) && !ContainerTarget->IADShaderRedirectContainer.IsEmpty())
			{
				bAnyIADRedirectHint = true;
				break;
			}
		}
	}

	if (!IADDestination && !NamedDestination && !bAnyIADRedirectHint)
	{
		// Without any destination, redirected containers fall through to normal override processing so no shadermaps are lost.
		UE_LOGF(LogIoStore, Display,
			"Shader assignment redirect skipped: no destination container available (configure [ShaderCodeLibrary.PakChunkOverride]:PrimaryContainerForIADShaderCodeRedirect or ensure a chunk0 container exists).");
		return;
	}

	// Containers that are values of FormatToOverrideContainer are explicit format-target destinations and
	// must keep their shader assignment regardless of IAD/named status -- ini-driven overrides win.
	TSet<const FContainerTargetSpec*> FormatTargetContainers;
	for (const TPair<FString, FContainerTargetSpec*>& Pair : FormatToOverrideContainer)
	{
		FormatTargetContainers.Add(Pair.Value);
	}

	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		const bool bIsIADRedirect = bRedirectIAD && IsIADContainer(*ContainerTarget);

		// Redirect non-numeric containers that lack a cook-emitted shader library. When a cook source is present,
		// the existing override pipeline handles naming via the bAlreadyChunked normalize skip.
		const bool bIsNamedRedirect = IsNonNumericPakChunkContainer(*ContainerTarget)
			&& GetContainerChunkId(*ContainerTarget) == INDEX_NONE
			&& !HasAnyShaderLibraryTargetFile(*ContainerTarget);

		if (!bIsIADRedirect && !bIsNamedRedirect)
		{
			// No redirect reason applies to this container, go to the next one
			continue;
		}

		if (FormatTargetContainers.Contains(ContainerTarget.Get()))
		{
			UE_LOGF(LogIoStore, Display,
				"Shader assignment redirect skipped for container '%ls': container is an explicit FormatTargetContainer override.",
				*ContainerTarget->Name.ToString());
			continue;
		}

		FContainerTargetSpec* Destination = bIsIADRedirect
			? FindIADShaderRedirectDestinationForContainer(ContainerTargets, *ContainerTarget, IADDestination)
			: NamedDestination;
		if (!Destination)
		{
			UE_LOGF(LogIoStore, Display,
				"Shader assignment redirect skipped for container '%ls': no destination resolved for reason '%ls'.",
				*ContainerTarget->Name.ToString(), bIsIADRedirect ? TEXT("IAD") : TEXT("non-numeric pakchunk name"));
			continue;
		}

		ContainersRedirectedFromAssignment.Add(ContainerTarget.Get());
		TSet<FName>& RedirectedPackages = AdditionalAssignmentPackages.FindOrAdd(Destination);
		for (const FCookedPackage* CookedPackage : ContainerTarget->Packages)
		{
			RedirectedPackages.Add(CookedPackage->PackageName);
		}

		// Merge each cook-emitted shader library into the monolithic archive so the destination's assign pass can
		// pull its shadermaps out, then drop the TargetFiles so this container produces no shader output of its
		// own and the TOC-move pass has nothing to relocate.
		int32 MergedTargetFiles = 0;
		for (auto Iter = ContainerTarget->TargetFiles.CreateIterator(); Iter; ++Iter)
		{
			if (Iter->ChunkType == EContainerChunkType::ShaderCodeLibrary)
			{
				if (!PreloadShaderArchive(*Iter))
				{
					UE_LOGF(LogIoStore, Warning,
						"Failed preloading shader library '%ls' from redirected container '%ls'; its shadermaps will not reach the destination.",
						*Iter->NormalizedSourcePath, *ContainerTarget->Name.ToString());
				}
				Iter.RemoveCurrent();
				++MergedTargetFiles;
			}
		}

		const TCHAR* Reason = bIsIADRedirect ? TEXT("IAD") : TEXT("non-numeric pakchunk name");
		UE_LOGF(LogIoStore, Display,
			"Shader assignment redirected: '%ls' -> '%ls' (%d packages, %d shader library target files merged into destination, reason: %ls)",
			*ContainerTarget->Name.ToString(), *Destination->Name.ToString(),
			ContainerTarget->Packages.Num(), MergedTargetFiles, Reason);
	}
}

void FIoStoreShaderLibraryProcessor::BuildIADSplitPromotions(TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets)
{
	IADSplitPromotions.Empty();
	if (!IsIADShaderAssignmentAllowed())
	{
		return;
	}

	// Resident containers that take part: they have chunk dependencies, are not external and keep their own shader assignment
	auto IsResidentParticipant = [this](const FContainerTargetSpec* ContainerTarget, const FContainerChunkDependency*& OutDependency) -> bool
	{
		OutDependency = ContainerTargetToChunkDependencies.Find(ContainerTarget);
		return OutDependency && OutDependency->ChunkId != INDEX_NONE && !OutDependency->bIsExternalContainer && !ContainersRedirectedFromAssignment.Contains(ContainerTarget);
	};

	// Resident container per chunk id, to turn a common ancestor chunk back into its container, and the resident containers referencing each shadermap
	TMap<int32, const FContainerTargetSpec*> ChunkIdToResidentContainer;
	TMap<FShaderHash, TArray<const FContainerTargetSpec*, TInlineAllocator<4>>> ResidentOwners;
	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		const FContainerChunkDependency* Dependency = nullptr;
		if (!IsResidentParticipant(ContainerTarget.Get(), Dependency))
		{
			continue;
		}
		if (!ChunkIdToResidentContainer.Contains(Dependency->ChunkId))
		{
			ChunkIdToResidentContainer.Add(Dependency->ChunkId, ContainerTarget.Get());
		}
		for (const FCookedPackage* CookedPackage : ContainerTarget->Packages)
		{
			if (const FShaderMapAssetAssociations::FAssociatedAssetData* AssetData = ShaderMapAssetAssociations.FindAsset(CookedPackage->PackageName))
			{
				for (const FShaderHash& ShaderMapHash : AssetData->ShaderMaps)
				{
					ResidentOwners.FindOrAdd(ShaderMapHash).AddUnique(ContainerTarget.Get());
				}
			}
		}
	}

	// On-demand containers that take part, each with its resident base resolved and its dependency chain extended by that base before any sharing is evaluated
	struct FOnDemandParticipant
	{
		const FContainerTargetSpec* Container = nullptr;
		const FContainerTargetSpec* Base = nullptr;
		const FContainerChunkDependency* Dependency = nullptr;
		TSet<FShaderHash> ShaderMaps;
	};
	TArray<FOnDemandParticipant> OnDemandParticipants;
	// The on-demand containers referencing each shadermap, as indices into OnDemandParticipants
	TMap<FShaderHash, TArray<int32, TInlineAllocator<4>>> OnDemandOwners;
	for (const TUniquePtr<FContainerTargetSpec>& IADContainer : ContainerTargets)
	{
		if (!IsIADContainer(*IADContainer) || ContainersRedirectedFromAssignment.Contains(IADContainer.Get()))
		{
			continue;
		}

		// A split twin names its base through the redirect hint. Any other on-demand container uses the resident container whose name is its own without the marker suffix.
		const FString BaseName = IADContainer->IADShaderRedirectContainer.IsEmpty() ? GetResidentBaseName(*IADContainer) : IADContainer->IADShaderRedirectContainer;
		const FContainerTargetSpec* Base = FindResidentContainerByName(ContainerTargets, BaseName);
		const FContainerChunkDependency* BaseDependency = Base ? ContainerTargetToChunkDependencies.Find(Base) : nullptr;
		FContainerChunkDependency* IADDependency = ContainerTargetToChunkDependencies.Find(IADContainer.Get());
		if (!BaseDependency || BaseDependency->ChunkId == INDEX_NONE || !IADDependency)
		{
			UE_LOGF(LogIoStore, Warning, "IAD split: no resident base '%ls' with a chunk id for '%ls'; its shadermaps stay on demand, nothing is deduplicated against a base, and shadermaps it shares with other containers have no installed home.",
				*BaseName, *IADContainer->Name.ToString());
			continue;
		}

		// The on-demand container requires its base installed, so the base and its ancestors are all parents for dedup
		IADDependency->ChunkDependencies.Add(BaseDependency->ChunkId);
		IADDependency->ChunkDependencies.Append(BaseDependency->ChunkDependencies);

		FOnDemandParticipant& Participant = OnDemandParticipants.AddDefaulted_GetRef();
		Participant.Container = IADContainer.Get();
		Participant.Base = Base;
		Participant.Dependency = IADDependency;
		for (const FCookedPackage* CookedPackage : IADContainer->Packages)
		{
			if (const FShaderMapAssetAssociations::FAssociatedAssetData* AssetData = ShaderMapAssetAssociations.FindAsset(CookedPackage->PackageName))
			{
				Participant.ShaderMaps.Append(AssetData->ShaderMaps);
			}
		}
		const int32 ParticipantIndex = OnDemandParticipants.Num() - 1;
		for (const FShaderHash& ShaderMapHash : Participant.ShaderMaps)
		{
			OnDemandOwners.FindOrAdd(ShaderMapHash).Add(ParticipantIndex);
		}
	}

	for (const FOnDemandParticipant& Participant : OnDemandParticipants)
	{
		const FContainerChunkDependency* IADDependency = Participant.Dependency;

		// A shadermap also referenced by a resident container outside the on-demand container's dependency chain, or by another on-demand container, has no home that is guaranteed mounted when this
		// container unmounts while the other copies' chunks are not installed. Assign it to the lowest common ancestor of the on-demand container and every such sharer: the ancestor is mounted whenever
		// any of them is in use, and all of them deduplicate against it. A resident sharer that is itself an ancestor already provides that home. Twins under one base meet at that base.
		TMap<const FContainerTargetSpec*, int32> NumPerDestination;
		int32 NumSharedWithResident = 0;
		int32 NumSharedWithOnDemand = 0;
		int32 NumWithoutDestination = 0;
		for (const FShaderHash& ShaderMapHash : Participant.ShaderMaps)
		{
			bool bAncestorOwner = false;
			bool bAnySharer = false;
			TSet<int32> CommonAncestors;
			auto IntersectSharer = [&IADDependency, &bAnySharer, &CommonAncestors](const TSet<int32>& SharerDependencies)
			{
				CommonAncestors = bAnySharer ? CommonAncestors.Intersect(SharerDependencies) : IADDependency->ChunkDependencies.Intersect(SharerDependencies);
				bAnySharer = true;
			};
			if (const TArray<const FContainerTargetSpec*, TInlineAllocator<4>>* Owners = ResidentOwners.Find(ShaderMapHash))
			{
				for (const FContainerTargetSpec* Owner : *Owners)
				{
					const FContainerChunkDependency* OwnerDependency = nullptr;
					IsResidentParticipant(Owner, OwnerDependency);
					if (IADDependency->ChunkDependencies.Contains(OwnerDependency->ChunkId))
					{
						bAncestorOwner = true;
						break;
					}
					IntersectSharer(OwnerDependency->ChunkDependencies);
				}
			}
			if (bAncestorOwner)
			{
				continue;
			}
			const bool bSharedWithResident = bAnySharer;
			if (const TArray<int32, TInlineAllocator<4>>* OwnerIndices = OnDemandOwners.Find(ShaderMapHash))
			{
				for (int32 OwnerIndex : *OwnerIndices)
				{
					const FOnDemandParticipant& Owner = OnDemandParticipants[OwnerIndex];
					if (Owner.Container == Participant.Container)
					{
						continue;
					}
					IntersectSharer(Owner.Dependency->ChunkDependencies);
				}
			}
			if (!bAnySharer)
			{
				continue;
			}
			if (bSharedWithResident)
			{
				++NumSharedWithResident;
			}
			else
			{
				++NumSharedWithOnDemand;
			}

			// Lowest common ancestor: the common chunk with the most ancestors of its own. Unrelated candidates at equal depth pick the lower chunk id for determinism.
			const FContainerTargetSpec* Destination = nullptr;
			int32 DestinationChunkId = INDEX_NONE;
			int32 DestinationDepth = -1;
			for (int32 ChunkId : CommonAncestors)
			{
				const FContainerTargetSpec* Candidate = ChunkIdToResidentContainer.FindRef(ChunkId);
				const FContainerChunkDependency* CandidateDependency = Candidate ? ContainerTargetToChunkDependencies.Find(Candidate) : nullptr;
				if (!CandidateDependency)
				{
					continue;
				}
				const int32 Depth = CandidateDependency->ChunkDependencies.Num();
				if (Depth > DestinationDepth || (Depth == DestinationDepth && ChunkId < DestinationChunkId))
				{
					Destination = Candidate;
					DestinationChunkId = ChunkId;
					DestinationDepth = Depth;
				}
			}
			if (!Destination)
			{
				++NumWithoutDestination;
				continue;
			}
			IADSplitPromotions.FindOrAdd(Destination).ShaderMaps.Add(ShaderMapHash);
			++NumPerDestination.FindOrAdd(Destination);
		}

		// Each destination needs the on-demand packages in its filter input so the promoted shadermaps pass the package filter
		FString DestinationSummary;
		for (const TPair<const FContainerTargetSpec*, int32>& Pair : NumPerDestination)
		{
			FIADSplitPromotion& Promotion = IADSplitPromotions.FindChecked(Pair.Key);
			for (const FCookedPackage* CookedPackage : Participant.Container->Packages)
			{
				Promotion.IADPackages.Add(CookedPackage->PackageName);
			}
			DestinationSummary += FString::Printf(TEXT("%s'%s' (%d)"), DestinationSummary.IsEmpty() ? TEXT("") : TEXT(", "), *Pair.Key->Name.ToString(), Pair.Value);
		}
		if (NumWithoutDestination > 0)
		{
			UE_LOGF(LogIoStore, Warning, "IAD split: %d of %d shadermaps in '%ls' are shared with containers outside its dependency chain but have no resident common ancestor; they stay on demand only.",
				NumWithoutDestination, Participant.ShaderMaps.Num(), *Participant.Container->Name.ToString());
		}
		UE_LOGF(LogIoStore, Display, "IAD split: '%ls' (base '%ls') shares %d of %d shadermaps with resident containers outside its dependency chain and %d more with other on-demand containers; those are assigned to their common ancestors %ls and the rest stay on demand.",
			*Participant.Container->Name.ToString(), *Participant.Base->Name.ToString(), NumSharedWithResident, Participant.ShaderMaps.Num(), NumSharedWithOnDemand, NumPerDestination.IsEmpty() ? TEXT("(none)") : *DestinationSummary);
	}
}

void FIoStoreShaderLibraryProcessor::BuildContainerTargetChunkDependencies(const FContainerTargetSpec* ContainerTarget)
{
	if (UChunkDependencyInfo* DependencyInfo = GetMutableDefault<UChunkDependencyInfo>())
	{
		FContainerChunkDependency& ContainerChunkDependency = ContainerTargetToChunkDependencies.Add(ContainerTarget);

		FString ContainerTargetChunkIdSuffix;
		bool bHasChunkId = FShaderLibraryNameInfo::ParsePakChunkId(ContainerTarget->Name.ToString(), ContainerChunkDependency.ChunkId, ContainerTargetChunkIdSuffix);
		if (!bHasChunkId)
		{
			// Named (non-numeric) containers don't parse to a chunk ID via the name. Fall back to the resolver so they
			// participate in dep-tree dedup against their parent chunks instead of producing a bloated library.
			const int32 ResolvedChunkId = GetContainerChunkId(*ContainerTarget);
			if (ResolvedChunkId != INDEX_NONE)
			{
				ContainerChunkDependency.ChunkId = ResolvedChunkId;
				bHasChunkId = true;
			}
		}
		if (bHasChunkId)
		{
			// Get chunk dependency tree to determine what shadermaps are already included in a parent chunk
			DependencyInfo->GetOrBuildChunkDependencyGraph(ContainerChunkDependency.ChunkId);
			DependencyInfo->GetChunkDependencies(ContainerChunkDependency.ChunkId, ContainerChunkDependency.ChunkDependencies);
			ContainerChunkDependency.ChunkDependencies.Remove(ContainerChunkDependency.ChunkId);
			// External containers (IAD or Optional) are not guaranteed to be installed alongside their dependent chunks,
			// so they must not act as parent dedup sources for shadermaps in child chunks.
			ContainerChunkDependency.bIsExternalContainer = IsExternalContainer(*ContainerTarget);

			// Log information about chunk dependencies for shader library
			UE_LOGF(LogIoStore, Display, "Processing chunk dependency for container '%ls': ChunkId=%d, bIsExternalContainer=%ls, ChunkDependencies=(%ls)",
				*ContainerTarget->Name.ToString(), ContainerChunkDependency.ChunkId, ContainerChunkDependency.bIsExternalContainer ? TEXT("Yes") : TEXT("No"),
				*PrintChunkDependenciesToString(ContainerChunkDependency.ChunkDependencies));
		}
	}
}

bool FIoStoreShaderLibraryProcessor::PreloadShaderArchive(const FContainerTargetFile& TargetFile)
{
	// Preload serialized shader archive for target file
	FShaderLibraryNameInfo LibraryNameInfo;
	FSerializedShaderArchiveBuffer SerializedShaders;
	const bool bIncludeTypeInfo = true;
	if (!LoadSerializedShaders(TargetFile, SerializedShaders, bIncludeTypeInfo, &LibraryNameInfo))
	{
		return false;
	}
	ShaderMapAssetAssociations.Append(SerializedShaders.GetShaderMapAssetAssociations());

	// Append serialized shaders to monolithic library so we can later create new chunks from it
	TUniquePtr<FEditorShaderCodeArchive>& MonolithicShaderArchive = AllMonolithicShaderArchives.FindOrAdd(LibraryNameInfo.GetFormatAndPlatformName());
	if (!MonolithicShaderArchive)
	{
		MonolithicShaderArchive = TUniquePtr<FEditorShaderCodeArchive>(new FEditorShaderCodeArchive(FName(LibraryNameInfo.GetFormatAndPlatformName())));
	}
	if (SerializedShaders.HasPreparedShaderCode())
	{
		MonolithicShaderArchive->AppendFromArchive(SerializedShaders, SerializedShaders.GetPreparedShaderCode(), ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook);
	}
	else
	{
		MonolithicShaderArchive->AppendFromArchive(SerializedShaders, SerializedShaders.GetShaderCodeView(), ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook);
	}

	// Keep track of old and new pakchunks if debug information is enabled
	if (IsChunkOverrideDebugEnabled())
	{
		AddShaderMapsToPakChunkDebugInfo(TargetFile, SerializedShaders, FName(LibraryNameInfo.GetFormatAndPlatformName()), ChunkAssignment_Old);
	}

	return true;
}

void FIoStoreShaderLibraryProcessor::AddShaderMapsToPakChunkDebugInfo(
	const FContainerTargetFile& TargetFile, const FSerializedShaderArchiveBuffer& SerializedShaders,
	FName FormatAndPlatformName, int32 ChunkAssignmentType)
{
	check(TargetFile.ContainerTarget);
	FMonolithicArchiveDebugInfo& DebugInfo = ChunkAssignmentDebugInfo.FindOrAdd(FormatAndPlatformName);
	for (const FShaderHash& ShaderMapHash : SerializedShaders.ShaderMapHashes)
	{
		FChunkAssignmentInfo& ShaderMapInfo = DebugInfo.ShaderMaps.FindOrAdd(ShaderMapHash);
		if ((ChunkAssignmentType & ChunkAssignment_New) != 0)
		{
			ShaderMapInfo.NewPakChunks.Add(TargetFile.ContainerTarget->Name);
		}
		if ((ChunkAssignmentType & ChunkAssignment_Old) != 0)
		{
			ShaderMapInfo.OldPakChunks.Add(TargetFile.ContainerTarget->Name);
		}
	}
}

void FIoStoreShaderLibraryProcessor::LogShaderRedirectStats() const
{
	if (AdditionalAssignmentPackages.IsEmpty())
	{
		return;
	}

	for (const TPair<const FContainerTargetSpec*, TSet<FName>>& Pair : AdditionalAssignmentPackages)
	{
		const FContainerTargetSpec* DestContainer = Pair.Key;
		const TSet<FName>& RedirectedPackages = Pair.Value;

		// Set of shadermaps already referenced by the destination's own packages, so we can count
		// only the shadermaps that the redirect actually pulled in beyond what was already there.
		TSet<FShaderHash> OwnPackageShaderMaps;
		for (const FCookedPackage* CookedPackage : DestContainer->Packages)
		{
			if (const FShaderMapAssetAssociations::FAssociatedAssetData* AssetData = ShaderMapAssetAssociations.FindAsset(CookedPackage->PackageName))
			{
				for (const FShaderHash& ShaderMapHash : AssetData->ShaderMaps)
				{
					OwnPackageShaderMaps.Add(ShaderMapHash);
				}
			}
		}

		// Walk redirected packages; count shadermaps that the destination wouldn't have included without the redirect.
		// Note: this is an upper bound -- some absorbed shadermaps may still be deduped against chunk-dependency parents
		// during AssignShaderArchives, so the destination's final archive may be slightly smaller than this number suggests.
		TSet<FShaderHash> AbsorbedShaderMaps;
		for (FName RedirectedPackageName : RedirectedPackages)
		{
			if (const FShaderMapAssetAssociations::FAssociatedAssetData* AssetData = ShaderMapAssetAssociations.FindAsset(RedirectedPackageName))
			{
				for (const FShaderHash& ShaderMapHash : AssetData->ShaderMaps)
				{
					if (!OwnPackageShaderMaps.Contains(ShaderMapHash))
					{
						AbsorbedShaderMaps.Add(ShaderMapHash);
					}
				}
			}
		}

		UE_LOGF(LogIoStore, Display,
			"Shader redirect: destination '%ls' absorbed up to %d shadermaps from %d redirected packages (upper bound -- chunk-dependency dedup may reduce the actual delta).",
			*DestContainer->Name.ToString(), AbsorbedShaderMaps.Num(), RedirectedPackages.Num());
	}
}

void FIoStoreShaderLibraryProcessor::LogChunkOverrideStats(FName FormatAndPlatformName)
{
	if (const FMonolithicArchiveDebugInfo* DebugInfo = ChunkAssignmentDebugInfo.Find(FormatAndPlatformName))
	{
		const int32 NumUniqueShaderMaps = DebugInfo->ShaderMaps.Num();

		int32 NumShaderMapCopiesInOldChunks = 0;
		int32 NumShaderMapCopiesInNewChunks = 0;

		for (const TPair<FShaderHash, FChunkAssignmentInfo>& Pair : DebugInfo->ShaderMaps)
		{
			NumShaderMapCopiesInOldChunks += Pair.Value.OldPakChunks.Num();
			NumShaderMapCopiesInNewChunks += Pair.Value.NewPakChunks.Num();
		}

		UE_LOGF(LogIoStore, Display,
			"Shader library collection %ls shadermap stats:\n"
			"  Unique shader maps:              %d\n"
			"  Shader map copies in old chunks: %d (%.3f : 1 ratio)\n"
			"  Shader map copies in new chunks: %d (%.3f : 1 ratio)",
			*FormatAndPlatformName.ToString(),
			NumUniqueShaderMaps,
			NumShaderMapCopiesInOldChunks,
			NumUniqueShaderMaps > 0 ? static_cast<double>(NumShaderMapCopiesInOldChunks) / static_cast<double>(NumUniqueShaderMaps) : 0.0,
			NumShaderMapCopiesInNewChunks,
			NumUniqueShaderMaps > 0 ? static_cast<double>(NumShaderMapCopiesInNewChunks) / static_cast<double>(NumUniqueShaderMaps) : 0.0
		);
	}
}

bool FIoStoreShaderLibraryProcessor::DumpChunkOverrideDebugInfo(FName FormatAndPlatformName, FArchive& Ar)
{
	if (!ChunkAssignmentDebugInfo.Contains(FormatAndPlatformName))
	{
		return false;
	}

	// Generate debug output text
	FUtf8String DebugOutput;

	auto AppendPakChunkNames = [&DebugOutput](const UTF8CHAR* InListName, const TArray<FName>& InPakChunks) -> void
		{
			DebugOutput.Appendf(UTF8TEXT("\n  %s: "), InListName);
			if (InPakChunks.IsEmpty())
			{
				DebugOutput.Append(UTF8TEXT("<None>"));
			}
			else
			{
				for (int32 PakChunkIndex = 0; PakChunkIndex < InPakChunks.Num(); ++PakChunkIndex)
				{
					if (PakChunkIndex > 0)
					{
						DebugOutput.Append(UTF8TEXT(", "));
					}
					DebugOutput.Append(TCHAR_TO_UTF8(*InPakChunks[PakChunkIndex].ToString()));
				}
			}
		};

	auto IsAssignmentUnchanged = [](const FChunkAssignmentInfo& InAssignment) -> bool
		{
			if (InAssignment.OldPakChunks.Num() != InAssignment.NewPakChunks.Num())
			{
				return false;
			}
			for (const FName& OldName : InAssignment.OldPakChunks)
			{
				if (!InAssignment.NewPakChunks.Contains(OldName))
				{
					return false;
				}
			}
			return true;
		};

	TOptional<int32> MaxNumIoChunksPerShadermap, MinNumIoChunksPerShadermap;
	uint64 TotalNumberOfIoChunksReferences = 0; // Used to determine average number of IoChunks per shadermap

	const FMonolithicArchiveDebugInfo& DebugInfo = ChunkAssignmentDebugInfo[FormatAndPlatformName];
	for (const TPair<FShaderHash, FChunkAssignmentInfo>& Pair : DebugInfo.ShaderMaps)
	{
		DebugOutput.Appendf("Shadermap %s", TCHAR_TO_UTF8(*Pair.Key.ToString()));
		{
			// Print old and new containers this shadermap resides in
			if (IsAssignmentUnchanged(Pair.Value))
			{
				AppendPakChunkNames(UTF8TEXT("Unchanged"), Pair.Value.OldPakChunks);
			}
			else
			{
				AppendPakChunkNames(UTF8TEXT("Old"), Pair.Value.OldPakChunks);
				AppendPakChunkNames(UTF8TEXT("New"), Pair.Value.NewPakChunks);
			}

			// Print IoChunks used by current shadermap
			DebugOutput.Append(UTF8TEXT("\n  IoChunks: "));
			if (const TArray<FIoChunkId>* IoChunkIds = ShaderMapToGroupChunkIds.Find(Pair.Key))
			{
				TotalNumberOfIoChunksReferences += static_cast<uint64>(IoChunkIds->Num());
				MaxNumIoChunksPerShadermap = FMath::Max<int32>(MaxNumIoChunksPerShadermap.Get(0), IoChunkIds->Num());
				MinNumIoChunksPerShadermap = FMath::Min<int32>(MinNumIoChunksPerShadermap.Get(MAX_int32), IoChunkIds->Num());

				for (int32 IoChunkIndex = 0; IoChunkIndex < IoChunkIds->Num(); ++IoChunkIndex)
				{
					if (IoChunkIndex > 0)
					{
						DebugOutput.Append(UTF8TEXT(", "));
					}
					DebugOutput.Append(TCHAR_TO_UTF8(*LexToString((*IoChunkIds)[IoChunkIndex])));
				}
			}
			else
			{
				DebugOutput.Append(UTF8TEXT("<None>"));
			}
		}
		DebugOutput.Append("\n\n");
	}

	const double AvgNumIoChunksPerShadermap = DebugInfo.ShaderMaps.Num() > 0 ? static_cast<double>(TotalNumberOfIoChunksReferences) / static_cast<double>(DebugInfo.ShaderMaps.Num()) : 0.0;

	// Write stats
	FUtf8String StatsOutput;

	StatsOutput.Appendf(
		UTF8TEXT("------------------------------------------\n")
		UTF8TEXT("Stats\n")
		UTF8TEXT("  Minimum IoChunks per shadermap: %d\n")
		UTF8TEXT("  Average IoChunks per shadermap: %.2f\n")
		UTF8TEXT("  Maximum IoChunks per shadermap: %d\n")
		UTF8TEXT("------------------------------------------\n\n"),
		MinNumIoChunksPerShadermap.Get(0),
		AvgNumIoChunksPerShadermap,
		MaxNumIoChunksPerShadermap.Get(0)
	);

	// Write debug output to file
	Ar.Serialize(StatsOutput.GetCharArray().GetData(), StatsOutput.Len() * sizeof(UTF8CHAR));
	Ar.Serialize(DebugOutput.GetCharArray().GetData(), DebugOutput.Len() * sizeof(UTF8CHAR));

	return true;
}

bool FIoStoreShaderLibraryProcessor::AssignShaderArchives(const FContainerTargetFile& TargetFile)
{
	// Convert shader format and platform name from *.ushaderbytecode filename
	FShaderLibraryNameInfo LibraryNameInfo;
	if (!ParseIoStoreShaderLibraryName(LibraryNameInfo, *TargetFile.NormalizedSourcePath))
	{
		return false;
	}

	// Get container for current target file and extract ChunkId from it
	const FContainerTargetSpec* ContainerTarget = TargetFile.ContainerTarget;
	check(ContainerTarget);

	// Gather all package names in container target
	TSet<FName> PackagesInChunk;
	for (const FCookedPackage* CookedPackage : ContainerTarget->Packages)
	{
		PackagesInChunk.Add(CookedPackage->PackageName);
	}

	// Pull in packages redirected here by BuildShaderAssignmentRedirects.
	if (const TSet<FName>* RedirectedPackages = AdditionalAssignmentPackages.Find(ContainerTarget))
	{
		PackagesInChunk.Append(*RedirectedPackages);
	}

	// Split IAD pair: the base also filters the IAD container's packages but keeps only its own and the promoted shadermaps (see below).
	// Own is everything in PackagesInChunk at this point, including packages redirected here.
	const FIADSplitPromotion* SplitPromotion = IADSplitPromotions.Find(ContainerTarget);
	TSet<FShaderHash> OwnShaderMaps;
	if (SplitPromotion)
	{
		for (FName PackageName : PackagesInChunk)
		{
			if (const FShaderMapAssetAssociations::FAssociatedAssetData* AssetData = ShaderMapAssetAssociations.FindAsset(PackageName))
			{
				OwnShaderMaps.Append(AssetData->ShaderMaps);
			}
		}
		PackagesInChunk.Append(SplitPromotion->IADPackages);
	}

	// Gather all chunk dependencies to deduplicate redundant shadermap entries
	FContainerChunkDependency* ContainerChunkDependency = ContainerTargetToChunkDependencies.Find(ContainerTarget);

	// Lambda to determine what shadermaps to exclude from current target file to deduplicate them across their chunk dependency tree
	auto ExcludeShaderMap = [this, ContainerChunkDependency, ContainerTarget](const FShaderHash& ShaderMapHash) -> bool
		{
			// Check if shadermap hash is already stored in any of the current container's chunk dependencies
			for (int32 ChunkDependencyId : ContainerChunkDependency->ChunkDependencies)
			{
				if (const FContainerShaderArchives* ContainerInfo = this->ChunkIdToContainerInfo.Find(ChunkDependencyId))
				{
					for (const FSerializedShaderArchiveBuffer* ShaderArchive : ContainerInfo->AssignedSerializedShaders)
					{
						if (ShaderArchive->ShaderMapHashes.Contains(ShaderMapHash))
						{
							// Found shadermap in a container that is a parent of the current container, so exclude this shadermap from assigning it to this one
							return true;
						}
					}
				}
			}
			return false;
		};

	// Build intermediate shader archive and assign relevant shaders from preloaded serialized shaders
	const FString FormatAndPlatformName = LibraryNameInfo.GetFormatAndPlatformName();

	// Detect whether this target file is the configured FormatTargetContainer override for its format.
	// Override targets pull every shader for the format, regardless of asset associations or chunk dependency tree,
	// and must not act as a dedup parent (since their content doesn't reflect "what packages in this chunk reference").
	bool bIsFormatOverrideTarget = false;
	if (FContainerTargetSpec* const* OverrideTarget = FormatToOverrideContainer.Find(FormatAndPlatformName))
	{
		bIsFormatOverrideTarget = (*OverrideTarget == ContainerTarget);
	}

	if (TUniquePtr<FEditorShaderCodeArchive>* FoundMonolithicShaderArchive = AllMonolithicShaderArchives.Find(FormatAndPlatformName))
	{
		FEditorShaderCodeArchive* MonolithicShaderArchive = FoundMonolithicShaderArchive->Get();
		check(MonolithicShaderArchive);

		TUniquePtr<FEditorShaderCodeArchive> NewChunkShaderArchive;
		if (bIsFormatOverrideTarget)
		{
			// Override path: take every asset and every shadermap for this format. The override container becomes
			// the sole destination for the format's shaders, so neither the per-package filter nor the parent-chunk
			// dedup applies. CreateArchiveFromFilteredAssets is private on FEditorShaderCodeArchive, so we go through
			// the public CreateNamedChunk and feed it the union of every package across every container -- which makes
			// the asset-name filter inside CreateNamedChunk pass for every shadermap referenced by any package.
			NewChunkShaderArchive = MonolithicShaderArchive->CreateNamedChunk(
				LibraryNameInfo.ChunkName, AllPackagesAcrossContainers);
		}
		else
		{
			// Normal path: create new chunk for packages.
			// All containers were added to ContainerTargetToChunkDependencies by the ProcessShaderLibraries's call to BuildContainerTargetChunkDependencies before calling AssignShaderArchives.
			FShaderMapAssetAssociations::FShaderMapFilterFunction ShaderMapFilterFunction =
				ensureMsgf(ContainerChunkDependency != nullptr, TEXT("Failed to find container chunk dependency information for container target '%s'"), *ContainerTarget->Name.ToString())
					? ExcludeShaderMap
					: FShaderMapAssetAssociations::FShaderMapFilterFunction(nullptr);
			if (SplitPromotion)
			{
				ShaderMapFilterFunction = [ParentFilter = MoveTemp(ShaderMapFilterFunction), OwnShaderMaps = MoveTemp(OwnShaderMaps), SplitPromotion](const FShaderHash& ShaderMapHash) -> bool
					{
						if (ParentFilter && ParentFilter(ShaderMapHash))
						{
							return true;
						}
						return !OwnShaderMaps.Contains(ShaderMapHash) && !SplitPromotion->ShaderMaps.Contains(ShaderMapHash);
					};
			}
			NewChunkShaderArchive = MonolithicShaderArchive->CreateNamedChunk(LibraryNameInfo.ChunkName, PackagesInChunk, ShaderMapFilterFunction);
		}
		check(NewChunkShaderArchive);

		// Convert constructed intermediate shader archive to final serialized archive with flat buffer
		TUniquePtr<FSerializedShaderArchiveBuffer> AssignedShaderArchive = TUniquePtr<FSerializedShaderArchiveBuffer>(new FSerializedShaderArchiveBuffer());
		{
			const bool bLoaded = ShaderLibraryInputs
				? AssignedShaderArchive->LoadFromEditorArchiveReady(*NewChunkShaderArchive)
				: AssignedShaderArchive->LoadFromEditorArchive(*NewChunkShaderArchive);
			if (bLoaded)
			{
				// Log stats and debug info for newly assigned shader archive. Without pakchunk override, this is only logged during cooking; see SaveShaderCodeChunk().
				NewChunkShaderArchive->DumpStatsAndDebugInfo();
			}
			else
			{
				UE_LOGF(LogIoStore, Error, "Monolithic shader library '%ls' exceeds the %.1f GiB flat-code cap; shaders will be dropped and the library not built. Raise FSerializedShaderArchiveBuffer::MaxFlatShaderCodeSize or split the content.", *LibraryNameInfo.GetLibraryName(), (double)FSerializedShaderArchiveBuffer::MaxFlatShaderCodeSize / (1024.0 * 1024.0 * 1024.0));
				return false;
			}

			// Link shader archive to current container chunk dependency if this is not an external container, i.e. no OnDemand or Optional ID suffix.
			// This information can be retrieved by subsequent shader archives in `ExcludeShaderMap` using their chunk dependency IDs
			// to check what shadermaps are already contained in their parent chunks to deduplicate them.
			// Override targets are excluded: they hold every shader for their format, not the natural per-package
			// subset, so they would mis-represent "what shadermaps a parent chunk normally contains".
			if (!bIsFormatOverrideTarget && ContainerChunkDependency && ContainerChunkDependency->ChunkId != INDEX_NONE && !ContainerChunkDependency->bIsExternalContainer)
			{
				FContainerShaderArchives& ContainerInfo = ChunkIdToContainerInfo.FindOrAdd(ContainerChunkDependency->ChunkId);
				ContainerInfo.AssignedSerializedShaders.Add(AssignedShaderArchive.Get());
			}

			// Keep track of old and new pakchunks if debug information is enabled
			if (IsChunkOverrideDebugEnabled())
			{
				AddShaderMapsToPakChunkDebugInfo(TargetFile, *AssignedShaderArchive, FName(FormatAndPlatformName), ChunkAssignment_New);
			}
		}
		AllAssignedSerializedShaders.Add(&TargetFile, MoveTemp(AssignedShaderArchive));
	}
	else
	{
		UE_LOGF(LogIoStore, Error, "Could not find monolithic shader archive for format '%ls'", *FormatAndPlatformName);
		return false;
	}
	return true;
}

#endif // WITH_EDITORONLY_DATA

void FIoStoreShaderLibraryProcessor::FlushCodeIoChunks(FContainerTargetSpec* ContainerTarget, FIoStoreShaderLibraryOutput& Output, FShaderInfo::EShaderType ShaderType, bool bLinkShaderMaps)
{
	TSet<FShaderInfo*>& ContainerTargetShaderInfos = ContainerTargetToShaderLibrary.FindOrAdd(ContainerTarget);

	for (const FShaderGroupIoChunk& CodeChunk : CodeIoChunks)
	{
		const FIoChunkId& ShaderChunkId = CodeChunk.ChunkId;
		FShaderInfo* ShaderInfo = ChunkIdToShaderInfoMap.FindRef(ShaderChunkId);
		if (!ShaderInfo)
		{
			ShaderInfo = new FShaderInfo();
			ShaderInfo->ShaderGroupChunk = CodeChunk;
			Output.ShaderInfos.Add(ShaderInfo);
			ChunkIdToShaderInfoMap.Add(ShaderChunkId, ShaderInfo);
		}
		else
		{
			// first, make sure that the code is exactly the same
			if (ShaderInfo->ShaderGroupChunk.CodeIoBuffer != CodeChunk.CodeIoBuffer)
			{
				UE_LOGF(LogIoStore, Error, "Collision of two shader code chunks, same Id (%ls), different code. Packaged game will likely crash, not being able to decompress the shaders.", *LexToString(ShaderChunkId));
			}

			// If we already exist, then we have two separate LoadOrderFactors,
			// which one we got first affects build determinism. Take the lower.
			if (ShaderInfo->ShaderGroupChunk.LoadOrderFactor > CodeChunk.LoadOrderFactor)
			{
				ShaderInfo->ShaderGroupChunk.LoadOrderFactor = CodeChunk.LoadOrderFactor;
			}
		}

		const FShaderInfo::EShaderType* CurrentShaderTypeInContainer = ShaderInfo->TypeInContainer.Find(ContainerTarget);
		if (!CurrentShaderTypeInContainer || *CurrentShaderTypeInContainer != FShaderInfo::Global)
		{
			// If a shader is both global and shared consider it to be global
			ShaderInfo->TypeInContainer.Add(ContainerTarget, ShaderType);
		}

		ContainerTargetShaderInfos.Add(ShaderInfo);
	}

	if (bLinkShaderMaps)
	{
		for (FShaderGroupIoChunkMap& ShaderMap : CodeIoChunkMaps)
		{
			TArray<FIoChunkId>& ShaderMapChunkIds = ShaderMapToGroupChunkIds.FindOrAdd(ShaderMap.ShaderMapHash);
			ShaderMapChunkIds.Append(MoveTemp(ShaderMap.ShaderGroupChunkIds));
		}
	}

	// Reset intermediate data for processing target files
	CodeIoChunks.Empty();
	CodeIoChunkMaps.Empty();
}

// Adds a new entry of type EContainerChunkType::ShaderCode to the specified container target
static void AddShaderCodeToContainerTarget(FContainerTargetSpec* ContainerTarget, const FShaderInfo& ShaderInfo)
{
	check(ContainerTarget);
	FContainerTargetFile& ShaderTargetFile = ContainerTarget->TargetFiles.AddDefaulted_GetRef();
	ShaderTargetFile.ContainerTarget = ContainerTarget;
	ShaderTargetFile.ChunkId = ShaderInfo.ShaderGroupChunk.ChunkId;
	ShaderTargetFile.ChunkType = EContainerChunkType::ShaderCode;
	ShaderTargetFile.bForceUncompressed = true;
	ShaderTargetFile.SourceBuffer.Emplace(ShaderInfo.ShaderGroupChunk.CodeIoBuffer);
	ShaderTargetFile.SourceSize = ShaderInfo.ShaderGroupChunk.CodeIoBuffer.DataSize();
}

void FIoStoreShaderLibraryProcessor::UpdatePackageStoreShaders(FCookedPackage* Package, const FName& ContainerTargetName)
{
	// 1. Update ShaderInfos with which packages we reference.
	// 2. Add to packages which shaders we use.
	// 3. Add to PackageStore what shaders we use.
	if (const FShaderMapAssetAssociations::FAssociatedAssetData* FindAssetData = ShaderMapAssetAssociations.FindAsset(Package->PackageName))
	{
		for (const FShaderHash& ShaderMapHash : FindAssetData->ShaderMaps)
		{
			const TArray<FIoChunkId>* FindChunkIds = ShaderMapToGroupChunkIds.Find(ShaderMapHash);
			if (!FindChunkIds)
			{
				UE_LOGF(LogIoStore, Warning, "Package '%ls' in '%ls' referencing missing shader map '%ls'", *Package->PackageName.ToString(), *ContainerTargetName.ToString(), *ShaderMapHash.ToString());
				continue;
			}
			Package->ShaderMapHashes.Add(ShaderMapHash);

			for (const FIoChunkId& ShaderChunkId : *FindChunkIds)
			{
				FShaderInfo* ShaderInfo = ChunkIdToShaderInfoMap.FindRef(ShaderChunkId);
				if (!ShaderInfo)
				{
					UE_LOGF(LogIoStore, Warning, "Package '%ls' in '%ls' referencing missing shader with chunk id '%ls'", *Package->PackageName.ToString(), *ContainerTargetName.ToString(), *LexToString(ShaderChunkId));
					continue;
				}

				check(ShaderInfo);
				ShaderInfo->ReferencedByPackages.Add(Package);
				Package->Shaders.AddUnique(ShaderInfo);
			}
		}
	}
	Algo::Sort(Package->ShaderMapHashes);
}

void FIoStoreShaderLibraryProcessor::AddAllReferencedShadersToContainerTarget(FContainerTargetSpec* ContainerTarget, FIoStoreShaderLibraryOutput& Output)
{
	const TSet<FShaderInfo*>* FoundContainerShaderLibraryShaders = ContainerTargetToShaderLibrary.Find(ContainerTarget);
	if (!FoundContainerShaderLibraryShaders)
	{
		// Early exit if package doesn't contain any shaders
		return;
	}

	for (FCookedPackage* Package : ContainerTarget->Packages)
	{
		for (FShaderInfo* ShaderInfo : Package->Shaders)
		{
			if (ShaderInfo->ReferencedByPackages.Num() == 1)
			{
				FShaderInfo::EShaderType* ShaderType = ShaderInfo->TypeInContainer.Find(ContainerTarget);
				if (ShaderType && *ShaderType != FShaderInfo::Global)
				{
					*ShaderType = FShaderInfo::Inline;
				}
			}
		}
	}

	for (FShaderInfo* ShaderInfo : *FoundContainerShaderLibraryShaders)
	{
		FShaderAssociationInfo::FShaderChunkInfoKey ShaderChunkInfoKey = { ContainerTarget->Name, ShaderInfo->ShaderGroupChunk.ChunkId };
		FShaderAssociationInfo::FShaderChunkInfo& ShaderChunkInfo = Output.AssocInfo.ShaderChunkInfos.Add(ShaderChunkInfoKey);

		const FShaderInfo::EShaderType* ShaderType = ShaderInfo->TypeInContainer.Find(ContainerTarget);
		check(ShaderType);
		if (*ShaderType == FShaderInfo::Global)
		{
			ContainerTarget->GlobalShaders.Add(ShaderInfo);
			ShaderChunkInfo.Type = FShaderAssociationInfo::FShaderChunkInfo::Global;
		}
		else if (*ShaderType == FShaderInfo::Inline)
		{
			ContainerTarget->InlineShaders.Add(ShaderInfo);

			ShaderChunkInfo.Type = FShaderAssociationInfo::FShaderChunkInfo::Package;
			checkf(ShaderInfo->ReferencedByPackages.Num() == 1, TEXT("Inline shader chunks must be referenced by 1 package only, but shader chunk %s is referenced by %d"),
				*LexToString(ShaderInfo->ShaderGroupChunk.ChunkId), ShaderInfo->ReferencedByPackages.Num());

			ShaderChunkInfo.ReferencedByPackages.Add(ShaderInfo->ReferencedByPackages[FSetElementId::FromInteger(0)]->PackageName);
		}
		else if (ShaderInfo->ReferencedByPackages.Num() > 1)
		{
			ContainerTarget->SharedShaders.Add(ShaderInfo);

			ShaderChunkInfo.Type = FShaderAssociationInfo::FShaderChunkInfo::Package;

			for (const FCookedPackage* Package : ShaderInfo->ReferencedByPackages)
			{
				ShaderChunkInfo.ReferencedByPackages.Add(Package->PackageName);

				Output.AssocInfo.AddPackageShaderInfoKey(Package->PackageName, ShaderChunkInfoKey);
			}
		}
		else
		{
			//
			// Note that we can get here with shaders that get split off in to another container (e.g. sm6 shaders). 
			// Since they are in a different pakChunk they can't get inlined or shared. However, they still "belong" to
			// the referencing packages for association purposes.
			//
			if (ShaderInfo->ReferencedByPackages.Num())
			{
				ShaderChunkInfo.Type = FShaderAssociationInfo::FShaderChunkInfo::Package;

				for (const FCookedPackage* Package : ShaderInfo->ReferencedByPackages)
				{
					ShaderChunkInfo.ReferencedByPackages.Add(Package->PackageName);

					Output.AssocInfo.AddPackageShaderInfoKey(Package->PackageName, ShaderChunkInfoKey);
				}
			}
			else
			{
				ShaderChunkInfo.Type = FShaderAssociationInfo::FShaderChunkInfo::Orphan;
			}

			ContainerTarget->UniqueShaders.Add(ShaderInfo);
		}
		AddShaderCodeToContainerTarget(ContainerTarget, *ShaderInfo);
	}
}

} // namespace UE::IoStore::Private
