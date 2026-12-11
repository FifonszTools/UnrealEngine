// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Misc/VersePath.h"
#include "Templates/Function.h"

class UClass;
class UObject;

namespace verse
{
class entity;
}

// Everything here is game-thread only.
namespace UE::SceneGraph::Style
{

using FCascadeObjects = TArray<const UObject*, TInlineAllocator<8>>;

/**
 * The entity followed by its components, in cascade order. The components are the ones entity::GetComponents() returns
 * to the Verse code at CallerPath: pending additions and removals count, and Entity.EnforceAccessSpecifiers hides the
 * components that code cannot access.
 */
COMPONENT_API void CollectCascadeObjects(const verse::entity& Entity, const UE::Core::FWeakVersePath& CallerPath,
	FCascadeObjects& Out);

/**
 * The entity followed by all of its components, pending additions and removals included, in cascade order.
 * For native code that styles what every viewer sees, so no access specifier hides a component.
 */
COMPONENT_API void CollectCascadeObjects(const verse::entity& Entity, FCascadeObjects& Out);

/**
 * The first object of StyleType at Objects[FirstIndex..] of Entity, then up the parent chain as far as the style scopes
 * let StyleType through. StyleType is an interface the object's class implements or a class it derives from.
 * Verse passes only castable style types, which are never parametric, so the UClass identifies the type exactly.
 * Objects are Entity's cascade objects as CollectCascadeObjects collects them for CallerPath, with its components at
 * Objects[1, ComponentsEnd). Entity's style scope is the one among those components, wherever FirstIndex is.
 */
const UObject* FindImplementer(const verse::entity& Entity, const UE::Core::FWeakVersePath& CallerPath,
	TConstArrayView<const UObject*> Objects, int32 ComponentsEnd, int32 FirstIndex, const UClass* StyleType);

/**
 * The style cascaded down to Self for the Verse code at CallerPath: the first StyleType after Self in its owner's cascade
 * objects, then up the parent chain. When Self is not among its owner's cascade objects, as a removed component that
 * still names its entity, the owner's objects are skipped and the cascade continues at the parent.
 */
COMPONENT_API const UObject* FindCascadedStyle(const UObject* Self, const UE::Core::FWeakVersePath& CallerPath,
	const UClass* StyleType);

/**
 * The style cascaded down to Self for native code, which sees every component as the path-free CollectCascadeObjects
 * does. Otherwise as the caller-path overload. The effective-style merger is not applied: the result is the nearest
 * implementer.
 */
COMPONENT_API const UObject* FindCascadedStyle(const UObject* Self, const UClass* StyleType);

/**
 * The nearest implementer of StyleType for each of Entities, as FindImplementer finds it from the entity itself
 * (FirstIndex 0), for the Verse code at CallerPath. OutImplementers has one entry per entity, null where nothing
 * cascades to the entity or the entity is null. Entities that share ancestors check each shared level once per call.
 * The effective-style merger is not applied.
 */
COMPONENT_API void FindImplementers(TConstArrayView<const verse::entity*> Entities,
	const UE::Core::FWeakVersePath& CallerPath, const UClass* StyleType, TArrayView<const UObject*> OutImplementers);

/** FindImplementers for native code, which sees every component as the path-free CollectCascadeObjects does. */
COMPONENT_API void FindImplementers(TConstArrayView<const verse::entity*> Entities, const UClass* StyleType,
	TArrayView<const UObject*> OutImplementers);

/**
 * FindImplementers that skips the implementers Accept rejects: for each of Entities, the nearest implementer of StyleType
 * that Accept takes, for the Verse code at CallerPath. Owner is the entity whose cascade objects hold Implementer.
 * A rejected implementer does not end the cascade: the search goes on after it among Owner's objects, then at Owner's
 * parent. A style scope that keeps StyleType out still ends it, whatever Accept says.
 * Accept must be pure for the duration of the call, giving the same answer for the same arguments without side effects:
 * results are memoized for the call, so one answer serves every entity whose cascade reaches that implementer. Like the
 * subtree visitor, it may run style queries but must not change entities or components or collect garbage.
 */
COMPONENT_API void FindImplementers(TConstArrayView<const verse::entity*> Entities,
	const UE::Core::FWeakVersePath& CallerPath, const UClass* StyleType,
	TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TArrayView<const UObject*> OutImplementers);

/** FindImplementers with Accept for native code, which sees every component. */
COMPONENT_API void FindImplementers(TConstArrayView<const verse::entity*> Entities, const UClass* StyleType,
	TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TArrayView<const UObject*> OutImplementers);

/**
 * Calls Visitor with Root and each of its descendants, parents before their children, and the entity's nearest
 * implementer of StyleType as FindImplementers finds it for the Verse code at CallerPath, or null. The effective-style
 * merger is not applied. Each level of the subtree and of Root's ancestors is checked at most once per call, so a
 * descendant costs one level on top of its parent's memoized result.
 * The descendants are the children with pending additions and removals counted. CallerPath filters cascade objects, not
 * the children walked. A child in the middle of a pending move, with its removal from one parent and its addition to
 * another both pending, is visited from neither parent, because neither lists it.
 * A null StyleType still visits every entity, with null.
 * Visitor must not add, remove or reparent entities or components in the subtree or on Root's ancestors, must not
 * change the escape types of their style scopes, and must not collect garbage: the walk holds raw pointers to entities
 * and the results it has memoized. It may run style queries, this one included.
 */
COMPONENT_API void ForEachImplementerInSubtree(const verse::entity& Root, const UE::Core::FWeakVersePath& CallerPath,
	const UClass* StyleType, TFunctionRef<void(const verse::entity&, const UObject*)> Visitor);

/** ForEachImplementerInSubtree for native code, which sees every component as the path-free CollectCascadeObjects does. */
COMPONENT_API void ForEachImplementerInSubtree(const verse::entity& Root, const UClass* StyleType,
	TFunctionRef<void(const verse::entity&, const UObject*)> Visitor);

/**
 * ForEachImplementerInSubtree that passes Visitor the nearest implementer Accept takes, as the FindImplementers overload
 * with Accept finds it, for the Verse code at CallerPath. Accept is held to the same rules as there.
 */
COMPONENT_API void ForEachImplementerInSubtree(const verse::entity& Root, const UE::Core::FWeakVersePath& CallerPath,
	const UClass* StyleType, TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TFunctionRef<void(const verse::entity&, const UObject*)> Visitor);

/** ForEachImplementerInSubtree with Accept for native code, which sees every component. */
COMPONENT_API void ForEachImplementerInSubtree(const verse::entity& Root, const UClass* StyleType,
	TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TFunctionRef<void(const verse::entity&, const UObject*)> Visitor);

/**
 * What the style natives return for StyleType in place of its nearest implementer, built from the cascade that starts
 * at Objects[FirstIndex..] of Entity, for the Verse code at CallerPath. Null keeps the nearest implementer.
 * A module that resolves its own style types field by field registers one, so that Verse reads see the merged values.
 */
using FEffectiveStyleMerger = const UObject* (*)(const verse::entity& Entity, const UE::Core::FWeakVersePath& CallerPath,
	TConstArrayView<const UObject*> Objects, int32 FirstIndex, const UClass& StyleType);

/** There is at most one merger; null unregisters it. Returns the merger it replaces, so that a scope can restore it. */
COMPONENT_API FEffectiveStyleMerger SetEffectiveStyleMerger(FEffectiveStyleMerger Merger);

/** Module lifetime of the style caches; the Component module calls them. */
void StartupStyles();
void ShutdownStyles();

#if WITH_DEV_AUTOMATION_TESTS
/** Tests attach plain style objects to an entity; they cascade after its components and count as owned by it. */
COMPONENT_API void SetTestStyleObjects(const verse::entity& Entity, TConstArrayView<UObject*> Objects);
COMPONENT_API void ClearTestStyleObjects();
#endif

} // namespace UE::SceneGraph::Style
