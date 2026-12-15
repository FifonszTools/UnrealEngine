// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassCommonTypes.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA

#include "EditorLevelUtils.h"
#include "Engine/Level.h"
#include "Engine/LevelStreamingAlwaysLoaded.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "MassDebuggerSubsystem.h"
#include "MassEntitySubsystem.h"
#include "MassGameplayDebugTypes.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtr.h"

/**
 * Regression test verifying Mass debug visualization spawns no actor into the world's current level.
 * The current level can belong to a foreign world when editing a level instance.
 * Caching an actor in that level keeps the foreign world alive after it is discarded.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisualizerLevelTest, "System.Mass.Debug.VisualizerLevelPlacement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassDebugVisualizerLevelTest::RunTest(const FString& Parameters)
{
	UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
	if (!TestNotNull(TEXT("Editor world"), World))
	{
		return false;
	}

	UMassDebuggerSubsystem* Debugger = World->GetSubsystem<UMassDebuggerSubsystem>();
	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!TestNotNull(TEXT("MassDebuggerSubsystem on the editor world"), Debugger)
		|| !TestNotNull(TEXT("MassEntitySubsystem on the editor world"), EntitySubsystem))
	{
		return false;
	}

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("Cube mesh"), CubeMesh))
	{
		return false;
	}

	// Add a streamed sub-level and make it current. Its ULevel is outered to its own UWorld,
	// mirroring what level instance editing sets up.
	const FString SubLevelFilename = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Temp"), TEXT("MassDebugVisualizerLevelTest.umap"));
	FCreateNewStreamingLevelForWorldParams CreateParams(ULevelStreamingAlwaysLoaded::StaticClass(), SubLevelFilename);
	CreateParams.bUseSaveAs = false;
	ULevelStreaming* StreamingLevel = UEditorLevelUtils::CreateNewStreamingLevelForWorld(*World, CreateParams);
	if (!TestNotNull(TEXT("Streaming sub-level"), StreamingLevel))
	{
		return false;
	}

	// Once the sub-level is loaded there are no early returns: it must be removed and the current level
	// restored even on a failed run, or the polluted editor world bleeds into later tests in the session.
	ULevel* SubLevel = StreamingLevel->GetLoadedLevel();
	if (TestNotNull(TEXT("Loaded sub-level"), SubLevel))
	{
		UEditorLevelUtils::MakeLevelCurrent(StreamingLevel);
		TestEqual(TEXT("Sub-level is the current level"), World->GetCurrentLevel(), SubLevel);

		const TWeakObjectPtr<UWorld> SubLevelOuterWorld = SubLevel->GetTypedOuter<UWorld>();
		TestTrue(TEXT("Sub-level is owned by a different world"), SubLevelOuterWorld.IsValid() && SubLevelOuterWorld.Get() != World);

		const int32 SubLevelActorsBefore = SubLevel->Actors.Num();
		const int32 PersistentActorsBefore = World->PersistentLevel->Actors.Num();

		FAgentDebugVisualization VisualDesc;
		VisualDesc.Mesh = CubeMesh;
		const uint16 VisualType = Debugger->AddDebugVisType(VisualDesc);

		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
		FMassElementBitSet Composition;
		Composition.Add<FTransformFragment>();
		Composition.Add<FSimDebugVisFragment>();
		Composition.Add<FMassDebuggableTag>();
		const FMassArchetypeHandle Archetype = EntityManager.CreateArchetype(Composition);

		TArray<FMassEntityHandle> SpawnedEntities;
		{
			TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = EntityManager.BatchCreateEntities(Archetype, 1, SpawnedEntities);
			EntityManager.GetFragmentDataChecked<FTransformFragment>(SpawnedEntities[0]).SetTransform(FTransform::Identity);
			EntityManager.GetFragmentDataChecked<FSimDebugVisFragment>(SpawnedEntities[0]).VisualType = static_cast<int16>(VisualType);
		}

		TestEqual(TEXT("No actor spawned into current streamed sub-level"), SubLevel->Actors.Num(), SubLevelActorsBefore);
		TestEqual(TEXT("No helper actor spawned into persistent level"), World->PersistentLevel->Actors.Num(), PersistentActorsBefore);
		TestEqual(TEXT("MassEngine ISM group entity built without spawning an actor"), Debugger->GetDebugVisGroupEntityCount(), 1);

		EntityManager.BatchDestroyEntities(SpawnedEntities);
		TestEqual(TEXT("MassEngine ISM group entity destroyed on despawn"), Debugger->GetDebugVisGroupEntityCount(), 0);

		World->SetCurrentLevel(World->PersistentLevel);
		UEditorLevelUtils::RemoveLevelFromWorld(SubLevel);

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/true);

		TestFalse(TEXT("Sub-level world got collected"), SubLevelOuterWorld.IsValid());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA
