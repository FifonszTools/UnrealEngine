// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessCommandletHelpers.h"
#include "NessEngineLog.h"
#include "NessTestAssets.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/World.h"
#include "HAL/PlatformFileManager.h"
#include "Interfaces/IPluginManager.h"
#include "IPlatformFileSandboxWrapper.h"
#include "Logging/StructuredLog.h"
#include "Misc/AsciiSet.h"
#include "Misc/CoreMisc.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"

#if WITH_EDITOR
#include "AssetCompilingManager.h"
#endif

namespace Ness::UE::CommandletHelper
{

void FlushAsyncOperations(const TCHAR* Context)
{
	UE_LOGFMT(LogNessEngine, Display, "FlushAsyncOperations : {Context} ...", Context);

	TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(Context);
	FlushAsyncLoading();
	(*GFlushStreamingFunc)();
#if WITH_EDITOR
	FAssetCompilingManager::Get().FinishAllCompilation();
#endif
}

void ForEachListEntry(FStringView List, TFunctionRef<void(FStringView)> Visitor)
{
	while (!List.IsEmpty())
	{
		int32 CommaIdx;
		bool bHasMore = List.FindChar(',', CommaIdx);
		FStringView Entry = bHasMore ? List.Left(CommaIdx) : List;
		List.RightChopInline(bHasMore ? CommaIdx + 1 : List.Len());

		if (!Entry.IsEmpty())
		{
			Visitor(Entry);
		}
	}
}

TArray<FAssetData> GatherAssets(bool bMapsOnly, TConstArrayView<FString> MountPathsFilter)
{
	UE_LOGFMT(LogNessEngine, Display, "Loading asset registry...");

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(AssetRegistryConstants::ModuleName);

	TArray<FAssetData> Assets;

	if (!MountPathsFilter.IsEmpty())
	{
		// The asset registry wants "/Root" package paths, not "/Root/" mount points
		TArray<FString> PackagePaths;
		FARFilter Filter;
		for (const FString& MountPath : MountPathsFilter)
		{
			FString PackagePath = MountPath.LeftChop(1);
			Filter.PackagePaths.Add(FName(PackagePath));
			PackagePaths.Add(MoveTemp(PackagePath));
		}
		const FString PackagePathsString = FString::Join(PackagePaths, TEXT(","));
		UE_LOGFMT(LogNessEngine, Display, "Scanning {Paths}...", PackagePathsString);
		AssetRegistryModule.Get().ScanPathsSynchronous(PackagePaths);

		Filter.bRecursivePaths = true;
		Filter.bIncludeOnlyOnDiskAssets = true;
		if (bMapsOnly)
		{
			Filter.ClassPaths.Add(FTopLevelAssetPath("/Script/Engine", "World"));
			Filter.bRecursiveClasses = true;
		}
		AssetRegistryModule.Get().GetAssets(Filter, Assets);
		UE_LOGFMT(LogNessEngine, Display, "Loading {Num} {Kind} in {Paths}...", Assets.Num(), bMapsOnly ? TEXT("maps") : TEXT("assets"), PackagePathsString);
	}
	else
	{
		AssetRegistryModule.Get().SearchAllAssets(true);

		if (bMapsOnly)
		{
			// find all .umaps in asset registry
			UE_LOGFMT(LogNessEngine, Display, "Gathering all maps...");
			AssetRegistryModule.Get().GetAssetsByClass(FTopLevelAssetPath("/Script/Engine", "World"), /* out */ Assets, true);
			UE_LOGFMT(LogNessEngine, Display, "Loading all {Assets} maps...", Assets.Num());
		}
		else
		{
			// find all .uassets and .umaps in asset registry
			UE_LOGFMT(LogNessEngine, Display, "Gathering all assets...");
			AssetRegistryModule.Get().GetAllAssets(Assets, true);
			UE_LOGFMT(LogNessEngine, Display, "Loading all {Assets} assets...", Assets.Num());
		}
	}

	return Assets;
}

// Transitively adds the mount points of Plugin's dependencies on published UEFN modules, which are plugins named by their module guid
static void AddGuidPluginDependencies(const IPlugin& Plugin, TArray<FString>& MountPathsFilter, TSet<FString>& VisitedPlugins)
{
	for (const FPluginReferenceDescriptor& Dependency : Plugin.GetDescriptor().Plugins)
	{
		// todo: Only the lowercase hyphenated format Fortnite uses for published module plugin names is recognized for now
		if (FGuid Guid; !Dependency.bEnabled || !FGuid::ParseExact(Dependency.Name, EGuidFormats::DigitsWithHyphensLower, Guid))
		{
			continue;
		}

		bool bAlreadyVisited = false;
		VisitedPlugins.Add(Dependency.Name, &bAlreadyVisited);
		if (bAlreadyVisited)
		{
			continue;
		}

		TSharedPtr<IPlugin> DependencyPlugin = IPluginManager::Get().FindPlugin(Dependency.Name);
		if (!DependencyPlugin || !DependencyPlugin->IsEnabled())
		{
			UE_LOGFMT(LogNessEngine, Warning, "Skipping dependency {Dependency} of {Plugin}, plugin is {Reason}", Dependency.Name, Plugin.GetName(), DependencyPlugin ? TEXT("not enabled") : TEXT("not found"));
			continue;
		}

		FString MountPath = FString::Printf(TEXT("/%s/"), *Dependency.Name);
		if (FPackageName::MountPointExists(MountPath))
		{
			UE_LOGFMT(LogNessEngine, Display, "Restricting assets to {MountPath} (dependency of {Plugin})", MountPath, Plugin.GetName());
			MountPathsFilter.Add(MoveTemp(MountPath));
		}
		else
		{
			UE_LOGFMT(LogNessEngine, Warning, "Skipping dependency {Dependency} of {Plugin}, its content is not mounted at {MountPath}", Dependency.Name, Plugin.GetName(), MountPath);
		}

		AddGuidPluginDependencies(*DependencyPlugin, MountPathsFilter, VisitedPlugins);
	}
}

TArray<FString> ParseMountPathsFilter(FStringView Params)
{
	TArray<FString> MountPathsFilter;

	constexpr FStringView DLCNameSwitch = TEXTVIEW("-dlcname=");
	if (int32 Index = Params.Find(DLCNameSwitch); Index != INDEX_NONE)
	{
		const TCHAR* It = Params.GetData() + Index + DLCNameSwitch.Len();
		const FStringView DLCName(It, FAsciiSet::FindFirstOrEnd(It, FAsciiSet(" ")) - It);

		FString MountPath = FString::Printf(TEXT("/%.*s/"), DLCName.Len(), DLCName.GetData());
		if (FPackageName::MountPointExists(MountPath))
		{
			UE_LOGFMT(LogNessEngine, Display, "Restricting assets to {MountPath}", MountPath);
		}
		else
		{
			UE_LOGFMT(LogNessEngine, Error, "-dlcname={DLCName} content is not mounted at {MountPath}, no assets will be loaded", DLCName, MountPath);
		}
		MountPathsFilter.Add(MoveTemp(MountPath));

		if (TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(DLCName))
		{
			TSet<FString> VisitedPlugins = { FString(DLCName) };
			AddGuidPluginDependencies(*Plugin, MountPathsFilter, VisitedPlugins);
		}
		else
		{
			UE_LOGFMT(LogNessEngine, Warning, "-dlcname={DLCName} plugin not found, skipping its dependencies", DLCName);
		}
	}

	return MountPathsFilter;
}

TArray<FName> ParseSkipAssets(FStringView Params)
{
	TArray<FName> SkipPackages;

	constexpr FStringView SkipAssetsSwitch = TEXTVIEW("-skipassets=");
	if (int32 Index = Params.Find(SkipAssetsSwitch); Index == INDEX_NONE)
	{
		return SkipPackages;
	}
	else
	{
		Params.RightChopInline(Index + SkipAssetsSwitch.Len());
	}

	const TCHAR* It = Params.GetData();
	FStringView ListString(It, FAsciiSet::FindFirstOrEnd(It, FAsciiSet(" ")) - It);

	ForEachListEntry(ListString, [&SkipPackages](FStringView PackageStr)
	{
		SkipPackages.AddUnique(FName(PackageStr));
	});

	UE_LOGFMT(LogNessEngine, Display, "Skipping {Num} packages...", SkipPackages.Num());
	return SkipPackages;
}

static void LoadObjectsString(TArray<UObject*>& Out, FStringView AssetString)
{
	ForEachListEntry(AssetString, [&Out](FStringView PathStr)
	{
		FSoftObjectPath AssetPath(PathStr);
		UObject* Object = AssetPath.TryLoad();
		checkf(Object, TEXT("Failed to load %s (%s)"), *AssetPath.ToString(), *FString(PathStr));
		Out.Add(Object);
	});
}

static void LoadObjectsFile(TArray<UObject*>& Out, FStringView FileString)
{
	FString FilePath(FileString.RightChop(5));
	FString AssetString;
	if (FFileHelper::LoadFileToString(AssetString, *FilePath))
	{
		AssetString.ReplaceInline(TEXT("\r\n"), TEXT(","), ESearchCase::CaseSensitive);
		AssetString.ReplaceInline(TEXT("\n"), TEXT(","), ESearchCase::CaseSensitive);
		LoadObjectsString(Out, AssetString);
	}
	else
	{
		checkf(false, TEXT("Failed to read assets file '%s'"), *FilePath);
	}
}

static void LoadObjectsTest(TArray<UObject*>& Out)
{
	using namespace Ness::UE;
	Out.Append(CreateTestAssets());
}

static void LoadObjectsAll(TArray<UObject*>& Out, bool bMapsOnly=false, TConstArrayView<FString> MountPathsFilter = {})
{
	TArray<FAssetData> Assets = GatherAssets(bMapsOnly, MountPathsFilter);

	for (FAssetData& Map : Assets)
	{
		FSoftObjectPath AssetPath = Map.GetSoftObjectPath();
		AssetPath.LoadAsync({});
	}

	// Dependencies might have been loaded so make sure we process only filtered mount paths by building an explicit Package list
	if (!MountPathsFilter.IsEmpty())
	{
		FlushAsyncOperations(TEXT("MountPathsFilterFlush"));

		ForEachObjectOfClass(UPackage::StaticClass(), [&Out, MountPathsFilter](UObject* Package)
		{
			const FString PackageName = Package->GetName();
			for (const FString& MountPath : MountPathsFilter)
			{
				if (PackageName.StartsWith(MountPath))
				{
					Out.Add(Package);
					break;
				}
			}
		}, /*bIncludeDerivedClasses*/ false);
		checkf(!Out.IsEmpty(), TEXT("No packages loaded from the mount paths filter"));
		UE_LOGFMT(LogNessEngine, Display, "Gathered {Num} packages in the mount paths filter", Out.Num());
	}
}

TArray<UObject*> LoadObjects(FStringView Params)
{
	TArray<UObject*> Objects;

	// E.g.
	// -assets=/BRRoot/BRRoot.BRRoot,/Game/Maps/FrontEnd
	// -assets=maps
	// -assets=all
	// -assets=all -dlcname=MyPlugin

	const TArray<FString> MountPathsFilter = ParseMountPathsFilter(Params);

	if (int32 Index = Params.Find(TEXT("-load=")); Index != INDEX_NONE)
	{
		check(!TEXT("'-load=...' is now '-assets=...'"));
		return Objects;
	}

	constexpr FStringView AssetsSwitch = TEXTVIEW("-assets=");
	if (int32 Index = Params.Find(AssetsSwitch); Index == INDEX_NONE)
	{
		return Objects;
	}
	else
	{
		Params.RightChopInline(Index + AssetsSwitch.Len());
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(LoadAssets);

	const TCHAR* It = Params.GetData();
	FStringView AssetString(It, FAsciiSet::FindFirstOrEnd(It, FAsciiSet(" ")) - It);
	UE_LOGFMT(LogNessEngine, Display, "Loading {AssetString}...", AssetString);

	if (AssetString == TEXT("maps"))
	{
		LoadObjectsAll(Objects, true, MountPathsFilter);
	}
	else if (AssetString == TEXT("all"))
	{
		LoadObjectsAll(Objects, false, MountPathsFilter);
	}
	else if (AssetString == TEXT("test"))
	{
		LoadObjectsTest(Objects);
	}
	else if (AssetString.StartsWith(TEXT("file:")))
	{
		LoadObjectsFile(Objects, AssetString);
	}
	else
	{
		LoadObjectsString(Objects, AssetString);
	}


	FlushAsyncOperations(TEXT("InitialFlush"));
	return Objects;
}


// ALevelEntity::PreSaveFromRoot called during save requires a verse::level_entity
// that is created from PreRegisterAllComponents.
void InitWorlds()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(InitWorlds);

	UE_LOGFMT(LogNessEngine, Display, "Init worlds...");

	// Code inspired by UE::Cook::FCookDirector::ValidateSourcePackage
	FWorldInitializationValues IVS;
	IVS.AllowAudioPlayback(false);
	IVS.RequiresHitProxies(false);
	IVS.ShouldSimulatePhysics(false);
	IVS.EnableTraceCollision(true);
	IVS.SetTransactional(false);
	IVS.CreateWorldPartition(true);
	IVS.CreateAISystem(false);
	IVS.CreateNavigation(false);

	for (TObjectIterator<UWorld> It; It; ++It)
	{
		if (!It->bIsWorldInitialized)
		{
			UE_LOGFMT(LogNessEngine, Log, "Init world {World}...", It->GetFName());
			It->InitWorld(IVS);
			It->UpdateWorldComponents(true, true);
		}
	}
}


FScopedSandboxFile::FScopedSandboxFile(const FString& SandboxDir)
{
	Sandbox = FSandboxPlatformFile::Create(/*bEntireEngineWillUseThisSandbox*/ false);
	IPlatformFile& CurrentTop = FPlatformFileManager::Get().GetPlatformFile();
	if (Sandbox->Initialize(&CurrentTop, *FString::Printf(TEXT("-Sandbox=%s"), *SandboxDir)))
	{
		bInserted = FPlatformFileManager::Get().InsertPlatformFile(Sandbox.Get());
	}
	checkf(bInserted, TEXT("Failed to mount sandbox at %s"), *SandboxDir);
	UE_LOGFMT(LogNessEngine, Display, "Mounted sandbox at {Dir}", *Sandbox->GetSandboxDirectory());
}

FScopedSandboxFile::~FScopedSandboxFile()
{
	if (bInserted)
	{
		FPlatformFileManager::Get().RemovePlatformFile(Sandbox.Get());
	}
}

} // namespace Ness::UE::CommandletHelper
