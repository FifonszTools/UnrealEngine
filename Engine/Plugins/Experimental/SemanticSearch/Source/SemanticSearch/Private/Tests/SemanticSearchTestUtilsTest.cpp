// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "HybridSearchIndex.h"
#include "ISemanticSearchModule.h"
#include "Misc/DateTime.h"
#include "Misc/Paths.h"
#include "Settings/SemanticSearchSettings.h"
#include "Tests/SemanticSearchTestUtils.h"

namespace UE::SemanticSearch::Private::Tests
{
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexFixtureTest,
		"System.SemanticSearch.TestUtils.IndexFixture",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexFixtureTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Cube}))
		{
			return true;
		}
		IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled"));
		if (!TestNotNull(TEXT("The feature CVar is registered"), Enabled))
		{
			return false;
		}
		const int32 OriginalEnabled = Enabled->GetInt();
		const int32 OriginalSetBy = Enabled->GetFlags() & ECVF_SetByMask;
		const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
		const bool bOriginalHybrid = Settings->bEnableHybridSearch;
		const bool bOriginalAutoIndex = Settings->bAutoIndexCachedOnStartup;
		const FString ProjectIndexPath = FPaths::ProjectSavedDir() / TEXT("SemanticSearch") / TEXT("SearchIndex.bin");
		const FDateTime OriginalProjectIndexTime = IFileManager::Get().GetTimeStamp(*ProjectIndexPath);
		FString FixturePath;
		{
			FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			FixturePath = Fixture.GetCachePath();
			TestTrue(TEXT("The fixture enables the feature"), ISemanticSearchModule::IsEnabled());
			TestEqual(TEXT("The fixture starts empty"), FHybridSearchIndex::Get().GetCachedIndexStats().VectorCount, 0);
			Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("fixture cube"));
			TestTrue(TEXT("An added asset becomes resident"), Fixture.WaitForVectorCount(1));
			const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(TEXT("fixture cube"), {1.0f, 0.0f}, 1);
			TestTrue(TEXT("Search finds the added asset"), Results && Results->Num() == 1 && (*Results)[0].ID == GetAssetIndexID(Cube));
			TestEqual(TEXT("The fixture never loads or saves the project's index"), IFileManager::Get().GetTimeStamp(*ProjectIndexPath), OriginalProjectIndexTime);
		}
		TestEqual(TEXT("The feature CVar value is restored"), Enabled->GetInt(), OriginalEnabled);
		TestEqual(TEXT("The feature CVar set-by is restored"), int32(Enabled->GetFlags() & ECVF_SetByMask), OriginalSetBy);
		TestEqual(TEXT("Hybrid search setting is restored"), Settings->bEnableHybridSearch, bOriginalHybrid);
		TestEqual(TEXT("Auto-index setting is restored"), Settings->bAutoIndexCachedOnStartup, bOriginalAutoIndex);
		TestFalse(TEXT("The fixture cache file is deleted"), IFileManager::Get().FileExists(*FixturePath));
		TestEqual(TEXT("The feature is initialized again exactly when it was enabled"), ISemanticSearchModule::Get().IsInitialized(), OriginalEnabled != 0);

		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>();
		const TSharedPtr<IEmbeddingProvider> OriginalProvider = FSemanticSearchModule::Get().GetRegisteredEmbeddingProvider();
		{
			FScopedModuleEmbeddingProvider Scoped(Provider);
			TestTrue(TEXT("The module uses the scoped provider"),
				FSemanticSearchModule::Get().GetRegisteredEmbeddingProvider() == StaticCastSharedRef<IEmbeddingProvider>(Provider));
		}
		TestTrue(TEXT("The original provider object is restored"),
			FSemanticSearchModule::Get().GetRegisteredEmbeddingProvider() == OriginalProvider);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexFixtureFromDisabledTest,
		"System.SemanticSearch.TestUtils.IndexFixtureFromDisabled",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexFixtureFromDisabledTest::RunTest(const FString& Parameters)
	{
		// From a disabled feature, the fixture's enable runs the module's Initialize.
		const FScopedConsoleVariable FeatureOff(TEXT("SemanticSearch.Enabled"), TEXT("0"));
		if (!TestTrue(TEXT("The feature CVar is registered"), FeatureOff.IsValid()))
		{
			return false;
		}
		const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
		const ESemanticSearchIndexType OriginalIndexType = Settings->IndexType;
		const FString ConfigPath = Settings->GetClass()->GetConfigName();
		const FString ProjectIndexPath = FPaths::ProjectSavedDir() / TEXT("SemanticSearch") / TEXT("SearchIndex.bin");
		const FDateTime OriginalConfigTime = IFileManager::Get().GetTimeStamp(*ConfigPath);
		const FDateTime OriginalProjectIndexTime = IFileManager::Get().GetTimeStamp(*ProjectIndexPath);
		{
			FScopedSemanticSearchIndexFixture Fixture(*this);
			TestTrue(TEXT("The fixture enables the feature"), Fixture.IsReady() && ISemanticSearchModule::IsEnabled());
			TestEqual(TEXT("Enabling never saves the settings to the user's config"), IFileManager::Get().GetTimeStamp(*ConfigPath), OriginalConfigTime);
			TestEqual(TEXT("Enabling never loads or saves the project's index"), IFileManager::Get().GetTimeStamp(*ProjectIndexPath), OriginalProjectIndexTime);
			FSemanticSearchModule::Get().SetIndexTypePreference(ESemanticSearchIndexType::PQ);
			TestTrue(TEXT("An index type change inside the fixture updates the preference"), Settings->IndexType == ESemanticSearchIndexType::PQ);
			TestEqual(TEXT("An index type change inside the fixture never saves the settings"), IFileManager::Get().GetTimeStamp(*ConfigPath), OriginalConfigTime);
		}
		TestEqual(TEXT("The index type preference is restored"), int32(Settings->IndexType), int32(OriginalIndexType));
		TestEqual(TEXT("Disabling again never saves the settings to the user's config"), IFileManager::Get().GetTimeStamp(*ConfigPath), OriginalConfigTime);
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
