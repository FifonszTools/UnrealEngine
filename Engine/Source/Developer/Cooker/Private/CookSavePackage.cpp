// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cooker/CookSavePackage.h"

#include "Algo/Sort.h"
#include "Algo/Unique.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetRegistry/PackageReader.h"
#include "Async/InheritedGuardValue.h"
#include "Commandlets/AssetRegistryGenerator.h"
#include "Cooker/CookActivePackage.h"
#include "Cooker/CookDependency.h"
#include "Cooker/CookDeterminismManager.h"
#include "Cooker/CookEvents.h"
#include "Cooker/CookGenerationHelper.h"
#include "Cooker/CookArtifact.h"
#include "Cooker/CookImportsChecker.h"
#include "Cooker/CookLogPrivate.h"
#include "Cooker/CookOnTheFlyServerInterface.h"
#include "Cooker/CookPackageArtifacts.h"
#include "Cooker/CookPackageData.h"
#include "Cooker/CookPlatformManager.h"
#include "Cooker/CookProfilingPrivate.h"
#include "Cooker/CookRequestCluster.h"
#include "Cooker/CookRequests.h"
#include "Cooker/CookSavePackageContext.h"
#include "Cooker/CookTypes.h"
#include "Cooker/ICookHost.h"
#include "Cooker/IWorkerRequests.h"
#include "Cooker/PackageReaderZen.h"
#include "Cooker/PackageTracker.h"
#include "CookerSettings.h"
#include "CookOnTheSide/CookLog.h"
#include "Cooker/CookDirector.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Misc/PackageAccessTracking.h"
#include "Misc/PackageAccessTrackingOps.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "Misc/RedirectCollector.h"
#include "Logging/LogMacros.h"
#include "Serialization/ArchiveCookData.h"
#include "Async/InheritedGuardValue.h"
#include "Tasks/Task.h"
#include "Templates/GuardValueAccessors.h"
#include "Templates/UnrealTemplate.h"
#include "Trace/Trace.h"
#include "UObject/CookEnums.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/LinkerLoad.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/ObjectSaveOverride.h"
#include "Tasks/TickingPipe.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"

COREUOBJECT_API extern bool GetOutputCookingWarnings();
COREUOBJECT_API extern void SetOutputCookingWarnings(bool bValue);

#if OUTPUT_COOKTIMING

UE_TRACE_EVENT_BEGIN(UE_CUSTOM_COOKTIMER_LOG, SaveCookedPackage, NoSync)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, PackageName)
UE_TRACE_EVENT_END()

#endif //OUTPUT_COOKTIMING

LLM_DEFINE_TAG(Cooker_SavePackage);

struct FTaskTime
{
	std::atomic<uint64> GameThreadTime = 0;
	std::atomic<uint64> WorkerThreadTime = 0;

	static uint64 GetTime() { return FPlatformTime::Cycles64(); }

	static void SumTime(const uint64& Start, FTaskTime& Time)
	{
		if (IsInGameThread())
		{
			Time.GameThreadTime.fetch_add(FPlatformTime::Cycles64() - Start, std::memory_order_relaxed);
		}
		else
		{
			Time.WorkerThreadTime.fetch_add(FPlatformTime::Cycles64() - Start, std::memory_order_relaxed);
		}
	}
};

namespace UE::Cook
{

// This function decomposes the synchronous SaveCookedPackage into tasks so it's easier to compose and multithread.
UE::Tasks::TTask<TSharedPtr<FSaveCookedPackageContext>> FCookDirector::SaveCookedPackageAsync(TSharedPtr<FSaveCookedPackageContext> Context)
{
	// The diff and incremental-validate package writers track one in-flight package, so save synchronously when one is
	// in use. They are the only writers with bDiffModeSupported=false, because they can not wrap another diff writer.
	for (const ITargetPlatform* TargetPlatform : Context->PlatformsForPackage)
	{
		const FCookSavePackageContext& CookSaveContext = FindOrCreateSaveContext(TargetPlatform);
		if (!CookSaveContext.PackageWriterCapabilities.bDiffModeSupported)
		{
			SaveCookedPackage(*Context);
			return UE::Tasks::MakeCompletedTask<TSharedPtr<FSaveCookedPackageContext>>(MoveTemp(Context));
		}
	}

	UE_INHERITED_SCOPED_HIERARCHICAL_CUSTOM_COOKTIMER_AND_DURATION(SaveCookedPackage, DetailedCookStats::TickCookOnTheSideSaveCookedPackageTimeSec)
		UE_ADD_CUSTOM_COOKTIMER_META(SaveCookedPackage, PackageName, *WriteToString<256>(Context->PackageData.GetFileName()));

	TRACE_CPUPROFILER_EVENT_SCOPE(FCookDirector::SaveCookedPackageAsync);

	UPackage* Package = Context->Package;
	uint32 OriginalPackageFlags = Package->GetPackageFlags();
	
	// SavePackage can CollectGarbage, so we need to store the currently-unqueued PackageData in a separate variable that we register for garbage collection
	SavingPackageData.Add(&Context->PackageData);

	Context->SetupPackage();

	// This stateful extension will gather the time spent on the whole task chain.
	UE::FInheritedContextExtension TaskTimingExtension = UE::MakeStatefulInheritedContextExtension<&FTaskTime::GetTime, &FTaskTime::SumTime, FTaskTime>();

	// Activate the extension
	UE::FInheritedContextExtensionScope ActivateTiming(TaskTimingExtension);
	
	// The OutputCookingWarnings will be passed on the whole task chain using InheritedGuardValue functionality
	TInheritedGuardValueAccessors<&GetOutputCookingWarnings, &SetOutputCookingWarnings> ScopedOutputCookerWarnings(IsCookFlagSet(ECookInitializationFlags::OutputVerboseCookerWarnings));
	
	// For legacy reasons, GIsCookerLoadingPackage needs to be set during save. Some classes use it to conditionally
	// execute cook operations in both save and load
	// 
	// GIsCookerLoadingPackage doesn't make sense in an async world. Make sure we're inside a cook commandlet since all code paths 
	// looking at GIsCookerLoadingPackage also look at IsRunningCookCommandlet(), giving us the same behavior.
	check(IsRunningCookCommandlet());

	TArray<UE::Tasks::FTask> SavePlatformTasks;
	for (int32 PlatformIndex = 0; PlatformIndex < Context->PlatformsForPackage.Num(); ++PlatformIndex)
	{
		// Launch on the async save pipe since we need this to run on the game thread with other save tasks.
		UE::Tasks::FTask SavePlatformTask =
			UPackage::GetAsyncSavePipe().Launch(
				TEXT("SavePlatformTask"),
				[this, OriginalPackageFlags, Context, PlatformIndex]()
				{
					check(IsInGameThread());
					TRACE_CPUPROFILER_EVENT_SCOPE(SavePlatformTask);

					const ITargetPlatform* TargetPlatform = Context->PlatformsForPackage[PlatformIndex];
					Context->SetupPlatform(TargetPlatform, PlatformIndex);
					if (Context->PlatformSetupResult == IPackageWriter::ECommitStatus::Success)
					{
						UE_SCOPED_HIERARCHICAL_COOKTIMER(GEditorSavePackage);
						UE_TRACK_REFERENCING_PLATFORM_SCOPED(TargetPlatform);

						struct FMultiPassContext
						{
							FMultiPassContext(const ITargetPlatform& InTargetPlatform, FArchiveCookContext& InCookContext)
								: CookData(InTargetPlatform, InCookContext)
							{
							}

							FArchiveCookData CookData;
							FSavePackageResultStruct AuthoritativeResult = ESavePackageResult::Error;
							bool bIsFirstPass = true;
							TFunction<void(TSharedRef<FMultiPassContext> MultiPassContext, FSavePackageResultStruct&& SavePackageResult)> EndSave;
							TMap<UObject*, FObjectSaveOverride> SaveOverrides;
						};
						
						auto MultiPassContext = MakeShared<FMultiPassContext>(*TargetPlatform, *Context->ArchiveCookContext);

						FSavePackageArgs SaveArgs;
						SaveArgs.TopLevelFlags = Context->FlagsToCook;
						SaveArgs.bForceByteSwapping = Context->bEndianSwap;
						SaveArgs.bWarnOfLongFilename = false;
						SaveArgs.SaveFlags = Context->SaveFlags;
						SaveArgs.ArchiveCookData = &MultiPassContext->CookData;
						SaveArgs.bSlowTask = false;
						SaveArgs.SavePackageContext = Context->SavePackageContext;
						SaveArgs.InOutSaveOverrides = &MultiPassContext->SaveOverrides;

						Context->PackageWriter->UpdateSaveArguments(SaveArgs);

						// This scope is inherited and will follow the whole task chain.
						FScopedCookActivePackage ScopedActivePackage(Context->PackageData.GetPackageName(), NAME_None);
						if (bSkipSave)
						{
							Context->SavePackageResult = ESavePackageResult::Success;
							++this->StatSavedPackageCount;
							Context->FinishPlatform();
						}
						else
						{
							auto ScheduleSave =
								[this, Context, SaveArgs](TSharedRef<FMultiPassContext> MultiPassContext)
								{
									// This is captured automatically and propagated to the whole task chain by FInheritedContext
									LLM_SCOPE_BYTAG(Cooker_SavePackage);

									auto SaveTask = Host.SavePackageAsync(Context->Package, Context->Map, *Context->PlatFilename, SaveArgs);

									// Launch on the async save pipe since we need this to run on the game thread with other save tasks.
									auto EndSaveTask =
										UPackage::GetAsyncSavePipe().Launch(
											TEXT("EndSave"),
											[MultiPassContext, SaveTask]() mutable
											{
												MultiPassContext->EndSave(MultiPassContext, MoveTemp(SaveTask.GetResult()));
											},
											SaveTask,
											LowLevelTasks::ETaskPriority::Normal
										);

									// Make sure this task cannot trigger subsequents before the save is done
									UE::Tasks::AddNested(EndSaveTask);
								};

							MultiPassContext->EndSave =
								[this, Context, SaveArgs, ScheduleSave](TSharedRef<FMultiPassContext> MultiPassContext, FSavePackageResultStruct&& SavePackageResult) mutable
								{
									check(IsInGameThread());

									TRACE_CPUPROFILER_EVENT_SCOPE(EndSave);

									Context->SavePackageResult = MoveTemp(SavePackageResult);

									if (MultiPassContext->bIsFirstPass)
									{
										Context->ArtifactsEndPackageSave();
									}
									const bool bIsAnotherSaveNeeded = Context->PackageWriter->IsAnotherSaveNeeded(Context->SavePackageResult, SaveArgs);
									if (MultiPassContext->bIsFirstPass)
									{
										MultiPassContext->AuthoritativeResult = MoveTemp(Context->SavePackageResult);
										MultiPassContext->bIsFirstPass = false;
									}

									if (bIsAnotherSaveNeeded)
									{
										// We must not try a second save of a package while the first save is still in flight.
										// The optimal solution is to wait for ONLY the package that needs a second save, but we don't
										// have the bookkeeping data to do that, so we have to wait for all async package writes to complete.
										UPackage::WaitForAsyncFileWrites();

										// Add an additional save task
										ScheduleSave(MultiPassContext);
										return;
									}

									Context->SavePackageResult = MoveTemp(MultiPassContext->AuthoritativeResult);

									// If package was actually saved check with asset manager to make sure it wasn't excluded for being a
									// development or never cook package. But skip sending the warnings from this check if it was editor-only.
									if (Context->SavePackageResult == ESavePackageResult::Success)
									{
										UE_SCOPED_HIERARCHICAL_COOKTIMER(VerifyCanCookPackage);
										if (!Host.VerifyCanCookPackage(this, Context->Package->GetFName(), true /* bLogError */))
										{
											Context->SavePackageResult = ESavePackageResult::Error;
										}
									}

									++this->StatSavedPackageCount;

									Context->FinishPlatform();
								};

							Context->ArtifactsBeginPackageSave();
							ScheduleSave(MultiPassContext);
						}
					}
					else
					{
						Context->FinishPlatform();
					}
				},
				SavePlatformTasks, // Avoid having multiple platform saved at the same time by using the other tasks as prerequisites
				LowLevelTasks::ETaskPriority::Normal
			);

		SavePlatformTasks.Add(SavePlatformTask);
	}

	// Launch on the async save pipe since we need this to run on the game thread with other save tasks.
	auto FinishTask =
		UPackage::GetAsyncSavePipe().Launch(
			TEXT("FinishPackage"),
			[this, Context, OriginalPackageFlags]()
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(FinishPackage);

				Context->Package->SetPackageFlagsTo(OriginalPackageFlags);
				Context->FinishPackage();

				SavingPackageData.Remove(&Context->PackageData);

				return Context;
			},
			SavePlatformTasks,
			LowLevelTasks::ETaskPriority::Normal
		);

	// Schedule a final task after the finish to output the total package save duration since we need to wait for the inherited context
	// to end for the total time to be summed up in the finishpackage task. We mark this one inline so it executes right after
	// finish task without scheduling anything.
	UE::Tasks::Launch(
		TEXT("OutputTime"),
		[Context, TaskTimingExtension]()
		{
			FTaskTime& TaskTime = TaskTimingExtension.GetState<FTaskTime>();
			
			double SaveDurationSeconds = FPlatformTime::ToSeconds64(TaskTime.GameThreadTime.load() + TaskTime.WorkerThreadTime.load());
			constexpr double SavePackageMinDurationLogTimeSeconds = 600.;
			if (SaveDurationSeconds >= SavePackageMinDurationLogTimeSeconds)
			{
				UE_LOGF(LogCook, Display, "SavePackagePerformance: Package %ls took %.02fs to save on game-thread, %.02fs on workers.",
					*WriteToString<256>(Context->Package->GetFName()), 
					FPlatformTime::ToSeconds64(TaskTime.GameThreadTime.load()), 
					FPlatformTime::ToSeconds64(TaskTime.WorkerThreadTime.load()));
			}
		},
		FinishTask,
		LowLevelTasks::ETaskPriority::Normal,
		UE::Tasks::EExtendedTaskPriority::Inline
	);

	return FinishTask;
}

void FCookDirector::SaveCookedPackage(FSaveCookedPackageContext& Context)
{
	UE_INHERITED_SCOPED_HIERARCHICAL_CUSTOM_COOKTIMER_AND_DURATION(SaveCookedPackage, DetailedCookStats::TickCookOnTheSideSaveCookedPackageTimeSec)
		UE_ADD_CUSTOM_COOKTIMER_META(SaveCookedPackage, PackageName, *WriteToString<256>(Context.PackageData.GetFileName()));
	double SaveStartTime = FPlatformTime::Seconds();

	// SavePackage can CollectGarbage, so we need to store the currently-unqueued PackageData in a separate variable that we register for garbage collection
	SavingPackageData.Add(&Context.PackageData);

	UPackage* Package = Context.Package;
	FOnScopeExit ScopedPackageFlags([this, Package, PackageData = &Context.PackageData, OriginalPackageFlags = Package->GetPackageFlags()]()
		{
			SavingPackageData.Remove(PackageData);

			Package->SetPackageFlagsTo(OriginalPackageFlags);
		});

	Context.SetupPackage();

	TInheritedGuardValueAccessors<GetOutputCookingWarnings, SetOutputCookingWarnings>
		ScopedOutputCookerWarnings(IsCookFlagSet(ECookInitializationFlags::OutputVerboseCookerWarnings));

	// For legacy reasons we set UE::GetIsCookerLoadingPackage() to return true during save. Some classes use it
	// to conditionally execute cook operations in both save and load.
	TGuardValueAccessors<bool> ScopedIsCookerLoadingPackage(UE::GetIsCookerLoadingPackage, UE::SetIsCookerLoadingPackage, true);

	for (int32 PlatformIndex = 0; PlatformIndex < Context.PlatformsForPackage.Num(); ++PlatformIndex)
	{
		const ITargetPlatform* TargetPlatform = Context.PlatformsForPackage[PlatformIndex];
		Context.SetupPlatform(TargetPlatform, PlatformIndex);
		if (Context.PlatformSetupResult == IPackageWriter::ECommitStatus::Success)
		{
			UE_SCOPED_HIERARCHICAL_COOKTIMER(GEditorSavePackage);
			UE_TRACK_REFERENCING_PLATFORM_SCOPED(TargetPlatform);

			TMap<UObject*, FObjectSaveOverride> SaveOverrides;
			FArchiveCookData CookData(*TargetPlatform, *Context.ArchiveCookContext);
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = Context.FlagsToCook;
			SaveArgs.bForceByteSwapping = Context.bEndianSwap;
			SaveArgs.bWarnOfLongFilename = false;
			SaveArgs.SaveFlags = Context.SaveFlags;
			SaveArgs.ArchiveCookData = &CookData;
			SaveArgs.bSlowTask = false;
			SaveArgs.SavePackageContext = Context.SavePackageContext;
			SaveArgs.InOutSaveOverrides = &SaveOverrides;

			Context.PackageWriter->UpdateSaveArguments(SaveArgs);
			FSavePackageResultStruct AuthoritativeResult = ESavePackageResult::Error;
			bool IsFirstPass = true;
			if (!bSkipSave)
			{
				Context.ArtifactsBeginPackageSave();
			}
			for (;;)
			{
#if !UE_AUTORTFM
				try
#endif
				{
					LLM_SCOPE_BYTAG(Cooker_SavePackage);
					FScopedCookActivePackage ScopedActivePackage(Context.PackageData.GetPackageName(), NAME_None);
					if (bSkipSave)
					{
						Context.SavePackageResult = ESavePackageResult::Success;
					}
					else
					{
						Context.SavePackageResult = Host.SavePackage(Package, Context.Map, *Context.PlatFilename, SaveArgs);
					}
				}
#if !UE_AUTORTFM
				catch (std::exception&)
				{
					UE_LOGF(LogCook, Warning, "Tried to save package %ls for target platform %ls but threw an exception",
						*Package->GetName(), *TargetPlatform->PlatformName());
					Context.SavePackageResult = ESavePackageResult::Error;
				}
#endif

				if (IsFirstPass && !bSkipSave)
				{
					Context.ArtifactsEndPackageSave();
				}
				bool IsAnotherSaveNeeded = Context.PackageWriter->IsAnotherSaveNeeded(Context.SavePackageResult, SaveArgs);
				if (IsFirstPass)
				{
					AuthoritativeResult = MoveTemp(Context.SavePackageResult);
					IsFirstPass = false;
				}
				if (IsAnotherSaveNeeded)
				{
					// We must not try a second save of a package while the first save is still in flight.
					// The optimal solution is to wait for ONLY the package that needs a second save, but we don't
					// have the bookkeeping data to do that, so we have to wait for all async package writes to complete.
					UPackage::WaitForAsyncFileWrites();
				}
				else
				{
					break;
				}
			}
			Context.SavePackageResult = MoveTemp(AuthoritativeResult);

			// If package was actually saved check with asset manager to make sure it wasn't excluded for being a
			// development or never cook package. But skip sending the warnings from this check if it was editor-only.
			if (Context.SavePackageResult == ESavePackageResult::Success)
			{
				UE_SCOPED_HIERARCHICAL_COOKTIMER(VerifyCanCookPackage);
				if (!Host.VerifyCanCookPackage(this, Package->GetFName(), true /* bLogError */))
				{
					Context.SavePackageResult = ESavePackageResult::Error;
				}
			}

			++this->StatSavedPackageCount;
		}

		Context.FinishPlatform();
	}

	// Need to restore flags before calling FinishPackage because it might need to save again
	ScopedPackageFlags.ExitEarly();
	Context.FinishPackage();

	constexpr double SavePackageMinDurationLogTimeSeconds = 600.;
	float SaveDurationSeconds = static_cast<float>(FPlatformTime::Seconds() - SaveStartTime);
	UE_CLOGF(SaveDurationSeconds >= SavePackageMinDurationLogTimeSeconds,
		LogCook, Display, "SavePackagePerformance: Package %ls took %.0fs to save.",
		*WriteToString<256>(Package->GetFName()), SaveDurationSeconds);
}

void FCookDirector::CommitUncookedPackage(FSaveCookedPackageContext& Context)
{
	UPackage* Package = Context.Package;
	FOnScopeExit ScopedPackageFlags([Package, OriginalPackageFlags = Package->GetPackageFlags()]()
		{
			Package->SetPackageFlagsTo(OriginalPackageFlags);
		});
	Context.bSavesPackage = false;
	Context.SetupPackage();

	for (int32 PlatformIndex = 0; PlatformIndex < Context.PlatformsForPackage.Num(); ++PlatformIndex)
	{
		const ITargetPlatform* TargetPlatform = Context.PlatformsForPackage[PlatformIndex];
		Context.SetupPlatform(TargetPlatform, PlatformIndex);
		Context.SavePackageResult = ESavePackageResult::Canceled;
		Context.FinishPlatform();
	}

	Context.FinishPackage();
}

bool FCookDirector::InternalTryReadClassesOfExportsInUnloadedPackage(FName PackageName,
	TMap<FString, FString>& OutObjectPathToClassPath) const
{
	return ReadClassesOfExportsInUnloadedPackage(PackageName, OutObjectPathToClassPath);
}

bool FCookDirector::ReadClassesOfExportsInUnloadedPackage(FName PackageName, TMap<FString, FString>& OutObjectPathToClassPath)
{
	if (PackageName.IsNone())
	{
		return false;
	}
	const FString PackageNameStr = PackageName.ToString();
	// Pre-check the mount point: a soft reference can target a package under a root that is not mounted during cook
	// (e.g. an editor-only content root). Calling DoesPackageExist on such a name logs a warning, so skip it here --
	// an unmounted package cannot be read or cooked anyway.
	if (FPackageName::GetPackageMountPoint(PackageNameStr).IsNone())
	{
		return false;
	}
	FPackagePath PackagePath;
	if (!FPackagePath::TryFromMountedName(PackageNameStr, PackagePath))
	{
		return false;
	}
	const FPackageName::EPackageLocationFilter Location = FPackageName::DoesPackageExistEx(PackagePath,
		FPackageName::EPackageLocationFilter::Any, false /* bMatchCaseOnDisk */, &PackagePath);
	TMap<FSoftObjectPath, FPackageReader::FObjectData> Exports;
	if ((uint8)Location & (uint8)FPackageName::EPackageLocationFilter::FileSystem)
	{
		FPackageReader Reader;
		if (!Reader.OpenPackageFile(PackageNameStr, PackagePath.GetLocalFullPath()))
		{
			return false;
		}
		// ReadLinkerObjects maps each export/import object path to its class path, parsed from the package header.
		TMap<FSoftObjectPath, FPackageReader::FObjectData> Imports;
		TMap<FName, bool> SoftPackageReferences;
		if (!Reader.ReadLinkerObjects(Exports, Imports, SoftPackageReferences))
		{
			return false;
		}
	}
	else if ((uint8)Location & (uint8)FPackageName::EPackageLocationFilter::IoDispatcher)
	{
		// FPackageReader can not read packages in IoStore containers.
		FPackageReaderZen Reader;
		if (!Reader.OpenPackageFile(PackageNameStr) || !Reader.ReadLinkerObjects(Exports))
		{
			return false;
		}
	}
	else
	{
		return false;
	}
	OutObjectPathToClassPath.Reserve(Exports.Num());
	for (const TPair<FSoftObjectPath, FPackageReader::FObjectData>& ExportPair : Exports)
	{
		OutObjectPathToClassPath.Add(ExportPair.Key.ToString(), ExportPair.Value.ClassPath.ToString());
	}
	return true;
}

FSaveCookedPackageContext::FSaveCookedPackageContext(FCookDirector& InCooker, FPackageData& InPackageData,
	TArrayView<const ITargetPlatform*> InPlatformsForPackage, FTickStackData& InStackData,
	EReachability InCommitType)
	: Cooker(InCooker)
	, PackageData(InPackageData)
	, PlatformsForPackage(InPlatformsForPackage.GetData(), InPlatformsForPackage.Num())
	, StackData(InStackData)
	, Package(PackageData.GetPackage())
	, PackageName(Package ? Package->GetName() : FString())
	, Filename(PackageData.GetFileName().ToString())
	, CommitType(InCommitType)
{
	bSavesPackage = EnumHasAnyFlags(CommitType, EReachability::TargetAll);
	PlatformDependencies.SetNum(InPlatformsForPackage.Num());
	// CommitType is a discriminator for the cook phase, not a reachability set: it is TargetAll for
	// ECookPhase::Cook and Build for ECookPhase::BuildDependencies.
	check(CommitType == EReachability::TargetAll || CommitType == EReachability::Build);
}

void FSaveCookedPackageContext::SetupPackage()
{
	check(Package && Package->IsFullyLoaded()); // PackageData should not be in the save state if Package is not fully loaded
	check(Package->GetPathName().Equals(PackageName)); // We should only be saving outermost packages, so the path name should be the same as the package name
	check(!Filename.IsEmpty()); // PackageData guarantees FileName is non-empty; if not found it should never make it into save state
	// Use SandboxFile to do path conversion to properly handle sandbox paths (outside of standard paths in particular).
	Filename = Cooker.ConvertToFullSandboxPath(*Filename, true);

	if (EnumHasAnyFlags(CommitType, EReachability::TargetAll))
	{
		if (Package->HasAnyPackageFlags(PKG_ReloadingForCooker))
		{
			UE_LOGF(LogCook, Warning, "Package %ls marked as reloading for cook was requested to save", *PackageName);
			UE_LOGF(LogCook, Fatal, "Package %ls marked as reloading for cook was requested to save", *PackageName);
		}

		SaveFlags = SAVE_Async
			| (Cooker.IsCookFlagSet(ECookInitializationFlags::Unversioned) ? SAVE_Unversioned : 0);
		SaveFlags |= Cooker.IsCookFlagSet(ECookInitializationFlags::CookEditorOptional) ? SAVE_Optional : SAVE_None;

		if (Cooker.CookByTheBookOptions->bCookSoftPackageReferences)
		{
			SaveFlags |= SAVE_CookSoftPackageReferences;
		}
	}
}

FCookPackageSave FSaveCookedPackageContext::GetCookPackageSave()
{
	return { Cooker, PackageData.GetPackageName(), TargetPlatform, *PackageWriter, ArchiveCookContext.GetPtrOrNull(),
		PlatformCookAttachments.AdditionalAttachments, ShaderMapHashes };
}

void FSaveCookedPackageContext::ArtifactsBeginPackageSave()
{
	FCookPackageSave Save = GetCookPackageSave();
	Cooker.ForEachArtifact([&Save](ICookArtifact& Artifact) { Artifact.BeginPackageSave(Save); });
}

void FSaveCookedPackageContext::ArtifactsEndPackageSave()
{
	FCookPackageSave Save = GetCookPackageSave();
	Cooker.ForEachArtifact([&Save](ICookArtifact& Artifact) { Artifact.EndPackageSave(Save); });
}

void FSaveCookedPackageContext::ArtifactsValidatePackageSave()
{
	if (PlatformSetupResult != IPackageWriter::ECommitStatus::Success
		|| !IsSavingPackage() || !SavePackageResult.IsSuccessful())
	{
		return;
	}
	FCookPackageSave Save = GetCookPackageSave();
	Save.ArchiveCookContext = nullptr;
	Cooker.ForEachArtifact([this, &Save](ICookArtifact& Artifact)
	{
		if (!Artifact.ValidatePackageSave(Save))
		{
			SavePackageResult = ESavePackageResult::Error;
		}
	});
}

void FSaveCookedPackageContext::ArtifactsCommitPackageSave(bool bSuccessful)
{
	FCookPackageSave Save = GetCookPackageSave();
	Save.ArchiveCookContext = nullptr;
	Cooker.ForEachArtifact([&Save, bSuccessful](ICookArtifact& Artifact) { Artifact.CommitPackageSave(Save, bSuccessful); });
}

void FSaveCookedPackageContext::SetupPlatform(const ITargetPlatform* InTargetPlatform, int32 InPlatformIndex)
{
	PlatformCookAttachments.AdditionalAttachments.Reset();
	ShaderMapHashes.Reset();
	PlatformIndex = InPlatformIndex;
	TargetPlatform = InTargetPlatform;
	PlatFilename = Filename.Replace(TEXT("[Platform]"), *TargetPlatform->PlatformName());
	PlatformSetupResult = IPackageWriter::ECommitStatus::NotCommitted;
	SavePackageResult = FSavePackageResultStruct();

	// It's safe to get this cook context even if we may fail to cook this package as the context is per-platform and not per-package.
	CookContext = &Cooker.FindOrCreateSaveContext(TargetPlatform);
	SavePackageContext = &CookContext->SaveContext;
	PackageWriter = CookContext->PackageWriter;

	ArchiveCookContext.Emplace(Package,
		Cooker.IsCoordinatorCookByTheBook() ? ECookType::ByTheBook : ECookType::OnTheFly,
		Cooker.GetCookingDLC(),
		TargetPlatform, &Cooker);

	// The dependencies reported by a package loaded from cooked content are incomplete compared to its uncooked
	// source, so to avoid false skips in incremental cook we should not allow an attempt to cook from cooked.
	// This notably comes up when build dependencies are detected on cooked basegame packages in DLC cooks.
	if (Package->HasAnyPackageFlags(PKG_Cooked))
	{
		PlatformSetupResult = IPackageWriter::ECommitStatus::NothingToCook;
		LogRejectedSave(TEXTVIEW("LoadedFromCooked"));
		return;
	}

	if (IsSavingPackage())
	{
		// Don't save Editor resources from the Engine if the target doesn't have editoronly data.
		if (Cooker.IsCookFlagSet(ECookInitializationFlags::SkipEditorContent) &&
			(PackageName.StartsWith(TEXT("/Engine/Editor")) || PackageName.StartsWith(TEXT("/Engine/VREditor"))) &&
			!TargetPlatform->HasEditorOnlyData())
		{
			PlatformSetupResult = IPackageWriter::ECommitStatus::NothingToCook;
			LogRejectedSave(TEXTVIEW("EngineEditorContent"));
			return;
		}
		// Check whether or not game-specific behaviour should prevent this package from being cooked for the target platform
		else if (!Cooker.Host.ShouldCookForPlatform(Package, TargetPlatform))
		{
			PlatformSetupResult = IPackageWriter::ECommitStatus::NothingToCook;
			LogRejectedSave(TEXTVIEW("NotAssetManagerShouldCookForPlatform"));
			return;
		}
		// check if this package is unsupported for the target platform (typically plugin content)
		else
		{
			if (TSet<FName>* NeverCookPackages = Cooker.PackageTracker->PlatformSpecificNeverCookPackages.Find(TargetPlatform))
			{
				FGenerationHelper* ParentGenerationHelper =
					PackageData.IsGenerated() ? PackageData.GetParentGenerationHelper().GetReference() : nullptr;

				if (NeverCookPackages->Find(Package->GetFName()) ||
					(ParentGenerationHelper && NeverCookPackages->Find(ParentGenerationHelper->GetOwner().GetPackageName())))
				{
					PlatformSetupResult = IPackageWriter::ECommitStatus::NothingToCook;
					LogRejectedSave(TEXTVIEW("PlatformSpecificNeverCook"));
					return;
				}
			}
		}

		if (!PackageWriter->GetCookCapabilities().bIgnorePathLengthLimits)
		{
			const FString FullFilename = FPaths::ConvertRelativePathToFull(PlatFilename);
			if (FullFilename.Len() >= FPlatformMisc::GetMaxPathLength())
			{
				LogCookerMessage(FString::Printf(TEXT("Couldn't save package, filename is too long (%d >= %d): %s"),
					FullFilename.Len(), FPlatformMisc::GetMaxPathLength(), *FullFilename), EMessageSeverity::Error);
				PlatformSetupResult = IPackageWriter::ECommitStatus::Error;
				return;
			}
		}

		bEndianSwap = (!TargetPlatform->IsLittleEndian()) ^ (!PLATFORM_LITTLE_ENDIAN);

		// Set platform-specific save flags
		FPackagePlatformData& PlatformData = PackageData.FindOrAddPlatformData(TargetPlatform);
		uint32 PlatformSaveFlagsMask = SAVE_AllowTimeout;
		SaveFlags = (SaveFlags & ~PlatformSaveFlagsMask);
		if (!PlatformData.IsSaveTimedOut())
		{
			// If we timedout before, do not allow another timeout, otherwise do allow it
			SaveFlags |= SAVE_AllowTimeout;
		}
	}

	if (EnumHasAnyFlags(CommitType, EReachability::TargetAll))
	{
		// Read by SavePackage, and by the dependency harvest of a generator that does not save a package.
		if (!TargetPlatform->HasEditorOnlyData())
		{
			Package->SetPackageFlags(PKG_FilterEditorOnly);
		}
		else
		{
			Package->ClearPackageFlags(PKG_FilterEditorOnly);
		}
	}

	if (!bHasDelayLoaded)
	{
		// look for a world object in the package (if there is one, there's a map)
		Map = Cooker.Host.FindMap(Package);
		if (Map)
		{
			FlagsToCook = RF_NoFlags;
		}
		bContainsMap = Package->ContainsMap();
		bHasDelayLoaded = true;
	}

	if (IsSavingPackage())
	{
		UE_CLOGF((GCookProgressDisplay & (int32)ECookProgressDisplayMode::Instigators) && PlatformIndex == 0,
			LogCook, Display, "Cooking %ls, Instigator: { %ls }",
			*PackageName, *(PackageData.GetInstigatorAny(EReachability::TargetAll).ToString()));
		UE_CLOGF(GCookProgressDisplay & (int32)ECookProgressDisplayMode::PackageNames, LogCook, Display,
			"Cooking %ls", *PackageName);
	}
	else if (CommitType == EReachability::Build)
	{
		UE_CLOGF((GCookProgressDisplay & (int32)ECookProgressDisplayMode::Instigators) && PlatformIndex == 0,
			LogCook, Display, "Committing BuildDependencies for %ls, Instigator: { %ls }",
			*PackageName, *(PackageData.GetInstigatorAny(EReachability::Build).ToString()));
		UE_CLOGF(GCookProgressDisplay & (int32)ECookProgressDisplayMode::PackageNames, LogCook, Display,
			"Committing BuildDependencies for %ls", *PackageName);
	}
	// else the caller is responsible for calling LogRejectedSave

	ICookedPackageWriter::FBeginPackageInfo Info;
	Info.PackageName = Package->GetFName();
	Info.LooseFilePath = PlatFilename;
	PackageWriter->BeginPackage(Info);
	if (CookContext->DeterminismManager)
	{
		CookContext->DeterminismManager->BeginPackage(Package, TargetPlatform, PackageWriter);
	}

	PlatformSetupResult = IPackageWriter::ECommitStatus::Success;

	SetupWorldForPlatform();
}

void FSaveCookedPackageContext::SetupWorldForPlatform()
{
	// UEditorEngine::Save synthesizes a physics scene for a world that has none, clearing and re-registering the world's
	// components before the save and clearing them again afterwards. Package writers that save a package more than once
	// (-DiffOnly, -IncrementalValidate) would repeat that before each save; re-registration respawns child actors and
	// re-runs registration-time fixups after PreSave has already run, so the later saves would serialize different
	// objects than the first. Synthesizing the scene here, once per platform, lets every save find it already present.
	if (!Map || !IsSavingPackage() || Cooker.bSkipSave)
	{
		return;
	}

	// Component registration reads assets, config and the asset registry; attribute those reads to this package's
	// save the way UEditorEngine::Save does, otherwise the trackers ignore them and the package's recorded
	// dependencies would be incomplete
	UE_TRACK_REFERENCING_PLATFORM_SCOPED(TargetPlatform);
	UE_TRACK_REFERENCING_PACKAGE_SCOPED(Package, PackageAccessTrackingOps::NAME_Save);

	bWorldInitializedForPlatform = Cooker.Host.BeginMapSaves(Map, bWorldInitializationForPlatformWasForced);
}

void FSaveCookedPackageContext::TeardownWorldForPlatform()
{
	if (bWorldInitializedForPlatform)
	{
		UE_TRACK_REFERENCING_PLATFORM_SCOPED(TargetPlatform);
		UE_TRACK_REFERENCING_PACKAGE_SCOPED(Package, PackageAccessTrackingOps::NAME_Save);
		Cooker.Host.EndMapSaves(Map, bWorldInitializationForPlatformWasForced);
	}
	bWorldInitializedForPlatform = false;
	bWorldInitializationForPlatformWasForced = false;
}

bool IsRetryErrorCode(ESavePackageResult Result)
{
	return Result == ESavePackageResult::Timeout;
}

void FSaveCookedPackageContext::FinishPlatform()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSaveCookedPackageContext::FinishPlatform);
	const bool bSetupSuccessful = PlatformSetupResult == IPackageWriter::ECommitStatus::Success;
	if (bSetupSuccessful)
	{
		TeardownWorldForPlatform();
	}
	check(PlatformIndex >= 0 && PlatformDependencies.IsValidIndex(PlatformIndex));

	ArtifactsValidatePackageSave();
	bool bSuccessful = bSetupSuccessful && IsSavingPackage() && SavePackageResult.IsSuccessful();
	ECookResult CookResult;

	// A save that finds nothing to save for the platform can still report packages that its objects declare as
	// used in game. TargetPlatform reachability follows them; the other modes get them from the AssetRegistry
	// dependencies instead, so keep only the result code from the save.
	bool bReportEditorOnlySaveReferences = false;
	if (bSetupSuccessful && IsSavingPackage()
		&& SavePackageResult.Result == ESavePackageResult::ContainsEditorOnlyDataButUsedInGameReferences)
	{
		if (Cooker.RequiredReachability == ERequiredReachability::TargetPlatform)
		{
			bReportEditorOnlySaveReferences = true;
		}
		else
		{
			SavePackageResult = FSavePackageResultStruct(SavePackageResult.Result);
		}
	}

	// Calculate up-to-date assetregistry data for Generator and Generated packages
	TOptional<TArray<FAssetDependency>> OverridePackageDependencies;
	TOptional<FBuildResultDependenciesMap> ExtraPackageBuildResultDependencies;
	TOptional<FAssetPackageData> AssetPackageDataBuffer;
	TOptional<FAssetPackageData> OverrideAssetPackageData;
	const FAssetPackageData* AssetPackageData = nullptr;
	TRefCountPtr<FGenerationHelper> GenerationHelper;
	bool bGenerated = false;
	if (EnumHasAnyFlags(CommitType, EReachability::TargetAll))
	{
		CookResult = bSuccessful ? ECookResult::Succeeded : ECookResult::Failed;

		if (GenerationHelper = PackageData.GetGenerationHelper(); GenerationHelper)
		{
			OverridePackageDependencies.Emplace();
			ExtraPackageBuildResultDependencies.Emplace();
			GenerationHelper->FinishGeneratorPlatformSave(PackageData, PlatformIndex == 0,
				*OverridePackageDependencies, *ExtraPackageBuildResultDependencies);
		}
		else if (GenerationHelper = PackageData.GetParentGenerationHelper(); GenerationHelper)
		{
			bGenerated = true;
			OverrideAssetPackageData.Emplace();
			OverridePackageDependencies.Emplace();
			ExtraPackageBuildResultDependencies.Emplace();
			GenerationHelper->FinishGeneratedPlatformSave(PackageData, TargetPlatform, *OverrideAssetPackageData,
				 *OverridePackageDependencies, *ExtraPackageBuildResultDependencies);
			AssetPackageData = OverrideAssetPackageData.GetPtrOrNull();
		}
		if (!AssetPackageData)
		{
			AssetPackageDataBuffer = Cooker.AssetRegistry->GetAssetPackageDataCopy(Package->GetFName());
			AssetPackageData = AssetPackageDataBuffer.GetPtrOrNull();
		}
	}
	else
	{
		CookResult = ECookResult::NotAttempted;
	}

	if (bSetupSuccessful)
	{
		// ProcessUnsolicitedPackages so that we record discovereddependencies for any hidden dependency
		// packages loaded during Save,BeginCacheForCookedPlatformData, or Generator functions. These dependencies
		// are added to the runtime dependencies stored in the oplog, so we need to know them now.
		Cooker.ProcessUnsolicitedPackages();
		// Flush any logs that were logged from other threads into the Package's RecordedCookLogs so we can store
		// them in the CommitAttachments.
		Cooker.LogHandler->FlushIncrementalCookLogs();

		// Collect dependencies from all sources and record them.
		CalculateImportsCheckerData();
		CalculatePlatformAgnosticRuntimeDependencies();
		CalculatePlatformRuntimeDependencies();
		// Note CalculateCookDependencies mutates this->SavePackageResult, including stealing some of its data with
		// MoveTemp and moving BuildResultDependencies out of it. It must come last in the Calculate functions.
		CalculateCookDependencies(GenerationHelper.GetReference(), bGenerated,
			OverridePackageDependencies.GetPtrOrNull() /** const, not modified */,
			ExtraPackageBuildResultDependencies.GetPtrOrNull() /** non-const, function sets it to empty */);
		RecordPlatformBuildDependencies();
		RecordCookImportsCheckerData();

		// Commit the saved bytes and the incremental cook data to the PackageWriter.
		ArtifactsCommitPackageSave(bSuccessful);
		ICookedPackageWriter::FCommitPackageInfo Info;
		Info.Attachments = GetCommitAttachments();
		Info.Status = IsSavingPackage() ? PackageResultToCommitStatus(SavePackageResult.Result)
			: IPackageWriter::ECommitStatus::NothingToCook;
		Info.PackageName = Package->GetFName();
		Info.PackageHash = AssetPackageData ? AssetPackageData->GetPackageSavedHash() : FIoHash();
		Info.WriteOptions = GetCommitWriteOptions();

		PackageWriter->CommitPackage(MoveTemp(Info));
		// Report the runtime references this save produced for this platform, both to queue them for
		// discovery/reachability and to store them in the RuntimeDependencyCache.
		const bool bHasRuntimeReferences = EnumHasAnyFlags(CommitType, EReachability::TargetAll)
			&& (bSuccessful || !IsSavingPackage());
		if ((bHasRuntimeReferences || bReportEditorOnlySaveReferences)
			&& !Cooker.CookByTheBookOptions->bSkipSoftReferences)
		{
			Cooker.WorkerRequests->ReportCookedRuntimeReferences(Cooker, PackageData, TargetPlatform,
				PlatformDependencies[PlatformIndex].RuntimeDependencies.Array());
		}
		// Capture the runtime references from the first platform that saved successfully, for
		// DebugAnalyzeDependencies to compare against the UsedInGame dependencies.
		if (bHasRuntimeReferences && Cooker.bRuntimeDependenciesDebug && !DebugTargetPlatform)
		{
			DebugTargetPlatform = TargetPlatform;
			DebugTargetPlatformDependencies = GetPlatformRuntimeDependencies();
		}
		if (CookContext->DeterminismManager)
		{
			CookContext->DeterminismManager->EndPackage(Package);
		}
	}

	// Update asset registry
	if (Cooker.IsCoordinatorCookByTheBook())
	{
		FPlatformData* PlatformData = Cooker.PlatformManager->GetPlatformData(TargetPlatform);
		IAssetRegistryReporter& Reporter = *(PlatformData->RegistryReporter);
		TOptional<TArray<FAssetData>> AssetDatasFromSave;
		if (bSuccessful)
		{
			AssetDatasFromSave.Emplace(MoveTemp(SavePackageResult.SavedAssets));
			// Apply the cook's tag filtering settings to the tags from SavePackage, e.g. remove tags that are allowed
			// or denied from runtime AssetRegistry by the AssetRegistry's configuration settings.
			for (FAssetData& AssetData : *AssetDatasFromSave)
			{
				FAssetRegistryState::FilterTags(AssetData, PlatformData->AssetRegistryDevelopmentSaveOptions);
			}
		}
		Reporter.UpdateAssetRegistryData(Package->GetFName(), Package, CookResult, &SavePackageResult,
			MoveTemp(AssetDatasFromSave), MoveTemp(OverrideAssetPackageData), MoveTemp(OverridePackageDependencies),
			Cooker);
	}

	if (EnumHasAnyFlags(CommitType, EReachability::TargetAll))
	{
		// If not retrying, mark the package as cooked, either successfully or with failure
		bool bIsRetryErrorCode = IsRetryErrorCode(SavePackageResult.Result);
		if (!bIsRetryErrorCode)
		{
			PackageData.SetPlatformCooked(TargetPlatform, CookResult);
		}

		// Update flags used to determine garbage collection.
		if (bSuccessful)
		{
			if (bContainsMap)
			{
				StackData.ResultFlags |= FCookDirector::COSR_CookedMap;
			}
			else
			{
				StackData.ResultFlags |= FCookDirector::COSR_CookedPackage;
			}
			++Cooker.CookedPackageCountSinceLastGC;
		}

		// Accumulate results for SaveCookedPackage_Finish
		if (SavePackageResult.Result == ESavePackageResult::Timeout)
		{
			PackageData.FindOrAddPlatformData(TargetPlatform).SetSaveTimedOut(true);
			bHasTimeOut = true;
		}
		bAnySaveSucceeded |= bSuccessful;

		bHasRetryErrorCode |= bIsRetryErrorCode;
	}
	else
	{
		PackageData.SetPlatformCommitted(TargetPlatform);
	}
	ArchiveCookContext.Reset();
	PlatformIndex = -1;
}

void FSaveCookedPackageContext::FinishPackage()
{
	// If any save succeeded, or the commit records the package without saving it, add all build dependencies from
	// all platforms to the cook for the platform. Runtime references were reported in FinishPlatform.
	bool bAddBuildReferences = bAnySaveSucceeded || !IsSavingPackage();
	if (bAddBuildReferences)
	{
		FName PackageFName = Package->GetFName();
		for (int32 LocalIndex = 0; LocalIndex < PlatformsForPackage.Num(); ++LocalIndex)
		{
			const ITargetPlatform* CurrentPlatform = PlatformsForPackage[LocalIndex];
			TConstArrayView<const ITargetPlatform*> ReachablePlatforms(&CurrentPlatform, 1);
			for (FPackageData* BuildDependency : PlatformDependencies[LocalIndex].BuildDependencies)
			{
				// Queue as Cooked because Staged references do not apply to build dependencies.
				Cooker.QueueDiscoveredPackage(*BuildDependency,
					FInstigator(EInstigator::BuildDependency, PackageFName), FDiscoveredPlatformSet(ReachablePlatforms),
					EDiscoveredEdgeType::Cooked);
			}
		}
	}

	if (EnumHasAnyFlags(CommitType, EReachability::TargetAll))
	{
		if (!bHasRetryErrorCode)
		{
			DebugAnalyzeDependencies();
			if (Cooker.IsCookOnTheFlyMode() && PackageData.GetUrgency() != EUrgency::Blocking &&
				(!Cooker.CookOnTheFlyRequestManager || Cooker.CookOnTheFlyRequestManager->ShouldUseLegacyScheduling()))
			{
				// this is an unsolicited package
				if (FPaths::FileExists(Filename))
				{
					Cooker.PackageTracker->UnsolicitedCookedPackages.AddCookedPackage(
						FFilePlatformRequest(PackageData.GetFileName(), EInstigator::Unspecified, PlatformsForPackage));

#if DEBUG_COOKONTHEFLY
					UE_LOGF(LogCook, Display, "UnsolicitedCookedPackages: %ls", *Filename);
#endif
				}
			}
		}
	}
}

void FSaveCookedPackageContext::CalculateImportsCheckerData()
{
	if (IsSavingPackage())
	{
		ImportsCheckerData = FImportsCheckerData::FromObjectLists(SavePackageResult.Exports,
			SavePackageResult.AllImports, Package->GetFName());
	}
	else
	{
		ImportsCheckerData.Reset();
	}
}

void FSaveCookedPackageContext::CalculatePlatformAgnosticRuntimeDependencies()
{
	if (bPlatformAgnosticDependenciesCalculated)
	{
		return;
	}
	bPlatformAgnosticDependenciesCalculated = true;

	FName PackageFName = PackageData.GetPackageName();
	for (FName LocalizedPackageName : FRequestCluster::GetLocalizationReferences(PackageFName, Cooker))
	{
		FPackageData* LocalizedPackageData = Cooker.PackageDatas->TryAddPackageDataByPackageName(LocalizedPackageName);
		if (LocalizedPackageData)
		{
			AddDependency(PlatformAgnosticDependencies, LocalizedPackageData, false /* bHard */);
		}
	}
	// Also add any references from the package that are required by the AssetManager
	for (FName AMPackageName : FRequestCluster::GetAssetManagerReferences(PackageFName, Cooker))
	{
		FPackageData* AMPackageData = Cooker.PackageDatas->TryAddPackageDataByPackageName(AMPackageName);
		if (AMPackageData)
		{
			AddDependency(PlatformAgnosticDependencies, AMPackageData, false /* bHard */);
		}
	}

	// Add discovered dependencies
	TMap<FPackageData*, EInstigator>* DiscoveredDependencies = PackageData.GetDiscoveredDependencies(nullptr /* PlatformAgnostic */);
	if (DiscoveredDependencies)
	{
		for (TPair<FPackageData*, EInstigator>& Pair : *DiscoveredDependencies)
		{
			// Editor reachability does not store EditorOnlyLoad edges. Only the coordinator records them, so storing
			// them would make the runtime dependencies depend on which process saved the package. They are not
			// needed: ProcessUnsolicitedPackages already queued these loads for this cook, and for incremental cooks
			// CalculateCookDependencies stores the packages in this package's tracked Load dependencies instead.
			if (Cooker.RequiredReachability == ERequiredReachability::Editor && Pair.Value == EInstigator::EditorOnlyLoad)
			{
				continue;
			}
			AddDependency(PlatformAgnosticDependencies, Pair.Key, false /* bHard */);
		}
	}
}

void FSaveCookedPackageContext::CalculatePlatformRuntimeDependencies()
{
	check(PlatformDependencies.IsValidIndex(PlatformIndex));
	TMap<FPackageData*, EInstigator>& CurrentDependencies = PlatformDependencies[PlatformIndex].RuntimeDependencies;
	CurrentDependencies.Reset();
	// Add PlatformAgnostic dependencies to the PlatformDependencies
	CurrentDependencies.Append(PlatformAgnosticDependencies);

	// Add imports and softobjectpaths from the save to the SaveDependencies for the current Platform and for all Platforms
	FName PackageFName = Package->GetFName();
	if (IsSavingPackage())
	{
		TConstArrayView<const ITargetPlatform*> ReachablePlatforms(&TargetPlatform, 1);
		for (const TArray<FName>* DependencyNames : { &SavePackageResult.ImportPackages, &SavePackageResult.SoftPackageReferences })
		{
			bool bHard = DependencyNames == &SavePackageResult.ImportPackages;
			for (FName DependencyName : *DependencyNames)
			{
				FPackageData* DependencyData = Cooker.PackageDatas->TryAddPackageDataByPackageName(DependencyName);
				if (DependencyData)
				{
					AddDependency(CurrentDependencies, DependencyData, bHard);
				}
			}
		}
	}

	// Add discovered dependencies
	TMap<FPackageData*, EInstigator>* DiscoveredDependencies = PackageData.GetDiscoveredDependencies(TargetPlatform);
	if (DiscoveredDependencies)
	{
		for (TPair<FPackageData*, EInstigator>& Pair : *DiscoveredDependencies)
		{
			// EditorOnlyLoad edges are not stored under Editor reachability, for the reason given in
			// CalculatePlatformAgnosticRuntimeDependencies.
			if (Cooker.RequiredReachability == ERequiredReachability::Editor && Pair.Value == EInstigator::EditorOnlyLoad)
			{
				continue;
			}
			AddDependency(CurrentDependencies, Pair.Key, false /* bHard */);
		}
	}
}

TArray<FName> FSaveCookedPackageContext::GetPlatformRuntimeDependencies() const
{
	TArray<FName> PlatformDependencyNames;
	PlatformDependencyNames.Reserve(PlatformDependencies[PlatformIndex].RuntimeDependencies.Num());
	for (const TPair<FPackageData*, EInstigator>& DependencyPair : PlatformDependencies[PlatformIndex].RuntimeDependencies)
	{
		PlatformDependencyNames.Add(DependencyPair.Key->GetPackageName());
	}
	return PlatformDependencyNames;
}

/** FArchive used to collect BuildResultDependencies from structs on UObjects in a package being recorded as a BuildDependency. */
class FBuildDependencyHarvestArchive : public UE::SavePackageUtilities::Private::FArchiveSavePackageCollector
{
public:
	FBuildDependencyHarvestArchive(UPackage* InPackage, FArchiveCookContext& ArchiveCookContext,
		FObjectSaveContextData& InObjectSaveContextData)
		: ObjectSaveContextData(InObjectSaveContextData)
		, ObjectSavePackageSerializeContext(ObjectSaveContextData)
		, ArchiveSavePackageData(ObjectSavePackageSerializeContext,
			InObjectSaveContextData.TargetPlatform, &ArchiveCookContext)
	{
		SetArchiveFlags(ArchiveSavePackageData, InPackage->HasAnyPackageFlags(PKG_FilterEditorOnly),
			(ObjectSaveContextData.SaveFlags & SAVE_Unversioned) != 0, true /* bCooking */);
	}

	// We use the empty operator<< functions defined on the parent class. The function of this class is not to interpret
	// any serialized data, it is instead only to provide structs and UObjects access to the
	// FObjectSavePackageSerializeContext API, which they get by calling
	// Archive.GetSavePackageData()->SavePackageContext.

private:
	/** The caller's data, which receives what the serialized objects report. */
	FObjectSaveContextData& ObjectSaveContextData;
	FObjectSavePackageSerializeContext ObjectSavePackageSerializeContext;
	FArchiveSavePackageData ArchiveSavePackageData;
};

void FSaveCookedPackageContext::CalculateCookDependencies(FGenerationHelper* GenerationHelper, bool bGenerated,
	const TArray<FAssetDependency>* ExtraArDependencies, FBuildResultDependenciesMap* ExtraBuildResultDependencies)
{
	if (!Cooker.bDependencyTrackingEnabled)
	{
		return;
	}

	UE_SCOPED_HIERARCHICAL_COOKTIMER(TargetDomainDependencies);
	FBuildResultDependenciesMap BuildResultDependencies;
	TArray<FName> PlatformRuntimeDependencies;
	TConstArrayView<FName> UntrackedSoftPackageReferences;
	TConstArrayView<UE::SavePackageUtilities::FPreloadDependency> PreloadDependencies;

	// At TargetPlatform reachability the stored RuntimeDependencies are contractually only the dependencies used
	// by SavePackage. This is relied upon by the TargetStaged search in the cooker and post-cook code such as the
	// ChunkAssignerCommandlet.
	const bool bOnlyReportedRuntimeDependencies =
		Cooker.RequiredReachability == ERequiredReachability::TargetPlatform;

	PlatformRuntimeDependencies = GetPlatformRuntimeDependencies();
	if (bOnlyReportedRuntimeDependencies)
	{
		const bool bGenerator = GenerationHelper && !bGenerated;
		if (bGenerator)
		{
			// Generated packages are staged with their generator even when its saved package does not reference them.
			TArrayView<FCookGenerationInfo> PackagesToGenerate = GenerationHelper->GetPackagesToGenerate();
			PlatformRuntimeDependencies.Reserve(PlatformRuntimeDependencies.Num() + PackagesToGenerate.Num());
			for (const FCookGenerationInfo& GeneratedInfo : PackagesToGenerate)
			{
				PlatformRuntimeDependencies.Add(GeneratedInfo.PackageData->GetPackageName());
			}
		}
	}
	else if (ExtraArDependencies)
	{
		PlatformRuntimeDependencies.Reserve(PlatformRuntimeDependencies.Num() + ExtraArDependencies->Num());
		for (const FAssetDependency& Dependency : *ExtraArDependencies)
		{
			PlatformRuntimeDependencies.Add(Dependency.AssetId.PackageName);
		}
	}
	if (ExtraBuildResultDependencies)
	{
		BuildResultDependencies.Append(MoveTemp(*ExtraBuildResultDependencies));
	}
	bool bIsSavingPackage = IsSavingPackage();
	FSavePackageResultStruct* LocalSavePackageResult = bIsSavingPackage ? &SavePackageResult : nullptr;
	const bool bUnsavedGenerator = !bIsSavingPackage && EnumHasAnyFlags(CommitType, EReachability::TargetAll);

	if (!bIsSavingPackage)
	{
		// During cook saves of a Package, SavePackage is responsible for collecting BuildResultDependencies from
		// objects, but if this commit does not save the package, we need to collect them here.
		// Call OnCookEvent(ECookEvent::LoadDependencies) on every UObject in the package, and to support UStructs,
		// also serialize each object into an FArchive that identifies as a SavePackage archive and contains an
		// FArchiveCookContext.
		// Pass the reported BuildResult dependencies into FIncrementalCookAttachments::Collect.
		FObjectSaveContextData ObjectSaveContextData;
		ObjectSaveContextData.Set(Package, TargetPlatform, FPackagePath(), SaveFlags);
		ObjectSaveContextData.CookType = Cooker.GetCookType();
		ObjectSaveContextData.CookingDLC = Cooker.GetCookingDLC();
		ObjectSaveContextData.CookInfo = &Cooker;
		ObjectSaveContextData.ObjectSaveContextPhase = EObjectSaveContextPhase::CookDependencyHarvest;

		FCookEventContext CookEventContext(ObjectSaveContextData);
		FBuildDependencyHarvestArchive Harvester(Package, *ArchiveCookContext, ObjectSaveContextData);

		for (FCachedObjectInOuter& CachedObjectInOuter : PackageData.GetCachedObjectsInOuter())
		{
			UObject* Object = CachedObjectInOuter.Object.Get();;
			ObjectSaveContextData.Object = Object;
			if (Object)
			{
				Object->OnCookEvent(ECookEvent::PlatformCookDependencies, CookEventContext);
				Object->Serialize(Harvester);
			}
		}

		BuildResultDependencies.Append(MoveTemp(ObjectSaveContextData.BuildResultDependencies));
		// The stored runtime dependencies of an unsaved generator are followed by later cooks, so they have to be the
		// ones that this cook follows. The ones its objects declare are not among those: the objects are not saved.
		if (!bUnsavedGenerator)
		{
			for (FSoftObjectPath& RuntimeDependency : ObjectSaveContextData.CookRuntimeDependencies)
			{
				FName PackageDependency = RuntimeDependency.GetLongPackageFName();
				if (!PackageDependency.IsNone())
				{
					PlatformRuntimeDependencies.Add(PackageDependency);
				}
			}
		}
	}

	if (bIsSavingPackage)
	{
		BuildResultDependencies.Append(MoveTemp(LocalSavePackageResult->BuildResultDependencies));
		PlatformRuntimeDependencies.Append(MoveTemp(LocalSavePackageResult->SoftPackageReferences));
		UntrackedSoftPackageReferences = LocalSavePackageResult->UntrackedSoftPackageReferences;
		PreloadDependencies = LocalSavePackageResult->PreloadDependencies;
	}
	const FBuildResultDependenciesMap* LoadDependencies = PackageData.GetLoadDependencies();
	checkf(LoadDependencies,
		TEXT("LoadDependencies not found during save of package %s. LoadDependencies are supposted to be created by LoadPackageInQueue before entering the Save state."),
		*PackageData.GetPackageName().ToString());
	BuildResultDependencies.Append(*LoadDependencies);

	if (Cooker.RequiredReachability == ERequiredReachability::Editor)
	{
		// Editor reachability: packages recorded while loading this one are cooked, so store them as runtime dependencies
		// for incrementals that skip it. They replace the EditorOnlyLoad discovery edges, which only the coordinator records.
		const FName SelfName = PackageData.GetPackageName();
		TArray<FName> LoadPackageNames;
		for (const TPair<FName, TArray<FCookDependency>>& ResultPair : *LoadDependencies)
		{
			for (const FCookDependency& Dependency : ResultPair.Value)
			{
				if (Dependency.GetType() == ECookDependency::Package)
				{
					const FName DependencyName = Dependency.GetPackageName();
					if (DependencyName != SelfName && Cooker.PackageDatas->TryAddPackageDataByPackageName(DependencyName))
					{
						LoadPackageNames.Add(DependencyName);
					}
				}
			}
		}
		Algo::Sort(LoadPackageNames, FNameLexicalLess());
		LoadPackageNames.SetNum(Algo::Unique(LoadPackageNames));
		PlatformRuntimeDependencies.Append(MoveTemp(LoadPackageNames));
	}

	auto AdditionalAttachments = MoveTemp(PlatformCookAttachments.AdditionalAttachments);
	PlatformCookAttachments = FIncrementalCookAttachments::Collect(Cooker.Host, Package, TargetPlatform,
		MoveTemp(BuildResultDependencies), bIsSavingPackage, UntrackedSoftPackageReferences, GenerationHelper,
		bGenerated, MoveTemp(PlatformRuntimeDependencies), bOnlyReportedRuntimeDependencies, ImportsCheckerData,
		PreloadDependencies, PackageData.GetLogMessages());
	// A generator that does not save a package still has runtime dependencies: the ones reported by its
	// CookPackageSplitter and discovered while it generated.
	PlatformCookAttachments.Artifacts.SetHasUsedInGameReferences(bUnsavedGenerator || (bIsSavingPackage
		&& SavePackageResult.Result == ESavePackageResult::ContainsEditorOnlyDataButUsedInGameReferences));
	PlatformCookAttachments.AdditionalAttachments = MoveTemp(AdditionalAttachments);
}

void FSaveCookedPackageContext::RecordPlatformBuildDependencies()
{
	if (!Cooker.bDependencyTrackingEnabled)
	{
		return;
	}

	TSet<FPackageData*>& CurrentDependencies = PlatformDependencies[PlatformIndex].BuildDependencies;
	TArray<FName, TInlineAllocator<10>> TransitiveBuildDependencies;
	PlatformCookAttachments.Artifacts.GetTransitiveBuildDependencies(TransitiveBuildDependencies);
	for (FName TransitivePackageName : TransitiveBuildDependencies)
	{
		FPackageData* BuildPackageData = Cooker.PackageDatas->TryAddPackageDataByPackageName(TransitivePackageName);
		if (!BuildPackageData)
		{
			continue;
		}
		if (BuildPackageData->IsGenerated())
		{
			// Generated packages are transitive build dependencies for IncrementalCook, but we do not need to mark
			// them reachable for EReachability::Build because that is redundant: CookGenerationHelper already reports
			// them for cooking. Reporting them as discovered EReachability::Build packages causes a race condition
			// with the completion of the GenerationHelper, and if the Build dependency message loses the race and
			// comes after GenerationHelper finishes saving, then we create a new GenerationHelper that then never
			// gets processed. Skip reporting these as EReachability::Build packages.
			continue;
		}
		CurrentDependencies.Add(BuildPackageData);
	}
}

void FSaveCookedPackageContext::RecordCookImportsCheckerData()
{
	if (IsSavingPackage())
	{
		// This is the last reader of ImportsCheckerData, so we can MoveTemp instead of copying it.
		FCookImportsCheckerThreadState::Get().AddSavedPackage(TargetPlatform, Package->GetFName(),
			MoveTemp(ImportsCheckerData), SavePackageResult.PreloadDependencies);
	}
}

TArray<IPackageWriter::FCommitAttachmentInfo> FSaveCookedPackageContext::GetCommitAttachments()
{
	using namespace UE::Cook::Artifact;
	FAppendPackageMetaDataContext Context;
	Context.Package = Package;

	for (const TRefCountPtr<ICookArtifact>& Artifact : Cooker.CookArtifacts)
	{
		Artifact->AppendPackageMetadata(Context);
	}

	if (Cooker.bDependencyTrackingEnabled)
	{
		PlatformCookAttachments.AppendCommitAttachments(Context);
	}
	if (CookContext->DeterminismManager)
	{
		CookContext->DeterminismManager->AppendCommitAttachments(Context);
	}

	TArray<IPackageWriter::FCommitAttachmentInfo> Result;
	Result.Reserve(Context.Entries.Num());
	for (FAppendPackageMetaDataContext::FEntry& PackageMetaEntry : Context.Entries)
	{
		IPackageWriter::FCommitAttachmentInfo& Info = Result.Emplace_GetRef();
		Info.Key = PackageMetaEntry.Key;
		Info.Value = MoveTemp(PackageMetaEntry.Value);
		Info.FieldStorage = PackageMetaEntry.FieldStorage;
	}
	return Result;
}

IPackageWriter::EWriteOptions FSaveCookedPackageContext::GetCommitWriteOptions() const
{
	IPackageWriter::EWriteOptions Result = IPackageWriter::EWriteOptions::None;
	if (!Cooker.bSkipSave)
	{
		Result |= IPackageWriter::EWriteOptions::Write;

		if (Cooker.IsCoordinatorCookByTheBook())
		{
			Result |= IPackageWriter::EWriteOptions::ComputeHash;
		}
	}
	return Result;
}

void FSaveCookedPackageContext::AddDependency(TMap<FPackageData*, EInstigator>& InDependencies,
	FPackageData* PackageData, bool bHard)
{
	EInstigator& Existing = InDependencies.FindOrAdd(PackageData, EInstigator::Unspecified);
	if (bHard)
	{
		Existing = EInstigator::SaveTimeHardDependency;
	}
	else if (Existing == EInstigator::Unspecified)
	{
		Existing = EInstigator::SoftDependency;
	}
}

bool FSaveCookedPackageContext::IsSavingPackage() const
{
	return bSavesPackage;
}

void FSaveCookedPackageContext::LogRejectedSave(FStringView RejectionReason) const
{
	const bool bCommitTypeCook = EnumHasAnyFlags(CommitType, EReachability::TargetAll);
	const TCHAR* CommitTypeVerb = bCommitTypeCook ? TEXT("Cooking") : TEXT("Committing BuildDependencies for");
	if (GCookProgressDisplay & (int32)ECookProgressDisplayMode::Instigators)
	{
		UE_LOGF(LogCook, Display, "%ls %ls, Instigator: { %ls } -> Rejected (%.*ls)", CommitTypeVerb, *PackageName,
			*(PackageData.GetInstigatorAny(bCommitTypeCook ? EReachability::TargetAll : EReachability::Build).ToString()),
			RejectionReason.Len(), RejectionReason.GetData());
	}
	// Suppress for build-dependency commits unless per-package display was requested; this fires for many basegame
	// build dependencies.
	else if (bCommitTypeCook || (GCookProgressDisplay & (int32)ECookProgressDisplayMode::PackageNames))
	{
		UE_LOGF(LogCook, Display, "%ls %ls -> Rejected (%.*ls)", CommitTypeVerb, *PackageName,
			RejectionReason.Len(), RejectionReason.GetData());
	}
}
} // namespace UE::Cook
