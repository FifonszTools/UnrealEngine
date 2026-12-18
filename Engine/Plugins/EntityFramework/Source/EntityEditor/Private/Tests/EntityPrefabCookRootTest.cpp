// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Engine/AssetManager.h"
#include "Entity.h"
#include "EntityPrefab.h"
#include "HAL/FileManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/ICookInfo.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EntityPrefabCookRootTest
{

/** Name of the content root the prefabs are saved under. ModifyDLCCook finds it as <ProjectPlugins>/<Name>/Content. */
static const TCHAR* TestPluginName = TEXT("EntityPrefabCookRootTest");

/** The cook information ModifyCook and ModifyDLCCook read, for one platform. */
class FTestCookInfo final : public UE::Cook::ICookInfo
{
public:
	FTestCookInfo(const ITargetPlatform* InTargetPlatform, FString InDLCName)
		: TargetPlatform(InTargetPlatform)
		, DLCName(MoveTemp(InDLCName))
	{
	}

	virtual UE::Cook::FInstigator GetInstigator(FName PackageName) const override
	{
		return UE::Cook::FInstigator(UE::Cook::EInstigator::NotYetRequested);
	}
	virtual TArray<UE::Cook::FInstigator> GetInstigatorChain(FName PackageName) const override
	{
		return {};
	}
	virtual UE::Cook::ECookType GetCookType() const override
	{
		return UE::Cook::ECookType::ByTheBook;
	}
	virtual UE::Cook::ERequiredReachability GetRequiredReachability() const override
	{
		return UE::Cook::ERequiredReachability::UsedInGame;
	}
	virtual UE::Cook::ECookingDLC GetCookingDLC() const override
	{
		return DLCName.IsEmpty() ? UE::Cook::ECookingDLC::No : UE::Cook::ECookingDLC::Yes;
	}
	virtual FString GetDLCName() const override
	{
		return DLCName;
	}
	virtual FString GetBasedOnReleaseVersion() const override
	{
		return FString();
	}
	virtual FString GetCreateReleaseVersion() const override
	{
		return FString();
	}
	virtual UE::Cook::EProcessType GetProcessType() const override
	{
		return UE::Cook::EProcessType::SingleProcess;
	}
	virtual UE::Cook::ECookValidationOptions GetCookValidationOptions() const override
	{
		return UE::Cook::ECookValidationOptions::None;
	}
	virtual bool IsIncremental() const override
	{
		return false;
	}
	virtual TArray<const ITargetPlatform*> GetSessionPlatforms() const override
	{
		return { TargetPlatform };
	}
	virtual FString GetCookOutputFolder(const ITargetPlatform* InTargetPlatform) const override
	{
		return FString();
	}
	virtual FString GetCookMetadataOutputFolder(const ITargetPlatform* InTargetPlatform) const override
	{
		return FString();
	}
	virtual const TSet<IPlugin*>* GetEnabledPlugins(const ITargetPlatform* InTargetPlatform) const override
	{
		return nullptr;
	}
	virtual ICookedPackageWriter::FCookCapabilities GetCookCapabilities(const ITargetPlatform* InTargetPlatform) const override
	{
		return ICookedPackageWriter::FCookCapabilities();
	}
	virtual TOptional<bool> IsCookedInBaseGame(FName PackageName, const ITargetPlatform* InTargetPlatform) const override
	{
		return false;
	}
	virtual void RegisterCollector(UE::Cook::IMPCollector* Collector, UE::Cook::EProcessType ProcessType) override
	{
	}
	virtual void UnregisterCollector(UE::Cook::IMPCollector* Collector) override
	{
	}
	virtual void RegisterArtifact(UE::Cook::ICookArtifact* Artifact) override
	{
	}
	virtual void UnregisterArtifact(UE::Cook::ICookArtifact* Artifact) override
	{
	}
	virtual void GetCulturesToCook(TArray<FString>& OutCulturesToCook) const override
	{
	}

private:
	const ITargetPlatform* TargetPlatform;
	FString DLCName;
};

/**
 * Prefabs saved to disk under a content root that nothing else references: one with public read access, one with internal
 * read access, one whose access was never set, and one with public read access in a package that is not externally referenceable.
 */
class FTestPrefabs
{
public:
	FName PublicPackage;
	FName InternalPackage;
	FName UnsetPackage;
	FName PrivatePackagePublicPackage;

	FTestPrefabs()
	{
		MountPoint = FString::Printf(TEXT("/%s/"), TestPluginName);
		// UAssetManager::ModifyDLCCook looks up unregistered DLC plugins under ProjectPluginsDir()/<DLCName>/Content
		ContentDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectPluginsDir() / TestPluginName / TEXT("Content/"));
		PluginDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectPluginsDir() / TestPluginName);
		// Each fixture uses new names: the prefabs of an earlier fixture stay in memory until garbage collection
		static int32 FixtureCount = 0;
		const int32 FixtureIndex = ++FixtureCount;
		PublicPackage = FName(FString::Printf(TEXT("%sPublicPrefab%d"), *MountPoint, FixtureIndex));
		InternalPackage = FName(FString::Printf(TEXT("%sInternalPrefab%d"), *MountPoint, FixtureIndex));
		UnsetPackage = FName(FString::Printf(TEXT("%sUnsetPrefab%d"), *MountPoint, FixtureIndex));
		PrivatePackagePublicPackage = FName(FString::Printf(TEXT("%sPrivatePackagePublicPrefab%d"), *MountPoint, FixtureIndex));
	}

	~FTestPrefabs()
	{
		Destroy();
	}

	bool Create(FAutomationTestBase& Test)
	{
		IFileManager::Get().DeleteDirectory(*PluginDir, false, true);
		FPackageName::RegisterMountPoint(MountPoint, ContentDir);

		const bool bCreated = CreatePrefab(Test, PublicPackage, FVerseAccessSpecifier(EVerseAccessLevel::Public), EAssetAccessSpecifier::Public)
			&& CreatePrefab(Test, InternalPackage, FVerseAccessSpecifier(EVerseAccessLevel::Internal), EAssetAccessSpecifier::Public)
			&& CreatePrefab(Test, UnsetPackage, FVerseAccessSpecifier(), EAssetAccessSpecifier::Public)
			&& CreatePrefab(Test, PrivatePackagePublicPackage, FVerseAccessSpecifier(EVerseAccessLevel::Public), EAssetAccessSpecifier::Private);
		if (!bCreated)
		{
			return false;
		}

		IAssetRegistry::GetChecked().ScanFilesSynchronous(Filenames, true /* bForceRescan */);
		return true;
	}

	void UnmountAndForgetAssets()
	{
		UnloadCreatedPackages();
		if (FPackageName::MountPointExists(MountPoint))
		{
			FPackageName::UnRegisterMountPoint(MountPoint, ContentDir);
		}
	}

	void Destroy()
	{
		UnloadCreatedPackages();
		IFileManager::Get().DeleteDirectory(*PluginDir, false, true);
		if (FPackageName::MountPointExists(MountPoint))
		{
			if (!Filenames.IsEmpty())
			{
				IAssetRegistry::GetChecked().ScanFilesSynchronous(Filenames, true /* bForceRescan */);
			}
			FPackageName::UnRegisterMountPoint(MountPoint, ContentDir);
		}
		Filenames.Reset();
	}

private:
	void UnloadCreatedPackages()
	{
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		for (UPackage* Package : Packages)
		{
			if (UObject* Asset = Package->FindAssetInPackage())
			{
				AssetRegistry.AssetDeleted(Asset);
			}
			ResetLoaders(Package);
			ForEachObjectWithPackage(Package, [](UObject* Object)
			{
				Object->ClearFlags(RF_Public | RF_Standalone);
				Object->MarkAsGarbage();
				return true;
			});
			Package->MarkAsGarbage();
		}
		Packages.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	}
	bool CreatePrefab(FAutomationTestBase& Test, FName PackageName, const FVerseAccessSpecifier& ReadAccess, EAssetAccessSpecifier PackageAccess)
	{
		UPackage* Package = CreatePackage(*PackageName.ToString());
		Package->SetAssetAccessSpecifier(PackageAccess);
		Packages.Add(Package);

		const FName AssetName = FPackageName::GetShortFName(PackageName);
		UEntityPrefab* Prefab = Cast<UEntityPrefab>(FKismetEditorUtilities::CreateBlueprint(verse::entity::StaticClass(), Package, AssetName, BPTYPE_Normal));
		if (!Test.TestNotNull(FString::Printf(TEXT("Entity prefab %s is created"), *PackageName.ToString()), Prefab))
		{
			return false;
		}
		Prefab->SetReadAccess(ReadAccess);
		Prefab->SetConstructAccess(ReadAccess);

		const FString Filename = FPackageName::LongPackageNameToFilename(PackageName.ToString(), FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.Error = GWarn;
		const bool bSaved = UPackage::SavePackage(Package, Prefab, *Filename, SaveArgs);
		Filenames.Add(Filename);
		return Test.TestTrue(FString::Printf(TEXT("Entity prefab %s is saved"), *PackageName.ToString()), bSaved);
	}

	FString MountPoint;
	FString ContentDir;
	FString PluginDir;
	TArray<UPackage*> Packages;
	TArray<FString> Filenames;
};

/** The long package names a cook adds from cook rules keyed by package name or by filename. */
static TSet<FName> GetPackagesAddedToCook(const TMap<FName, UE::Cook::FPackageCookRule>& PackageCookRules)
{
	TSet<FName> AddedPackages;
	for (const TPair<FName, UE::Cook::FPackageCookRule>& Pair : PackageCookRules)
	{
		if (Pair.Value.CookRule != UE::Cook::EPackageCookRule::AddToCook)
		{
			continue;
		}
		FString LongPackageName = Pair.Key.ToString();
		if (FPackageName::IsValidLongPackageName(LongPackageName) || FPackageName::TryConvertFilenameToLongPackageName(Pair.Key.ToString(), LongPackageName))
		{
			AddedPackages.Add(FName(LongPackageName));
		}
	}
	return AddedPackages;
}

static const ITargetPlatform* FindAnyTargetPlatform()
{
	ITargetPlatformManagerModule* TargetPlatformManager = ITargetPlatformManagerModule::Get();
	if (!TargetPlatformManager)
	{
		return nullptr;
	}
	if (const ITargetPlatform* RunningPlatform = TargetPlatformManager->GetRunningTargetPlatform())
	{
		return RunningPlatform;
	}
	const TArray<ITargetPlatform*> Platforms = TargetPlatformManager->GetTargetPlatforms();
	return Platforms.IsEmpty() ? nullptr : Platforms[0];
}

} // namespace UE::EntityPrefabCookRootTest

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityPrefabCookRootAccessLevelsTest, "System.Engine.EntityFramework.PrefabCookRoot.AccessLevels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityPrefabCookRootAccessLevelsTest::RunTest(const FString& Parameters)
{
	TestTrue(TEXT("Public read access makes a cook root"), UEntityPrefab::IsPublicCookRoot(FVerseAccessSpecifier(EVerseAccessLevel::Public)) == TOptional<bool>(true));
	TestTrue(TEXT("Internal read access cooks only when referenced"), UEntityPrefab::IsPublicCookRoot(FVerseAccessSpecifier(EVerseAccessLevel::Internal)) == TOptional<bool>(false));
	TestTrue(TEXT("Protected read access cooks only when referenced"), UEntityPrefab::IsPublicCookRoot(FVerseAccessSpecifier(EVerseAccessLevel::Protected)) == TOptional<bool>(false));
	TestTrue(TEXT("Private read access cooks only when referenced"), UEntityPrefab::IsPublicCookRoot(FVerseAccessSpecifier(EVerseAccessLevel::Private)) == TOptional<bool>(false));
	TestTrue(TEXT("Scoped read access leaves the default rule"), UEntityPrefab::IsPublicCookRoot(FVerseAccessSpecifier(EVerseAccessLevel::Scoped)) == TOptional<bool>());
	TestTrue(TEXT("Epic internal read access leaves the default rule"), UEntityPrefab::IsPublicCookRoot(FVerseAccessSpecifier(EVerseAccessLevel::EpicInternal)) == TOptional<bool>());
	TestTrue(TEXT("Unset read access leaves the default rule"), UEntityPrefab::IsPublicCookRoot(FVerseAccessSpecifier()) == TOptional<bool>());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityPrefabCookRootAssetRegistryTest, "System.Engine.EntityFramework.PrefabCookRoot.AssetRegistry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityPrefabCookRootAssetRegistryTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityPrefabCookRootTest;

	FTestPrefabs TestPrefabs;
	if (!TestPrefabs.Create(*this))
	{
		return false;
	}

	const UAssetManager& AssetManager = UAssetManager::Get();
	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	auto GetTagValue = [this, &AssetRegistry](FName PackageName)
	{
		TArray<FAssetData> PackageAssets;
		AssetRegistry.GetAssetsByPackageName(PackageName, PackageAssets, true /* bIncludeOnlyOnDiskAssets */);
		TestTrue(FString::Printf(TEXT("Asset registry contains package %s"), *PackageName.ToString()), PackageAssets.Num() > 0);
		FString TagValue;
		for (const FAssetData& AssetData : PackageAssets)
		{
			if (AssetData.GetTagValue(UAssetManager::GetPublicCookRootAssetTagName(), TagValue))
			{
				break;
			}
		}
		return TagValue;
	};

	TestEqual(TEXT("The public prefab records True on disk"), GetTagValue(TestPrefabs.PublicPackage), FString(TEXT("True")));
	TestEqual(TEXT("The internal prefab records False on disk"), GetTagValue(TestPrefabs.InternalPackage), FString(TEXT("False")));
	TestEqual(TEXT("The prefab with unset access records no tag"), GetTagValue(TestPrefabs.UnsetPackage), FString());

	TestTrue(TEXT("The public prefab is a public cook root"), AssetManager.IsPublicCookRootPackage(TestPrefabs.PublicPackage));
	TestFalse(TEXT("The internal prefab is not a public cook root"), AssetManager.IsPublicCookRootPackage(TestPrefabs.InternalPackage));
	TestFalse(TEXT("The prefab with unset access is not a public cook root"), AssetManager.IsPublicCookRootPackage(TestPrefabs.UnsetPackage));
	TestFalse(TEXT("A public prefab in a package that is not externally referenceable is not a public cook root"), AssetManager.IsPublicCookRootPackage(TestPrefabs.PrivatePackagePublicPackage));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityPrefabCookRootModifyDLCCookTest, "System.Engine.EntityFramework.PrefabCookRoot.ModifyDLCCook",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityPrefabCookRootModifyDLCCookTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityPrefabCookRootTest;

	const ITargetPlatform* TargetPlatform = FindAnyTargetPlatform();
	if (!TestNotNull(TEXT("A target platform exists"), TargetPlatform))
	{
		return false;
	}

	FTestPrefabs TestPrefabs;
	if (!TestPrefabs.Create(*this))
	{
		return false;
	}

	FTestCookInfo CookInfo(TargetPlatform, TestPluginName);
	UAssetManager& AssetManager = UAssetManager::Get();

	auto CheckDLCCook = [this, &AssetManager, &CookInfo, &TestPrefabs](const TCHAR* CaseLabel)
	{
		TMap<FName, UE::Cook::FPackageCookRule> PackageCookRules;
		// The engine rule is tested, whatever asset manager the project installs: a project override of ModifyDLCCook can follow its own DLC
		// cook rules, and a project tests those itself.
		AssetManager.UAssetManager::ModifyDLCCook(CookInfo, PackageCookRules);
		const TSet<FName> AddedPackages = GetPackagesAddedToCook(PackageCookRules);

		TestTrue(FString::Printf(TEXT("%s: ModifyDLCCook cooks the unreferenced public prefab"), CaseLabel), AddedPackages.Contains(TestPrefabs.PublicPackage));
		TestFalse(FString::Printf(TEXT("%s: ModifyDLCCook does not cook the unreferenced internal prefab"), CaseLabel), AddedPackages.Contains(TestPrefabs.InternalPackage));
		TestTrue(FString::Printf(TEXT("%s: ModifyDLCCook keeps cooking every other package of the plugin, such as a prefab with unset access"), CaseLabel), AddedPackages.Contains(TestPrefabs.UnsetPackage));
		TestTrue(FString::Printf(TEXT("%s: ModifyDLCCook keeps cooking a package that is not externally referenceable"), CaseLabel), AddedPackages.Contains(TestPrefabs.PrivatePackagePublicPackage));
	};

	CheckDLCCook(TEXT("Mounted DLC"));

	// Exercise the unmounted path where ModifyDLCCook registers the mount point and scans the DLC files on first encounter
	TestPrefabs.UnmountAndForgetAssets();
	CheckDLCCook(TEXT("Unmounted DLC"));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
