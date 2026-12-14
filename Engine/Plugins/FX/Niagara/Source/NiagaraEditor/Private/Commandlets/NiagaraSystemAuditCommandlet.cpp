// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Commandlets/NiagaraSystemAuditCommandlet.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "CollectionManagerTypes.h"
#include "ICollectionContainer.h"
#include "ICollectionManager.h"
#include "CollectionManagerModule.h"
#include "FileHelpers.h"

#include "ViewModels/NiagaraSystemViewModel.h"
#include "Misc/App.h"
#include "NiagaraComponent.h"
#include "NiagaraComponentSettings.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraSettings.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemImpl.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "NiagaraSystemPlaybackTypeResolver.h"
#include "PreviewScene.h"
#include "NiagaraDataInterfaceSkeletalMesh.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraLightRendererProperties.h"
#include "NiagaraRibbonRendererProperties.h"
#include "NiagaraValidationRules.h"
#include "NiagaraValidationRule.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraSystemAuditCommandlet)

DEFINE_LOG_CATEGORY_STATIC(LogNiagaraSystemAuditCommandlet, Log, All);

namespace NiagaraSystemAuditCommandletLocal
{
	// Looks for specific, known-problematic hard references held by a data interface and appends any it finds to OutReferences.
	void FindDataInterfaceHardReferences(UNiagaraDataInterface* DataInterface, TArray<FString>& OutReferences)
	{
		if (const UNiagaraDataInterfaceSkeletalMesh* SkeletalMeshDI = Cast<UNiagaraDataInterfaceSkeletalMesh>(DataInterface))
		{
			if (SkeletalMeshDI->DefaultMesh != nullptr)
			{
				OutReferences.Add(FString::Printf(TEXT("%s.DefaultMesh=%s"), *SkeletalMeshDI->GetClass()->GetName(), *SkeletalMeshDI->DefaultMesh->GetPathName()));
			}
		}
	}

	// Adds a row for the system, and counts each reason a one shot has no duration once per system with the emitter name removed so the same cause groups across systems.
	FNiagaraPlaybackTypeResult CapturePlaybackInfo(const UNiagaraSystem& NiagaraSystem, TSet<FString>& OutSystemRows, TMap<FString, UNiagaraSystemAuditCommandlet::FPlaybackDurationIssueUsage>& OutIssueUsage)
	{
		FNiagaraPlaybackTypeResult Result = FNiagaraSystemPlaybackTypeResolver::Resolve(NiagaraSystem);
		const FString SystemPath = NiagaraSystem.GetPathName();

		TSet<FString> SystemIssues;
		for (const FString& DurationIssue : Result.DurationIssues)
		{
			FString Issue = DurationIssue;
			for (const FNiagaraPlaybackTypeEmitterResult& EmitterResult : Result.Emitters)
			{
				const FString EmitterPrefix = EmitterResult.EmitterName.ToString() + TEXT(": ");
				if (Issue.StartsWith(EmitterPrefix, ESearchCase::CaseSensitive))
				{
					Issue.RightChopInline(EmitterPrefix.Len());
					break;
				}
			}
			Issue.ReplaceCharInline(TEXT('"'), TEXT('\''));
			SystemIssues.Add(MoveTemp(Issue));
		}
		for (const FString& Issue : SystemIssues)
		{
			UNiagaraSystemAuditCommandlet::FPlaybackDurationIssueUsage& IssueUsage = OutIssueUsage.FindOrAdd(Issue);
			if (IssueUsage.SystemCount++ == 0)
			{
				IssueUsage.ExampleSystem = SystemPath;
			}
		}

		OutSystemRows.Add(FString::Printf(
			TEXT("%s,%s,%s,%s,%s,\"%s\""),
			*SystemPath,
			*StaticEnum<ENiagaraSystemPlaybackType>()->GetNameStringByValue(int64(Result.PlaybackType)),
			LexToString(Result.PrimaryCode),
			Result.SpawnDuration.IsSet() ? *FString::SanitizeFloat(Result.SpawnDuration.GetValue()) : TEXT(""),
			Result.TotalDuration.IsSet() ? *FString::SanitizeFloat(Result.TotalDuration.GetValue()) : TEXT(""),
			*FString::Join(SystemIssues, TEXT(" | "))
		));
		return Result;
	}

	// Plays the system in the preview world with its default parameters, and writes when it last spawned, when its last particle died and when it completed next to the resolved durations.
	void SimulatePlayback(UNiagaraSystem& NiagaraSystem, FPreviewScene& PreviewScene, const FNiagaraPlaybackTypeResult& Result, FArchive& Output)
	{
		const float SpawnDuration = Result.SpawnDuration.GetValue();
		const float TotalDuration = Result.TotalDuration.GetValue();
		const float TickDeltaSeconds = 1.0f / 30.0f;
		// Only far enough past the resolved duration to tell a late finish from one that never comes.
		const float MaxSimulatedSeconds = TotalDuration + FMath::Max(2.0f, TotalDuration * 0.5f);
		// A system can advance by less than was asked for each tick, when it clamps the delta time or ticks at a fixed rate.
		const int32 MaxTickCount = FMath::CeilToInt32(MaxSimulatedSeconds / TickDeltaSeconds) * 4;

		UNiagaraComponent* Component = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Component->SetAllowScalability(false);
		Component->SetAsset(&NiagaraSystem);
		Component->SetForceSolo(true);
		Component->SetAutoDestroy(false);
		Component->SetRenderingEnabled(false);
		Component->bWaitForCompilationOnActivate = true;
		PreviewScene.AddComponent(Component, FTransform::Identity);
		Component->Activate(true);

		// An activation that waits, for example on PSO precaching, is taken up again by the component tick.
		const int32 MaxActivationTicks = 200;
		for (int32 TickIndex = 0; TickIndex < MaxActivationTicks && !Component->GetSystemInstanceController().IsValid() && Component->IsPSOPrecaching(); ++TickIndex)
		{
			FlushRenderingCommands();
			FPlatformProcess::Sleep(0.01f);
			Component->TickComponent(0.0f, ELevelTick::LEVELTICK_All, nullptr);
		}

		TOptional<float> SpawnEnd;
		TOptional<float> ParticleEnd;
		TOptional<float> CompleteTime;
		TMap<FName, float> EmitterParticleEnds;
		const TCHAR* Note = TEXT("");
		if (!Component->GetSystemInstanceController().IsValid() || Component->IsComplete())
		{
			Note =
				!FNiagaraComponentSettings::IsSystemAllowedToRun(&NiagaraSystem) ? TEXT("Not activated: system is not allowed to run") :
				!NiagaraSystem.IsReadyToRun() ? TEXT("Not activated: system is not ready to run") :
				!Component->IsWorldReadyToRun() ? TEXT("Not activated: world is not ready to run") :
				Component->IsPSOPrecaching() ? TEXT("Not activated: PSOs are still precaching") :
				!NiagaraSystem.IsAllowedByScalability() ? TEXT("Not activated: culled by scalability") :
				!Component->GetSystemInstanceController().IsValid() ? TEXT("Not activated: no system instance") :
				TEXT("Not activated: completed on activation");
		}
		else
		{
			// A warmed up system starts part way through its life, with the particles it spawned on the way.
			float Age = Component->GetSystemInstanceController()->GetAge();
			int32 PreviousSpawnedParticles = 0;
			for (const FNiagaraEmitterInstanceRef& EmitterInstance : Component->GetSystemInstanceController()->GetSystemInstance_Unsafe()->GetEmitters())
			{
				PreviousSpawnedParticles += EmitterInstance->GetTotalSpawnedParticles();
			}
			for (int32 TickIndex = 0; TickIndex < MaxTickCount && Age < MaxSimulatedSeconds && !CompleteTime.IsSet(); ++TickIndex)
			{
				Component->AdvanceSimulation(1, TickDeltaSeconds);

				// Completing can release the instance, so it is looked up again after every tick.
				FNiagaraSystemInstanceControllerPtr Controller = Component->GetSystemInstanceController();
				FNiagaraSystemInstance* SystemInstance = Controller.IsValid() ? Controller->GetSystemInstance_Unsafe() : nullptr;
				Age = SystemInstance != nullptr ? SystemInstance->GetAge() : Age + TickDeltaSeconds;
				if (SystemInstance != nullptr)
				{
					SystemInstance->WaitForConcurrentTickAndFinalize();

					int32 NumParticles = 0;
					int32 SpawnedParticles = 0;
					for (const FNiagaraEmitterInstanceRef& EmitterInstance : SystemInstance->GetEmitters())
					{
						const int32 EmitterNumParticles = EmitterInstance->GetNumParticles();
						if (EmitterNumParticles > 0)
						{
							EmitterParticleEnds.Add(FName(*EmitterInstance->GetEmitterHandle().GetUniqueInstanceName()), Age);
						}
						NumParticles += EmitterNumParticles;
						SpawnedParticles += EmitterInstance->GetTotalSpawnedParticles();
					}
					if (SpawnedParticles > PreviousSpawnedParticles)
					{
						SpawnEnd = Age;
						PreviousSpawnedParticles = SpawnedParticles;
					}
					if (NumParticles > 0)
					{
						ParticleEnd = Age;
					}
				}
				if (SystemInstance == nullptr || Component->IsComplete())
				{
					CompleteTime = Age;
				}
			}
			if (!CompleteTime.IsSet())
			{
				Note = TEXT("Did not complete");
			}
		}

		PreviewScene.RemoveComponent(Component);
		Component->DestroyComponent();

		// Which emitters still had particles after the system was resolved to be over, and what each was resolved as.
		TArray<FString> LateEmitters;
		for (const FNiagaraPlaybackTypeEmitterResult& EmitterResult : Result.Emitters)
		{
			const float* EmitterParticleEnd = EmitterParticleEnds.Find(EmitterResult.EmitterName);
			if (EmitterParticleEnd != nullptr && *EmitterParticleEnd > TotalDuration + TickDeltaSeconds)
			{
				LateEmitters.Add(FString::Printf(
					TEXT("%s %s resolved %s simulated %s spawn %s loop %s mode %s lifetime %s %s"),
					*EmitterResult.EmitterName.ToString(),
					LexToString(EmitterResult.Code),
					EmitterResult.End.IsSet() ? *FString::SanitizeFloat(EmitterResult.End.GetValue()) : TEXT("unset"),
					*FString::SanitizeFloat(*EmitterParticleEnd),
					EmitterResult.SpawnEnd.IsSet() ? *FString::SanitizeFloat(EmitterResult.SpawnEnd.GetValue()) : TEXT("unset"),
					EmitterResult.LoopBehavior.IsEmpty() ? TEXT("none") : *EmitterResult.LoopBehavior.Replace(TEXT(" "), TEXT("")),
					EmitterResult.LifeCycleMode.IsEmpty() ? TEXT("none") : *EmitterResult.LifeCycleMode.Replace(TEXT(" "), TEXT("")),
					EmitterResult.MaxParticleLifetime.IsSet() ? *FString::SanitizeFloat(EmitterResult.MaxParticleLifetime.GetValue()) : TEXT("unset"),
					EmitterResult.bKillsParticlesWhenInactive ? TEXT("kills") : TEXT("keeps")));
			}
		}
		if (LateEmitters.Num() > 0)
		{
			// The reasons the system as a whole was classified with, which say how the system state ends it.
			for (const FNiagaraPlaybackTypeReason& Reason : Result.Reasons)
			{
				if (Reason.EmitterName.IsNone())
				{
					LateEmitters.Add(FString::Printf(TEXT("system %s"), LexToString(Reason.Code)));
				}
			}
		}

		Output.Logf(
			TEXT("%s,%s,%s,%s,%s,%s,%s,%s,%s"),
			*NiagaraSystem.GetPathName(),
			*FString::SanitizeFloat(SpawnDuration),
			*FString::SanitizeFloat(TotalDuration),
			SpawnEnd.IsSet() ? *FString::SanitizeFloat(SpawnEnd.GetValue()) : TEXT(""),
			ParticleEnd.IsSet() ? *FString::SanitizeFloat(ParticleEnd.GetValue()) : TEXT(""),
			CompleteTime.IsSet() ? *FString::SanitizeFloat(CompleteTime.GetValue()) : TEXT(""),
			NiagaraSystem.HasAnyGPUEmitters() ? TEXT("GPU") : TEXT(""),
			Note,
			*FString::Join(LateEmitters, TEXT(" | "))
		);
		Output.Flush();
	}

	void RunValidation(FArchive* Output, UNiagaraSystem* NiagaraSystem)
	{
		NiagaraSystem->WaitForCompilationComplete();

		TSharedPtr<FNiagaraSystemViewModel> SystemViewModel = MakeShared<FNiagaraSystemViewModel>();
		{
			FNiagaraSystemViewModelOptions SystemOptions;
			SystemOptions.bCanModifyEmittersFromTimeline = false;
			SystemOptions.bCanSimulate = false;
			SystemOptions.bCanAutoCompile = false;
			SystemOptions.bIsForDataProcessingOnly = true;
			SystemOptions.MessageLogGuid = NiagaraSystem->GetAssetGuid();
			SystemViewModel->Initialize(*NiagaraSystem, SystemOptions);
		}

		NiagaraValidation::ValidateAllRulesInSystem(
			SystemViewModel,
			[Output, NiagaraSystem](const FNiagaraValidationResult& Result)
			{
				if ( Result.Severity == ENiagaraValidationSeverity::Error || Result.Severity == ENiagaraValidationSeverity::Warning )
				{
					Output->Logf(
						TEXT("%s,%s,%s,%s"),
						*GetFullNameSafe(NiagaraSystem),
						(Result.Severity == ENiagaraValidationSeverity::Error) ? TEXT("Error") : TEXT("Warning"),
						*Result.SummaryText.ToString(),
						*Result.Description.ToString()
					);
				}
			}
		);
	}
}


UNiagaraSystemAuditCommandlet::UNiagaraSystemAuditCommandlet(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

static FAutoConsoleCommand GNiagaraSystemAuditCommand(
	TEXT("fx.Niagara.SystemAudit"),
	TEXT("Runs the Niagara system audit inside the editor, taking the same arguments as the NiagaraSystemAudit commandlet. Audits that simulate systems, such as -SimulatePlayback, only work this way."),
	FConsoleCommandWithArgsDelegate::CreateLambda(
		[](const TArray<FString>& Args)
		{
			UNiagaraSystemAuditCommandlet* Commandlet = NewObject<UNiagaraSystemAuditCommandlet>();
			Commandlet->AddToRoot();
			Commandlet->Main(FString::Join(Args, TEXT(" ")));
			Commandlet->RemoveFromRoot();
		}
	)
);

int32 UNiagaraSystemAuditCommandlet::Main(const FString& Params)
{
	if (!FParse::Value(*Params, TEXT("AuditOutputFolder="), AuditOutputFolder))
	{
		// No output folder specified. Use the default folder.
		AuditOutputFolder = FPaths::ProjectSavedDir() / TEXT("Audit");
	}

	// Add a timestamp to the folder
	AuditOutputFolder /= FDateTime::Now().ToString();

	FParse::Value(*Params, TEXT("FilterCollection="), FilterCollection);

	INiagaraModule& NiagaraModule = FModuleManager::LoadModuleChecked<INiagaraModule>("Niagara");
	// User Data Interfaces to Find
	{
		FString DataInterfacesToFindString;
		if (FParse::Value(*Params, TEXT("DataInterfacesToFind="), DataInterfacesToFindString, false))
		{
			TArray<FString> DataInterfaceNames;
			DataInterfacesToFindString.ParseIntoArray(DataInterfaceNames, TEXT(","));
			for (const FString& DIName : DataInterfaceNames)
			{
				if (UClass* FoundClass = UClass::TryFindTypeSlow<UClass>(DIName, EFindFirstObjectOptions::ExactClass))
				{
					DataInterfacesToFind.Add(FoundClass);
				}
				else
				{
					UE_LOGF(LogNiagaraSystemAuditCommandlet, Warning, "DataInterace %ls was not found so will not be searched", *DIName);
				}
			}
		}
	}

	// Disable on specific platforms
	// Example: -run=NiagaraSystemAuditCommandlet -DeviceProfilesToDisableGpu=Mobile
	{
		FString DeviceNamesArrayString;
		if ( FParse::Value(*Params, TEXT("DeviceProfilesToDisableGpu="), DeviceNamesArrayString, false))
		{
			TArray<FString> DeviceNamesArray;
			DeviceNamesArrayString.ParseIntoArray(DeviceNamesArray, TEXT(","));

			for (FString DeviceString : DeviceNamesArray)
			{
				FName DeviceName(DeviceString);
				TObjectPtr<UDeviceProfile>* DeviceProfile = UDeviceProfileManager::Get().Profiles.FindByPredicate([&](UObject* Device) {return Device->GetFName() == DeviceName; });
				if (DeviceProfile)
				{
					DeviceProfilesToDisableGpu.Add(*DeviceProfile);
				}
			}
		}
	}

	FParse::Bool(*Params, TEXT("RendererDetailed="), bRendererDetailed);

	// Disable on specific platforms
	// Example To Capture Specific: -run=NiagaraSystemAuditCommandlet -CaptureDataInterfaceUsage=MyDataInterface
	// Example To Capture All: -run=NiagaraSystemAuditCommandlet -CaptureDataInterfaceUsage
	{
		FString DINamesArrayString;
		if (FParse::Value(*Params, TEXT("CaptureDataInterfaceUsage="), DINamesArrayString, false))
		{
			bCaptureDataInterfaceUsage = true;

			TArray<FString> DINamesArray;
			DINamesArrayString.ParseIntoArray(DINamesArray, TEXT(","));

			for (FString DIString : DINamesArray)
			{
				NiagaraDataInterfaceUsageToCapture.Add(FName(*DIString));
			}
		}
		else
		{
			bCaptureDataInterfaceUsage = FParse::Param(*Params, TEXT("CaptureDataInterfaceUsage"));
		}
	}

	// Find data interfaces holding hard references that are commonly misconfigured (e.g. a Skeletal Mesh DI with a Default Mesh set)
	// Example: -run=NiagaraSystemAuditCommandlet -FindDataInterfaceHardReferences
	bFindDataInterfaceHardReferences = FParse::Param(*Params, TEXT("FindDataInterfaceHardReferences"));

	// Capture what playback type each system resolves to, and for one shots the durations or why they could not be resolved
	// Example: -run=NiagaraSystemAuditCommandlet -CapturePlaybackInfo
	bCapturePlaybackInfo = FParse::Param(*Params, TEXT("CapturePlaybackInfo"));

	// Play the one shots that resolved a duration to see whether they finish within it, optionally only every Nth one
	// Example: -ExecCmds="fx.Niagara.SystemAudit -CapturePlaybackInfo -SimulatePlayback -SimulatePlaybackStride=8"
	bSimulatePlayback = bCapturePlaybackInfo && FParse::Param(*Params, TEXT("SimulatePlayback"));
	FParse::Value(*Params, TEXT("SimulatePlaybackStride="), SimulatePlaybackStride);
	SimulatePlaybackStride = FMath::Max(SimulatePlaybackStride, 1);
	if (bSimulatePlayback && (IsRunningCommandlet() || !FApp::CanEverRender()))
	{
		// A world gets no FX system in a commandlet, so no system can activate there.
		UE_LOGF(LogNiagaraSystemAuditCommandlet, Warning, "SimulatePlayback is ignored, Niagara systems only run inside the editor with rendering. Run the audit with the fx.Niagara.SystemAudit console command instead.");
		bSimulatePlayback = false;
	}
	if (bSimulatePlayback)
	{
		NiagaraPlaybackSimulation.Reset(GetOutputFile(TEXT("NiagaraSystemsPlaybackSimulation")));
		if (NiagaraPlaybackSimulation.IsValid())
		{
			NiagaraPlaybackSimulation->Logf(TEXT("System,Spawn Duration,Total Duration,Simulated Spawn End,Simulated Particle End,Simulated Complete,GPU,Note,Late Emitters"));
		}
	}

	// Validation enabled?
	bool bRunValidation = false;
	FParse::Bool(*Params, TEXT("RunValidation="), bRunValidation);
	if ( bRunValidation )
	{
		NiagaraValidationIssues.Reset(GetOutputFile(TEXT("NiagaraValidationIssues")));
	}

	// Package Paths
	FString PackagePathsString;
	if (FParse::Value(*Params, TEXT("PackagePaths="), PackagePathsString, false))
	{
		TArray<FString> PackagePathsStrings;
		PackagePathsString.ParseIntoArray(PackagePathsStrings, TEXT(","));
		for (const FString& v : PackagePathsStrings)
		{
			PackagePaths.Add(FName(v));
		}
	}

	if (PackagePaths.Num() == 0 && FParse::Param(*Params, TEXT("GameContentOnly")))
	{
		PackagePaths.Add(FName(TEXT("/Game")));
	}

	// Include only assets
	FString IncludeOnlyPackagesFileName;
	if (FParse::Value(*Params, TEXT("IncludeOnlyPackages="), IncludeOnlyPackagesFileName, false))
	{
		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		if (PlatformFile.FileExists(*IncludeOnlyPackagesFileName))
		{
			TArray<FString> IncludeOnlyPackagesStringArray;
			FFileHelper::LoadFileToStringArray(IncludeOnlyPackagesStringArray, *IncludeOnlyPackagesFileName);
			for (const FString& Entry : IncludeOnlyPackagesStringArray)
			{
				IncludeOnlyPackages.Add(FName(Entry));
			}
		}
		else
		{
			UE_LOGF(LogNiagaraSystemAuditCommandlet, Warning, "IncludeOnlyPackages file '%ls' was not found, every system will be audited", *IncludeOnlyPackagesFileName);
		}
	}

	ProcessNiagaraSystems();
	DumpResults();
	NiagaraValidationIssues.Reset();
	NiagaraPlaybackSimulation.Reset();

	return 0;
}

bool UNiagaraSystemAuditCommandlet::ProcessNiagaraSystems()
{
	using namespace NiagaraSystemAuditCommandletLocal;

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();
	AssetRegistry.SearchAllAssets(true);

	FARFilter Filter;
	Filter.PackagePaths = PackagePaths;
	Filter.bRecursivePaths = true;

	Filter.ClassPaths.Add(UNiagaraSystem::StaticClass()->GetClassPathName());
	if (!FilterCollection.IsEmpty())
	{
		ICollectionManager& CollectionManager = FCollectionManagerModule::GetModule().Get();
		TSharedPtr<ICollectionContainer> CollectionContainer;
		FName CollectionName;
		ECollectionShareType::Type ShareType = ECollectionShareType::CST_All;
		if (CollectionManager.TryParseCollectionPath(FilterCollection, &CollectionContainer, &CollectionName, &ShareType))
		{
			CollectionContainer->GetObjectsInCollection(CollectionName, ShareType, Filter.SoftObjectPaths, ECollectionRecursionFlags::SelfAndChildren);
		}
	}

	TArray<FAssetData> AssetList;
	AssetRegistry.GetAssets(Filter, AssetList);

	const double StartProcessNiagaraSystemsTime = FPlatformTime::Seconds();

	// Get Settings
	const UNiagaraSettings* NiagaraSettings = GetDefault<UNiagaraSettings>();

	//  Iterate over all systems
	const FString DevelopersFolder = FPackageName::FilenameToLongPackageName(FPaths::GameDevelopersDir().LeftChop(1));
	FString LastPackageName = TEXT("");
	UPackage* CurrentPackage = nullptr;

	const bool bColledGarbage = NiagaraValidationIssues.IsValid() || bCapturePlaybackInfo;
	const int32 CollectGarbageFrequency = 256;
	int32 CollectGarabageCounter = 0;

	TUniquePtr<FPreviewScene> PlaybackPreviewScene;
	int32 NumPlaybackSimulationCandidates = 0;

	for (const FAssetData& AssetIt : AssetList)
	{
		const FString SystemName = AssetIt.GetObjectPathString();
		const FString PackageName = AssetIt.PackageName.ToString();

		if (IncludeOnlyPackages.Num())
		{
			if (!IncludeOnlyPackages.Contains(AssetIt.PackagePath) && !IncludeOnlyPackages.Contains(FName(SystemName)))
			{
				continue;
			}
		}

		if (PackageName.StartsWith(DevelopersFolder))
		{
			// Skip developer folders
			continue;
		}

		if (PackageName != LastPackageName)
		{
			UPackage* Package = ::LoadPackage(nullptr, *PackageName, LOAD_None);
			if (Package != nullptr)
			{
				LastPackageName = PackageName;
				Package->FullyLoad();
				CurrentPackage = Package;
			}
			else
			{
				UE_LOGF(LogNiagaraSystemAuditCommandlet, Warning, "Failed to load package %ls processing %ls", *PackageName, *SystemName);
				CurrentPackage = nullptr;
			}
		}

		const FString ShorterSystemName = AssetIt.AssetName.ToString();
		UNiagaraSystem* NiagaraSystem = FindObject<UNiagaraSystem>(CurrentPackage, *ShorterSystemName);
		if (NiagaraSystem == nullptr)
		{
			UE_LOGF(LogNiagaraSystemAuditCommandlet, Warning, "Failed to load Niagara system %ls", *SystemName);
			continue;
		}

		NiagaraSystem->WaitForCompilationComplete(true, false);

		// Iterate over all data interfaces used by the system / emitters
		TSet<FName> SystemDataInterfacesWihPrereqs;
		TSet<FName> SystemUserDataInterfaces;
		TArray<FString> SystemDataInterfaceHardReferences;
		for (UNiagaraDataInterface* DataInterface : GetDataInterfaces(NiagaraSystem))
		{
			if (bFindDataInterfaceHardReferences)
			{
				FindDataInterfaceHardReferences(DataInterface, SystemDataInterfaceHardReferences);
			}

			if (bCaptureDataInterfaceUsage)
			{
				const FName DIClassName = DataInterface->GetClass()->GetFName();
				if ( NiagaraDataInterfaceUsageToCapture.IsEmpty() || NiagaraDataInterfaceUsageToCapture.Contains(DIClassName) )
				{
					FDataInterfaceUsage& DataInterfaceUsage = NiagaraDataInterfaceUsage.FindOrAdd(DataInterface->GetClass()->GetFName());
					++DataInterfaceUsage.UsageCount;
					DataInterfaceUsage.Systems.Add(NiagaraSystem->GetFName());
				}
			}

			if (DataInterface->HasTickGroupPrereqs())
			{
				SystemDataInterfacesWihPrereqs.Add(DataInterface->GetClass()->GetFName());
			}
			if (DataInterfacesToFind.Contains(DataInterface->GetClass()))
			{
				SystemUserDataInterfaces.Add(DataInterface->GetClass()->GetFName());
			}
		}

		// Iterate over all emitters
		FString EmittersWithDynamicBounds;
		FString EmittersWithSimulationStages;
		bool bHasLights = false;
		bool bHasEvents = false;
		bool bHasGPUEmitters = false;
		bool bHasCPUEmitters = false;
		bool bHasStatelessEmitters = false;

		for (const FNiagaraEmitterHandle& EmitterHandle : NiagaraSystem->GetEmitterHandles())
		{
			bHasStatelessEmitters |= (EmitterHandle.GetEmitterMode() == ENiagaraEmitterMode::Stateless) && EmitterHandle.GetStatelessEmitter();

			FVersionedNiagaraEmitterData* EmitterData = EmitterHandle.GetEmitterData();
			if (EmitterData == nullptr)
			{
				continue;
			}

			if ( !EmitterHandle.GetIsEnabled() )
			{
				continue;
			}

			bHasGPUEmitters |= EmitterData->SimTarget == ENiagaraSimTarget::GPUComputeSim;
			bHasCPUEmitters |= EmitterData->SimTarget != ENiagaraSimTarget::GPUComputeSim;

			if (EmitterData->SimTarget == ENiagaraSimTarget::GPUComputeSim)
			{
				// Optionally disable GPU emitters
				for (UDeviceProfile* DeviceProfile : DeviceProfilesToDisableGpu)
				{
					const int32 DeviceQualityLevelMask = EmitterData->Platforms.IsEnabledForDeviceProfile(DeviceProfile);
					if (DeviceQualityLevelMask != 0)
					{
						for (int32 iQualityLevel = 0; iQualityLevel < NiagaraSettings->QualityLevels.Num(); ++iQualityLevel)
						{
							if ( (DeviceQualityLevelMask & (1 << iQualityLevel)) != 0 )
							{
								EmitterData->Platforms.SetDeviceProfileState(DeviceProfile, iQualityLevel, ENiagaraPlatformSelectionState::Disabled);
							}
						}

						PackagesToSave.AddUnique(CurrentPackage);
						CurrentPackage->SetDirtyFlag(true);

						UE_LOGF(LogNiagaraSystemAuditCommandlet, Log, "Disabling Emitter %ls for System %ls Device Quality Level Mask 0x%08x", *EmitterHandle.GetUniqueInstanceName(), *GetNameSafe(NiagaraSystem), DeviceQualityLevelMask);
					}
				}

				// Build information to write out
				TStringBuilder<512> GpuEmitterBuilder;
				GpuEmitterBuilder.Append(EmitterData->GetDebugSimName());

				GpuEmitterBuilder.Append(EmitterData->UsesInterpolatedSpawning() ? TEXT(",true") : TEXT(",false"));

				for (int32 iQualityLevel=0; iQualityLevel < NiagaraSettings->QualityLevels.Num(); ++iQualityLevel)
				{
					const bool bEnabled = EmitterData->Platforms.IsEffectQualityEnabled(iQualityLevel);

					TArray<UDeviceProfile*> EnabledProfiles;
					TArray<UDeviceProfile*> DisabledProfiles;
					EmitterData->Platforms.GetOverridenDeviceProfiles(iQualityLevel, EnabledProfiles, DisabledProfiles);

					GpuEmitterBuilder.Append(TEXT(","));
					GpuEmitterBuilder.Append(bEnabled ? TEXT("Enabled") : TEXT("Disabled"));

					for (UDeviceProfile* EnabledProfile : EnabledProfiles)
					{
						GpuEmitterBuilder.Appendf(TEXT(" +%s"), *EnabledProfile->GetFName().ToString());
					}
					for (UDeviceProfile* DisabledProfile : DisabledProfiles)
					{
						GpuEmitterBuilder.Appendf(TEXT(" -%s"), *DisabledProfile->GetFName().ToString());
					}
				}

				GpuEmitterBuilder.Append(TEXT(","));
				for (const FNiagaraPlatformSetCVarCondition& Condition : EmitterData->Platforms.CVarConditions)
				{
					GpuEmitterBuilder.Appendf(TEXT(" CVarName(%s)"), *Condition.CVarName.ToString());
				}

				GpuEmitterBuilder.Append(TEXT(","));
				GpuEmitterBuilder.Append(NiagaraSystem->GetPathName());
				NiagaraSystemsWithGPUEmitters.Add(GpuEmitterBuilder.ToString());

				// Do we have simulation stages enabled
				const TArray<UNiagaraSimulationStageBase*>& SimulationStages = EmitterData->GetSimulationStages();
				if (SimulationStages.Num() > 0 )
				{
					int32 TotalIterations = 0;
					for (UNiagaraSimulationStageBase* SimStage : SimulationStages)
					{
						UNiagaraSimulationStageGeneric* SimStageGeneric = Cast<UNiagaraSimulationStageGeneric>(SimStage);
						if (SimStage->bEnabled && SimStageGeneric)
						{
							TotalIterations += SimStageGeneric->NumIterations.GetDefaultValue<int32>();
						}
					}
					EmittersWithSimulationStages.Appendf(TEXT("%s(%d Stages %d Iterations) "), EmitterData->GetDebugSimName(), SimulationStages.Num(), TotalIterations);
				}
			}

			bHasEvents |= EmitterData->GetEventHandlers().Num() > 0;

			for (UNiagaraRendererProperties* RendererProperties : EmitterData->GetRenderers())
			{
				if (UNiagaraLightRendererProperties* LightRendererProperties = Cast<UNiagaraLightRendererProperties>(RendererProperties))
				{
					bHasLights = true;
				}

				if ( bRendererDetailed )
				{
					if (UNiagaraRibbonRendererProperties* RibbonRendererProperties = Cast<UNiagaraRibbonRendererProperties>(RendererProperties))
					{
						static UEnum* NiagaraRibbonTessellationModeEnum = StaticEnum<ENiagaraRibbonTessellationMode>();

						TStringBuilder<512> RendererBuilder;
						RendererBuilder.Append(EmitterHandle.GetInstance().Emitter->GetPathName());
						RendererBuilder.Append(TEXT(","));
						RendererBuilder.Append(NiagaraRibbonTessellationModeEnum->GetValueAsString(RibbonRendererProperties->TessellationMode));
						RendererBuilder.Append(TEXT(","));
						if (RibbonRendererProperties->bUseGPUInit)
						{
							RendererBuilder.Append(TEXT("GPUInit=true "));
						}
						if (EmitterData->SimTarget == ENiagaraSimTarget::GPUComputeSim)
						{
							RendererBuilder.Append(TEXT("GPUSim=true "));
						}
						NiagaraRibbonRenderers.Add(RendererBuilder.ToString());
					}
				}
			}

			if ( (EmitterData->CalculateBoundsMode == ENiagaraEmitterCalculateBoundMode::Dynamic) && !NiagaraSystem->bFixedBounds )
			{
				const FString EmitterName = EmitterHandle.GetUniqueInstanceName();
				if (EmittersWithDynamicBounds.Find(EmitterName) == INDEX_NONE)
				{
					if (EmittersWithDynamicBounds.Len() != 0)
					{
						EmittersWithDynamicBounds.Append(TEXT(" "));
					}
					EmittersWithDynamicBounds.Append(EmitterName);
				}
			}
		}

		// Add to different charts we will write out
		if (NiagaraSystem->GetWarmupTime() > 0.0f)
		{
			NiagaraSystemsWithWarmup.Add(FString::Printf(TEXT("%s,%f"), *NiagaraSystem->GetPathName(), NiagaraSystem->GetWarmupTime()));
		}

		if (bHasLights)
		{
			NiagaraSystemsWithLights.Add(NiagaraSystem->GetPathName());
		}

		if (bHasEvents)
		{
			NiagaraSystemsWithEvents.Add(NiagaraSystem->GetPathName());
		}

		if (bHasStatelessEmitters)
		{
			NiagaraSystemsWithStatelessEmitters.Add(NiagaraSystem->GetPathName());
		}

		if (SystemDataInterfacesWihPrereqs.Num() > 0)
		{
			FString DataInterfaceNames;
			for (auto it = SystemDataInterfacesWihPrereqs.CreateConstIterator(); it; ++it)
			{
				if (!DataInterfaceNames.IsEmpty())
				{
					DataInterfaceNames.AppendChar(TEXT(' '));
				}
				DataInterfaceNames.Append(*it->ToString());
			}
			NiagaraSystemsWithPrerequisites.Add(FString::Printf(TEXT("%s,%s"), *NiagaraSystem->GetPathName(), *DataInterfaceNames));
		}

		if ( !EmittersWithSimulationStages.IsEmpty() )
		{
			NiagaraSystemsWithSimulationStages.Add(FString::Printf(TEXT("%s,%s"), *NiagaraSystem->GetPathName(), *EmittersWithSimulationStages));
		}

		if (NiagaraSystem->ShouldCompressAttributes())
		{
			TStringBuilder<256> StringBuilder;
			StringBuilder.Append(NiagaraSystem->GetPathName());
			StringBuilder.Append(",");
			if (bHasGPUEmitters)
			{
				StringBuilder.Append("GPU ");
			}
			if (bHasCPUEmitters)
			{
				StringBuilder.Append("CPU ");
			}

			NiagaraSystemsWithCompression.Add(StringBuilder.ToString());
		}

		if ( !EmittersWithDynamicBounds.IsEmpty() )
		{
			NiagaraSystemsWithDynamicBounds.Add(FString::Printf(TEXT("%s,%s"), *NiagaraSystem->GetPathName(), *EmittersWithDynamicBounds));
		}

		if (SystemUserDataInterfaces.Num() > 0)
		{
			FString DataInterfaceNames;
			for (auto it = SystemUserDataInterfaces.CreateConstIterator(); it; ++it)
			{
				if (!DataInterfaceNames.IsEmpty())
				{
					DataInterfaceNames.AppendChar(TEXT(' '));
				}
				DataInterfaceNames.Append(*it->ToString());
			}
			NiagaraSystemsWithDataInterfaceToFind.Add(FString::Printf(TEXT("%s,%s"), *NiagaraSystem->GetPathName(), *DataInterfaceNames));
		}

		if (SystemDataInterfaceHardReferences.Num() > 0)
		{
			NiagaraSystemsWithDataInterfaceHardReferences.Add(FString::Printf(TEXT("%s,%s"), *NiagaraSystem->GetPathName(), *FString::Join(SystemDataInterfaceHardReferences, TEXT(" "))));
		}

		if (bCapturePlaybackInfo)
		{
			const FNiagaraPlaybackTypeResult PlaybackResult = CapturePlaybackInfo(*NiagaraSystem, NiagaraSystemsPlaybackInfo, NiagaraPlaybackDurationIssues);
			if (NiagaraPlaybackSimulation.IsValid() && PlaybackResult.SpawnDuration.IsSet() && PlaybackResult.TotalDuration.IsSet() && (NumPlaybackSimulationCandidates++ % SimulatePlaybackStride) == 0)
			{
				if (!PlaybackPreviewScene.IsValid())
				{
					PlaybackPreviewScene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues());
				}
				SimulatePlayback(*NiagaraSystem, *PlaybackPreviewScene, PlaybackResult, *NiagaraPlaybackSimulation);
			}
		}

		// Run validation last as it will potentially modify the asset
		if (NiagaraValidationIssues.IsValid())
		{
			RunValidation(NiagaraValidationIssues.Get(), NiagaraSystem);
		}

		if (bColledGarbage && (++CollectGarabageCounter >= CollectGarbageFrequency) )
		{
			UE_LOGF(LogNiagaraSystemAuditCommandlet, Display, "Processed %d of %d Niagara systems", int32(&AssetIt - AssetList.GetData()) + 1, AssetList.Num());
			CollectGarabageCounter = 0;
			::CollectGarbage(RF_NoFlags);
			// The collection may have taken the package with it.
			LastPackageName.Reset();
			CurrentPackage = nullptr;
		}
	}

	// Anything to save do it
	if ( PackagesToSave.Num() > 0 )
	{
		UEditorLoadingAndSavingUtils::SavePackages(PackagesToSave, true);
	}

	// Probably don't need to do this, but just in case we have any 'hanging' packages 
	// and more processing steps are added later, let's clean up everything...
	::CollectGarbage(RF_NoFlags);

	double ProcessNiagaraSystemsTime = FPlatformTime::Seconds() - StartProcessNiagaraSystemsTime;
	UE_LOGF(LogNiagaraSystemAuditCommandlet, Log, "Took %5.3f seconds to process referenced Niagara systems...", ProcessNiagaraSystemsTime);

	return true;
}

/** Dump the results of the audit */
void UNiagaraSystemAuditCommandlet::DumpResults()
{
	// Dump all the simple mappings...
	DumpSimpleSet(NiagaraSystemsWithWarmup, TEXT("NiagaraSystemsWithWarmup"), TEXT("Name,WarmupTime"));
	DumpSimpleSet(NiagaraSystemsWithLights, TEXT("NiagaraSystemsWithLights"), TEXT("Name"));
	DumpSimpleSet(NiagaraSystemsWithEvents, TEXT("NiagaraSystemsWithEvents"), TEXT("Name"));
	DumpSimpleSet(NiagaraSystemsWithPrerequisites, TEXT("NiagaraSystemsWithPrerequisites"), TEXT("Name,DataInterface"));
	DumpSimpleSet(NiagaraSystemsWithDynamicBounds, TEXT("NiagaraSystemsWithDynamicBounds"), TEXT("Name,Emitters With Dynamic Bounds"));
	if (DataInterfacesToFind.Num() > 0)
	{
		DumpSimpleSet(NiagaraSystemsWithDataInterfaceToFind, TEXT("NiagaraSystemsWithDataInterfaceToFind"), TEXT("Name,DataInterface"));
	}
	if (bFindDataInterfaceHardReferences)
	{
		DumpSimpleSet(NiagaraSystemsWithDataInterfaceHardReferences, TEXT("NiagaraSystemsWithDataInterfaceHardReferences"), TEXT("Name,DataInterface Hard References"));
	}
	if (NiagaraSystemsWithGPUEmitters.Num() > 0)
	{
		TStringBuilder<512> HeaderString;
		HeaderString.Append(TEXT("Emitter Name,Interpolated Spawn"));
		for (const FText& QualityLevelName : GetDefault<UNiagaraSettings>()->QualityLevels)
		{
			HeaderString.Append(TEXT(","));
			HeaderString.Append(QualityLevelName.ToString());
		}
		HeaderString.Append(TEXT(",CVar Conditions,System Path"));
		DumpSimpleSet(NiagaraSystemsWithGPUEmitters, TEXT("NiagaraSystemsWithGPUEmitters"), HeaderString.ToString());
	}
	DumpSimpleSet(NiagaraSystemsWithSimulationStages, TEXT("NiagaraSystemsWithSimulationStages"), TEXT("System,Emitters"));
	DumpSimpleSet(NiagaraSystemsWithCompression, TEXT("NiagaraSystemsWithCompression"), TEXT("System,ExecutionTypes"));
	DumpSimpleSet(NiagaraSystemsWithStatelessEmitters, TEXT("NiagaraSystemsWithStatelessEmitters"), TEXT("System"));

	if (NiagaraDataInterfaceUsage.Num() > 0)
	{
		if ( FArchive* OutputStream = GetOutputFile(TEXT("NiagaraDataInterfaceUsage")) )
		{
			OutputStream->Logf(TEXT("Name,Usage Count,Systems"));
			for ( auto UsageIt=NiagaraDataInterfaceUsage.CreateConstIterator(); UsageIt; ++UsageIt)
			{
				FString SystemList;
				for ( FName SystemName : UsageIt.Value().Systems )
				{
					SystemList.Append(*SystemName.ToString());
					SystemList.AppendChar(' ');
				}

				OutputStream->Logf(TEXT("%s,%d,%s"), *UsageIt.Key().ToString(), UsageIt.Value().UsageCount, *SystemList);
			}
			OutputStream->Close();
			delete OutputStream;
		}
	}

	if (bCapturePlaybackInfo)
	{
		DumpSimpleSet(NiagaraSystemsPlaybackInfo, TEXT("NiagaraSystemsPlaybackInfo"), TEXT("System,Playback Type,Reason,Spawn Duration,Total Duration,Duration Issues"));

		if (FArchive* OutputStream = GetOutputFile(TEXT("NiagaraPlaybackDurationIssues")))
		{
			NiagaraPlaybackDurationIssues.ValueSort([](const FPlaybackDurationIssueUsage& Lhs, const FPlaybackDurationIssueUsage& Rhs) { return Lhs.SystemCount > Rhs.SystemCount; });
			OutputStream->Logf(TEXT("System Count,Example System,Issue"));
			for (const TPair<FString, FPlaybackDurationIssueUsage>& IssueUsage : NiagaraPlaybackDurationIssues)
			{
				OutputStream->Logf(TEXT("%d,%s,\"%s\""), IssueUsage.Value.SystemCount, *IssueUsage.Value.ExampleSystem, *IssueUsage.Key);
			}
			OutputStream->Close();
			delete OutputStream;
		}
	}

	if (bRendererDetailed)
	{
		DumpSimpleSet(NiagaraRibbonRenderers,TEXT("NiagaraRibbonRenderers"), TEXT("Name,TessellationMode,GPU"));
	}
}

bool UNiagaraSystemAuditCommandlet::DumpSimpleSet(TSet<FString>& InSet, const TCHAR* InShortFilename, const TCHAR* OptionalHeader)
{
	if (InSet.Num() > 0)
	{
		check(InShortFilename != NULL);

		FArchive* OutputStream = GetOutputFile(InShortFilename);
		if (OutputStream != NULL)
		{
			UE_LOGF(LogNiagaraSystemAuditCommandlet, Log, "Dumping '%ls' results...", InShortFilename);
			if (OptionalHeader != nullptr)
			{
				OutputStream->Logf(TEXT("%s"), OptionalHeader);
			}

			for (TSet<FString>::TIterator DumpIt(InSet); DumpIt; ++DumpIt)
			{
				FString ObjName = *DumpIt;
				OutputStream->Logf(TEXT("%s"), *ObjName);
			}

			OutputStream->Close();
			delete OutputStream;
		}
		else
		{
			return false;
		}
	}
	return true;
}

FArchive* UNiagaraSystemAuditCommandlet::GetOutputFile(const TCHAR* InShortFilename)
{
	const FString Filename = FString::Printf(TEXT("%s/%s.csv"), *AuditOutputFolder, InShortFilename);
	FArchive* OutputStream = IFileManager::Get().CreateDebugFileWriter(*Filename, FILEWRITE_AllowRead);
	if (OutputStream == NULL)
	{
		UE_LOGF(LogNiagaraSystemAuditCommandlet, Warning, "Failed to create output stream %ls", *Filename);
	}
	return OutputStream;
}

TArray<class UNiagaraDataInterface*> UNiagaraSystemAuditCommandlet::GetDataInterfaces(class UNiagaraSystem* NiagaraSystem)
{
	TArray<UNiagaraDataInterface*> DataInterfaces;
	for (UNiagaraDataInterface* DataInterface : NiagaraSystem->GetExposedParameters().GetDataInterfaces())
	{
		if (DataInterface != nullptr)
		{
			DataInterfaces.AddUnique(DataInterface);
		}
	}

	NiagaraSystem->ForEachScriptWithRuntimeData(
		[&DataInterfaces](const UNiagaraScript* Script, const FNiagaraScriptRuntimeData* ScriptRuntimeData)
		{
			for (const FNiagaraScriptResolvedDataInterfaceInfo& ResolveDataInterfaceInfo : ScriptRuntimeData->GetResolvedDataInterfaces())
			{
				if ( UNiagaraDataInterface* DataInterface = ResolveDataInterfaceInfo.ResolvedDataInterface )
				{
					DataInterfaces.AddUnique(DataInterface);
				}
			}
		}
	);
	return DataInterfaces;
}

