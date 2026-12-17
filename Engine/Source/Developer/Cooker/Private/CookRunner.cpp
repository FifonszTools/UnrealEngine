// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cooker/CookRunner.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AutoRTFM.h"
#include "Cooker/CookDirector.h"
#include "Cooker/ICookHost.h"
#include "CookOnTheSide/CookLog.h"
#include "Cooker/CookProfilingPrivate.h"
#include "Cooker/CookTypes.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/MemoryBase.h"
#include "HAL/MemoryMisc.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/ITargetPlatform.h"
#include "Logging/StructuredLog.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CookStats.h"
#include "Settings/ProjectPackagingSettings.h"
#include "Stats/Stats.h"
#include "Stats/StatsMisc.h"
#include "Templates/UniquePtr.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/UObjectArray.h"

DEFINE_LOG_CATEGORY_STATIC(LogCookCommandlet, Log, All);

namespace UE::Cook
{

static bool bAllowContentValidation = true;
static FAutoConsoleVariableRef AllowContentValidationCVar(
	TEXT("Cook.AllowContentValidation"),
	bAllowContentValidation,
	TEXT("True to allow content validation to run during cook (if requested), or false to disable it."));

#if ENABLE_COOK_STATS

static void RecordCookStatsTargetPlatforms(const FCookDirector& Cooker)
{
	// If we aborted before selecting session platforms we record empty TargetPlatforms.
	DetailedCookStats::TargetPlatforms.Reset();
	if (!Cooker.IsInSession())
	{
		return;
	}

	for (const ITargetPlatform* TargetPlatform : Cooker.GetSessionPlatforms())
	{
		if (!DetailedCookStats::TargetPlatforms.IsEmpty())
		{
			DetailedCookStats::TargetPlatforms += TEXT("+");
		}
		DetailedCookStats::TargetPlatforms += TargetPlatform->PlatformName();
	}
}
#endif

void ConditionalCollectGarbage(uint32 TickResults, FCookDirector& Cooker, bool bPartialGC)
{
	if ((TickResults & FCookDirector::COSR_RequiresGC) == 0)
	{
		return;
	}

	double GCStartTime = FPlatformTime::Seconds();
	bool bSoft = (TickResults & FCookDirector::COSR_RequiresGC_Soft) != 0;
	bool bPeriodic = (TickResults & FCookDirector::COSR_RequiresGC_Periodic) != 0;
	FString GCReason;
	FString GCType = bPartialGC && !bSoft ? TEXT(" partial gc") : TEXT("");

	if ((TickResults & FCookDirector::COSR_RequiresGC_PackageCount) != 0)
	{
		GCReason = TEXT("Exceeded packages per GC");
	}
	else if ((TickResults & FCookDirector::COSR_RequiresGC_OOM) != 0)
	{
		// this can cause thrashing if the cooker loads the same stuff into memory next tick
		GCReason = TEXT("Exceeded Max Memory");

		if ((TickResults & FCookDirector::COSR_RequiresGC_Soft) != 0)
		{
			int32 JobsToLogAt = Cooker.GetNumRemainingArtifactAsyncJobs();
			double NextFlushMsgSeconds = FPlatformTime::Seconds();
			UE_SCOPED_COOKTIMER_AND_DURATION(CookByTheBook_ShaderJobFlush, DetailedCookStats::ShaderFlushTimeSec);
			UE_LOGF(LogCookCommandlet, Display, "Detected max mem exceeded - forcing shader compilation flush");
			while (true)
			{
				int32 NumRemainingJobs = Cooker.GetNumRemainingArtifactAsyncJobs();
				if (NumRemainingJobs < 1000)
				{
					UE_LOGF(LogCookCommandlet, Display, "Finished flushing shader jobs at %d", NumRemainingJobs);
					break;
				}

				if (NumRemainingJobs < JobsToLogAt)
				{
					double Now = FPlatformTime::Seconds();
					if (NextFlushMsgSeconds <= Now)
					{
						UE_LOGF(LogCookCommandlet, Display, "Flushing shader jobs, remaining jobs %d", NumRemainingJobs);
						NextFlushMsgSeconds = Now + 10;
					}
				}

				Cooker.ProcessArtifactAsyncResults(0.f);

				FPlatformProcess::Sleep(0.05f);
			}
		}
	}
	else if (bPeriodic)
	{
		GCReason = TEXT("Periodic GC");
	}
	else
	{
		// cooker loaded some object which needs to be cleaned up before the cooker can proceed so force gc
		GCReason = TEXT("COSR_RequiresGC");
	}

	// Flush the asset registry before GC
	{
		UE_SCOPED_COOKTIMER(CookByTheBook_TickAssetRegistry);
		FAssetRegistryModule::TickAssetRegistry(-1.0f);
	}
	UE_SCOPED_COOKTIMER_AND_DURATION(CookCommandlet_GC, DetailedCookStats::TickLoopGCTimeSec);

	const FPlatformMemoryStats MemStatsBeforeGC = FPlatformMemory::GetStats();
	int32 NumObjectsBeforeGC = GUObjectArray.GetObjectArrayNumMinusAvailable();
	int32 NumPackagesBeforeGC = Cooker.NumLoadedPackages();
	FGenericMemoryStats AllocatorStatsBeforeGC;
	UE::Private::GMalloc->GetAllocatorStats(AllocatorStatsBeforeGC);
#if ENABLE_LOW_LEVEL_MEM_TRACKER
	FLowLevelMemTracker::Get().UpdateStatsPerFrame();
#endif
	Cooker.SetGarbageCollectType(TickResults);

	UE_LOGF(LogCookCommandlet, Display, "GarbageCollection...%ls (%ls)", *GCType, *GCReason);
	TGuardValue<bool> SoftGCGuard(UPackage::bSupportCookerSoftGC, true);
	{
#if !NO_LOGGING
		ELogVerbosity::Type SavedVerbosity = LogGarbage.GetVerbosity();
		bool bSuppressGCLogs = bSoft && bPeriodic && SavedVerbosity > ELogVerbosity::Warning;
		if (bSuppressGCLogs)
		{
			LogGarbage.SetVerbosity(ELogVerbosity::Warning);
		}
#endif
		Cooker.OnCookerStartCollectGarbage(TickResults);
		CollectGarbage(RF_NoFlags);
		Cooker.OnCookerEndCollectGarbage(TickResults);
#if !NO_LOGGING
		if (bSuppressGCLogs)
		{
			LogGarbage.SetVerbosity(SavedVerbosity);
		}
#endif
		if (Cooker.NeedsDiagnosticSecondGC())
		{
			UE_LOGF(LogCookCommandlet, Display, "Second GarbageCollect requested by cooker...");
			Cooker.OnCookerStartCollectGarbage(TickResults);
			CollectGarbage(RF_NoFlags);
			Cooker.OnCookerEndCollectGarbage(TickResults);
		}
	}

	FPlatformMemoryStats MemStatsAfterGC = FPlatformMemory::GetStats();
	int32 NumObjectsAfterGC = GUObjectArray.GetObjectArrayNumMinusAvailable();
	int32 NumPackagesAfterGC = Cooker.NumLoadedPackages();
	FGenericMemoryStats AllocatorStatsAfterGC;
	UE::Private::GMalloc->GetAllocatorStats(AllocatorStatsAfterGC);
#if ENABLE_LOW_LEVEL_MEM_TRACKER
	FLowLevelMemTracker::Get().UpdateStatsPerFrame();
#endif

	float GCDurationSeconds = FPlatformTime::Seconds() - GCStartTime;
	bool bWasDueToOOM = (TickResults & FCookDirector::COSR_RequiresGC_OOM) != 0;
	Cooker.EvaluateGarbageCollectionResults(bWasDueToOOM, bPartialGC, TickResults,
		NumObjectsBeforeGC, MemStatsBeforeGC, NumPackagesBeforeGC, AllocatorStatsBeforeGC,
		NumObjectsAfterGC, MemStatsAfterGC, NumPackagesAfterGC, AllocatorStatsAfterGC, GCDurationSeconds);

	Cooker.ClearGarbageCollectType();

	// Only check stalling in this is the coordinator and if garbage collection was triggered by OOM.
	bool bRunStallDetector = !Cooker.IsCookWorkerMode() && bWasDueToOOM;
	if (bRunStallDetector)
	{
		bool bCookStalled = Cooker.IsStalled();
		if (bCookStalled)
		{
			UE_LOGF(LogCook, Fatal, "Cook stalled probably because of memory settings being too restrictive and triggering garbage collection.");
		}
	}
}

static void RunCookList(FCookDirector& Cooker, FCookDirector::FCookByTheBookStartupOptions& StartupOptions, bool bShowRejected)
{
	StartupOptions.bCookList = true;
	Cooker.StartCookByTheBook(StartupOptions);
	COOK_STAT(RecordCookStatsTargetPlatforms(Cooker));
	Cooker.RunCookList(bShowRejected ? ECookListOptions::ShowRejected : ECookListOptions::None);
}

static void RunCook(FCookDirector& Cooker, FCookDirector::FCookByTheBookStartupOptions& StartupOptions, bool bShowProgress, bool bPartialGC)
{
	bool bTestCook = EnumHasAnyFlags(Cooker.GetCookFlags(), ECookInitializationFlags::TestCook);

#if ENABLE_LOW_LEVEL_MEM_TRACKER
	// Cook commandlet flush callbacks must not be registered from a transaction.
	AutoRTFM::UnreachableIfClosed();
	FDelegateHandle FlushUpdateHandle = FCoreDelegates::OnAsyncLoadingFlushUpdate.AddLambda([]()
		{
			FLowLevelMemTracker::Get().UpdateStatsPerFrame();
		});
	FDelegateHandle FlushHandle = FCoreDelegates::OnAsyncLoadingFlush.AddLambda([]()
		{
			FLowLevelMemTracker::Get().UpdateStatsPerFrame();
		});
	FLowLevelMemTracker::Get().UpdateStatsPerFrame();
#endif
	do
	{
		{
			COOK_STAT(FScopedDurationTimer StartCookByTheBookTimer(DetailedCookStats::StartCookByTheBookTimeSec));
			Cooker.StartCookByTheBook(StartupOptions);
		}
		COOK_STAT(RecordCookStatsTargetPlatforms(Cooker));
		DECLARE_SCOPE_CYCLE_COUNTER(TEXT("CookByTheBook.MainLoop"), STAT_CookByTheBook_MainLoop, STATGROUP_LoadTime);
		while (Cooker.IsInSession())
		{
			uint32 TickResults = Cooker.TickCookByTheBook(MAX_flt,
				bShowProgress ? ETickFlags::None : ETickFlags::HideProgressDisplay);
			ConditionalCollectGarbage(TickResults, Cooker, bPartialGC);
		}
	} while (bTestCook);

#if ENABLE_LOW_LEVEL_MEM_TRACKER
	FLowLevelMemTracker::Get().UpdateStatsPerFrame();
#endif

#if ENABLE_LOW_LEVEL_MEM_TRACKER
	FCoreDelegates::OnAsyncLoadingFlushUpdate.Remove(FlushUpdateHandle);
	FCoreDelegates::OnAsyncLoadingFlush.Remove(FlushHandle);
#endif
}

bool RunCookByTheBook(ICookHost& Host, const FString& Params, TConstArrayView<ITargetPlatform*> Platforms)
{
#if OUTPUT_COOKTIMING
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(CookByTheBook, CookChannel);
#endif // OUTPUT_COOKTIMING

	TArray<FString> Tokens;
	TArray<FString> Switches;
	FCommandLine::Parse(*Params, Tokens, Switches);
	const bool bCookAll = Switches.Contains(TEXT("COOKALL"));
	const bool bUnversioned = Switches.Contains(TEXT("UNVERSIONED"));
	const bool bCookEditorOptional = Switches.Contains(TEXT("EDITOROPTIONAL"));
	const bool bGenerateStreamingInstallManifests = Switches.Contains(TEXT("MANIFESTS"));
	const bool bSkipEditorContent = Switches.Contains(TEXT("SKIPEDITORCONTENT"));
	const bool bErrorOnEngineContentUse = Switches.Contains(TEXT("ERRORONENGINECONTENTUSE"));
	// cooksinglepackage is a legacy name: it keeps the hard references that cooksinglepackagenorefs skips.
	// Both can be given as -<switch> or as -<switch>=<name of package>.
	auto HasSwitchWithOptionalValue = [&Switches](FStringView SwitchKey) -> bool
	{
		return Switches.ContainsByPredicate([SwitchKey](const FString& Switch) -> bool
			{
				return Switch.StartsWith(SwitchKey)
					&& (Switch.Len() == SwitchKey.Len() || Switch[SwitchKey.Len()] == TEXT('='));
			});
	};
	const bool bKeepSinglePackageRefs = HasSwitchWithOptionalValue(TEXTVIEW("cooksinglepackage"));
	const bool bCookSinglePackage = bKeepSinglePackageRefs
		|| HasSwitchWithOptionalValue(TEXTVIEW("cooksinglepackagenorefs"));
	const bool bVerboseCookerWarnings = Switches.Contains(TEXT("verbosecookerwarnings"));
	const bool bPartialGC = Switches.Contains(TEXT("Partialgc"));
	const bool bShowProgress = !Switches.Contains(TEXT("DIFFONLY"));

	TUniquePtr<FCookDirector> Cooker = MakeUnique<FCookDirector>(Host);

	const UProjectPackagingSettings* const PackagingSettings = GetDefault<UProjectPackagingSettings>();

	ECookInitializationFlags CookFlags = ECookInitializationFlags::IncludeServerMaps;
	CookFlags |= bSkipEditorContent ? ECookInitializationFlags::SkipEditorContent : ECookInitializationFlags::None;
	CookFlags |= bUnversioned ? ECookInitializationFlags::Unversioned : ECookInitializationFlags::None;
	CookFlags |= bCookEditorOptional ? ECookInitializationFlags::CookEditorOptional : ECookInitializationFlags::None;
	CookFlags |= bVerboseCookerWarnings ? ECookInitializationFlags::OutputVerboseCookerWarnings : ECookInitializationFlags::None;
	CookFlags |= bPartialGC ? ECookInitializationFlags::EnablePartialGC : ECookInitializationFlags::None;
	CookFlags |= Switches.Contains(TEXT("TestCook")) ? ECookInitializationFlags::TestCook : ECookInitializationFlags::None;
	CookFlags |= Switches.Contains(TEXT("LogDebugInfo")) ? ECookInitializationFlags::LogDebugInfo : ECookInitializationFlags::None;

	//////////////////////////////////////////////////////////////////////////
	// parse commandline options

	FString DLCName;
	FParse::Value(*Params, TEXT("DLCNAME="), DLCName);

	FString BasedOnReleaseVersion;
	FParse::Value(*Params, TEXT("BasedOnReleaseVersion="), BasedOnReleaseVersion);

	FString CreateReleaseVersion;
	FParse::Value(*Params, TEXT("CreateReleaseVersion="), CreateReleaseVersion);

	FString OutputDirectoryOverride;
	FParse::Value(*Params, TEXT("OutputDir="), OutputDirectoryOverride);

	TArray<FString> CmdLineMapEntries;
	TArray<FString> CmdLineDirEntries;
	TArray<FString> CmdLineCultEntries;
	TArray<FString> CmdLineNeverCookDirEntries;
	for (int32 SwitchIdx = 0; SwitchIdx < Switches.Num(); SwitchIdx++)
	{
		const FString& Switch = Switches[SwitchIdx];

		auto GetSwitchValueElements = [&Switch](const FString SwitchKey) -> TArray<FString>
		{
			TArray<FString> ValueElements;
			if (Switch.StartsWith(SwitchKey + TEXT("=")) == true)
			{
				FString ValuesList = Switch.Right(Switch.Len() - (SwitchKey + TEXT("=")).Len());

				// Allow support for -KEY=Value1+Value2+Value3 as well as -KEY=Value1 -KEY=Value2
				for (int32 PlusIdx = ValuesList.Find(TEXT("+"), ESearchCase::CaseSensitive); PlusIdx != INDEX_NONE; PlusIdx = ValuesList.Find(TEXT("+"), ESearchCase::CaseSensitive))
				{
					const FString ValueElement = ValuesList.Left(PlusIdx);
					ValueElements.Add(ValueElement);

					ValuesList.RightInline(ValuesList.Len() - (PlusIdx + 1), EAllowShrinking::No);
				}
				ValueElements.Add(ValuesList);
			}
			return ValueElements;
		};

		// Check for -MAP=<name of map> entries
		CmdLineMapEntries += GetSwitchValueElements(TEXT("MAP"));
		CmdLineMapEntries += GetSwitchValueElements(TEXT("PACKAGE"));
		// -COOKSINGLEPACKAGE=<name of package> and -COOKSINGLEPACKAGENOREFS=<name of package> also name
		// the package to cook
		CmdLineMapEntries += GetSwitchValueElements(TEXT("COOKSINGLEPACKAGE"));
		CmdLineMapEntries += GetSwitchValueElements(TEXT("COOKSINGLEPACKAGENOREFS"));

		// Check for -COOKDIR=<path to directory> entries
		const FString CookDirPrefix = TEXT("COOKDIR=");
		if (Switch.StartsWith(CookDirPrefix))
		{
			FString Entry = Switch.Mid(CookDirPrefix.Len()).TrimQuotes();
			FPaths::NormalizeDirectoryName(Entry);
			CmdLineDirEntries.Add(Entry);
		}

		// Check for -NEVERCOOKDIR=<path to directory> entries
		for (FString& NeverCookDir : GetSwitchValueElements(TEXT("NEVERCOOKDIR")))
		{
			FPaths::NormalizeDirectoryName(NeverCookDir);
			CmdLineNeverCookDirEntries.Add(MoveTemp(NeverCookDir));
		}

		// Check for -COOKCULTURES=<culture name> entries
		CmdLineCultEntries += GetSwitchValueElements(TEXT("COOKCULTURES"));
	}

	Cooker->Initialize(ECookMode::CookByTheBook, CookFlags, OutputDirectoryOverride);

	TArray<FString> MapIniSections;
	FString SectionStr;
	if (FParse::Value(*Params, TEXT("MAPINISECTION="), SectionStr))
	{
		if (SectionStr.Contains(TEXT("+")))
		{
			TArray<FString> Sections;
			SectionStr.ParseIntoArray(Sections, TEXT("+"), true);
			for (int32 Index = 0; Index < Sections.Num(); Index++)
			{
				MapIniSections.Add(Sections[Index]);
			}
		}
		else
		{
			MapIniSections.Add(SectionStr);
		}
	}

	// Set the list of cultures to cook as those on the commandline, if specified.
	// Otherwise, use the project packaging settings.
	TArray<FString> CookCultures;
	if (Switches.ContainsByPredicate([](const FString& Switch) -> bool
		{
			return Switch.StartsWith("COOKCULTURES=");
		}))
	{
		CookCultures = CmdLineCultEntries;
	}
	else
	{
		CookCultures = PackagingSettings->CulturesToStage;
	}

	const bool bUseZenStore =
		!Switches.Contains(TEXT("SkipZenStore")) &&
		(Switches.Contains(TEXT("ZenStore")) || PackagingSettings->GetUseZenStoreEffective());

	//////////////////////////////////////////////////////////////////////////
	// start cook by the book
	ECookByTheBookOptions CookOptions = ECookByTheBookOptions::None;

	CookOptions |= bCookAll ? ECookByTheBookOptions::CookAll : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("MAPSONLY")) ? ECookByTheBookOptions::MapsOnly : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("NODEV")) ? ECookByTheBookOptions::NoDevContent : ECookByTheBookOptions::None;
	if (Switches.Contains(TEXT("FullLoadAndSave"))) // Deprecated in UE 5.3
	{
		UE_LOGF(LogCook, Warning, "-FullLoadAndSave has been deprecated; remove the argument to remove this warning.\n"
			"For cook optimizations, try using multiprocess cook (-cookprocesscount=<N>, N>1).\n"
			"If you still need further optimizations, contact Epic on UDN.");
	}
	CookOptions |= bUseZenStore ? ECookByTheBookOptions::ZenStore : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("NoGameAlwaysCook")) ? ECookByTheBookOptions::NoGameAlwaysCookPackages : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("DisableUnsolicitedPackages")) ? (ECookByTheBookOptions::SkipHardReferences | ECookByTheBookOptions::SkipSoftReferences) : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("NoDefaultMaps")) ? ECookByTheBookOptions::NoDefaultMaps : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("SkipSoftReferences")) ? ECookByTheBookOptions::SkipSoftReferences : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("SkipHardReferences")) ? ECookByTheBookOptions::SkipHardReferences : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("CookAgainstFixedBase")) ? ECookByTheBookOptions::CookAgainstFixedBase : ECookByTheBookOptions::None;
	CookOptions |= (Switches.Contains(TEXT("DlcLoadMainAssetRegistry")) || !bErrorOnEngineContentUse) ? ECookByTheBookOptions::DlcLoadMainAssetRegistry : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("DlcReevaluateUncookedAssets")) ? ECookByTheBookOptions::DlcReevaluateUncookedAssets : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("ForceDisableSaveGlobalShaders")) ? ECookByTheBookOptions::ForceDisableSaveGlobalShaders : ECookByTheBookOptions::None;
	CookOptions |= Switches.Contains(TEXT("NoMaterialShaderCompile")) ? ECookByTheBookOptions::NoMaterialShaderCompile : ECookByTheBookOptions::None;
	bool bCookList = Switches.Contains(TEXT("CookList"));

	if (bAllowContentValidation)
	{
		CookOptions |= Switches.Contains(TEXT("RunAssetValidation")) ? ECookByTheBookOptions::RunAssetValidation : ECookByTheBookOptions::None;
		CookOptions |= Switches.Contains(TEXT("RunMapValidation")) ? ECookByTheBookOptions::RunMapValidation : ECookByTheBookOptions::None;
		CookOptions |= Switches.Contains(TEXT("ValidationErrorsAreFatal")) ? ECookByTheBookOptions::ValidationErrorsAreFatal : ECookByTheBookOptions::None;
	}

	const ECookByTheBookOptions SkipRequestFlags = ECookByTheBookOptions::NoAlwaysCookMaps |
		ECookByTheBookOptions::NoDefaultMaps | ECookByTheBookOptions::NoGameAlwaysCookPackages |
		ECookByTheBookOptions::NoInputPackages | ECookByTheBookOptions::ForceDisableSaveGlobalShaders;
	if (bCookSinglePackage)
	{
		CookOptions |= SkipRequestFlags;
		CookOptions |= ECookByTheBookOptions::SkipSoftReferences;
		CookOptions |= bKeepSinglePackageRefs ? ECookByTheBookOptions::None : ECookByTheBookOptions::SkipHardReferences;
	}
	if (Switches.Contains(TEXT("CookSkipRequests")))
	{
		CookOptions |= SkipRequestFlags;
		CookOptions |= ECookByTheBookOptions::NoStartupPackages;
	}
	if (Switches.Contains(TEXT("CookSkipSoftRefs")))
	{
		CookOptions |= ECookByTheBookOptions::SkipSoftReferences;
	}
	if (Switches.Contains(TEXT("CookSkipHardRefs")))
	{
		CookOptions |= ECookByTheBookOptions::SkipHardReferences;
	}

	// Also append any cookdirs from the project ini files; these dirs are relative to the game content directory or start with a / root
	if (!(CookOptions & ECookByTheBookOptions::NoGameAlwaysCookPackages))
	{
		for (const FDirectoryPath& DirToCook : PackagingSettings->DirectoriesToAlwaysCook)
		{
			FString LocalPath;
			if (FPackageName::TryConvertGameRelativePackagePathToLocalPath(DirToCook.Path, LocalPath))
			{
				CmdLineDirEntries.Add(LocalPath);
			}
			else
			{
				UE_LOGF(LogCook, Warning, "'ProjectSettings -> PackagingSettings -> Directories to always cook' has invalid element '%ls'", *DirToCook.Path);
			}
		}
	}

	FCookDirector::FCookByTheBookStartupOptions StartupOptions;

	// Validate target platforms and add them to StartupOptions
	for (ITargetPlatform* TargetPlatform : Platforms)
	{
		if (TargetPlatform)
		{
			if (TargetPlatform->HasEditorOnlyData())
			{
				UE_LOGF(LogCook, Warning, "Target platform \"%ls\" is an editor platform and can not be a cook target", *TargetPlatform->PlatformName());
			}
			else
			{
				StartupOptions.TargetPlatforms.Add(TargetPlatform);
			}
		}
	}
	if (!StartupOptions.TargetPlatforms.Num())
	{
		UE_LOGF(LogCook, Error, "No target platforms specified or all target platforms are invalid");
		return false;
	}

	Swap(StartupOptions.CookMaps, CmdLineMapEntries);
	Swap(StartupOptions.CookDirectories, CmdLineDirEntries);
	Swap(StartupOptions.NeverCookDirectories, CmdLineNeverCookDirEntries);
	Swap(StartupOptions.CookCultures, CookCultures);
	Swap(StartupOptions.DLCName, DLCName);
	Swap(StartupOptions.BasedOnReleaseVersion, BasedOnReleaseVersion);
	Swap(StartupOptions.CreateReleaseVersion, CreateReleaseVersion);
	Swap(StartupOptions.IniMapSections, MapIniSections);
	StartupOptions.CookOptions = CookOptions;
	StartupOptions.bErrorOnEngineContentUse = bErrorOnEngineContentUse;
	StartupOptions.bGenerateDependenciesForMaps = Switches.Contains(TEXT("GenerateDependenciesForMaps"));
	StartupOptions.bGenerateStreamingInstallManifests = bGenerateStreamingInstallManifests;

	if (bCookList)
	{
		RunCookList(*Cooker, StartupOptions, Switches.Contains(TEXT("showrejected")));
	}
	else
	{
		RunCook(*Cooker, StartupOptions, bShowProgress, bPartialGC);
	}
	return true;
}

bool RunCookWorker(ICookHost& Host, const FString& Params)
{
#if OUTPUT_COOKTIMING
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(CookAsCookWorker, CookChannel);
#endif // OUTPUT_COOKTIMING

	TArray<FString> Tokens;
	TArray<FString> Switches;
	FCommandLine::Parse(*Params, Tokens, Switches);
	const bool bPartialGC = Switches.Contains(TEXT("Partialgc"));

	TUniquePtr<FCookDirector> Cooker = MakeUnique<FCookDirector>(Host);

	if (!Cooker->TryInitializeCookWorker())
	{
		UE_LOGF(LogCook, Display, "CookWorker initialization failed, aborting CookCommandlet.");
		return false;
	}

	{
		DECLARE_SCOPE_CYCLE_COUNTER(TEXT("CookByTheBook.MainLoop"), STAT_CookByTheBook_MainLoop, STATGROUP_LoadTime);
		while (Cooker->IsInSession())
		{
			uint32 TickResults = Cooker->TickCookWorker();
			ConditionalCollectGarbage(TickResults, *Cooker, bPartialGC);
		}
	}
	Cooker->ShutdownCookAsCookWorker();

	return true;
}

} // namespace UE::Cook
