// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVDToolset.h"

#include "ChaosVDRecordingReader.h"
#include "ChaosVDToolsetShared.h"

// Core
#include "Algo/AllOf.h"
#include "Algo/Sort.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "UObject/Class.h"

// Editor
#include "Editor.h"
#include "Subsystems/SubsystemCollection.h"
#include "ToolsetRegistry/ToolsetRegistrySubsystem.h"
#include "ToolsetRegistry/UToolsetRegistry.h"

// Json
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

// Chaos Visual Debugger
#include "ChaosVDModule.h"
#include "ChaosVDRecording.h"
#include "ChaosVDSettingsManager.h"
#include "Settings/ChaosVDGeneralSettings.h"
#include "Trace/ChaosVDTraceProvider.h"
#include "TraceSessionsManager.h"
#include "TraceServices/Model/AnalysisSession.h"

#if WITH_CHAOS_VISUAL_DEBUGGER
#include "ChaosVDRecordingDetails.h"
#include "ChaosVDRuntimeModule.h"
#include "ChaosVisualDebugger/ChaosVDOptionalDataChannel.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogChaosVDToolset, Log, All);

namespace UE::ChaosVDToolset
{

namespace Private
{
	constexpr int32 MaxCandidatesInError = 10;

	FString SerializeJsonObject(const TSharedRef<FJsonObject>& JsonObject)
	{
		FString Output;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Output);
		FJsonSerializer::Serialize(JsonObject, Writer);
		return Output;
	}

	FString MakeErrorJson(const FString& Message)
	{
		UE_LOGF(LogChaosVDToolset, Log, "%ls", *Message);
		const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("Error"), Message);
		return SerializeJsonObject(Root);
	}

	double RoundToDecimals(double Value, int32 Decimals)
	{
		const double Scale = FMath::Pow(10.0, static_cast<double>(Decimals));
		return FMath::RoundToDouble(Value * Scale) / Scale;
	}

	TSharedRef<FJsonValue> MakeVectorJson(FVector Vector, int32 Decimals)
	{
		TArray<TSharedPtr<FJsonValue>> Components;
		Components.Add(MakeShared<FJsonValueNumber>(RoundToDecimals(Vector.X, Decimals)));
		Components.Add(MakeShared<FJsonValueNumber>(RoundToDecimals(Vector.Y, Decimals)));
		Components.Add(MakeShared<FJsonValueNumber>(RoundToDecimals(Vector.Z, Decimals)));
		return MakeShared<FJsonValueArray>(Components);
	}

	TSharedRef<FJsonValue> MakeRangeJson(int32 First, int32 Last)
	{
		TArray<TSharedPtr<FJsonValue>> Bounds;
		Bounds.Add(MakeShared<FJsonValueNumber>(First));
		Bounds.Add(MakeShared<FJsonValueNumber>(Last));
		return MakeShared<FJsonValueArray>(Bounds);
	}

	TArray<TSharedPtr<FJsonValue>> MakeStringArrayJson(TConstArrayView<FString> Strings)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		Values.Reserve(Strings.Num());
		for (const FString& String : Strings)
		{
			Values.Add(MakeShared<FJsonValueString>(String));
		}
		return Values;
	}

	FString ParticleTypeToString(EChaosVDParticleType ParticleType)
	{
		return StaticEnum<EChaosVDParticleType>()->GetNameStringByValue(static_cast<int64>(ParticleType));
	}

	/**
	 * Normalizes a caller-supplied path. Agents run in other working directories, so relative paths are refused
	 * rather than resolved against the editor's.
	 */
	bool TryNormalizeAbsolutePath(const FString& InPath, FString& OutPath, FString& OutError)
	{
		if (InPath.IsEmpty())
		{
			OutError = TEXT("Path is empty.");
			return false;
		}

		if (FPaths::IsRelative(InPath))
		{
			OutError = FString::Printf(TEXT("Path must be absolute: '%s'."), *InPath);
			return false;
		}

		OutPath = InPath;
		FPaths::NormalizeFilename(OutPath);
		FPaths::CollapseRelativeDirectories(OutPath);
		return true;
	}

	FString MakeDefaultRecordingPath(const FString& Role)
	{
		FString SafeRole = Role;
		if (SafeRole.IsEmpty())
		{
			SafeRole = TEXT("Editor");
		}
		SafeRole.ReplaceCharInline(TEXT(' '), TEXT('_'));
		SafeRole.ReplaceCharInline(TEXT(','), TEXT('_'));

		const FString FileName = FString::Printf(TEXT("CVD_%s_%s.utrace"), *SafeRole, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
		const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProfilingDir() / TEXT("ChaosVD"));
		return Directory / FileName;
	}

	/** Splits channel names on commas and whitespace and drops empty entries. */
	TArray<FString> NormalizeChannelNames(TConstArrayView<FString> Channels)
	{
		TArray<FString> ChannelNames;
		for (const FString& Channel : Channels)
		{
			TArray<FString> Parts;
			Channel.ParseIntoArrayWS(Parts, TEXT(","));
			for (const FString& Part : Parts)
			{
				ChannelNames.AddUnique(Part);
			}
		}
		return ChannelNames;
	}

	/** Splits channel names into those this process knows and those it does not; all roles run the same build. */
	void ClassifyChannels(TConstArrayView<FString> ChannelNames, TArray<FString>& OutKnownChannels, TArray<FString>& OutUnknownChannels)
	{
		for (const FString& ChannelName : ChannelNames)
		{
#if WITH_CHAOS_VISUAL_DEBUGGER
			if (Chaos::VisualDebugger::FChaosVDDataChannelsManager::Get().GetChannelById(FName(*ChannelName)).IsValid())
			{
				OutKnownChannels.Add(ChannelName);
				continue;
			}
#endif
			OutUnknownChannels.Add(ChannelName);
		}
	}

	bool MatchesNameFilter(const FParticleCatalogEntry& Entry, const FString& NameFilter)
	{
		if (NameFilter.IsEmpty())
		{
			return true;
		}

		// Only whole numbers are indices; anything else, such as "1.5", is matched as a name.
		const bool bIsIndex = Algo::AllOf(NameFilter, [](TCHAR Character) { return FChar::IsDigit(Character); });
		if (bIsIndex)
		{
			return Entry.ParticleIndex == FCString::Atoi(*NameFilter);
		}

		return Entry.DebugName.Contains(NameFilter, ESearchCase::IgnoreCase)
			|| Entry.OwnerName.Contains(NameFilter, ESearchCase::IgnoreCase)
			|| Entry.ComponentName.Contains(NameFilter, ESearchCase::IgnoreCase);
	}

	TArray<const FParticleCatalogEntry*> FindMatchingParticles(const FParticleCatalog& Catalog, const FString& NameFilter, int32 SolverId)
	{
		TArray<const FParticleCatalogEntry*> Matches;
		for (const TPair<int32, TMap<int32, FParticleCatalogEntry>>& SolverParticles : Catalog)
		{
			if (SolverId != INDEX_NONE && SolverParticles.Key != SolverId)
			{
				continue;
			}

			for (const TPair<int32, FParticleCatalogEntry>& ParticleWithIndex : SolverParticles.Value)
			{
				if (MatchesNameFilter(ParticleWithIndex.Value, NameFilter))
				{
					Matches.Add(&ParticleWithIndex.Value);
				}
			}
		}

		Algo::Sort(Matches, [](const FParticleCatalogEntry* Lhs, const FParticleCatalogEntry* Rhs) -> bool
		{
			if (Lhs->SolverId != Rhs->SolverId)
			{
				return Lhs->SolverId < Rhs->SolverId;
			}
			return Lhs->ParticleIndex < Rhs->ParticleIndex;
		});
		return Matches;
	}

	TSharedRef<FJsonObject> MakeParticleJson(const FParticleCatalogEntry& Entry)
	{
		const TSharedRef<FJsonObject> ParticleJson = MakeShared<FJsonObject>();
		ParticleJson->SetNumberField(TEXT("SolverId"), Entry.SolverId);
		ParticleJson->SetNumberField(TEXT("ParticleIndex"), Entry.ParticleIndex);
		ParticleJson->SetStringField(TEXT("Name"), Entry.DebugName);
		ParticleJson->SetStringField(TEXT("Owner"), Entry.OwnerName);
		ParticleJson->SetStringField(TEXT("Component"), Entry.ComponentName);
		ParticleJson->SetStringField(TEXT("Type"), ParticleTypeToString(Entry.Type));
		ParticleJson->SetField(TEXT("FrameRange"), MakeRangeJson(Entry.FirstSolverFrame, Entry.LastSolverFrame));
		ParticleJson->SetNumberField(TEXT("UpdateCount"), Entry.UpdateCount);
		return ParticleJson;
	}

	/**
	 * Resolves a particle spec to exactly one catalog entry. An exact owner-name match wins over substring matches
	 * so "Rotator_2" does not also pick "Rotator_20".
	 */
	const FParticleCatalogEntry* ResolveParticle(const FParticleCatalog& Catalog, const FString& ParticleSpec, int32 SolverId, FString& OutError)
	{
		if (ParticleSpec.IsEmpty())
		{
			OutError = TEXT("Particle is empty; pass a particle index or a name (see CvdListParticles).");
			return nullptr;
		}

		const TArray<const FParticleCatalogEntry*> Matches = FindMatchingParticles(Catalog, ParticleSpec, SolverId);
		if (Matches.Num() == 1)
		{
			return Matches[0];
		}

		if (Matches.IsEmpty())
		{
			OutError = FString::Printf(TEXT("No particle matches '%s'%s. Use CvdListParticles to see names."),
				*ParticleSpec, SolverId != INDEX_NONE ? *FString::Printf(TEXT(" in solver %d"), SolverId) : TEXT(""));
			return nullptr;
		}

		TArray<const FParticleCatalogEntry*> ExactOwnerMatches;
		for (const FParticleCatalogEntry* Match : Matches)
		{
			if (Match->OwnerName.Equals(ParticleSpec, ESearchCase::IgnoreCase))
			{
				ExactOwnerMatches.Add(Match);
			}
		}

		if (ExactOwnerMatches.Num() == 1)
		{
			return ExactOwnerMatches[0];
		}

		TArray<FString> CandidateDescriptions;
		for (int32 MatchIndex = 0; MatchIndex < Matches.Num() && MatchIndex < MaxCandidatesInError; ++MatchIndex)
		{
			const FParticleCatalogEntry* Match = Matches[MatchIndex];
			CandidateDescriptions.Add(FString::Printf(TEXT("[Solver %d, Index %d] %s"), Match->SolverId, Match->ParticleIndex, *Match->DebugName));
		}

		OutError = FString::Printf(TEXT("'%s' matches %d particles; pass SolverId or the particle index. Candidates: %s"),
			*ParticleSpec, Matches.Num(), *FString::Join(CandidateDescriptions, TEXT("; ")));
		return nullptr;
	}

	/** An absolute path to a .utrace file with a name the trace writer accepts. The recording tools write there. */
	bool TryResolveRecordingPath(const FString& InPath, FString& OutPath, FString& OutError)
	{
		if (!TryNormalizeAbsolutePath(InPath, OutPath, OutError))
		{
			return false;
		}
		if (!OutPath.EndsWith(TEXT(".utrace"), ESearchCase::IgnoreCase))
		{
			OutError = FString::Printf(TEXT("FilePath must be a .utrace file: '%s'."), *OutPath);
			return false;
		}
		const FString BaseFilename = FPaths::GetBaseFilename(OutPath);
		FText InvalidReason;
		if (!FFileHelper::IsFilenameValidForSaving(BaseFilename, InvalidReason))
		{
			OutError = FString::Printf(TEXT("FilePath has an invalid file name: '%s' (%s)."), *OutPath, *InvalidReason.ToString());
			return false;
		}
		for (const TCHAR InvalidChar : FPaths::GetInvalidFileSystemChars())
		{
			int32 UnusedIndex = INDEX_NONE;
			if (BaseFilename.FindChar(InvalidChar, UnusedIndex))
			{
				OutError = FString::Printf(TEXT("FilePath has a character files cannot use ('%c'): '%s'."), InvalidChar, *OutPath);
				return false;
			}
		}
		return true;
	}

	bool ResolveDumpFile(const FString& DumpName, FString& OutPath, FString& OutError)
	{
		const FString DumpDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("ChaosVDToolset/Dumps"));
		const bool bIsPlainName = !DumpName.IsEmpty() && !DumpName.Contains(TEXT("/")) && !DumpName.Contains(TEXT("\\"))
			&& !DumpName.Contains(TEXT(":")) && !DumpName.Contains(TEXT(".."));
		if (!bIsPlainName)
		{
			OutError = FString::Printf(TEXT("DumpName must be a plain file name such as \"rows\"; dumps are written to %s."), *DumpDirectory);
			return false;
		}

		OutPath = DumpDirectory / (DumpName.EndsWith(TEXT(".json"), ESearchCase::IgnoreCase) ? DumpName : DumpName + TEXT(".json"));
		return true;
	}

	/** Whether Load Particle Extra Data is on in the CVD general settings. On when the settings aren't available, like its default. */
	bool IsParticleExtraDataLoaded()
	{
		if (FChaosVDSettingsManager* SettingsManager = FChaosVDSettingsManager::TryGet())
		{
			if (const UChaosVDGeneralSettings* Settings = SettingsManager->GetSettingsObject<UChaosVDGeneralSettings>())
			{
				return Settings->bLoadParticleExtraData;
			}
		}
		return true;
	}

	bool SaveDumpFile(const FString& DumpPath, const FString& Contents, FString& OutError)
	{
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(DumpPath), /* Tree = */ true);
		if (!FFileHelper::SaveStringToFile(Contents, *DumpPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutError = FString::Printf(TEXT("Failed to write dump file '%s'."), *DumpPath);
			return false;
		}
		return true;
	}

} // namespace Private
} // namespace UE::ChaosVDToolset

static bool bEnableChaosVDToolset = true;

static void OnEnableChaosVDToolsetChanged(IConsoleVariable* Variable)
{
	if (UChaosVDToolset* Toolset = GEditor ? GEditor->GetEditorSubsystem<UChaosVDToolset>() : nullptr)
	{
		Toolset->SetToolsetEnabled(Variable->GetBool());
	}
}

static FAutoConsoleVariableRef CVarEnableChaosVDToolset(
	TEXT("ChaosVDToolset.Enable"),
	bEnableChaosVDToolset,
	TEXT("Enable or disable the ChaosVD toolset registration. When disabled, CVD tools will not appear in the MCP tool list."),
	FConsoleVariableDelegate::CreateStatic(&OnEnableChaosVDToolsetChanged),
	ECVF_Default);

void UChaosVDToolset::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Collection.InitializeDependency<UToolsetRegistrySubsystem>();
	SetToolsetEnabled(bEnableChaosVDToolset);
}

void UChaosVDToolset::Deinitialize()
{
	SetToolsetEnabled(/* bEnabled = */ false);
	if (FModuleManager::Get().IsModuleLoaded(TEXT("ChaosVD")))
	{
		if (const TSharedPtr<UE::TraceBasedDebuggers::FTraceSessionsManager>& SessionsManager = FChaosVDModule::Get().GetTraceSessionsManager())
		{
			for (const TPair<int32, TSharedPtr<UE::ChaosVDToolset::FLoadedRecording>>& LoadedWithId : LoadedRecordings)
			{
				SessionsManager->CloseSession(LoadedWithId.Value->SessionName);
			}
		}
	}
	LoadedRecordings.Reset();
	Super::Deinitialize();
}

void UChaosVDToolset::SetToolsetEnabled(bool bEnabled)
{
	// RegisterToolsetClass can bail without registering, so the flag follows the registry rather than the request.
	if (bEnabled && !bToolsetRegistered)
	{
		UToolsetRegistry::RegisterToolsetClass(UChaosVDToolset::StaticClass());
		bToolsetRegistered = UToolsetRegistry::IsToolsetClassRegistered(UChaosVDToolset::StaticClass());
	}
	else if (!bEnabled && bToolsetRegistered)
	{
		UToolsetRegistry::UnregisterToolsetClass(UChaosVDToolset::StaticClass());
		bToolsetRegistered = UToolsetRegistry::IsToolsetClassRegistered(UChaosVDToolset::StaticClass());
	}
}

UChaosVDToolset* UChaosVDToolset::Get()
{
	return GEditor ? GEditor->GetEditorSubsystem<UChaosVDToolset>() : nullptr;
}

TSharedPtr<UE::ChaosVDToolset::FLoadedRecording> UChaosVDToolset::FindRecording(int32 RecordingId) const
{
	const TSharedPtr<UE::ChaosVDToolset::FLoadedRecording>* Found = LoadedRecordings.Find(RecordingId);
	return Found ? *Found : nullptr;
}

FString UChaosVDToolset::CvdGetRecordCommands(const FString& Role, const TArray<FString>& Channels, const FString& FilePath)
{
	using namespace UE::ChaosVDToolset::Private;

	FString RecordingPath;
	FString PathError;
	const FString RequestedPath = FilePath.IsEmpty() ? MakeDefaultRecordingPath(Role) : FilePath;
	if (!TryResolveRecordingPath(RequestedPath, RecordingPath, PathError))
	{
		return MakeErrorJson(PathError);
	}

	// The console splits arguments on whitespace and the -tracefile parser stops at commas.
	int32 UnusedIndex = INDEX_NONE;
	if (RecordingPath.FindChar(TEXT(' '), UnusedIndex) || RecordingPath.FindChar(TEXT(','), UnusedIndex))
	{
		return MakeErrorJson(FString::Printf(TEXT("FilePath must not contain spaces or commas when sent as a console command: '%s'."), *RecordingPath));
	}

	const TArray<FString> ChannelNames = NormalizeChannelNames(Channels);
	TArray<FString> KnownChannels;
	TArray<FString> UnknownChannels;
	ClassifyChannels(ChannelNames, KnownChannels, UnknownChannels);

	TArray<FString> StartCommands;
	if (!ChannelNames.IsEmpty())
	{
		StartCommands.Add(FString::Printf(TEXT("p.Chaos.VD.SetCVDDataChannelEnabled true %s"), *FString::Join(ChannelNames, TEXT(","))));
	}
	StartCommands.Add(FString::Printf(TEXT("p.Chaos.StartVDRecording -tracefile=%s"), *RecordingPath));

	TArray<FString> StopCommands;
	StopCommands.Add(TEXT("p.Chaos.StopVDRecording"));

	TArray<FString> Notes;
	Notes.Add(TEXT("Send StartCommands in order to the target process's console, run the scenario, then send StopCommands."));
	Notes.Add(TEXT("Then call CvdLoadRecording with FilePath from this editor."));
	Notes.Add(TEXT("Launching with -StartCVDRecording records from boot to an auto-named file under that process's Saved/Profiling and ignores FilePath."));

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("Role"), Role);
	Root->SetStringField(TEXT("FilePath"), RecordingPath);
	Root->SetArrayField(TEXT("StartCommands"), MakeStringArrayJson(StartCommands));
	Root->SetArrayField(TEXT("StopCommands"), MakeStringArrayJson(StopCommands));
	Root->SetArrayField(TEXT("UnknownChannels"), MakeStringArrayJson(UnknownChannels));
	Root->SetArrayField(TEXT("Notes"), MakeStringArrayJson(Notes));
	return SerializeJsonObject(Root);
}

FString UChaosVDToolset::CvdLoadRecording(const FString& FilePath, double WaitSeconds, bool bForceReload, bool bAllowUnsafeData)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::Private;

	UChaosVDToolset* Toolset = Get();
	if (!Toolset)
	{
		return MakeErrorJson(TEXT("ChaosVDToolset subsystem is not available."));
	}

	FString RecordingPath;
	FString PathError;
	if (!TryNormalizeAbsolutePath(FilePath, RecordingPath, PathError))
	{
		return MakeErrorJson(PathError);
	}

	if (!IFileManager::Get().FileExists(*RecordingPath))
	{
		return MakeErrorJson(FString::Printf(TEXT("File not found: '%s'."), *RecordingPath));
	}

	TSharedPtr<FLoadedRecording> Loaded;
	for (const TPair<int32, TSharedPtr<FLoadedRecording>>& LoadedWithId : Toolset->LoadedRecordings)
	{
		if (LoadedWithId.Value->FilePath.Equals(RecordingPath, ESearchCase::IgnoreCase))
		{
			Loaded = LoadedWithId.Value;
			break;
		}
	}

	const TSharedPtr<UE::TraceBasedDebuggers::FTraceSessionsManager>& SessionsManager = FChaosVDModule::Get().GetTraceSessionsManager();
	if (!SessionsManager.IsValid())
	{
		return MakeErrorJson(TEXT("The Chaos Visual Debugger trace sessions manager is not available."));
	}

	if (Loaded.IsValid() && (bForceReload || Loaded->bAllowUnsafeData != bAllowUnsafeData))
	{
		Toolset->LoadedRecordings.Remove(Loaded->RecordingId);
		SessionsManager->CloseSession(Loaded->SessionName);
		Loaded.Reset();
	}

	if (!Loaded.IsValid())
	{
		// The toolset's session has its own name. A load by file path first closes the session of that name, so sharing
		// the file path with the CVD window would let either load stop the other's analysis part way through.
		const FString ToolSessionName = FString::Printf(TEXT("ChaosVDToolset: %s"), *RecordingPath);
		IFileHandle* FileHandle = IPlatformFile::GetPlatformPhysical().OpenRead(*RecordingPath, /* bAllowWrite = */ false);
		if (!FileHandle)
		{
			return MakeErrorJson(FString::Printf(TEXT("Failed to open '%s'."), *RecordingPath));
		}

		// The trace provider is created on this thread inside LoadTraceFile (FChaosVDTraceModule::OnAnalysisBegin) and
		// reads the options then, so they are cleared right after.
		FChaosVDTraceLoadOptions LoadOptions;
		LoadOptions.bSuppressInteractiveDialogs = true;
		LoadOptions.bAllowUnsafeData = bAllowUnsafeData;
		FChaosVDTraceProvider::SetLoadOptionsForSession(ToolSessionName, LoadOptions);

		const FString SessionName = SessionsManager->LoadTraceFile(TUniquePtr<IFileHandle>(FileHandle), ToolSessionName);
		FChaosVDTraceProvider::ClearLoadOptionsForSession(ToolSessionName);
		if (SessionName.IsEmpty())
		{
			return MakeErrorJson(FString::Printf(TEXT("Failed to start trace analysis for '%s' (empty or unreadable file?)."), *RecordingPath));
		}

		Loaded = MakeShared<FLoadedRecording>();
		Loaded->RecordingId = Toolset->NextRecordingId++;
		Loaded->FilePath = RecordingPath;
		Loaded->SessionName = SessionName;
		Loaded->bAllowUnsafeData = bAllowUnsafeData;
		Loaded->bLoadParticleExtraData = IsParticleExtraDataLoaded();
		Loaded->Session = SessionsManager->GetSession(SessionName);
		if (!Loaded->Session.IsValid())
		{
			return MakeErrorJson(FString::Printf(TEXT("Trace session '%s' was not registered."), *SessionName));
		}
		Toolset->LoadedRecordings.Add(Loaded->RecordingId, Loaded);
	}

	// Analysis runs on its own thread, so a blocking wait here does not starve it.
	const double WaitEndTime = FPlatformTime::Seconds() + FMath::Max(WaitSeconds, 0.0);
	constexpr float PollIntervalSeconds = 0.05f;
	while (!Loaded->IsAnalysisComplete() && FPlatformTime::Seconds() < WaitEndTime)
	{
		FPlatformProcess::Sleep(PollIntervalSeconds);
	}

	const bool bComplete = Loaded->IsAnalysisComplete();

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("RecordingId"), Loaded->RecordingId);
	Root->SetStringField(TEXT("FilePath"), Loaded->FilePath);
	Root->SetBoolField(TEXT("bComplete"), bComplete);
	Root->SetBoolField(TEXT("bAllowUnsafeData"), Loaded->bAllowUnsafeData);

	if (const TOptional<FChaosVDTraceLoadReport> Report = Loaded->GetLoadReport())
	{
		const TSharedRef<FJsonObject> ReportJson = MakeShared<FJsonObject>();
		ReportJson->SetArrayField(TEXT("TypesSkippedInSafeMode"), MakeStringArrayJson(Report->TypesSkippedInSafeMode));
		ReportJson->SetBoolField(TEXT("bLoadParticleExtraData"), Loaded->bLoadParticleExtraData);
		ReportJson->SetArrayField(TEXT("TypesSkippedByProcessor"), MakeStringArrayJson(Report->TypesSkippedByProcessor));
		ReportJson->SetArrayField(TEXT("MissingDataProcessors"), MakeStringArrayJson(Report->MissingDataProcessors));
		ReportJson->SetArrayField(TEXT("TypesFailedToSerialize"), MakeStringArrayJson(Report->TypesFailedToSerialize));
		ReportJson->SetArrayField(TEXT("UnsafeTypesProcessed"), MakeStringArrayJson(Report->UnsafeTypesProcessed));
		Root->SetObjectField(TEXT("LoadReport"), ReportJson);
	}

	FChaosVDRecording* Recording = Loaded->ResolveRecording();
	if (!Recording)
	{
		Root->SetStringField(TEXT("Status"), bComplete
			? TEXT("Analysis finished but the file holds no CVD data.")
			: TEXT("Analysis has not produced CVD data yet; call CvdLoadRecording again with the same FilePath."));
		return SerializeJsonObject(Root);
	}

	Root->SetNumberField(TEXT("GameFrameCount"), Recording->GetAvailableGameFramesNumber());

	TArray<TSharedPtr<FJsonValue>> SolversJson;
	for (const FSolverSummary& Summary : GatherSolverSummaries(*Recording))
	{
		const TSharedRef<FJsonObject> SolverJson = MakeShared<FJsonObject>();
		SolverJson->SetNumberField(TEXT("Id"), Summary.SolverId);
		SolverJson->SetStringField(TEXT("Name"), Summary.Name);
		SolverJson->SetBoolField(TEXT("bIsServer"), Summary.bIsServer);
		SolverJson->SetField(TEXT("FrameRange"), MakeRangeJson(0, Summary.FrameCount - 1));
		SolverJson->SetNumberField(TEXT("FrameCount"), Summary.FrameCount);
		SolverJson->SetNumberField(TEXT("KeyFrameCount"), Summary.KeyFrameCount);
		SolverJson->SetNumberField(TEXT("ResimFrameCount"), Summary.ResimFrameCount);
		SolverJson->SetBoolField(TEXT("bHasNetworkTickOffset"), Summary.FramesWithNetworkTickOffset > 0);
		SolverJson->SetField(TEXT("InternalFrameRange"), MakeRangeJson(Summary.FirstInternalFrame, Summary.LastInternalFrame));
		SolversJson.Add(MakeShared<FJsonValueObject>(SolverJson));
	}
	Root->SetArrayField(TEXT("Solvers"), SolversJson);

	if (!bComplete)
	{
		Root->SetStringField(TEXT("Status"), TEXT("Analysis still running; frame counts will grow. Call CvdLoadRecording again with the same FilePath."));
	}

	return SerializeJsonObject(Root);
}

FString UChaosVDToolset::CvdListParticles(int32 RecordingId, const FString& NameFilter, int32 MaxResults)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::Private;

	UChaosVDToolset* Toolset = Get();
	const TSharedPtr<FLoadedRecording> Loaded = Toolset ? Toolset->FindRecording(RecordingId) : nullptr;
	if (!Loaded.IsValid())
	{
		return MakeErrorJson(FString::Printf(TEXT("Unknown RecordingId %d; call CvdLoadRecording first."), RecordingId));
	}

	const FParticleCatalog* Catalog = Loaded->ResolveCatalog();
	if (!Catalog)
	{
		return MakeErrorJson(FString::Printf(TEXT("Recording %d has no CVD data yet."), RecordingId));
	}

	const TArray<const FParticleCatalogEntry*> Matches = FindMatchingParticles(*Catalog, NameFilter, INDEX_NONE);

	TArray<TSharedPtr<FJsonValue>> ParticlesJson;
	for (const FParticleCatalogEntry* Match : Matches)
	{
		if (MaxResults > 0 && ParticlesJson.Num() >= MaxResults)
		{
			break;
		}
		ParticlesJson.Add(MakeShared<FJsonValueObject>(MakeParticleJson(*Match)));
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("RecordingId"), RecordingId);
	Root->SetBoolField(TEXT("bComplete"), Loaded->IsAnalysisComplete());
	Root->SetNumberField(TEXT("TotalMatches"), Matches.Num());
	Root->SetBoolField(TEXT("bTruncated"), ParticlesJson.Num() < Matches.Num());
	Root->SetArrayField(TEXT("Particles"), ParticlesJson);
	return SerializeJsonObject(Root);
}

FString UChaosVDToolset::CvdStartRecording(const TArray<FString>& Channels, const FString& FilePath)
{
	using namespace UE::ChaosVDToolset::Private;

#if WITH_CHAOS_VISUAL_DEBUGGER
	UChaosVDToolset* Toolset = Get();
	if (!Toolset)
	{
		return MakeErrorJson(TEXT("ChaosVDToolset subsystem is not available."));
	}

	FChaosVDRuntimeModule& RuntimeModule = FChaosVDRuntimeModule::Get();
	if (RuntimeModule.IsRecording())
	{
		return MakeErrorJson(TEXT("A CVD recording is already running in this process; call CvdStopRecording first."));
	}

	FString RecordingPath;
	FString PathError;
	const FString RequestedPath = FilePath.IsEmpty() ? MakeDefaultRecordingPath(TEXT("Editor")) : FilePath;
	if (!TryResolveRecordingPath(RequestedPath, RecordingPath, PathError))
	{
		return MakeErrorJson(PathError);
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(RecordingPath), /* Tree = */ true);

	const TArray<FString> ChannelNames = NormalizeChannelNames(Channels);
	TArray<FString> KnownChannels;
	TArray<FString> UnknownChannels;
	ClassifyChannels(ChannelNames, KnownChannels, UnknownChannels);

	TArray<FString> EnabledChannels;
	TArray<TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel>> ChannelsTurnedOn;
	for (const FString& ChannelName : KnownChannels)
	{
		const TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel> Channel =
			Chaos::VisualDebugger::FChaosVDDataChannelsManager::Get().GetChannelById(FName(*ChannelName)).Pin();
		if (Channel.IsValid() && Channel->CanChangeEnabledState())
		{
			if (!Channel->IsChannelEnabled())
			{
				ChannelsTurnedOn.Add(Channel);
			}
			Channel->SetChannelEnabled(/* bNewEnabled = */ true);
			EnabledChannels.Add(ChannelName);
		}
		else if (Channel.IsValid() && Channel->IsChannelEnabled())
		{
			EnabledChannels.Add(ChannelName);
		}
	}

	// Building the command directly keeps paths with spaces or commas intact, which the console form cannot.
	FChaosVDStartRecordingCommandMessage StartCommand;
	StartCommand.InstanceId = FApp::GetInstanceId();
	StartCommand.RecordingMode = UE::TraceBasedDebuggers::ERecordingMode::File;
	StartCommand.TransportMode = UE::TraceBasedDebuggers::ETraceTransportMode::FileSystem;
	StartCommand.Target = RecordingPath;
	RuntimeModule.StartRecording(StartCommand);

	if (RuntimeModule.IsRecording())
	{
		Toolset->ActiveRecordingFilePath = RecordingPath;
	}
	else
	{
		for (const TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel>& Channel : ChannelsTurnedOn)
		{
			Channel->SetChannelEnabled(/* bNewEnabled = */ false);
		}
		EnabledChannels.Reset();
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetBoolField(TEXT("bRecording"), RuntimeModule.IsRecording());
	Root->SetStringField(TEXT("FilePath"), RecordingPath);
	Root->SetArrayField(TEXT("EnabledChannels"), MakeStringArrayJson(EnabledChannels));
	Root->SetArrayField(TEXT("UnknownChannels"), MakeStringArrayJson(UnknownChannels));
	return SerializeJsonObject(Root);
#else
	return MakeErrorJson(TEXT("This build was compiled without the Chaos Visual Debugger."));
#endif
}

FString UChaosVDToolset::CvdStopRecording()
{
	using namespace UE::ChaosVDToolset::Private;

#if WITH_CHAOS_VISUAL_DEBUGGER
	UChaosVDToolset* Toolset = Get();
	FChaosVDRuntimeModule& RuntimeModule = FChaosVDRuntimeModule::Get();
	const bool bWasRecording = RuntimeModule.IsRecording();

	// The file being written is read from the trace connection, since the recording may have been started elsewhere.
	FString FilePath;
	if (bWasRecording)
	{
		const UE::TraceBasedDebuggers::FTraceConnectionDetails Connection = RuntimeModule.GetCurrentTraceConnectionDetails();
		if (Connection.IsValid() && Connection.TransportMode == UE::TraceBasedDebuggers::ETraceTransportMode::FileSystem)
		{
			FilePath = Connection.TraceTarget;
		}
		RuntimeModule.StopRecording();
	}
	if (FilePath.IsEmpty() && Toolset)
	{
		FilePath = Toolset->ActiveRecordingFilePath;
	}
	if (Toolset)
	{
		Toolset->ActiveRecordingFilePath.Reset();
	}

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetBoolField(TEXT("bWasRecording"), bWasRecording);
	if (!FilePath.IsEmpty())
	{
		Root->SetStringField(TEXT("FilePath"), FilePath);
	}
	return SerializeJsonObject(Root);
#else
	return MakeErrorJson(TEXT("This build was compiled without the Chaos Visual Debugger."));
#endif
}

bool UChaosVDToolset::IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const
{
	return Provider->IsRestricted();
}
