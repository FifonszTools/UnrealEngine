// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UISpaces.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "TedsFeatureOrchestratorSpaceStore.h"
#include "TedsFeatureOrchestratorSpaces.h"

namespace A2UISpaceStoreTestsPrivate
{
	using namespace UE::Editor::DataStorage::FeatureOrchestrator;

	/** Unique per test, so user data is never touched. */
	FName MakeSurfaceId()
	{
		return FName(*FString::Printf(TEXT("a2ui_space_store_test_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	}

	/** Deletes the test's store directories. */
	void Clean(FName SurfaceId)
	{
		for (const EFeatureSpaceLocation Location : { EFeatureSpaceLocation::User, EFeatureSpaceLocation::ProjectLocal })
		{
			IFileManager::Get().DeleteDirectory(*GetSpaceStoreDirectory(SurfaceId, Location), false, true);
		}
	}

	FFeatureSpaceDefinition MakeSpace(FName SpaceId, EFeatureSpaceLocation Location)
	{
		FFeatureSpaceDefinition Space;
		Space.SpaceId = SpaceId;
		Space.DisplayName = FText::FromString(TEXT("Store Test"));
		Space.Location = Location;
		Space.Layout = FTabManager::NewLayout("A2UISpaceStoreTest")->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab("A2UISpaceStoreTest.Tab", ETabState::OpenedTab)));
		return Space;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISpaceStoreSaveTest, "System.A2UIFeatures.Spaces.SavedInOrchestratorStore", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FA2UISpaceStoreSaveTest::RunTest(const FString& Parameters)
{
	using namespace A2UISpaceStoreTestsPrivate;
	using namespace UE::A2UIFeatures;

	const FName SurfaceId = MakeSurfaceId();
	ON_SCOPE_EXIT { Clean(SurfaceId); };

	const FFeatureSpaceDefinition Space = MakeSpace(TEXT("A2UISpaceStoreTest.Space"), EFeatureSpaceLocation::ProjectLocal);
	TestTrue(TEXT("The space is saved"), SaveSpace(SurfaceId, Space).IsEmpty());
	TestTrue(TEXT("It is a file of the orchestrator's store for the surface"),
		IFileManager::Get().FileExists(*GetSpaceStoreFilename(SurfaceId, Space.SpaceId, Space.Location)));

	const TArray<FSpaceEntry> Spaces = GetSpaces(SurfaceId);
	const FSpaceEntry* Saved = Spaces.FindByPredicate([&Space](const FSpaceEntry& Entry) { return Entry.Definition.GetRef() == Space.GetRef(); });
	if (TestNotNull(TEXT("The surface's spaces have it"), Saved))
	{
		TestEqual(TEXT("Its source is the store's file"), Saved->Source, GetSpaceStoreFilename(SurfaceId, Space.SpaceId, Space.Location));
	}
	TestFalse(TEXT("The built-ins don't"), GetBuiltInSpaces(SurfaceId).ContainsByPredicate([&Space](const FSpaceEntry& Entry) { return Entry.Definition.GetRef() == Space.GetRef(); }));

	TestFalse(TEXT("A built-in isn't saved"), SaveSpace(SurfaceId, MakeSpace(Space.SpaceId, EFeatureSpaceLocation::BuiltIn)).IsEmpty());

	TestTrue(TEXT("The space is removed"), RemoveSpace(SurfaceId, Space.SpaceId, Space.Location).IsEmpty());
	TestFalse(TEXT("Its file is gone"), IFileManager::Get().FileExists(*GetSpaceStoreFilename(SurfaceId, Space.SpaceId, Space.Location)));
	return true;
}

#endif
