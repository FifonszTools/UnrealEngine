// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Misc/NotNull.h"
#include "UObject/NameTypes.h"

namespace verse
{
	class entity;
}

namespace UE::EntityMetaData
{
	class FEntityMetaDataStore;
	struct FEntityMetaDataId;
}

namespace UE::EntityMetaData::Read
{
	class FResolvedEntityTree;
	struct FResolvedEntityId;
}

/**
 * Addressing a gym entity by the readable part of its name.
 *
 * Entities are created through UE::SceneGraphAPI::CreateEntity, which appends a universally unique suffix to whatever
 * prefix it is given: the child authored as 'KeepMe' is called 'KeepMe_<session>_<id>' on disk, and a different one
 * every time the gym is rebuilt. So no test can hold an exact name or an exact object path, and the only part of a
 * name a test can state up front is the prefix the content was authored with.
 *
 * Every lookup here is therefore by base name -- the name with its unique suffix stripped by
 * UE::EntityNameHelpers::GetEntityNameWithoutGuid -- and an entity deeper than one level is addressed by the chain of
 * base names leading down to it rather than by a path string. Shared rather than repeated per test file because the
 * gym tests all have to agree on what "the entity called KeepMe" means.
 */
namespace UE::EntityMetaData::Tests::GymLookup
{

/** The name with any universally unique suffix removed, which is the part content was authored with. */
FName BaseNameOf(FName InName);

/** A chain of base names as one dotted string, for messages that name an entity the way the lookups here address it. */
FString DescribeBaseNamePath(TConstArrayView<FName> InBaseNames);

/** The child entity of InParent whose base name is InBaseName, or null. */
verse::entity* FindChildEntity(TNotNull<const verse::entity*> InParent, FName InBaseName);

/** Record index of the child of InParent whose base name is InBaseName, or an unset FEntityMetaDataId. */
UE::EntityMetaData::FEntityMetaDataId FindChildRecord(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::FEntityMetaDataId InParent, FName InBaseName);

/**
 * Record index of the entity reached from one of the store's roots by following a chain of base names, or an unset FEntityMetaDataId.
 *
 * Every root is tried, because which root holds a given entity is a fact about how the content was packaged rather
 * than about the entity, and a test addressing an entity by name should not have to know which root holds the entity.
 */
UE::EntityMetaData::FEntityMetaDataId FindRecord(const UE::EntityMetaData::FEntityMetaDataStore& InStore, TConstArrayView<FName> InBaseNames);

/** The child node of InParent in InTree (a record or a template-only child) whose base name is InBaseName, or an unset handle. */
UE::EntityMetaData::Read::FResolvedEntityId FindResolvedChild(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InParent, FName InBaseName);

/**
 * The node of InTree reached from one of its roots by following a chain of base names, the first one a root's child (FindRecord through the
 * tree's nodes, so a template-only entity is reached too), or an unset handle. Every root is tried, as FindRecord tries every root of the store.
 */
UE::EntityMetaData::Read::FResolvedEntityId FindNode(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, TConstArrayView<FName> InBaseNames);

/**
 * Whether the trailing components of InObjectPath have the base names InBaseNames, in order.
 *
 * For the one check that happens before anything is loaded, where a section entry's recorded path is all there is and
 * no store exists to ask instead.
 */
bool PathEndsWithBaseNames(const FString& InObjectPath, TConstArrayView<FName> InBaseNames);

} // namespace UE::EntityMetaData::Tests::GymLookup

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
