// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cooker/BaseGameAssetRegistry.h"

#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "Async/UniqueLock.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Cooker/CookDirector.h"
#include "Cooker/CookPackageData.h"
#include "Cooker/CookPlatformManager.h"
#include "Cooker/CookProfilingPrivate.h"
#include "Cooker/CookSavePackageContext.h"
#include "Cooker/ICookHost.h"
#include "CookOnTheSide/CookLog.h"
#include "CookMetadata.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CommandLine.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeRWLock.h"
#include "PlatformInfo.h"
#include "UObject/ObjectMacros.h"

namespace UE::Cook
{

static TRefCountPtr<FBaseGameAssetRegistry> GPreloadedBaseGameAssetRegistry;

/** Whether the cook that wrote the AssetRegistry cooked RegistryData's package. Uncooked packages have PackageFlags == 0. */
static bool WasPackageCooked(const FAssetData& RegistryData)
{
	return EnumHasAnyFlags(static_cast<EPackageFlags>(RegistryData.PackageFlags), PKG_Cooked);
}

const FString& GetAssetRegistryFilename()
{
	static const FString AssetRegistryFilename = FString(TEXT("AssetRegistry.bin"));
	return AssetRegistryFilename;
}

void FBaseGameAssetRegistry::ClearGlobalPreloads()
{
	GPreloadedBaseGameAssetRegistry.SafeRelease();
}

FBaseGameAssetRegistry::~FBaseGameAssetRegistry()
{
	DestroyEvent();
}

void FBaseGameAssetRegistry::DestroyEvent()
{
	if (LoadEvent)
	{
		LoadEvent->Wait();
		FPlatformProcess::ReturnSynchEventToPool(LoadEvent);
		LoadEvent = nullptr;
	}
}

void FBaseGameAssetRegistry::SetFileName(FStringView InFileName)
{
	FileName = InFileName;
}

const FString& FBaseGameAssetRegistry::GetFileName() const
{
	return FileName;
}

void FBaseGameAssetRegistry::SetPreloaded()
{
	bPreloaded = true;
}

void FBaseGameAssetRegistry::WaitStateAsync()
{
	double Start = FPlatformTime::Seconds();
	if (LoadEvent)
	{
		LoadEvent->Wait();
		DestroyEvent();
	}

	if (bPreloaded && !bPreloadReviewed)
	{
		bPreloadReviewed = true;
		double TimeWaiting = FPlatformTime::Seconds() - Start;
		UE_LOGF(LogCook, Display, "Blocked %.4f ms waiting for AR to finish loading", TimeWaiting * 1000.0);

		// if something went wrong, the num assets may be zero, in which case we try the load one more time now.
		const FAssetRegistryState* LocalState = GetStateInnerNoWait();
		if (!LocalState || LocalState->GetNumAssets() == 0)
		{
			UE_LOGF(LogCook, Warning, "Preloading of the PreloadDevAR failed, trying again...");

			Start = FPlatformTime::Seconds();
			ClearStateInnerNoWait();
			LoadStateSyncInnerNoWait();
			TimeWaiting = FPlatformTime::Seconds() - Start;
			UE_LOGF(LogCook, Display, "Spent %.4f ms for second load attempt", TimeWaiting * 1000.0);
		}
	}
}

void FBaseGameAssetRegistry::LoadStateAsync()
{
	if (FileName.IsEmpty())
	{
		return;
	}

	{
		UE::TUniqueLock ScopeLock(Lock);
		if (State || bLoadFailed)
		{
			return;
		}
		if (bLoadStarted)
		{
			return;
		}
		bLoadStarted = true;
	}
	if (!LoadEvent)
	{
		LoadEvent = FPlatformProcess::GetSynchEventFromPool(true /* IsManualReset */);
	}
	LoadEvent->Reset();

	Async(EAsyncExecution::Thread, [this, LocalFileName=FileName]()
		{
			UE_SCOPED_COOKTIMER(GetAllPackageFilenamesFromAssetRegistry);
			TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*LocalFileName));
			if (!Reader)
			{
				if (IFileManager::Get().FileExists(*LocalFileName))
				{
					UE_LOGF(LogCook, Error,
						"Loading basegame AssetRegistry from %ls failed; the file exists but is not readable.",
						*LocalFileName);
				}
				// else fail silently; in the preload case we log later, and for non-preload we already
				// checked the file earlier so this is an edge case we don't need to handle.

				{
					UE::TUniqueLock ScopeLock(Lock);
					State.Reset();
					bLoadFailed = true;
					bLoadStarted = false;
				}

				check(LoadEvent);
				LoadEvent->Trigger();
				return;
			}

			TUniquePtr<FAssetRegistryState> LocalState = MakeUnique<FAssetRegistryState>();
			LocalState->Serialize(*Reader.Get(), FAssetRegistrySerializationOptions());

			{
				UE::TUniqueLock ScopeLock(Lock);
				State = MoveTemp(LocalState);
				bLoadFailed = false;
				bLoadStarted = false;
			}
			check(LoadEvent);
			LoadEvent->Trigger();
		});
}

void FBaseGameAssetRegistry::LoadStateSync()
{
	WaitStateAsync();
	LoadStateSyncInnerNoWait();
}

void FBaseGameAssetRegistry::LoadStateSyncInnerNoWait()
{
	if (FileName.IsEmpty())
	{
		return;
	}

	{
		UE::TUniqueLock ScopeLock(Lock);
		if (State || bLoadFailed)
		{
			return;
		}
		check(!bLoadStarted);
	}

	UE_SCOPED_COOKTIMER(GetAllPackageFilenamesFromAssetRegistry);
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*FileName));
	if (!Reader)
	{
		UE_LOGF(LogCook, Error,
			"Loading basegame AssetRegistry from %ls failed; the file exists but is not readable.",
			*FileName);
		{
			UE::TUniqueLock ScopeLock(Lock);
			State.Reset();
			bLoadFailed = true;
		}
		return;
	}

	TUniquePtr<FAssetRegistryState> LocalState = MakeUnique<FAssetRegistryState>();
	LocalState->Serialize(*Reader.Get(), FAssetRegistrySerializationOptions());

	{
		UE::TUniqueLock ScopeLock(Lock);
		State = MoveTemp(LocalState);
		bLoadFailed = false;
	}
}

const FAssetRegistryState* FBaseGameAssetRegistry::GetState()
{
	WaitStateAsync();
	return GetStateInnerNoWait();
}

const FAssetRegistryState* FBaseGameAssetRegistry::GetStateInnerNoWait()
{
	{
		UE::TUniqueLock ScopeLock(Lock);
		check(!bLoadStarted);
		// Since !bLoadStarted, we know that no asyncthread is trying to access State, so we our caller
		// can access it outside the lock.
		return State.Get();
	}
}

void FBaseGameAssetRegistry::ClearState()
{
	WaitStateAsync();
	ClearStateInnerNoWait();
}

void FBaseGameAssetRegistry::ClearStateInnerNoWait()
{
	{
		UE::TUniqueLock ScopeLock(Lock);
		check(!bLoadStarted);
		State.Reset();
		bLoadFailed = false;
	}
}

void FBaseGameAssetRegistry::LoadPackageDatas(FCookDirector& Cooker, bool bVerifyPackagesExist,
	bool bSkipUncookedPackages, const TSet<FName>* RequestedPackages)
{
	if (bPackageDatasLoadAttempted)
	{
		return;
	}
	bPackageDatasLoadAttempted = true;

	LoadStateSync();
	const FAssetRegistryState* LocalState = GetState();
	if (!LocalState)
	{
		return;
	}
	UE_SCOPED_COOKTIMER(GetAllPackageFilenamesFromAssetRegistry);

	PackageDatas.Reset();
	const int32 NumAssets = LocalState->GetNumAssets();

	auto TryAddPackageFromAssetData = [this, &Cooker, bVerifyPackagesExist, bSkipUncookedPackages]
	(const FAssetData& RegistryData, FConstructPackageData& OutData)
		{
			// bSkipUncookedPackages: callers may want to reevaluate (try cooking again) uncooked packages
			// (packages found empty when we cooked them before) and we should therefore not return them, or caller
			// may want to skip them for some other reason.
			if (bSkipUncookedPackages && !WasPackageCooked(RegistryData))
			{
				return false;
			}

			FName PackageName = RegistryData.PackageName;
			TStringBuilder<256> PackageNameStr(InPlace, PackageName);
			if (FPackageName::GetPackageMountPoint(PackageNameStr).IsNone())
			{
				// Skip any packages that are not currently mounted; if we tried to find their FileNames below
				// we would get log spam
				return false;
			}

			// For any PackageNames that already have PackageDatas, use their already-recorded FileName to finish
			// populating the ConstructData.
			FPackageData* ExistingPackageData = Cooker.PackageDatas->FindPackageDataByPackageName(PackageName);
			if (ExistingPackageData)
			{
				OutData.PackageName = ExistingPackageData->GetPackageName(); // Might differ in capitalization
				OutData.NormalizedFileName = ExistingPackageData->GetFileName();
				return true;
			}

			FName CorrectCasePackageName;
			FName PackageFileName = FPackageDatas::LookupFileNameOnDisk(PackageName, true /* bRequireExists */,
				false /* bCreateAsMap */, &CorrectCasePackageName);
			if (!PackageFileName.IsNone())
			{
				OutData.PackageName = CorrectCasePackageName;
				OutData.NormalizedFileName = PackageFileName;
				return true;
			}

			bool bGeneratedPackage = !!(RegistryData.PackageFlags & PKG_CookGenerated);
			if (bVerifyPackagesExist && !bGeneratedPackage)
			{
				UE_LOGF(LogCook, Warning, "Could not resolve package %ls from %ls", *PackageName.ToString(), *FileName);
				return false;
			}
			// Do not report generated packages (eg WorldPartition cells) when creating a patch release.
			// Doing so results in including those packages in the cook, which is a problem for patches.
			// But reporting generated packages is required when cooking a DLC; we need to know not to cook them.
			else if (!bGeneratedPackage || Cooker.IsCookingDLC())
			{
				const bool bContainsMap = !!(RegistryData.PackageFlags & PKG_ContainsMap);
				PackageFileName = FPackageDatas::LookupFileNameOnDisk(PackageName, false /* bRequireExists */,
					bContainsMap, &CorrectCasePackageName);
				if (!PackageFileName.IsNone())
				{
					OutData.PackageName = CorrectCasePackageName;
					OutData.NormalizedFileName = PackageFileName;
					return true;
				}
				else
				{
					return false;
				}
			}
			else
			{
				return false;
			}
		};

	if (RequestedPackages && RequestedPackages->Num() < NumAssets / 2)
	{
		// Enumerate all packages in RequestedPackages, ask the LocalState for each one, if it exists
		// consider whether to keep it.
		PackageDatas.Reserve(RequestedPackages->Num());
		for (FName PackageName : *RequestedPackages)
		{
			LocalState->EnumerateAssetsByPackageName(PackageName,
				[this, &TryAddPackageFromAssetData](const FAssetData* RegistryDataPtr)
				{
					FConstructPackageData* OutData = &PackageDatas.Emplace_GetRef();
					if (!TryAddPackageFromAssetData(*RegistryDataPtr, *OutData))
					{
						PackageDatas.Pop(EAllowShrinking::No);
					}

					// Stop iterating after the first asset in the package; we only consider the package data and do
					// not make any per-asset decisions.
					return false;
				});
		}
	}
	else
	{
		// Enumerate in parallel all assets from the LocalState and consider whether to keep each one.

		// Apply lock striping to reduce contention.
		constexpr int32 UNIQUEPACKAGENAMES_BUCKETS = 31; /* prime number for best distribution using modulo */

		struct FUniquePackageNames
		{
			FRWLock Lock;
			TSet<FName> Names;
		} UniquePackageNames[UNIQUEPACKAGENAMES_BUCKETS];


		TArray<const FAssetData*> StateAssets;
		StateAssets.Reserve(NumAssets);
		LocalState->EnumerateAllAssets([&StateAssets](const FAssetData& AssetData)
			{
				StateAssets.Add(&AssetData);
			});

		// We set the output packages size to the number of assets, even though the number of packages will be less than
		// the number of assets. We check for duplicates in a critical section inside the parallel for and skip the duplicate
		// work. We remove the entries for the skipped duplicates after the parallel for.
		// We are iterating over assets instead of packages because it is faster in the parallelfor to do the flat iteration over assets.
		PackageDatas.SetNum(NumAssets);
		// populate PackageNames in the output array
		ParallelFor(NumAssets,
			[this, &TryAddPackageFromAssetData, &StateAssets, &UniquePackageNames, RequestedPackages]
			(int32 Index)
			{
				const FAssetData& RegistryData = *StateAssets[Index];

				const FName PackageName = RegistryData.PackageName;
				const uint32 NameHash = GetTypeHash(PackageName);
				FUniquePackageNames& Bucket = UniquePackageNames[NameHash % UNIQUEPACKAGENAMES_BUCKETS];
				bool bPackageAlreadyTested;
				{
					FWriteScopeLock ScopeLock(Bucket.Lock);
					Bucket.Names.FindOrAddByHash(NameHash, PackageName, &bPackageAlreadyTested);
				}
				if (bPackageAlreadyTested)
				{
					// There may be multiple assets per package, so an earlier (or concurrent) loop body may have already
					// tested the package. Skip acting on any further assets once we've already tested the package.  We
					// only consider the package data and do not make any per-asset decisions.
					return;
				}
				if (RequestedPackages && !RequestedPackages->Contains(PackageName))
				{
					return;
				}

				TryAddPackageFromAssetData(RegistryData, PackageDatas[Index]);
			}
		);

		PackageDatas.RemoveAllSwap([](FConstructPackageData& PackageData)
			{
				return PackageData.NormalizedFileName.IsNone();
			}, EAllowShrinking::No);
	}

	UE_LOGF(LogCook, Log, "Loaded assetregistry: %ls", *FileName);
}

void FBaseGameAssetRegistry::ClearPackageDatas()
{
	PackageDatas.Empty();
	bPackageDatasLoadAttempted = false;
}

const TArray<FConstructPackageData>& FBaseGameAssetRegistry::GetPackageDatas() const
{
	return PackageDatas;
}

TOptional<bool> FBaseGameAssetRegistry::IsPackageCooked(FName PackageName)
{
	LoadStateSync();
	const FAssetRegistryState* LocalState = GetState();
	if (!LocalState)
	{
		return {};
	}

	bool bCooked = false;
	LocalState->EnumerateAssetsByPackageName(PackageName, [&bCooked](const FAssetData* RegistryData)
		{
			// Every asset in a package carries the package's flags, so the first one decides, as in LoadPackageDatas.
			bCooked = WasPackageCooked(*RegistryData);
			return false;
		});
	return bCooked;
}

FString FBaseGameAssetRegistry::GetCookMetadataPath() const
{
	FString Directory = FPaths::GetPath(FileName);
	// TryGetBaseGameAssetRegistryFilename can return either <Platform>/Metadata/DevelopmentAssetRegistry.bin or
	// <Platform>/AssetRegistry.bin; the CookMetadata file is always in the Metadata directory.
	if (FPaths::GetCleanFilename(FileName) == GetAssetRegistryFilename())
	{
		Directory /= TEXT("Metadata");
	}
	return Directory / GetCookMetadataFilename();
}

const TSet<FString>* FBaseGameAssetRegistry::GetPluginsEnabledInBaseGameCook()
{
	if (!bPluginsEnabledInBaseGameCookLoadAttempted)
	{
		bPluginsEnabledInBaseGameCookLoadAttempted = true;
		if (!FileName.IsEmpty())
		{
			FString CookMetadataPath = GetCookMetadataPath();
			FCookMetadataState CookMetadata;
			if (IFileManager::Get().FileExists(*CookMetadataPath) && CookMetadata.ReadFromFile(CookMetadataPath)
				&& CookMetadata.IsValid())
			{
				for (const FCookMetadataPluginEntry& Entry : CookMetadata.GetPluginHierarchy().PluginsEnabledAtCook)
				{
					PluginsEnabledInBaseGameCook.Add(Entry.Name);
				}
				bPluginsEnabledInBaseGameCookValid = true;
			}
		}
	}
	return bPluginsEnabledInBaseGameCookValid ? &PluginsEnabledInBaseGameCook : nullptr;
}

FString FBaseGameAssetRegistry::GetBasedOnReleaseVersionAssetRegistryPath(const FString& ReleaseVersion,
	const FString& PlatformName)
{
	static FOneTimeCommandlineReader<FString> BasedOnReleaseVersionRoot(TEXT("-basedonreleaseversionroot="));
	return GetReleaseVersionAssetRegistryPath(ReleaseVersion, PlatformName, BasedOnReleaseVersionRoot.Value);
}

FString FBaseGameAssetRegistry::GetCreateReleaseVersionAssetRegistryPath(const FString& ReleaseVersion,
	const FString& PlatformName)
{
	static FOneTimeCommandlineReader<FString> CreateReleaseVersionRoot(TEXT("-createreleaseversionroot="));
	return GetReleaseVersionAssetRegistryPath(ReleaseVersion, PlatformName, CreateReleaseVersionRoot.Value);
}

FString FBaseGameAssetRegistry::GetReleaseVersionAssetRegistryPath(const FString& ReleaseVersion,
	const FString& PlatformName, const FString& RootOverride)
{
	// cache the ReleasesRoot because getting the ProjectDir is slow and has many string manipulations
	const FString* ReleasesRoot;
	if (RootOverride.IsEmpty())
	{
		const static FString DefaultReleasesRoot = FPaths::ProjectDir() / FString(TEXT("Releases"));
		ReleasesRoot = &DefaultReleasesRoot;
	}
	else
	{
		ReleasesRoot = &RootOverride;
	}
	return (*ReleasesRoot) / ReleaseVersion / PlatformName;
}

bool FBaseGameAssetRegistry::TryGetBaseGameAssetRegistryFilename(FCookDirector& Cooker,
	const FString& InPlatformName, FString& OutFileName, TArray<FString>& OutAttemptedNames)
{
	OutAttemptedNames.Reset();

	const FString& BasedOnReleaseVersion = Cooker.CookByTheBookOptions->BasedOnReleaseVersion;
	if (BasedOnReleaseVersion.IsEmpty())
	{
		return false;
	}

	FString FileName =
		GetBasedOnReleaseVersionAssetRegistryPath(BasedOnReleaseVersion, InPlatformName)
		/ TEXT("Metadata")
		/ GetDevelopmentAssetRegistryFilename();
	OutAttemptedNames.Add(FileName);
	if (IFileManager::Get().FileExists(*FileName))
	{
		OutFileName = FileName;
		return true;
	}

	FileName =
		GetBasedOnReleaseVersionAssetRegistryPath(BasedOnReleaseVersion, InPlatformName)
		/ GetAssetRegistryFilename();
	OutAttemptedNames.Add(FileName);
	if (IFileManager::Get().FileExists(*FileName))
	{
		OutFileName = FileName;
		return true;
	}

	const PlatformInfo::FTargetPlatformInfo* PlatformInfo = PlatformInfo::FindPlatformInfo(*InPlatformName);
	if (PlatformInfo)
	{
		for (const PlatformInfo::FTargetPlatformInfo* PlatformFlavor : PlatformInfo->Flavors)
		{
			FileName =
				GetBasedOnReleaseVersionAssetRegistryPath(BasedOnReleaseVersion, PlatformFlavor->Name.ToString())
				/ GetAssetRegistryFilename();
			OutAttemptedNames.Add(FileName);
			if (IFileManager::Get().FileExists(*FileName))
			{
				OutFileName = MoveTemp(FileName);
				return true;
			}
		}
	}

	return false;
}

void FCookDirector::RecordDLCPackagesFromBaseGame(FBeginCookContext& BeginContext)
{
	UE_SCOPED_COOKTIMER(RecordDLCPackagesFromBaseGame);

	if (!IsCookingDLC())
	{
		return;
	}

	FString DevelopmentAssetRegistryPlatformOverride;
	const bool bUsingDevRegistryOverride = FParse::Value(FCommandLine::Get(), TEXT("DevelopmentAssetRegistryPlatformOverride="),
		DevelopmentAssetRegistryPlatformOverride);
	TRefCountPtr<FBaseGameAssetRegistry> SharedRegistry;
	if (bUsingDevRegistryOverride)
	{
		// DevelopmentAssetRegistryPlatformOverride is a narrower use case; it requires BasedOnReleaseVersion.
		check(!CookByTheBookOptions->BasedOnReleaseVersion.IsEmpty());

		FString FileName;
		TArray<FString> AttemptedNames;
		if (!FBaseGameAssetRegistry::TryGetBaseGameAssetRegistryFilename(*this,
			DevelopmentAssetRegistryPlatformOverride, FileName, AttemptedNames))
		{
			bool bFatal = !IsCookingDLCPluginOnly();

			FString DiagnosticMessage = FString::Printf(
				TEXT("Failed to find DevelopmentAssetRegistry. Attempted the following names:\n%s"),
				*FString::Join(AttemptedNames, TEXT("\n")));
			FString ExampleFile = FBaseGameAssetRegistry::GetBasedOnReleaseVersionAssetRegistryPath(
				CookByTheBookOptions->BasedOnReleaseVersion, DevelopmentAssetRegistryPlatformOverride)
				/ TEXT("Metadata") / GetAssetRegistryFilename();
			FString FailureMessage = FString::Printf(
				TEXT("Could not find based-on AssetRegistry file %s for DevelopmentAssetRegistryPlatformOverride %s. ")
				TEXT("When cooking DLC, if DevelopmentAssetRegistryPlatformOverride is specified %s is expected to exist under Release/<override>.%s"),
				*ExampleFile, *DevelopmentAssetRegistryPlatformOverride, *GetAssetRegistryFilename(),
				bFatal ? TEXT(" Terminating the cook.") : TEXT(""));
			if (bFatal)
			{
				UE_LOGF(LogCook, Warning, "%ls", *DiagnosticMessage);
				UE_LOGF(LogCook, Fatal, "%ls", *FailureMessage);
			}
			else
			{
				UE_LOGF(LogCook, Display, "%ls", *DiagnosticMessage);
				UE_LOGF(LogCook, Display, "%ls", *FailureMessage);
			}
		}
		else
		{
			// If we preloaded the AR, point to that existing global, otherwise make a new one.
			if (GPreloadedBaseGameAssetRegistry && FileName == GPreloadedBaseGameAssetRegistry->GetFileName())
			{
				SharedRegistry = GPreloadedBaseGameAssetRegistry;
			}
			else
			{
				if (GPreloadedBaseGameAssetRegistry)
				{
					UE_LOGF(LogCook, Warning,
						"We Preloaded the baseGame AssetRegistry, but did not use it because the filenames did not match: %ls != %ls.",
						*FileName, *GPreloadedBaseGameAssetRegistry->GetFileName());
				}
				SharedRegistry = MakeRefCount<FBaseGameAssetRegistry>();
				SharedRegistry->SetFileName(FileName);
			}

			for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
			{
				FCookSavePackageContext& Context = FindOrCreateSaveContext(TargetPlatform);
				Context.BaseGameAssetRegistry = SharedRegistry;
			}
		}
	}
	else
	{
		if (GPreloadedBaseGameAssetRegistry)
		{
			UE_LOGF(LogCook, Error,
				"We Preloaded the baseGame AssetRegistry, but did not use it because DevelopmentAssetRegistryPlatformOverride is not set during StartCookByTheBook.");
		}

		for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
		{
			FString PlatformName = TargetPlatform->PlatformName();

			FString FileName;
			TArray<FString> AttemptedNames;
			if (!FBaseGameAssetRegistry::TryGetBaseGameAssetRegistryFilename(*this,
				PlatformName, FileName, AttemptedNames))
			{
				// AllowUncookedAssetReferences governs references to uncooked assets; it does not permit cooking without
				// the base manifest, which would silently recook the entire base game into the DLC.
				const bool bAllowMissingBaseGameAssetRegistry =
					FParse::Param(FCommandLine::Get(), TEXT("AllowMissingBaseGameAssetRegistry"));
				bool bFatal = !IsCookingDLCPluginOnly() && !bAllowMissingBaseGameAssetRegistry;

				FString DiagnosticMessage = FString::Printf(
					TEXT("Failed to find DevelopmentAssetRegistry for platform %s. Attempted the following names:\n%s"),
					*PlatformName, *FString::Join(AttemptedNames, TEXT("\n")));
				FString ExampleFile = FBaseGameAssetRegistry::GetBasedOnReleaseVersionAssetRegistryPath(
					CookByTheBookOptions->BasedOnReleaseVersion, PlatformName)
					/ TEXT("Metadata") / GetDevelopmentAssetRegistryFilename();
				FString FailureMessage = FString::Printf(
					TEXT("Could not find based-on AssetRegistry file %s for platform %s (all attempted paths are in the warning above). ")
					TEXT("When cooking DLC, %s is expected to exist under Release/<platform>/Metadata for each platform being cooked. ")
					TEXT("(Use DevelopmentAssetRegistryPlatformOverride=<PlatformName> to specify an override platform that all platforms should use, ")
					TEXT("or pass -AllowMissingBaseGameAssetRegistry to cook everything reachable instead).%s"),
					*ExampleFile, *PlatformName, GetDevelopmentAssetRegistryFilename(),
					bFatal ? TEXT(" Terminating the cook.") : TEXT(""));

				if (bFatal)
				{
					UE_LOGF(LogCook, Warning, "%ls", *DiagnosticMessage);
					UE_LOGF(LogCook, Fatal, "%ls", *FailureMessage);
				}
				else
				{
					UE_LOGF(LogCook, Display, "%ls", *DiagnosticMessage);
					if (!bAllowMissingBaseGameAssetRegistry)
					{
						UE_LOGF(LogCook, Display, "%ls", *FailureMessage);
					}
				}
			}
			else
			{
				FCookSavePackageContext& Context = FindOrCreateSaveContext(TargetPlatform);
				Context.BaseGameAssetRegistry = MakeRefCount<FBaseGameAssetRegistry>();
				Context.BaseGameAssetRegistry->SetFileName(FileName);
			}
		}
	}

	// If we're only cooking the DLC plugin we don't need to read basegame packages and mark them cooked.
	// All references outside the plugin are never explored or cooked due to FRequestCluster::IsRequestCookable.
	if (IsCookingDLCPluginOnly())
	{
		UE_LOGF(LogCook, Log, "Performing plugin only cook for: %ls", *GetMountedAssetPathForDLC());

		if (IsCookImportsCheckerEnabled())
		{
			// Asynchronously load the BaseGameAssetRegistry(s), we may need them during CookByTheBookFinished.
			for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
			{
				FCookSavePackageContext& Context = FindOrCreateSaveContext(TargetPlatform);
				if (Context.BaseGameAssetRegistry)
				{
					Context.BaseGameAssetRegistry->LoadStateAsync();
				}
				else
				{
					UE_LOGF(LogCook, Display,
						"The plugin-only cook still needs the base-game AssetRegistry to validate Content is Missing from cook tests on its references to the basegame, but the base-game assetregistry is not available. "
						"Content is Missing from Cook tests will not be run. "
						"Add commandline argument -Cook.ImportsChecker=false if the missing base-game AssetRegistry is expected and this warning should be silenced.");
				}
			}
		}
		return;
	}

	const ECookByTheBookOptions& CookOptions = CookByTheBookOptions->StartupOptions;
	bool bVerifyPackagesExist = !IsCookingAgainstFixedBase();
	// If we are cooking a standard DLC, do not try to recook packages that the basegame tried and failed to cook (e.g.
	// because they only have editor-only data). But if we have changed the rules for editoronly, or otherwise want
	// to retry, then do try to recook those. In that case, set bSkipUncookedPackages=true so that we do not mark
	// those uncooked packages as already cook-attempted.
	bool bSkipUncookedPackages = !!(CookOptions & ECookByTheBookOptions::DlcReevaluateUncookedAssets);

	bool bFirstPlatformForStatusReporting = true;
	for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
	{
		FCookSavePackageContext& Context = FindOrCreateSaveContext(TargetPlatform);
		TRefCountPtr<FBaseGameAssetRegistry> BaseGameAssetRegistry = Context.BaseGameAssetRegistry;
		if (BaseGameAssetRegistry)
		{
			BaseGameAssetRegistry->LoadPackageDatas(*this, bVerifyPackagesExist,
				bSkipUncookedPackages, nullptr /* RequestedPackages */);
			if (bUsingDevRegistryOverride && BaseGameAssetRegistry->GetPackageDatas().IsEmpty())
			{
				UE_LOGF(LogCook, Fatal,
					"Empty based-on AssetRegistry file %ls for DevelopmentAssetRegistryPlatformOverride %ls. "
					"When cooking DLC, if DevelopmentAssetRegistryPlatformOverride is specified it is expected to contain valid data. Terminating the cook.",
					*BaseGameAssetRegistry->GetFileName(), *DevelopmentAssetRegistryPlatformOverride);
			}

			int32 UnusedFromOtherCooksNumForOtherPlatforms = 0;
			int32& NumForStatusReporting = bFirstPlatformForStatusReporting
				? this->PackageDataFromOtherCooksNum : UnusedFromOtherCooksNumForOtherPlatforms;
			if (!BaseGameAssetRegistry->GetPackageDatas().IsEmpty())
			{
				PackageDatas->AddExistingPackageDatasForPlatform(BaseGameAssetRegistry->GetPackageDatas(), TargetPlatform,
					EWhereCooked::BaseGame, bFirstPlatformForStatusReporting, NumForStatusReporting);
			}
			{
				// allow game or plugins to modify if certain packages from the base game should be recooked.
				TArray<FName> PlatformBasedPackages;
				PlatformBasedPackages.Reset(BaseGameAssetRegistry->GetPackageDatas().Num());
				for (const FConstructPackageData& PackageData : BaseGameAssetRegistry->GetPackageDatas())
				{
					PlatformBasedPackages.Add(PackageData.NormalizedFileName);
				}

				TSet<FName> PackagesToClearCookResults;
				Host.ModifyDLCBasePackages(TargetPlatform, PlatformBasedPackages, PackagesToClearCookResults);
				if (PackagesToClearCookResults.Num())
				{
					PackageDatas->ClearCookResultsForPackages(PackagesToClearCookResults, TargetPlatform, NumForStatusReporting);
				}
			}
		}

		// We no longer need to carry the memory for the LoadedPackages or AssetRegistryState
		if (BaseGameAssetRegistry != SharedRegistry)
		{
			BaseGameAssetRegistry->ClearPackageDatas();
			BaseGameAssetRegistry->ClearState();
		}

		bFirstPlatformForStatusReporting = false;
	}
	if (SharedRegistry)
	{
		SharedRegistry->ClearPackageDatas();
		SharedRegistry->ClearState();
	}


	FString ExtraReleaseVersionAssetsFile;
	const bool bUsingExtraReleaseVersionAssets = FParse::Value(FCommandLine::Get(),
		TEXT("ExtraReleaseVersionAssets="), ExtraReleaseVersionAssetsFile);
	if (bUsingExtraReleaseVersionAssets)
	{
		// read AssetPaths out of the file and add them as already-cooked PackageDatas
		TArray<FString> OutAssetPaths;
		FPaths::MakePlatformFilename(ExtraReleaseVersionAssetsFile);
		FString FullPathFromBaseDir = FPaths::ConvertRelativePathToFull(FPlatformProcess::BaseDir(), ExtraReleaseVersionAssetsFile);
		FString FullPathFromRootDir = FPaths::ConvertRelativePathToFull(FPaths::RootDir(), ExtraReleaseVersionAssetsFile);
		if (!FFileHelper::LoadFileToStringArray(OutAssetPaths, *FullPathFromBaseDir))
		{
			ensureMsgf(FFileHelper::LoadFileToStringArray(OutAssetPaths, *FullPathFromRootDir),
				TEXT("Failed to load from %s or %s"), *FullPathFromBaseDir, *FullPathFromRootDir);
		}

		for (const FString& AssetPath : OutAssetPaths)
		{
			if (FPackageData* PackageData = PackageDatas->TryAddPackageDataByFileName(FName(*AssetPath)))
			{
				for (const ITargetPlatform* TargetPlatform : BeginContext.TargetPlatforms)
				{
					{
						FPackagePlatformData& PlatformData = PackageData->FindOrAddPlatformData(TargetPlatform);
						if (!PlatformData.IsCookAttempted() && TargetPlatform == BeginContext.TargetPlatforms[0])
						{
							++PackageDataFromOtherCooksNum;
						}
						PlatformData.SetWhereCooked(EWhereCooked::ExtraReleaseVersionAssets);
					}
					PackageData->SetPlatformCooked(TargetPlatform, ECookResult::Succeeded, /*bWasCookedThisSession=*/false);
				}
			}
			else
			{
				UE_LOGF(LogCook, Error, "Failed to resolve package data for ExtraReleaseVersionAsset [%ls]", *AssetPath);
			}
		}
	}
}

void FCookDirector::SelectivelyRecordDLCPackagesFromBaseGame(const TSet<FName>& PossiblePackages,
	const ITargetPlatform* TargetPlatform)
{
	// We currently only support use with IsCookingDLCPluginOnly, and we only need a subset of the loading
	// functionality from RecordDLCPackagesFromBaseGame.
	check(IsCookingDLCPluginOnly());

	// UAssetManager::Get().ModifyDLCBasePackages: Not needed, it is used only if we wanted to recook those packages.
	// ExtraReleaseVersionAssets: Not needed, if we need this we can change RecordDLCPackagesFromBaseGame to allow it.

	FCookSavePackageContext& Context = FindOrCreateSaveContext(TargetPlatform);
	TRefCountPtr<FBaseGameAssetRegistry> BaseGameAssetRegistry = Context.BaseGameAssetRegistry;
	if (!BaseGameAssetRegistry)
	{
		return;
	}

	// We assume they are available at runtime if the basegame reported them
	const bool bVerifyPackagesExist = false;
	// An uncooked package should not be reported as available at runtime
	const bool bSkipUncookedPackages = true;

	BaseGameAssetRegistry->ClearPackageDatas();
	BaseGameAssetRegistry->LoadPackageDatas(*this, bVerifyPackagesExist, bSkipUncookedPackages, &PossiblePackages);

	int32 UnusedFromOtherCooksNumForOtherPlatforms = 0;
	
	// We want to record stats only for the first target platform. This is what RecordDLCPackagesFromBaseGame does as well. 
	TConstArrayView<const ITargetPlatform*> SessionPlatforms = PlatformManager->GetSessionPlatforms();
	int32& NumForStatusReporting = (!SessionPlatforms.IsEmpty() && TargetPlatform == SessionPlatforms[0])
		? PackageDataFromOtherCooksNum : UnusedFromOtherCooksNumForOtherPlatforms;
	
	PackageDatas->AddExistingPackageDatasForPlatform(BaseGameAssetRegistry->GetPackageDatas(), TargetPlatform,
		EWhereCooked::BaseGame, false /* bExpectPackageDatasAreNew */, NumForStatusReporting);
}

TOptional<bool> FCookDirector::IsCookedInBaseGame(FName PackageName, const ITargetPlatform* TargetPlatform) const
{
	if (!IsCookingDLC())
	{
		return false;
	}

	// Asks the AssetRegistry rather than EWhereCooked, which can miss base-game packages: a plugin-only cook records
	// only those its imports checker finds referenced, at the end of the cook, and LoadPackageDatas skips those it
	// cannot resolve to a file, such as packages that are not mounted.
	const FCookSavePackageContext* Context = FindSaveContext(TargetPlatform);
	if (!Context || !Context->BaseGameAssetRegistry)
	{
		return {};
	}
	return Context->BaseGameAssetRegistry->IsPackageCooked(PackageName);
}

void FCookDirector::RecordDLCPackagesFromPluginDependencies(const TSet<FName>& PossiblePackages,
	const ITargetPlatform* TargetPlatform)
{
	check(IsCookingDLCPluginOnly());

	FCookSavePackageContext& Context = FindOrCreateSaveContext(TargetPlatform);
	TRefCountPtr<FBaseGameAssetRegistry> BaseGameAssetRegistry = Context.BaseGameAssetRegistry;
	const TSet<FString>* BaseGamePlugins = BaseGameAssetRegistry
		? BaseGameAssetRegistry->GetPluginsEnabledInBaseGameCook() : nullptr;
	if (!BaseGamePlugins)
	{
		UE_CALL_ONCE([&BaseGameAssetRegistry]
			{
				UE_LOGF(LogCook, Display,
					"The plugin-only cook could not read the list of plugins enabled in the base-game cook from %ls. "
					"Assuming that every plugin dependency is cooked separately; Content is Missing from Cook will "
					"not be reported for references to packages in plugin dependencies.",
					BaseGameAssetRegistry
						? *BaseGameAssetRegistry->GetCookMetadataPath() : TEXT("missing base-game AssetRegistry"));
			});
	}

	// Collect the mount points of the DLC plugin's transitive dependencies, excluding plugins that were enabled in
	// the base-game cook: packages from those are available only if the base-game AssetRegistry has them.
	// Without the base-game plugin list we cannot exclude any, and some missing content will go unreported.
	TSet<FString> DependencyMountPoints;
	{
		IPluginManager& PluginManager = IPluginManager::Get();
		TSet<FString> Visited;
		TArray<TSharedRef<IPlugin>> Stack;
		Visited.Add(CookByTheBookOptions->DlcName);
		if (TSharedPtr<IPlugin> DlcPlugin = PluginManager.FindPlugin(CookByTheBookOptions->DlcName))
		{
			Stack.Add(DlcPlugin.ToSharedRef());
		}
		while (!Stack.IsEmpty())
		{
			TSharedRef<IPlugin> Plugin = Stack.Pop(EAllowShrinking::No);
			for (const FPluginReferenceDescriptor& Reference : Plugin->GetDescriptor().Plugins)
			{
				if (!Reference.bEnabled)
				{
					continue;
				}
				bool bAlreadyVisited;
				Visited.Add(Reference.Name, &bAlreadyVisited);
				if (bAlreadyVisited)
				{
					continue;
				}

				// A reference can leave its plugin disabled, e.g. if it is optional or excluded for the current
				// target; such a plugin is not a dependency, and neither are its own references.
				TSharedPtr<IPlugin> DependencyPlugin = PluginManager.FindPlugin(Reference.Name);
				if (!DependencyPlugin || !DependencyPlugin->IsEnabled())
				{
					continue;
				}
				Stack.Add(DependencyPlugin.ToSharedRef());

				if (DependencyPlugin->CanContainContent()
					&& (!BaseGamePlugins || !BaseGamePlugins->Contains(Reference.Name)))
				{
					DependencyMountPoints.Add(DependencyPlugin->GetMountedAssetPath());
				}
			}
		}
	}
	if (DependencyMountPoints.IsEmpty())
	{
		return;
	}

	TArray<FConstructPackageData> ConstructDatas;
	TStringBuilder<256> PackageNameStr;
	for (FName PackageName : PossiblePackages)
	{
		PackageNameStr.Reset();
		PackageNameStr << PackageName;
		// Request the slashes to match the format of IPlugin::GetMountedAssetPath.
		FStringView MountPoint = FPackageName::SplitPackageNameRoot(PackageNameStr.ToView(), nullptr,
			FPackageName::EPathFormatFlags::MountPointSlashes);
		if (!DependencyMountPoints.ContainsByHash(GetTypeHash(MountPoint), MountPoint))
		{
			continue;
		}

		FPackageData* PackageData = PackageDatas->TryAddPackageDataByPackageName(PackageName);
		if (!PackageData)
		{
			// The package does not exist on disk, so the other plugin's cook will not produce it either.
			continue;
		}
		const FPackagePlatformData* PlatformData = PackageData->FindPlatformData(TargetPlatform);
		if (PlatformData && PlatformData->GetWhereCooked() != EWhereCooked::ThisSession)
		{
			// Already recorded as available, e.g. found in the base-game AssetRegistry.
			continue;
		}
		FConstructPackageData& ConstructData = ConstructDatas.Emplace_GetRef();
		ConstructData.PackageName = PackageData->GetPackageName();
		ConstructData.NormalizedFileName = PackageData->GetFileName();
	}

	int32 UnusedFromOtherCooksNumForOtherPlatforms = 0;

	// We want to record stats only for the first target platform. This is what RecordDLCPackagesFromBaseGame does as well.
	TConstArrayView<const ITargetPlatform*> SessionPlatforms = PlatformManager->GetSessionPlatforms();
	int32& NumForStatusReporting = (!SessionPlatforms.IsEmpty() && TargetPlatform == SessionPlatforms[0])
		? PackageDataFromOtherCooksNum : UnusedFromOtherCooksNumForOtherPlatforms;

	PackageDatas->AddExistingPackageDatasForPlatform(ConstructDatas, TargetPlatform,
		EWhereCooked::PluginDependency, false /* bExpectPackageDatasAreNew */, NumForStatusReporting);
}

} // namespace UE::Cook

// allow for a command line to start async preloading a Development AssetRegistry if requested
static FDelayedAutoRegisterHelper GPreloadARHelper(EDelayedRegisterRunPhase::EarliestPossiblePluginsLoaded, []()
	{
		using namespace UE::Cook;

		// if we don't want to preload, then do nothing here
		if (!FParse::Param(FCommandLine::Get(), TEXT("PreloadDevAR")))
		{
			return;
		}

		FString BasedOnReleaseVersion;
		FString DevelopmentAssetRegistryPlatformOverride;
		// some manual commandline processing - we don't have the cooker params set properly yet - but this is not a generic solution, it is opt-in
		if (!FParse::Value(FCommandLine::Get(), TEXT("BasedOnReleaseVersion="), BasedOnReleaseVersion) ||
			!FParse::Value(FCommandLine::Get(), TEXT("DevelopmentAssetRegistryPlatformOverride="), DevelopmentAssetRegistryPlatformOverride))
		{
			return;
		}
		GPreloadedBaseGameAssetRegistry = MakeRefCount<FBaseGameAssetRegistry>();
		GPreloadedBaseGameAssetRegistry->SetFileName(FBaseGameAssetRegistry::GetBasedOnReleaseVersionAssetRegistryPath(
			BasedOnReleaseVersion, DevelopmentAssetRegistryPlatformOverride)
			/ TEXT("Metadata")
			/ GetDevelopmentAssetRegistryFilename());
		GPreloadedBaseGameAssetRegistry->SetPreloaded();
		GPreloadedBaseGameAssetRegistry->LoadStateAsync();
	});
