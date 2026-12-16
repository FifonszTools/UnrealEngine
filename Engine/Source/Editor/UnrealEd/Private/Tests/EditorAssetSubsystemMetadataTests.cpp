// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
#include "Curves/CurveFloat.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Factories/BlueprintFactory.h"
#include "GameFramework/Actor.h"
#include "Misc/PackageName.h"
#include "Misc/RedirectCollector.h"
#include "Misc/ScopeExit.h"
#include "PackageTools.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "Tests/TestAssetSandbox.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"

namespace UE::EditorAssetSubsystem::Tests
{
	namespace
	{
		UCurveFloat* CreateCurveAsset(const FString& PackageName)
		{
			UPackage* Package = CreatePackage(*PackageName);
			UCurveFloat* Curve = NewObject<UCurveFloat>(
				Package, *FPackageName::GetShortName(PackageName), RF_Public | RF_Standalone);
			FAssetRegistryModule::AssetCreated(Curve);
			Package->MarkPackageDirty();
			return Curve;
		}

		UBlueprint* CreateActorBlueprintAsset(const FString& PackageName)
		{
			UPackage* Package = CreatePackage(*PackageName);
			UBlueprintFactory* Factory = NewObject<UBlueprintFactory>();
			Factory->ParentClass = AActor::StaticClass();
			UBlueprint* Blueprint = Cast<UBlueprint>(Factory->FactoryCreateNew(
				UBlueprint::StaticClass(),
				Package,
				*FPackageName::GetShortName(PackageName),
				RF_Public | RF_Standalone,
				nullptr,
				GWarn));
			if (Blueprint)
			{
				FAssetRegistryModule::AssetCreated(Blueprint);
				Package->MarkPackageDirty();
			}
			return Blueprint;
		}

		FSoftObjectPath MakeTopLevelObjectPath(const FString& PackageName)
		{
			return FSoftObjectPath(FTopLevelAssetPath(FName(*PackageName), FName(*FPackageName::GetShortName(PackageName))));
		}

		void UnloadPackageAndGC(UPackage* Package)
		{
			if (Package)
			{
				UPackageTools::FUnloadPackageParams UnloadParams({ Package });
				UnloadParams.bUnloadDirtyPackages = true;
				UnloadParams.bResetTransBuffer = false;
				UPackageTools::UnloadPackages(UnloadParams);
			}
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		}
	}

	// Regression test for UE-422235:
	// A metadata tag set via EditorAssetSubsystem::SetMetadataTag must survive save and reload
	// when the asset is created at a package path that another asset was renamed away from in the same session.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMetadataTagPreservedOnReusedPathAfterRenameTest,
		"System.Editor.UnrealEd.EditorAssetSubsystem.MetadataTagPreservedOnReusedPathAfterRename",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FMetadataTagPreservedOnReusedPathAfterRenameTest::RunTest(const FString& Parameters)
	{
		UEditorAssetSubsystem* EditorAssetSubsystem = GEditor ? GEditor->GetEditorSubsystem<UEditorAssetSubsystem>() : nullptr;
		UTEST_NOT_NULL(TEXT("EditorAssetSubsystem should be available"), EditorAssetSubsystem);

		FTestAssetSandbox Sandbox(TEXT("MetadataTagReusePath"));
		IAssetRegistry::GetChecked().WaitForCompletion();
		const FString PathA = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("Asset_A"));
		const FString PathB = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("Asset_B"));
		const FSoftObjectPath ObjectPathA = MakeTopLevelObjectPath(PathA);
		const FSoftObjectPath ObjectPathB = MakeTopLevelObjectPath(PathB);
		ON_SCOPE_EXIT
		{
			GRedirectCollector.RemoveAssetPathRedirection(ObjectPathA);
			GRedirectCollector.RemoveAssetPathRedirection(ObjectPathB);
		};

		const FName TagName(TEXT("ReproTag"));
		const FString ExpectedTagValue(TEXT("newtag"));

		// 1. Create Asset_A and save it.
		UCurveFloat* OriginalAsset = CreateCurveAsset(PathA);
		UTEST_NOT_NULL(TEXT("Original Asset_A created"), OriginalAsset);
		UTEST_TRUE(TEXT("Original Asset_A saved"), EditorAssetSubsystem->SaveLoadedAsset(OriginalAsset, /*bOnlyIfIsDirty*/ false));

		// 2. Rename Asset_A -> Asset_B (no referencers, so no redirector is left behind).
		UTEST_TRUE(TEXT("Rename Asset_A to Asset_B succeeded"), EditorAssetSubsystem->RenameAsset(PathA, PathB));

		// 3. Create a new asset at the reused path Asset_A; AssetCreated must clear any stale redirector before save.
		UCurveFloat* ReusedAsset = CreateCurveAsset(PathA);
		UTEST_NOT_NULL(TEXT("New Asset_A created at reused path"), ReusedAsset);
		TestTrue(
			TEXT("AssetCreated clears stale redirection in GRedirectCollector before first save"),
			GRedirectCollector.GetAssetPathRedirection(ObjectPathA).IsNull());
		UTEST_TRUE(TEXT("New Asset_A saved"), EditorAssetSubsystem->SaveLoadedAsset(ReusedAsset, /*bOnlyIfIsDirty*/ false));

		// 4. Set metadata tag and verify before save.
		EditorAssetSubsystem->SetMetadataTag(ReusedAsset, TagName, ExpectedTagValue);
		UTEST_EQUAL(TEXT("Metadata tag readable right after SetMetadataTag"),
			EditorAssetSubsystem->GetMetadataTag(ReusedAsset, TagName), ExpectedTagValue);

		// 5. Save and verify metadata tag is still readable in memory (no in-place TMap key corruption).
		UTEST_TRUE(TEXT("Reused Asset_A saved after setting metadata tag"),
			EditorAssetSubsystem->SaveLoadedAsset(ReusedAsset, /*bOnlyIfIsDirty*/ false));
		UTEST_EQUAL(TEXT("Metadata tag readable immediately after save"),
			EditorAssetSubsystem->GetMetadataTag(ReusedAsset, TagName), ExpectedTagValue);

		// 6. Unload and reload the package from disk, then verify metadata tag persisted under the right object.
		UnloadPackageAndGC(ReusedAsset->GetPackage());

		UObject* ReloadedAsset = EditorAssetSubsystem->LoadAsset(PathA);
		UTEST_NOT_NULL(TEXT("Reloaded Asset_A loaded from disk"), ReloadedAsset);
		UTEST_EQUAL(TEXT("Metadata tag readable after reload from disk"),
			EditorAssetSubsystem->GetMetadataTag(ReloadedAsset, TagName), ExpectedTagValue);

		return true;
	}

	// Renaming A -> B and then renaming another asset C -> A must clear A's stale redirect in AssetRenamed
	// so C's redirect does not chain C -> A -> B and A's metadata is not saved under B.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMetadataTagPreservedWhenRenamingAnotherAssetOntoReusedPathTest,
		"System.Editor.UnrealEd.EditorAssetSubsystem.MetadataTagPreservedWhenRenamingAnotherAssetOntoReusedPath",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FMetadataTagPreservedWhenRenamingAnotherAssetOntoReusedPathTest::RunTest(const FString& Parameters)
	{
		UEditorAssetSubsystem* EditorAssetSubsystem = GEditor ? GEditor->GetEditorSubsystem<UEditorAssetSubsystem>() : nullptr;
		UTEST_NOT_NULL(TEXT("EditorAssetSubsystem should be available"), EditorAssetSubsystem);

		FTestAssetSandbox Sandbox(TEXT("MetadataTagRenameOntoReusedPath"));
		IAssetRegistry::GetChecked().WaitForCompletion();
		const FString PathA = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("Asset_A"));
		const FString PathB = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("Asset_B"));
		const FString PathC = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("Asset_C"));
		const FSoftObjectPath ObjectPathA = MakeTopLevelObjectPath(PathA);
		const FSoftObjectPath ObjectPathB = MakeTopLevelObjectPath(PathB);
		const FSoftObjectPath ObjectPathC = MakeTopLevelObjectPath(PathC);
		ON_SCOPE_EXIT
		{
			GRedirectCollector.RemoveAssetPathRedirection(ObjectPathA);
			GRedirectCollector.RemoveAssetPathRedirection(ObjectPathB);
			GRedirectCollector.RemoveAssetPathRedirection(ObjectPathC);
		};

		const FName TagName(TEXT("RenameOntoTag"));
		const FString ExpectedTagValue(TEXT("fromC"));

		// 1. Create and save Asset_A and Asset_C (with metadata on Asset_C).
		UCurveFloat* AssetA = CreateCurveAsset(PathA);
		UTEST_NOT_NULL(TEXT("Asset_A created"), AssetA);
		UTEST_TRUE(TEXT("Asset_A saved"), EditorAssetSubsystem->SaveLoadedAsset(AssetA, /*bOnlyIfIsDirty*/ false));

		UCurveFloat* AssetC = CreateCurveAsset(PathC);
		UTEST_NOT_NULL(TEXT("Asset_C created"), AssetC);
		EditorAssetSubsystem->SetMetadataTag(AssetC, TagName, ExpectedTagValue);
		UTEST_TRUE(TEXT("Asset_C saved"), EditorAssetSubsystem->SaveLoadedAsset(AssetC, /*bOnlyIfIsDirty*/ false));

		// 2. Rename Asset_A -> Asset_B, then rename Asset_C -> Asset_A.
		UTEST_TRUE(TEXT("Rename Asset_A to Asset_B succeeded"), EditorAssetSubsystem->RenameAsset(PathA, PathB));
		UTEST_TRUE(TEXT("Rename Asset_C to Asset_A succeeded"), EditorAssetSubsystem->RenameAsset(PathC, PathA));

		// AssetRenamed must have cleared PathA's stale redirect before saving and before adding C -> A.
		TestTrue(
			TEXT("No stale redirection remains for reused PathA after Rename(C, A)"),
			GRedirectCollector.GetAssetPathRedirection(ObjectPathA).IsNull());
		UTEST_EQUAL(
			TEXT("PathC redirects to PathA and did not chain to PathB"),
			GRedirectCollector.GetAssetPathRedirection(ObjectPathC),
			ObjectPathA);

		// 3. Verify metadata tag survived the rename+save in memory and after reload from disk.
		UTEST_EQUAL(TEXT("Metadata tag readable on Asset_C after rename to PathA"),
			EditorAssetSubsystem->GetMetadataTag(AssetC, TagName), ExpectedTagValue);

		UnloadPackageAndGC(AssetC->GetPackage());

		UObject* ReloadedAsset = EditorAssetSubsystem->LoadAsset(PathA);
		UTEST_NOT_NULL(TEXT("Reloaded asset at PathA loaded from disk"), ReloadedAsset);
		UTEST_EQUAL(TEXT("Metadata tag readable after reload from disk"),
			EditorAssetSubsystem->GetMetadataTag(ReloadedAsset, TagName), ExpectedTagValue);

		return true;
	}

	// Blueprint renames register _C and Default__*_C redirections in GRedirectCollector in addition to the
	// Blueprint asset path. Reusing a Blueprint path must clear all three so GeneratedClass metadata survives save.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FBlueprintMetadataTagPreservedOnReusedPathAfterRenameTest,
		"System.Editor.UnrealEd.EditorAssetSubsystem.BlueprintMetadataTagPreservedOnReusedPathAfterRename",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FBlueprintMetadataTagPreservedOnReusedPathAfterRenameTest::RunTest(const FString& Parameters)
	{
		UEditorAssetSubsystem* EditorAssetSubsystem = GEditor ? GEditor->GetEditorSubsystem<UEditorAssetSubsystem>() : nullptr;
		UTEST_NOT_NULL(TEXT("EditorAssetSubsystem should be available"), EditorAssetSubsystem);

		FTestAssetSandbox Sandbox(TEXT("BlueprintMetadataReusePath"));
		IAssetRegistry::GetChecked().WaitForCompletion();
		const FString PathA = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("BP_A"));
		const FString PathB = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("BP_B"));
		const FString ShortNameA = FPackageName::GetShortName(PathA);
		const FSoftObjectPath ObjectPathA = MakeTopLevelObjectPath(PathA);
		const FSoftObjectPath ClassPathA(FTopLevelAssetPath(FName(*PathA), FName(*(ShortNameA + TEXT("_C")))));
		const FSoftObjectPath DefaultPathA(FTopLevelAssetPath(FName(*PathA), FName(*(TEXT("Default__") + ShortNameA + TEXT("_C")))));
		ON_SCOPE_EXIT
		{
			GRedirectCollector.RemoveAssetPathRedirection(ObjectPathA);
			GRedirectCollector.RemoveAssetPathRedirection(ClassPathA);
			GRedirectCollector.RemoveAssetPathRedirection(DefaultPathA);
		};

		const FName AssetTagName(TEXT("BPTag"));
		const FString ExpectedAssetTagValue(TEXT("bpval"));
		const FName ClassTagName(TEXT("BPClassTag"));
		const FString ExpectedClassTagValue(TEXT("bpclassval"));

		// 1. Create BP_A, save, and rename BP_A -> BP_B.
		UBlueprint* OriginalBP = CreateActorBlueprintAsset(PathA);
		UTEST_NOT_NULL(TEXT("Original BP_A created"), OriginalBP);
		UTEST_TRUE(TEXT("Original BP_A saved"), EditorAssetSubsystem->SaveLoadedAsset(OriginalBP, /*bOnlyIfIsDirty*/ false));
		UTEST_TRUE(TEXT("Rename BP_A to BP_B succeeded"), EditorAssetSubsystem->RenameAsset(PathA, PathB));

		// 2. Recreate BP_A at the reused path; all three redirects (asset, _C, Default__*_C) must be cleared.
		UBlueprint* ReusedBP = CreateActorBlueprintAsset(PathA);
		UTEST_NOT_NULL(TEXT("New BP_A created at reused path"), ReusedBP);
		UTEST_NOT_NULL(TEXT("New BP_A has GeneratedClass"), ReusedBP->GeneratedClass.Get());
		TestTrue(TEXT("No stale Blueprint asset redirection remains"), GRedirectCollector.GetAssetPathRedirection(ObjectPathA).IsNull());
		TestTrue(TEXT("No stale Blueprint _C redirection remains"), GRedirectCollector.GetAssetPathRedirection(ClassPathA).IsNull());
		TestTrue(TEXT("No stale Blueprint Default__*_C redirection remains"), GRedirectCollector.GetAssetPathRedirection(DefaultPathA).IsNull());

		// 3. Set metadata tags on both the Blueprint and its GeneratedClass, save, and reload.
		EditorAssetSubsystem->SetMetadataTag(ReusedBP, AssetTagName, ExpectedAssetTagValue);
		EditorAssetSubsystem->SetMetadataTag(ReusedBP->GeneratedClass, ClassTagName, ExpectedClassTagValue);
		UTEST_TRUE(TEXT("Reused BP_A saved"), EditorAssetSubsystem->SaveLoadedAsset(ReusedBP, /*bOnlyIfIsDirty*/ false));

		UTEST_EQUAL(TEXT("Blueprint metadata tag readable after save"),
			EditorAssetSubsystem->GetMetadataTag(ReusedBP, AssetTagName), ExpectedAssetTagValue);
		UTEST_EQUAL(TEXT("Blueprint GeneratedClass metadata tag readable after save"),
			EditorAssetSubsystem->GetMetadataTag(ReusedBP->GeneratedClass, ClassTagName), ExpectedClassTagValue);

		UnloadPackageAndGC(ReusedBP->GetPackage());

		UBlueprint* ReloadedBP = Cast<UBlueprint>(EditorAssetSubsystem->LoadAsset(PathA));
		UTEST_NOT_NULL(TEXT("Reloaded BP_A loaded from disk"), ReloadedBP);
		UTEST_NOT_NULL(TEXT("Reloaded BP_A has GeneratedClass"), ReloadedBP->GeneratedClass.Get());
		UTEST_EQUAL(TEXT("Blueprint metadata tag readable after reload"),
			EditorAssetSubsystem->GetMetadataTag(ReloadedBP, AssetTagName), ExpectedAssetTagValue);
		UTEST_EQUAL(TEXT("Blueprint GeneratedClass metadata tag readable after reload"),
			EditorAssetSubsystem->GetMetadataTag(ReloadedBP->GeneratedClass, ClassTagName), ExpectedClassTagValue);

		return true;
	}

	// Saving a package while a redirection exists in GRedirectCollector must never mutate FMetaData::ObjectMetaDataMap
	// keys in place (which would corrupt the TMap hash table).
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FSaveMetaDataDoesNotCorruptMapOnRedirectTest,
		"System.Editor.UnrealEd.EditorAssetSubsystem.SaveMetaDataDoesNotCorruptMapOnRedirect",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSaveMetaDataDoesNotCorruptMapOnRedirectTest::RunTest(const FString& Parameters)
	{
		UEditorAssetSubsystem* EditorAssetSubsystem = GEditor ? GEditor->GetEditorSubsystem<UEditorAssetSubsystem>() : nullptr;
		UTEST_NOT_NULL(TEXT("EditorAssetSubsystem should be available"), EditorAssetSubsystem);

		FTestAssetSandbox Sandbox(TEXT("MetadataMapCorruption"));
		IAssetRegistry::GetChecked().WaitForCompletion();
		const FString PathC = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("Asset_C"));
		const FString PathD = Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("Asset_D"));
		const FName TagName(TEXT("CorruptionTestTag"));
		const FString ExpectedTagValue(TEXT("tagvalue"));

		UCurveFloat* AssetC = CreateCurveAsset(PathC);
		UTEST_NOT_NULL(TEXT("Asset_C created"), AssetC);
		EditorAssetSubsystem->SetMetadataTag(AssetC, TagName, ExpectedTagValue);

		const FSoftObjectPath ObjectPathC = FSoftObjectPath::ConstructFromObject(AssetC);
		const FSoftObjectPath RedirectTargetD = MakeTopLevelObjectPath(PathD);
		GRedirectCollector.AddAssetPathRedirection(ObjectPathC, RedirectTargetD);
		ON_SCOPE_EXIT
		{
			GRedirectCollector.RemoveAssetPathRedirection(ObjectPathC);
		};

		UTEST_TRUE(TEXT("Asset_C saved"), EditorAssetSubsystem->SaveLoadedAsset(AssetC, /*bOnlyIfIsDirty*/ false));

		// In-memory ObjectMetaDataMap must not have had its key mutated in place.
		UTEST_EQUAL(TEXT("In-memory metadata tag remains intact after save with active redirect"),
			EditorAssetSubsystem->GetMetadataTag(AssetC, TagName), ExpectedTagValue);

		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
