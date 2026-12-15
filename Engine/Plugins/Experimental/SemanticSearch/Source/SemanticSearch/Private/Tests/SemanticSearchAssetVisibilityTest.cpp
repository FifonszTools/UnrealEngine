// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetSearchCache.h"
#include "AssetVisibilityFilter.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "ContentBrowserDataSubsystem.h"
#include "CoreGlobals.h"
#include "Delegates/Delegate.h"
#include "HAL/FileManager.h"
#include "HybridSearchIndex.h"
#include "IAssetTools.h"
#include "IContentBrowserDataModule.h"
#include "IContentBrowserSingleton.h"
#include "ISemanticSearchModule.h"
#include "Misc/AssetAccessRestrictions.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestAliasDataSource.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "TextIndex/BM25Index.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"

namespace UE::SemanticSearch::Private::Tests
{
namespace AssetVisibilityTest
{
	/** Classes no real asset uses, so a deny entry on them hides nothing outside the test. */
	static const TCHAR* const HiddenClassPath = TEXT("/Script/SemanticSearchAssetVisibilityTest.HiddenClass");
	static const TCHAR* const ShownClassPath = TEXT("/Script/SemanticSearchAssetVisibilityTest.ShownClass");

	/** A synthetic asset in a mount point no real content uses. The filter only reads its names, class and package flags. */
	static FAssetData MakeAsset(const TCHAR* PackageName, uint32 PackageFlags = 0, const TCHAR* ClassPath = ShownClassPath)
	{
		return FAssetData(
			FName(PackageName),
			FName(*FPackageName::GetLongPackagePath(FString(PackageName))),
			FName(*FPackageName::GetShortName(PackageName)),
			FTopLevelAssetPath(ClassPath),
			FAssetDataTagMap(),
			TArrayView<const int32>(),
			PackageFlags);
	}

	/** The live permission lists the filter copies. The Content Browser lists can be null if it did not create them. */
	struct FLists
	{
		TSharedPtr<FPathPermissionList> Classes;
		TSharedPtr<FPathPermissionList> Folders;
		TSharedPtr<FPathPermissionList> ShowPrivateContent;
		TSharedPtr<FPathPermissionList> ShowEpicInternalContent;
	};

	static FLists GetLists()
	{
		IAssetTools& AssetTools = IAssetTools::Get();
		IContentBrowserSingleton& ContentBrowser = IContentBrowserSingleton::Get();
		FLists Lists;
		Lists.Classes = AssetTools.GetAssetClassPathPermissionList(EAssetClassAction::ViewAsset);
		Lists.Folders = AssetTools.GetFolderPermissionList();
		Lists.ShowPrivateContent = ContentBrowser.GetShowPrivateContentPermissionList();
		Lists.ShowEpicInternalContent = ContentBrowser.GetShowEpicInternalContentPermissionList();
		return Lists;
	}

	/** Returns true, after logging why, when the filter applies no rules here and the test should stop. */
	static bool SkipInCommandlet(FAutomationTestBase& Test)
	{
		if (IsRunningCommandlet())
		{
			Test.AddInfo(TEXT("Skipped: commandlets have no editor user, so the visibility filter applies no rules."));
			return true;
		}
		return false;
	}

	/** Whether the Content Browser shows the asset, the rules FAssetVisibilityFilter documents that it copies. */
	static bool IsVisibleInContentBrowser(const FAssetData& Asset)
	{
		return IAssetTools::Get().IsAssetVisible(Asset)
			&& IContentBrowserSingleton::Get().IsAssetAccessible(FIsAssetAccessibleParams(Asset));
	}

	/**
	 * Returns whether the module's current filter shows the asset, after checking that IsAssetVisible gives the same
	 * answer and that the answer matches the Content Browser's.
	 */
	static bool Query(FAutomationTestBase& Test, const TCHAR* What, const FAssetData& Asset)
	{
		const bool bVisible = ISemanticSearchModule::GetAssetVisibilityFilter()->IsVisible(Asset);
		Test.TestEqual(*FString::Printf(TEXT("IsAssetVisible agrees with the current filter for %s"), What),
			ISemanticSearchModule::IsAssetVisible(Asset), bVisible);
		Test.TestEqual(*FString::Printf(TEXT("The filter shows %s exactly when the Content Browser does"), What),
			bVisible, IsVisibleInContentBrowser(Asset));
		return bVisible;
	}

	/** Adds deny entries under a unique owner on one list, and unregisters that owner at the latest on destruction. */
	class FScopedDenyOwner : public FNoncopyable
	{
	public:
		FScopedDenyOwner(TSharedPtr<FPathPermissionList> InList, const TCHAR* InOwnerName)
			: List(MoveTemp(InList))
			, OwnerName(InOwnerName)
		{
		}

		~FScopedDenyOwner()
		{
			Release();
		}

		void Deny(const TCHAR* Item)
		{
			if (List)
			{
				List->AddDenyListItem(OwnerName, Item);
				bRegistered = true;
			}
		}

		/** Unregisters the owner now instead of at the end of the scope. */
		void Release()
		{
			if (List && bRegistered)
			{
				bRegistered = false;
				List->UnregisterOwner(OwnerName);
			}
		}

		bool IsOwnerRegistered() const
		{
			return List && List->GetOwnerNames().Contains(OwnerName);
		}

	private:
		TSharedPtr<FPathPermissionList> List;
		FName OwnerName;
		bool bRegistered = false;
	};

	/**
	 * Unregisters every owner of a live permission list for the scope, then puts its rules back exactly: entries,
	 * deny-all owners and enable-path-filter delegates, which UnregisterOwner drops and Append would not re-add.
	 * The list's current OnFilterChanged bindings are kept, and both changes broadcast it.
	 */
	template <typename ListType>
	class TScopedEmptyPermissionList : public FNoncopyable
	{
	public:
		explicit TScopedEmptyPermissionList(TSharedPtr<ListType> InList)
			: List(MoveTemp(InList))
		{
			if (List)
			{
				Snapshot = *List;
				List->UnregisterOwners(List->GetOwnerNames());
			}
		}

		~TScopedEmptyPermissionList()
		{
			if (List)
			{
				const FSimpleMulticastDelegate Bindings = List->OnFilterChanged();
				*List = Snapshot;
				List->OnFilterChanged() = Bindings;
				List->OnFilterChanged().Broadcast();
			}
		}

		bool HasFiltering() const
		{
			return List && List->HasFiltering();
		}

	private:
		TSharedPtr<ListType> List;
		ListType Snapshot;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityUnrestrictedTest,
	"System.SemanticSearch.AssetVisibility.UnrestrictedPassesEverything",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityUnrestrictedTest::RunTest(const FString& Parameters)
{
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	// The host's rules are removed for the scope, so the module captures the filter it would get with none registered.
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();
	const AssetVisibilityTest::TScopedEmptyPermissionList<FPathPermissionList> EmptyClasses(Lists.Classes);
	const AssetVisibilityTest::TScopedEmptyPermissionList<FNamePermissionList> EmptyPackages(IAssetTools::Get().GetAssetPermissionList());
	const AssetVisibilityTest::TScopedEmptyPermissionList<FPathPermissionList> EmptyFolders(Lists.Folders);
	const AssetVisibilityTest::TScopedEmptyPermissionList<FPathPermissionList> EmptyPrivateContent(Lists.ShowPrivateContent);
	const AssetVisibilityTest::TScopedEmptyPermissionList<FPathPermissionList> EmptyEpicInternalContent(Lists.ShowEpicInternalContent);
	if (EmptyClasses.HasFiltering() || EmptyPackages.HasFiltering() || EmptyFolders.HasFiltering()
		|| EmptyPrivateContent.HasFiltering() || EmptyEpicInternalContent.HasFiltering())
	{
		AddInfo(TEXT("Skipped: a permission list still filters without owners, so the unrestricted default cannot be observed."));
		return true;
	}

	const FAssetData PublicAsset = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/Unrestricted/PublicAsset"));
	const FAssetData PrivateAsset = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/Unrestricted/PrivateAsset"), PKG_NotExternallyReferenceable);
	const FAssetData EpicInternalAsset = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/Unrestricted/EpicInternalAsset"), PKG_AccessSpecifierEpicInternal);
	const FAssetData OtherClass = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/Unrestricted/OtherClassAsset"), 0, AssetVisibilityTest::HiddenClassPath);

	TestTrue(TEXT("Without rules a public asset is visible"), AssetVisibilityTest::Query(*this, TEXT("a public asset"), PublicAsset));
	TestTrue(TEXT("Without rules a private asset is visible"), AssetVisibilityTest::Query(*this, TEXT("a private asset"), PrivateAsset));
	TestTrue(TEXT("Without rules an Epic-internal asset is visible"),
		AssetVisibilityTest::Query(*this, TEXT("an Epic-internal asset"), EpicInternalAsset));
	TestTrue(TEXT("Without rules an asset of any class is visible"),
		AssetVisibilityTest::Query(*this, TEXT("an asset of another class"), OtherClass));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityClassDenyTest,
	"System.SemanticSearch.AssetVisibility.ClassDenyHides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityClassDenyTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const FAssetData Hidden = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/ClassDeny/HiddenClassAsset"), 0, AssetVisibilityTest::HiddenClassPath);
	const FAssetData HiddenPrivate = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/ClassDeny/HiddenClassPrivateAsset"), PKG_NotExternallyReferenceable,
		AssetVisibilityTest::HiddenClassPath);
	const FAssetData Shown = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/ClassDeny/ShownClassAsset"));
	const bool bHiddenBefore = AssetVisibilityTest::Query(*this, TEXT("the asset before its class is denied"), Hidden);
	const bool bShownBefore = AssetVisibilityTest::Query(*this, TEXT("an asset of another class before the deny"), Shown);

	AssetVisibilityTest::FScopedDenyOwner Owner(Lists.Classes, TEXT("SemanticSearchAssetVisibilityTest.ClassDeny"));
	Owner.Deny(AssetVisibilityTest::HiddenClassPath);

	TestFalse(TEXT("An asset whose class is denied is hidden"),
		AssetVisibilityTest::Query(*this, TEXT("an asset of a denied class"), Hidden));
	TestFalse(TEXT("A private asset whose class is denied is hidden"),
		AssetVisibilityTest::Query(*this, TEXT("a private asset of a denied class"), HiddenPrivate));
	TestEqual(TEXT("Assets of other classes keep their visibility"),
		AssetVisibilityTest::Query(*this, TEXT("an asset of another class"), Shown), bShownBefore);

	Owner.Release();
	TestFalse(TEXT("The test owner is unregistered from the class list"), Owner.IsOwnerRegistered());
	TestEqual(TEXT("Removing the deny entry restores the asset's visibility"),
		AssetVisibilityTest::Query(*this, TEXT("the asset after the deny is removed"), Hidden), bHiddenBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityPackageDenyTest,
	"System.SemanticSearch.AssetVisibility.PackageDenyHides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityPackageDenyTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const FAssetData Denied = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/PackageDeny/DeniedAsset"));
	const FAssetData Sibling = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/PackageDeny/SiblingAsset"));
	const bool bDeniedBefore = AssetVisibilityTest::Query(*this, TEXT("the package before it is denied"), Denied);
	const bool bSiblingBefore = AssetVisibilityTest::Query(*this, TEXT("a sibling package before the deny"), Sibling);

	const TSharedRef<FNamePermissionList>& PackageList = IAssetTools::Get().GetAssetPermissionList();
	const FName OwnerName(TEXT("SemanticSearchAssetVisibilityTest.PackageDeny"));
	ON_SCOPE_EXIT
	{
		IAssetTools::Get().GetAssetPermissionList()->UnregisterOwner(OwnerName);
	};
	if (!TestTrue(TEXT("The package deny entry is added"), PackageList->AddDenyListItem(OwnerName, Denied.PackageName)))
	{
		return false;
	}

	TestFalse(TEXT("A package denied by name is hidden"), AssetVisibilityTest::Query(*this, TEXT("a denied package"), Denied));
	TestEqual(TEXT("Other packages keep their visibility"),
		AssetVisibilityTest::Query(*this, TEXT("a sibling package"), Sibling), bSiblingBefore);

	PackageList->UnregisterOwner(OwnerName);
	TestEqual(TEXT("Removing the deny entry restores the package's visibility"),
		AssetVisibilityTest::Query(*this, TEXT("the package after the deny is removed"), Denied), bDeniedBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityFolderDenyTest,
	"System.SemanticSearch.AssetVisibility.FolderDenyHides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityFolderDenyTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const FAssetData InFolder = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/FolderDeny/Hidden/Asset"));
	const FAssetData InSubfolder = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/FolderDeny/Hidden/Sub/Asset"));
	const FAssetData PrivateInFolder = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/FolderDeny/Hidden/PrivateAsset"), PKG_NotExternallyReferenceable);
	const FAssetData Sibling = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/FolderDeny/HiddenSibling/Asset"));
	const FAssetData Elsewhere = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/FolderDeny/Shown/Asset"));
	const bool bInFolderBefore = AssetVisibilityTest::Query(*this, TEXT("the asset before its folder is denied"), InFolder);
	const bool bSiblingBefore = AssetVisibilityTest::Query(*this, TEXT("an asset in a sibling folder before the deny"), Sibling);
	const bool bElsewhereBefore = AssetVisibilityTest::Query(*this, TEXT("an asset in another folder before the deny"), Elsewhere);

	AssetVisibilityTest::FScopedDenyOwner Owner(Lists.Folders, TEXT("SemanticSearchAssetVisibilityTest.FolderDeny"));
	Owner.Deny(TEXT("/SemanticSearchAssetVisibilityTest/FolderDeny/Hidden"));

	TestFalse(TEXT("An asset in a denied folder is hidden"),
		AssetVisibilityTest::Query(*this, TEXT("an asset in a denied folder"), InFolder));
	TestFalse(TEXT("An asset below a denied folder is hidden"),
		AssetVisibilityTest::Query(*this, TEXT("an asset below a denied folder"), InSubfolder));
	TestFalse(TEXT("A private asset in a denied folder is hidden"),
		AssetVisibilityTest::Query(*this, TEXT("a private asset in a denied folder"), PrivateInFolder));
	TestEqual(TEXT("A folder whose name only starts with the denied folder's name keeps its visibility"),
		AssetVisibilityTest::Query(*this, TEXT("an asset in a sibling folder"), Sibling), bSiblingBefore);
	TestEqual(TEXT("Assets in other folders keep their visibility"),
		AssetVisibilityTest::Query(*this, TEXT("an asset in another folder"), Elsewhere), bElsewhereBefore);

	Owner.Release();
	TestFalse(TEXT("The test owner is unregistered from the folder list"), Owner.IsOwnerRegistered());
	TestEqual(TEXT("Removing the deny entry restores the asset's visibility"),
		AssetVisibilityTest::Query(*this, TEXT("the asset after the deny is removed"), InFolder), bInFolderBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityAliasTest,
	"System.SemanticSearch.AssetVisibility.AliasInVisibleFolderShows",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityAliasTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem();
	if (!TestNotNull(TEXT("The Content Browser data subsystem exists"), ContentBrowserData))
	{
		return false;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const TStrongObjectPtr<USemanticSearchTestAliasDataSource> AliasSource(NewObject<USemanticSearchTestAliasDataSource>(
		GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USemanticSearchTestAliasDataSource::StaticClass())));
	AliasSource->Initialize();
	ON_SCOPE_EXIT
	{
		// Unregistering also deactivates the source.
		AliasSource->Shutdown();
	};
	if (!TestTrue(TEXT("The test alias source activates"), ContentBrowserData->ActivateDataSource(AliasSource->GetFName())))
	{
		return false;
	}

	const FAssetData Hidden = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/Alias/Hidden/Asset"));
	const FAssetData InAliasFolder = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/Alias/Shown/Asset"));
	AssetVisibilityTest::FScopedDenyOwner Owner(Lists.Folders, TEXT("SemanticSearchAssetVisibilityTest.Alias"));
	Owner.Deny(TEXT("/SemanticSearchAssetVisibilityTest/Alias/Hidden"));
	if (!TestFalse(TEXT("An asset in a denied folder is hidden"), AssetVisibilityTest::Query(*this, TEXT("the asset before it has an alias"), Hidden)))
	{
		return false;
	}
	if (!AssetVisibilityTest::Query(*this, TEXT("an asset in the alias folder"), InAliasFolder))
	{
		AddInfo(TEXT("Skipped the alias checks: the host's rules hide the alias folder too."));
		return true;
	}

	AliasSource->SetAlias(Hidden.GetSoftObjectPath(), TEXT("/SemanticSearchAssetVisibilityTest/Alias/Shown/HiddenAlias"));
	TestTrue(TEXT("An asset in a denied folder is visible through an alias in a visible folder"),
		AssetVisibilityTest::Query(*this, TEXT("the asset with an alias in a visible folder"), Hidden));

	AliasSource->SetAlias(Hidden.GetSoftObjectPath(), TEXT("/SemanticSearchAssetVisibilityTest/Alias/Hidden/Sub/HiddenAlias"));
	TestFalse(TEXT("An alias in a denied folder does not make the asset visible"),
		AssetVisibilityTest::Query(*this, TEXT("the asset with an alias in a denied folder"), Hidden));

	AliasSource->ClearAliases();
	TestFalse(TEXT("Removing the alias hides the asset again"), AssetVisibilityTest::Query(*this, TEXT("the asset after its alias is removed"), Hidden));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityPrivateContentDenyTest,
	"System.SemanticSearch.AssetVisibility.PrivateContentDenyHidesOnlyPrivateAssets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityPrivateContentDenyTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();
	if (!TestNotNull(TEXT("The Content Browser has a private content list"), Lists.ShowPrivateContent.Get()))
	{
		return false;
	}

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const FAssetData PrivateHidden = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/PrivateDeny/Hidden/PrivateAsset"), PKG_NotExternallyReferenceable);
	const FAssetData PublicHidden = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/PrivateDeny/Hidden/PublicAsset"));
	const FAssetData EpicInternalHidden = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/PrivateDeny/Hidden/EpicInternalAsset"), PKG_AccessSpecifierEpicInternal);
	const FAssetData PrivateElsewhere = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/PrivateDeny/Shown/PrivateAsset"), PKG_NotExternallyReferenceable);
	TestTrue(TEXT("PKG_NotExternallyReferenceable marks the fixture asset private"),
		PrivateHidden.GetAssetAccessSpecifier() == EAssetAccessSpecifier::Private);
	const bool bPublicIsPublic = PublicHidden.GetAssetAccessSpecifier() == EAssetAccessSpecifier::Public;

	const bool bPrivateBefore = AssetVisibilityTest::Query(*this, TEXT("the private asset before the deny"), PrivateHidden);
	const bool bPublicBefore = AssetVisibilityTest::Query(*this, TEXT("a public asset before the deny"), PublicHidden);
	const bool bPrivateElsewhereBefore = AssetVisibilityTest::Query(*this, TEXT("a private asset elsewhere before the deny"), PrivateElsewhere);

	AssetVisibilityTest::FScopedDenyOwner Owner(Lists.ShowPrivateContent, TEXT("SemanticSearchAssetVisibilityTest.PrivateContentDeny"));
	Owner.Deny(TEXT("/SemanticSearchAssetVisibilityTest/PrivateDeny/Hidden"));

	TestFalse(TEXT("A private asset under a path denied private content is hidden"),
		AssetVisibilityTest::Query(*this, TEXT("a private asset under the denied path"), PrivateHidden));
	const bool bPublicAfter = AssetVisibilityTest::Query(*this, TEXT("a public asset under the denied path"), PublicHidden);
	if (bPublicIsPublic)
	{
		TestEqual(TEXT("A public asset under a path denied private content keeps its visibility"), bPublicAfter, bPublicBefore);
	}
	TestEqual(TEXT("Private assets under other paths keep their visibility"),
		AssetVisibilityTest::Query(*this, TEXT("a private asset under another path"), PrivateElsewhere), bPrivateElsewhereBefore);
	// Epic-internal assets follow both content lists; Query checks the filter agrees with the Content Browser.
	AssetVisibilityTest::Query(*this, TEXT("an Epic-internal asset under the denied path"), EpicInternalHidden);

	Owner.Release();
	TestFalse(TEXT("The test owner is unregistered from the private content list"), Owner.IsOwnerRegistered());
	TestEqual(TEXT("Removing the deny entry restores the private asset's visibility"),
		AssetVisibilityTest::Query(*this, TEXT("the private asset after the deny is removed"), PrivateHidden), bPrivateBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityEpicInternalDenyTest,
	"System.SemanticSearch.AssetVisibility.EpicInternalDenyHidesOnlyEpicInternalAssets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityEpicInternalDenyTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();
	if (!TestNotNull(TEXT("The Content Browser has a private content list"), Lists.ShowPrivateContent.Get())
		|| !TestNotNull(TEXT("The Content Browser has an Epic-internal content list"), Lists.ShowEpicInternalContent.Get()))
	{
		return false;
	}

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const FAssetData EpicInternalHidden = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalDeny/Hidden/EpicInternalAsset"), PKG_AccessSpecifierEpicInternal);
	const FAssetData EpicInternalElsewhere = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalDeny/Shown/EpicInternalAsset"), PKG_AccessSpecifierEpicInternal);
	const FAssetData PublicHidden = AssetVisibilityTest::MakeAsset(TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalDeny/Hidden/PublicAsset"));
	const FAssetData PrivateHidden = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalDeny/Hidden/PrivateAsset"), PKG_NotExternallyReferenceable);
	TestTrue(TEXT("PKG_AccessSpecifierEpicInternal marks the fixture asset Epic-internal"),
		EpicInternalHidden.GetAssetAccessSpecifier() == EAssetAccessSpecifier::EpicInternal);
	const bool bPublicIsPublic = PublicHidden.GetAssetAccessSpecifier() == EAssetAccessSpecifier::Public;

	const bool bEpicInternalBefore = AssetVisibilityTest::Query(*this, TEXT("the Epic-internal asset before the deny"), EpicInternalHidden);
	const bool bElsewhereBefore = AssetVisibilityTest::Query(*this, TEXT("an Epic-internal asset elsewhere before the deny"), EpicInternalElsewhere);
	const bool bPublicBefore = AssetVisibilityTest::Query(*this, TEXT("a public asset before the deny"), PublicHidden);
	const bool bPrivateBefore = AssetVisibilityTest::Query(*this, TEXT("a private asset before the deny"), PrivateHidden);

	AssetVisibilityTest::FScopedDenyOwner Owner(Lists.ShowEpicInternalContent, TEXT("SemanticSearchAssetVisibilityTest.EpicInternalDeny"));
	Owner.Deny(TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalDeny/Hidden"));

	const bool bEpicInternalAfter = AssetVisibilityTest::Query(*this, TEXT("an Epic-internal asset under the denied path"), EpicInternalHidden);
	// A private content list with rules can show Epic-internal content too, so only assert hiding when it has none.
	if (!Lists.ShowPrivateContent->HasFiltering())
	{
		TestFalse(TEXT("An Epic-internal asset under a path denied Epic-internal content is hidden"), bEpicInternalAfter);
	}
	TestEqual(TEXT("Epic-internal assets under other paths keep their visibility"),
		AssetVisibilityTest::Query(*this, TEXT("an Epic-internal asset under another path"), EpicInternalElsewhere), bElsewhereBefore);
	const bool bPublicAfter = AssetVisibilityTest::Query(*this, TEXT("a public asset under the denied path"), PublicHidden);
	if (bPublicIsPublic)
	{
		TestEqual(TEXT("A public asset under a path denied Epic-internal content keeps its visibility"), bPublicAfter, bPublicBefore);
	}
	TestEqual(TEXT("A private asset follows only the private content list"),
		AssetVisibilityTest::Query(*this, TEXT("a private asset under the denied path"), PrivateHidden), bPrivateBefore);

	Owner.Release();
	TestFalse(TEXT("The test owner is unregistered from the Epic-internal content list"), Owner.IsOwnerRegistered());
	TestEqual(TEXT("Removing the deny entry restores the Epic-internal asset's visibility"),
		AssetVisibilityTest::Query(*this, TEXT("the Epic-internal asset after the deny is removed"), EpicInternalHidden), bEpicInternalBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityEpicInternalFollowsPrivateTest,
	"System.SemanticSearch.AssetVisibility.EpicInternalShownByPrivateContentList",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityEpicInternalFollowsPrivateTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();
	if (!TestNotNull(TEXT("The Content Browser has a private content list"), Lists.ShowPrivateContent.Get())
		|| !TestNotNull(TEXT("The Content Browser has an Epic-internal content list"), Lists.ShowEpicInternalContent.Get()))
	{
		return false;
	}
	const bool bPrivateListHadRules = Lists.ShowPrivateContent->HasFiltering();

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const FAssetData EpicInternalAsset = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalFollowsPrivate/Asset/EpicInternalAsset"), PKG_AccessSpecifierEpicInternal);
	const bool bBefore = AssetVisibilityTest::Query(*this, TEXT("the Epic-internal asset before the deny entries"), EpicInternalAsset);

	// Deny the asset's path on the Epic-internal list, and give the private content list a rule that does not cover it.
	AssetVisibilityTest::FScopedDenyOwner EpicInternalOwner(Lists.ShowEpicInternalContent,
		TEXT("SemanticSearchAssetVisibilityTest.EpicInternalFollowsPrivate.EpicInternal"));
	AssetVisibilityTest::FScopedDenyOwner PrivateOwner(Lists.ShowPrivateContent,
		TEXT("SemanticSearchAssetVisibilityTest.EpicInternalFollowsPrivate.Private"));
	EpicInternalOwner.Deny(TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalFollowsPrivate/Asset"));
	PrivateOwner.Deny(TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalFollowsPrivate/Other"));

	const bool bShownByPrivateList = AssetVisibilityTest::Query(*this, TEXT("an Epic-internal asset the private content list allows"), EpicInternalAsset);
	// Only observable when no other rule of the host, such as a folder rule, already hides the asset.
	if (!bPrivateListHadRules && bBefore)
	{
		TestTrue(TEXT("An Epic-internal asset the private content list allows stays visible when the Epic-internal list denies it"),
			bShownByPrivateList);
	}
	else
	{
		AddInfo(TEXT("Skipped the private content list check: the host's rules already apply to this asset."));
	}

	PrivateOwner.Deny(TEXT("/SemanticSearchAssetVisibilityTest/EpicInternalFollowsPrivate/Asset"));
	TestFalse(TEXT("An Epic-internal asset denied by both content lists is hidden"),
		AssetVisibilityTest::Query(*this, TEXT("an Epic-internal asset both lists deny"), EpicInternalAsset));

	PrivateOwner.Release();
	EpicInternalOwner.Release();
	TestFalse(TEXT("The test owner is unregistered from the private content list"), PrivateOwner.IsOwnerRegistered());
	TestFalse(TEXT("The test owner is unregistered from the Epic-internal content list"), EpicInternalOwner.IsOwnerRegistered());
	TestEqual(TEXT("Removing the deny entries restores the asset's visibility"),
		AssetVisibilityTest::Query(*this, TEXT("the Epic-internal asset after the deny entries are removed"), EpicInternalAsset), bBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilitySnapshotTest,
	"System.SemanticSearch.AssetVisibility.CapturedFilterIsSnapshot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilitySnapshotTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}

	const FAssetData Asset = AssetVisibilityTest::MakeAsset(
		TEXT("/SemanticSearchAssetVisibilityTest/Snapshot/Asset"), 0, AssetVisibilityTest::HiddenClassPath);
	const TSharedRef<const FAssetVisibilityFilter> Before = ISemanticSearchModule::GetAssetVisibilityFilter();
	const bool bBefore = Before->IsVisible(Asset);
	TestTrue(TEXT("While the rules are unchanged the module returns the same copy"),
		&ISemanticSearchModule::GetAssetVisibilityFilter().Get() == &Before.Get());

	AssetVisibilityTest::FScopedDenyOwner Owner(Lists.Classes, TEXT("SemanticSearchAssetVisibilityTest.Snapshot"));
	Owner.Deny(AssetVisibilityTest::HiddenClassPath);

	const TSharedRef<const FAssetVisibilityFilter> During = ISemanticSearchModule::GetAssetVisibilityFilter();
	TestTrue(TEXT("A rule change makes the module capture a new copy"), &During.Get() != &Before.Get());
	TestFalse(TEXT("The new copy applies the new deny entry"), During->IsVisible(Asset));
	TestEqual(TEXT("A copy captured before the change keeps the rules it copied"), Before->IsVisible(Asset), bBefore);

	Owner.Release();
	TestFalse(TEXT("The test owner is unregistered from the class list"), Owner.IsOwnerRegistered());
	TestFalse(TEXT("A copy captured during the change keeps hiding the asset after the entry is removed"), During->IsVisible(Asset));
	const TSharedRef<const FAssetVisibilityFilter> After = ISemanticSearchModule::GetAssetVisibilityFilter();
	TestTrue(TEXT("Removing the entry makes the module capture another copy"), &After.Get() != &During.Get());
	TestEqual(TEXT("The copy captured after the entry is removed shows the asset as before"), After->IsVisible(Asset), bBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchAssetVisibilityDuplicateRecordTest,
	"System.SemanticSearch.AssetVisibility.GrantRestoresAssetCachedInBaseAndProject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchAssetVisibilityDuplicateRecordTest::RunTest(const FString& Parameters)
{
	if (AssetVisibilityTest::SkipInCommandlet(*this))
	{
		return true;
	}
	const AssetVisibilityTest::FLists Lists = AssetVisibilityTest::GetLists();
	if (!TestNotNull(TEXT("The Content Browser has a private content list"), Lists.ShowPrivateContent.Get()))
	{
		return false;
	}
	const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
	{
		return false;
	}
	if (SkipIfAssetsHidden(*this, {Cube}))
	{
		return true;
	}
	const TOptional<FAssetPackageData> CubePackage = IAssetRegistry::GetChecked().GetAssetPackageDataCopy(Cube.PackageName);
	if (!TestTrue(TEXT("The fixture package has a saved version"), CubePackage && !CubePackage->GetPackageSavedHash().IsZero()))
	{
		return false;
	}

	const FString ProjectPath = FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / (FGuid::NewGuid().ToString() + TEXT(".cache"));
	// Deleted after the fixture, whose teardown waits for the index to release the file.
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*ProjectPath);
	};
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	FHybridSearchIndex& Index = Fixture.GetIndex();

	// The deny entry hides the cube only once its metadata is marked private, as access metadata updates do.
	AssetVisibilityTest::FScopedDenyOwner Owner(Lists.ShowPrivateContent, TEXT("SemanticSearchAssetVisibilityTest.DuplicateRecord"));
	Owner.Deny(*Cube.PackageName.ToString());
	FAssetData PrivateCube = Cube;
	PrivateCube.PackageFlags |= PKG_NotExternallyReferenceable;
	const TSharedRef<const FAssetVisibilityFilter> Filter = ISemanticSearchModule::GetAssetVisibilityFilter();
	if (!TestTrue(TEXT("The deny entry hides only the private cube"), Filter->IsVisible(Cube) && !Filter->IsVisible(PrivateCube)))
	{
		return false;
	}
	Index.SetAssetVisibilityFilter(Filter);

	Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("duplicate cube"));
	if (!TestTrue(TEXT("The base cache record becomes resident"), Fixture.WaitForVectorCount(1)))
	{
		return false;
	}

	// A project cache that also holds the cube, as when the base cache indexed it before the project owned its root.
	{
		FAssetSearchCachePolicy Policy;
		Policy.IndexType = static_cast<uint8>(ESemanticSearchIndexType::Flat);
		Policy.Dimension = Fixture.GetDimension();
		Policy.VectorBytes = Fixture.GetDimension() * sizeof(float);
		FAssetSearchCache Cache;
		Cache.Create(ProjectPath, Policy);
		const float Vector[] = {1.0f, 0.0f};
		FAssetSearchCacheRecord Record;
		Record.ID = GetAssetIndexID(Cube);
		Record.AssetPath = Cube.GetObjectPathString();
		Record.PackageHash = CubePackage->GetPackageSavedHash();
		Record.Vector.Append(reinterpret_cast<const uint8*>(Vector), sizeof(Vector));
		Record.Text = FBM25Index::BuildDocument(Record.AssetPath, TEXT("duplicate cube"), {});
		if (!TestTrue(TEXT("Save the project cache fixture"), Cache.Put(Record) && Cache.Save(ProjectPath)))
		{
			return false;
		}
	}
	ISemanticSearchModule& Module = ISemanticSearchModule::Get();
	ON_SCOPE_EXIT
	{
		Module.UnmountProjectCache(ProjectPath);
		Fixture.Flush();
	};
	const TArray<FString> Roots = {TEXT("/Engine/BasicShapes")};
	Module.MountProjectCache(ProjectPath, Roots);
	if (!TestTrue(TEXT("The mount and its visibility refresh complete"), Fixture.Flush() && PumpGameThreadUntil([&Index]()
		{
			const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
			return !Stats.bIsLoading && Stats.VectorCount == 1;
		})))
	{
		return false;
	}

	Index.UpdateAssetMetadata({PrivateCube});
	TestTrue(TEXT("Revoking access evicts the cube"), Fixture.WaitForVectorCount(0));
	// A search submitted after the update waits for it, so the grant has been applied when the results arrive.
	Index.UpdateAssetMetadata({Cube});
	const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(TEXT("duplicate cube"), {1.0f, 0.0f}, 2);
	TestTrue(TEXT("The cube is found once after access is granted again"),
		Results && Results->Num() == 1 && (*Results)[0].ID == GetAssetIndexID(Cube));
	return true;
}
}

#endif // WITH_DEV_AUTOMATION_TESTS
