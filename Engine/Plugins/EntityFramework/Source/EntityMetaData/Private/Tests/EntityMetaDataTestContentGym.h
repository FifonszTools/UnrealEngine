// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Entity.h"
#include "Misc/AutomationTest.h"
#include "Misc/NotNull.h"

class UEntityPrefab;

/**
 * The building blocks of the gym (EntityMetaDataTestContent.cpp) that other content builders of the tests use too: one build's error
 * reporting, and the entity, component and prefab helpers the gym's prefabs and maps are made with.
 */
namespace UE::EntityMetaData::Tests::Content::Gym
{

/** One gym build: where it goes, and the test its errors go to. */
struct FBuild
{
	FAutomationTestBase& Test;
	FString Folder;
	mutable bool bFailed = false;

	bool Error(const FString& InMessage) const
	{
		Test.AddError(TEXT("Gym: ") + InMessage);
		bFailed = true;
		return false;
	}
};

/** The generated component class for one of the engine's basic shapes, by the path the content uses. */
UClass* LoadShapeComponentClass(const FBuild& InBuild, const TCHAR* InShapeName);

/**
 * Creates a child entity of InOutParent with a transform at InLocalOffset, set through the transform's Verse setter (which records the
 * override itself), and, when InShapeName is not null, a mesh of that basic shape. Null, with an error, when a part cannot be made.
 *
 * Why without a shape: a child that exists so that a derived level (a derived prefab or an instance) can be the one to give the child a
 * mesh. A child that already has a mesh could only ever exercise replacing a component, never adding one.
 *
 * The prefix is passed to the creation path rather than applied afterwards, so the entity ends up with the universally unique name an
 * editor-created entity has: 'Cube' becomes 'Cube_<session>_<id>'. Metadata identifies a subobject by name, and content authored any other
 * way would be testing names no real content has. The prefix survives as the readable part, which every lookup compares
 * (UE::EntityNameHelpers::GetEntityNameWithoutGuid).
 */
verse::entity* AddChild(const FBuild& InBuild, const TCHAR* InNamePrefix, const TCHAR* InShapeName, const FVector& InLocalOffset, TNotNull<verse::entity*> InOutParent);

/** The child entity of InParent whose name without its unique suffix is InBaseName, or null. */
verse::entity* FindChild(TNotNull<const verse::entity*> InParent, const TCHAR* InBaseName);

/** The first component of InEntity whose class derives from InBase, or null (always null when InBase is null). */
verse::component* FindComponentOfClass(TNotNull<const verse::entity*> InEntity, const UClass* InBase);

/**
 * Removes InOutChild, subtree and all, from InOutParent as the editor deletes it: an entity of a level (a placed instance's child) through
 * its level's ALevelEntity::DestroyEntity, as the outliner's delete does; a template entity with UE::SceneGraphAPI::RemoveOwnedEntity, as
 * the prefab editor's delete does. False when the template's removal fails, or the entity is in no level.
 */
bool DestroyChild(TNotNull<verse::entity*> InOutParent, TNotNull<verse::entity*> InOutChild);

/**
 * Logs the child list of a prefab's compiled template, read from the class default object the compile produced: structural edits go
 * through the override system, and the compile is where they either take or are lost.
 */
void LogTemplateChildren(UEntityPrefab& InPrefab, const TCHAR* InPrefabName);

/** A new prefab whose template is authored directly (its class default object), and that template; null with an error when it fails. */
UEntityPrefab* MakeTemplatePrefab(const FBuild& InBuild, const TCHAR* InPrefabName, verse::entity*& OutRoot);

/**
 * Places one instance of a prefab as the editor places an entity in a level (UE::SceneGraphUtil::CreateEntity): under a readable name prefix,
 * with the universally unique suffix a placement in the editor gives, spread out along X with an initial transform, which is what placing a
 * prefab means.
 */
verse::entity* PlaceInstance(TNotNull<UClass*> InPrefabClass, const TCHAR* InNamePrefix, double InXOffset, TNotNull<verse::entity*> InOutLevelRoot);

} // namespace UE::EntityMetaData::Tests::Content::Gym

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
