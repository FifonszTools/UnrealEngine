// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Style/StyleCore.h"

#include "Component.h"
#include "Containers/Map.h"
#include "Entity.h"
#include "Misc/Optional.h"
#include "Style/StyleClassInfo.h"
#include "Style/StyleScopeComponent.h"
#include "UObject/ObjectKey.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtr.h"
#include "VerseVM/VVMVerse.h"

#include "SceneGraph.has_cascading_style.gen.h"
#include "Component.StyleNatives.gen.h"

#include "SceneGraph.has_cascading_style.gen.ipp"
#include "SceneGraph.style_scope_component.gen.ipp"
#include "Component.StyleNatives.gen.ipp"

namespace verse
{
STYLE_SCOPE_COMPONENT_IMPL()
}

namespace UE::SceneGraph::Style
{

namespace
{

FDelegateHandle GPostGCHandle;
FEffectiveStyleMerger GEffectiveStyleMerger = nullptr;
#if WITH_EDITOR
FDelegateHandle GReinstancedHandle;
#endif
#if WITH_DEV_AUTOMATION_TESTS
TMap<FObjectKey, TArray<TWeakObjectPtr<UObject>>> GTestStyleObjects;
#endif

using FCascadeComponents = TArray<TNonNullPtr<verse::component>>;

/** Whether a batched query takes an implementer. A query without one takes every implementer. */
using FAcceptImplementer = TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)>;

/**
 * The components of Entity as entity::GetComponents() returns them to the Verse code at CallerPath, so a style the caller
 * could not reach through GetComponents does not reach it through the cascade either. A null CallerPath is native code,
 * which sees every component. OutComponents is reset first, so that one array serves every level of a query.
 */
void GetCascadeComponents(const verse::entity& Entity, const UE::Core::FWeakVersePath* CallerPath,
	FCascadeComponents& OutComponents)
{
	OutComponents.Reset();
	if (CallerPath)
	{
		Entity.GetComponents(OutComponents, EEntityIterationFlags::IncludePending, *CallerPath);
	}
	else
	{
		Entity.GetComponents(OutComponents, EEntityIterationFlags::IncludePending);
	}
}

/**
 * Appends Entity's cascade objects to Out: the entity, then its components, then (in tests) its test style objects.
 * Returns the index one past Entity's last component, so that only components are searched for the style scope:
 * a test style object can be a component too.
 */
int32 AppendCascadeObjects(const verse::entity& Entity, const UE::Core::FWeakVersePath* CallerPath,
	FCascadeComponents& ScratchComponents, FCascadeObjects& Out)
{
	Out.Add(&Entity);
	GetCascadeComponents(Entity, CallerPath, ScratchComponents);
	for (const TNonNullPtr<verse::component>& Component : ScratchComponents)
	{
		Out.Add(Component.Get());
	}
	const int32 ComponentsEnd = Out.Num();
#if WITH_DEV_AUTOMATION_TESTS
	if (!GTestStyleObjects.IsEmpty())
	{
		if (const TArray<TWeakObjectPtr<UObject>>* TestObjects = GTestStyleObjects.Find(&Entity))
		{
			for (const TWeakObjectPtr<UObject>& Object : *TestObjects)
			{
				if (const UObject* Resolved = Object.Get())
				{
					Out.Add(Resolved);
				}
			}
		}
	}
#endif
	return ComponentsEnd;
}

/** One entity's cascade objects, as AppendCascadeObjects collects them. */
struct FLevelObjects
{
	TConstArrayView<const UObject*> Objects;
	/** Objects[1, ComponentsEnd) are the entity's components. */
	int32 ComponentsEnd = 1;
};

/** The style scope among the entity's components. */
const verse::style_scope_component* FindScope(const FLevelObjects& Level)
{
	for (int32 Index = 1; Index < Level.ComponentsEnd; ++Index)
	{
		if (const verse::style_scope_component* Scope = Cast<verse::style_scope_component>(Level.Objects[Index]))
		{
			return Scope;
		}
	}
	return nullptr;
}

/**
 * A style type escapes when an entry is it or one of its bases,
 * so an entry lets through itself and the types derived from it.
 * has_cascading_style asks for any style, so only an entry of has_cascading_style itself lets it through.
 */
bool EscapesScope(const verse::style_scope_component& Scope, const UClass& StyleType)
{
	const bool bRootType = &StyleType == verse::has_cascading_style::StaticClass();
	for (const verse::castable_type& Type : Scope.EscapeStyleTypes.Get())
	{
		const UClass* Escape = Type.AsUEClassNullableUnsafeDoNotUse();
		if (!Escape)
		{
			continue;
		}
		// A Verse interface class lists its base interfaces as implemented interfaces, not as its super class.
		const bool bEscapes = bRootType
			? Escape == &StyleType
			: Escape == &StyleType || StyleType.IsChildOf(Escape) || StyleType.ImplementsInterface(Escape);
		if (bEscapes)
		{
			return true;
		}
	}
	return false;
}

/** What one level of the cascade decides. */
struct FCascadeLevel
{
	/** The first object of the style type at the level, which ends the cascade. */
	const UObject* Implementer = nullptr;
	/**
	 * Without an implementer, the parent the style type cascades in from: null at the root and where a style scope keeps
	 * the style type out.
	 */
	const verse::entity* Parent = nullptr;
};

/**
 * One level of the cascade. Every query runs it, so the cascade rules live only here: the first object of StyleType at
 * Level.Objects[FirstIndex..] that Accept takes and, without one, whether StyleType cascades in from Entity's parent past
 * the style scope among Entity's components, wherever FirstIndex is. Accept has no say in the scope. A null Accept takes
 * every object of StyleType.
 */
FCascadeLevel CascadeLevel(const verse::entity& Entity, const FLevelObjects& Level, int32 FirstIndex,
	const UClass& StyleType, const FAcceptImplementer* Accept)
{
	const bool bInterfaceType = StyleType.HasAnyClassFlags(CLASS_Interface);
	for (int32 Index = FirstIndex; Index < Level.Objects.Num(); ++Index)
	{
		const UClass* Class = Level.Objects[Index]->GetClass();
		// Most entities and components carry no style; the cached class info rejects them without walking interfaces.
		if (bInterfaceType && !GetStyleClassInfo(*Class).bIsStyleObject)
		{
			continue;
		}
		const bool bOfStyleType = bInterfaceType ? Class->ImplementsInterface(&StyleType) : Class->IsChildOf(&StyleType);
		// A rejected implementer does not stop the cascade: the search goes on past it.
		if (bOfStyleType && (!Accept || (*Accept)(Entity, Level.Objects[Index])))
		{
			return {.Implementer = Level.Objects[Index]};
		}
	}
	const verse::entity* Parent = Entity.GetParentNative();
	if (!Parent)
	{
		return {};
	}
	if (const verse::style_scope_component* Scope = FindScope(Level); Scope && !EscapesScope(*Scope, StyleType))
	{
		return {};
	}
	return {.Parent = Parent};
}

/** The arrays one query reuses for every level it checks, so that a level allocates nothing once they have grown. */
struct FCascadeScratch
{
	FCascadeObjects Objects;
	FCascadeComponents Components;

	/** Entity's cascade objects for CallerPath, valid until the next call. */
	FLevelObjects Collect(const verse::entity& Entity, const UE::Core::FWeakVersePath* CallerPath)
	{
		Objects.Reset();
		const int32 ComponentsEnd = AppendCascadeObjects(Entity, CallerPath, Components, Objects);
		return {.Objects = Objects, .ComponentsEnd = ComponentsEnd};
	}
};

const UObject* FindImplementerImpl(const verse::entity& Entity, const UE::Core::FWeakVersePath* CallerPath,
	const FLevelObjects& Objects, int32 FirstIndex, const UClass& StyleType)
{
	FCascadeLevel Level = CascadeLevel(Entity, Objects, FirstIndex, StyleType, nullptr);
	FCascadeScratch Scratch;
	// Iterative so that a deep parent chain can't exhaust the stack.
	while (!Level.Implementer && Level.Parent)
	{
		Level = CascadeLevel(*Level.Parent, Scratch.Collect(*Level.Parent, CallerPath), 0, StyleType, nullptr);
	}
	return Level.Implementer;
}

/**
 * The whole-entity cascades of one batched query. Each entity's result is memoized for the call, so entities that share
 * ancestors check each shared level once. Nothing outlives the call, so it sees every change made between calls, and a
 * result holds only for the call's Accept.
 */
class FBatchCascade
{
public:
	FBatchCascade(const UE::Core::FWeakVersePath* InCallerPath, const UClass& InStyleType,
		const FAcceptImplementer* InAccept)
		: CallerPath(InCallerPath)
		, StyleType(InStyleType)
		, Accept(InAccept)
	{
	}

	void Reserve(int32 NumEntities)
	{
		Memo.Reserve(NumEntities);
	}

	/** The nearest implementer in Entity's whole cascade. */
	const UObject* Resolve(const verse::entity& Entity)
	{
		Chain.Reset();
		const UObject* Result = nullptr;
		for (const verse::entity* Current = &Entity; Current;)
		{
			if (const UObject* const* Known = Memo.Find(Current))
			{
				Result = *Known;
				break;
			}
			const FCascadeLevel Level =
				CascadeLevel(*Current, Scratch.Collect(*Current, CallerPath), 0, StyleType, Accept);
			Chain.Add(Current);
			Result = Level.Implementer;
			Current = Level.Parent;
		}
		for (const verse::entity* Resolved : Chain)
		{
			Memo.Add(Resolved, Result);
		}
		return Result;
	}

private:
	const UE::Core::FWeakVersePath* CallerPath;
	const UClass& StyleType;
	const FAcceptImplementer* Accept;
	FCascadeScratch Scratch;
	/**
	 * An entity's nearest implementer that Accept takes, or null where a style scope blocks the cascade or no such
	 * implementer is above.
	 */
	TMap<const verse::entity*, const UObject*> Memo;
	/** The entities Resolve walked through, which share the result it finds. */
	TArray<const verse::entity*, TInlineAllocator<16>> Chain;
};

void FindImplementersImpl(TConstArrayView<const verse::entity*> Entities, const UE::Core::FWeakVersePath* CallerPath,
	const UClass* StyleType, const FAcceptImplementer* Accept, TArrayView<const UObject*> OutImplementers)
{
	check(IsInGameThread());
	check(OutImplementers.Num() == Entities.Num());
	if (!StyleType)
	{
		for (const UObject*& Implementer : OutImplementers)
		{
			Implementer = nullptr;
		}
		return;
	}
	FBatchCascade Cascade(CallerPath, *StyleType, Accept);
	Cascade.Reserve(Entities.Num());
	for (int32 Index = 0; Index < Entities.Num(); ++Index)
	{
		OutImplementers[Index] = Entities[Index] ? Cascade.Resolve(*Entities[Index]) : nullptr;
	}
}

void ForEachImplementerInSubtreeImpl(const verse::entity& Root, const UE::Core::FWeakVersePath* CallerPath,
	const UClass* StyleType, const FAcceptImplementer* Accept,
	TFunctionRef<void(const verse::entity&, const UObject*)> Visitor)
{
	check(IsInGameThread());
	TOptional<FBatchCascade> Cascade;
	if (StyleType)
	{
		Cascade.Emplace(CallerPath, *StyleType, Accept);
	}
	// Iterative so that a deep subtree can't exhaust the stack. A parent's result is memoized before its children are
	// resolved, so each child adds one level.
	TArray<const verse::entity*, TInlineAllocator<64>> Stack = {&Root};
	TArray<TNonNullPtr<verse::entity>> Children;
	while (!Stack.IsEmpty())
	{
		const verse::entity* Entity = Stack.Pop(EAllowShrinking::No);
		Visitor(*Entity, Cascade ? Cascade->Resolve(*Entity) : nullptr);
		Children.Reset();
		// SkipValidCheck tolerates a null owned entry that entity initialization hasn't cleaned up yet.
		Entity->GetEntities(Children, EEntityIterationFlags::IncludePending | EEntityIterationFlags::SkipValidCheck);
		for (int32 Index = Children.Num() - 1; Index >= 0; --Index)
		{
			Stack.Add(Children[Index].Get());
		}
	}
}

/** The entity that owns Object in the cascade. */
const verse::entity* FindStyleOwner(const UObject* Object)
{
	if (const verse::entity* Entity = Cast<verse::entity>(Object))
	{
		return Entity;
	}
	if (const verse::component* Component = Cast<verse::component>(Object); Component && Component->GetEntity())
	{
		return Component->GetEntity();
	}
#if WITH_DEV_AUTOMATION_TESTS
	for (auto It = GTestStyleObjects.CreateConstIterator(); It; ++It)
	{
		if (It->Value.Contains(Object))
		{
			return Cast<verse::entity>(It->Key.ResolveObjectPtr());
		}
	}
#endif
	return nullptr;
}

/** The owner of Self with its cascade objects, and the index among them where the cascade after Self starts. */
struct FCascadeAfter
{
	const verse::entity* Entity = nullptr;
	FCascadeObjects Objects;
	int32 ComponentsEnd = 1;
	int32 FirstIndex = 0;

	FCascadeAfter(const UObject& Self, const UE::Core::FWeakVersePath* CallerPath)
		: Entity(FindStyleOwner(&Self))
	{
		if (Entity)
		{
			FCascadeComponents Components;
			ComponentsEnd = AppendCascadeObjects(*Entity, CallerPath, Components, Objects);
			// Components follow the entity and later components follow earlier ones. Self outside its owner's objects has
			// no position among them, so none of them comes after it.
			const int32 SelfIndex = Objects.IndexOfByKey(&Self);
			FirstIndex = SelfIndex == INDEX_NONE ? Objects.Num() : SelfIndex + 1;
		}
	}
};

const UObject* FindCascadedStyleImpl(const UObject* Self, const UE::Core::FWeakVersePath* CallerPath,
	const UClass* StyleType)
{
	check(IsInGameThread());
	if (!Self || !StyleType)
	{
		return nullptr;
	}
	const FCascadeAfter After(*Self, CallerPath);
	return After.Entity
		? FindImplementerImpl(*After.Entity, CallerPath, {After.Objects, After.ComponentsEnd}, After.FirstIndex, *StyleType)
		: nullptr;
}

TOptional<TInterfaceInstance<verse::has_cascading_style>> ToStyleInstance(const UObject* Implementer)
{
	if (Implementer)
	{
		return TInterfaceInstance<verse::has_cascading_style>(const_cast<UObject*>(Implementer));
	}
	return {};
}

/** The nearest implementer of StyleType, or what the registered merger builds in its place. */
const UObject* FindEffectiveStyle(const verse::entity& Entity, const UE::Core::FWeakVersePath& CallerPath,
	TConstArrayView<const UObject*> Objects, int32 ComponentsEnd, int32 FirstIndex, const UClass* StyleType)
{
	const UObject* Implementer = FindImplementer(Entity, CallerPath, Objects, ComponentsEnd, FirstIndex, StyleType);
	if (Implementer && GEffectiveStyleMerger)
	{
		if (const UObject* Merged = GEffectiveStyleMerger(Entity, CallerPath, Objects, FirstIndex, *StyleType))
		{
			return Merged;
		}
	}
	return Implementer;
}

/** The Verse code that called the style natives, past the /Verse.org/SceneGraph function that forwards to them. */
UE::Core::FWeakVersePath GetStyleCallerVersePath()
{
	constexpr int32 CallerDepth = 2;
	return ::Verse::VerseVM::GetCallerVersePath(CallerDepth);
}

void OnPostGarbageCollect()
{
	// Classes die in a collection: class metadata is rebuilt lazily.
	ResetStyleClassInfoCache();
#if WITH_DEV_AUTOMATION_TESTS
	for (auto It = GTestStyleObjects.CreateIterator(); It; ++It)
	{
		if (!It->Key.ResolveObjectPtr())
		{
			It.RemoveCurrent();
		}
	}
#endif
}

#if WITH_EDITOR
void OnObjectsReinstanced(const FCoreUObjectDelegates::FReplacementObjectMap& Replaced)
{
	// A reinstanced Verse class can change its interfaces and fields without a collection in between.
	ResetStyleClassInfoCache();
}
#endif

} // namespace

void CollectCascadeObjects(const verse::entity& Entity, const UE::Core::FWeakVersePath& CallerPath, FCascadeObjects& Out)
{
	FCascadeComponents Components;
	AppendCascadeObjects(Entity, &CallerPath, Components, Out);
}

void CollectCascadeObjects(const verse::entity& Entity, FCascadeObjects& Out)
{
	FCascadeComponents Components;
	AppendCascadeObjects(Entity, nullptr, Components, Out);
}

const UObject* FindImplementer(const verse::entity& Entity, const UE::Core::FWeakVersePath& CallerPath,
	TConstArrayView<const UObject*> Objects, int32 ComponentsEnd, int32 FirstIndex, const UClass* StyleType)
{
	return StyleType ? FindImplementerImpl(Entity, &CallerPath, {Objects, ComponentsEnd}, FirstIndex, *StyleType) : nullptr;
}

const UObject* FindCascadedStyle(const UObject* Self, const UE::Core::FWeakVersePath& CallerPath, const UClass* StyleType)
{
	return FindCascadedStyleImpl(Self, &CallerPath, StyleType);
}

const UObject* FindCascadedStyle(const UObject* Self, const UClass* StyleType)
{
	return FindCascadedStyleImpl(Self, nullptr, StyleType);
}

void FindImplementers(TConstArrayView<const verse::entity*> Entities, const UE::Core::FWeakVersePath& CallerPath,
	const UClass* StyleType, TArrayView<const UObject*> OutImplementers)
{
	FindImplementersImpl(Entities, &CallerPath, StyleType, nullptr, OutImplementers);
}

void FindImplementers(TConstArrayView<const verse::entity*> Entities, const UClass* StyleType,
	TArrayView<const UObject*> OutImplementers)
{
	FindImplementersImpl(Entities, nullptr, StyleType, nullptr, OutImplementers);
}

void FindImplementers(TConstArrayView<const verse::entity*> Entities, const UE::Core::FWeakVersePath& CallerPath,
	const UClass* StyleType, TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TArrayView<const UObject*> OutImplementers)
{
	FindImplementersImpl(Entities, &CallerPath, StyleType, &Accept, OutImplementers);
}

void FindImplementers(TConstArrayView<const verse::entity*> Entities, const UClass* StyleType,
	TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TArrayView<const UObject*> OutImplementers)
{
	FindImplementersImpl(Entities, nullptr, StyleType, &Accept, OutImplementers);
}

void ForEachImplementerInSubtree(const verse::entity& Root, const UE::Core::FWeakVersePath& CallerPath,
	const UClass* StyleType, TFunctionRef<void(const verse::entity&, const UObject*)> Visitor)
{
	ForEachImplementerInSubtreeImpl(Root, &CallerPath, StyleType, nullptr, Visitor);
}

void ForEachImplementerInSubtree(const verse::entity& Root, const UClass* StyleType,
	TFunctionRef<void(const verse::entity&, const UObject*)> Visitor)
{
	ForEachImplementerInSubtreeImpl(Root, nullptr, StyleType, nullptr, Visitor);
}

void ForEachImplementerInSubtree(const verse::entity& Root, const UE::Core::FWeakVersePath& CallerPath,
	const UClass* StyleType, TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TFunctionRef<void(const verse::entity&, const UObject*)> Visitor)
{
	ForEachImplementerInSubtreeImpl(Root, &CallerPath, StyleType, &Accept, Visitor);
}

void ForEachImplementerInSubtree(const verse::entity& Root, const UClass* StyleType,
	TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)> Accept,
	TFunctionRef<void(const verse::entity&, const UObject*)> Visitor)
{
	ForEachImplementerInSubtreeImpl(Root, nullptr, StyleType, &Accept, Visitor);
}

FEffectiveStyleMerger SetEffectiveStyleMerger(FEffectiveStyleMerger Merger)
{
	check(IsInGameThread());
	const FEffectiveStyleMerger Previous = GEffectiveStyleMerger;
	GEffectiveStyleMerger = Merger;
	return Previous;
}

void StartupStyles()
{
	GPostGCHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddStatic(&OnPostGarbageCollect);
#if WITH_EDITOR
	GReinstancedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddStatic(&OnObjectsReinstanced);
#endif
}

void ShutdownStyles()
{
	FCoreUObjectDelegates::GetPostGarbageCollect().Remove(GPostGCHandle);
	GPostGCHandle.Reset();
#if WITH_EDITOR
	FCoreUObjectDelegates::OnObjectsReinstanced.Remove(GReinstancedHandle);
	GReinstancedHandle.Reset();
#endif
	ResetStyleClassInfoCache();
#if WITH_DEV_AUTOMATION_TESTS
	GTestStyleObjects.Reset();
#endif
}

#if WITH_DEV_AUTOMATION_TESTS
void SetTestStyleObjects(const verse::entity& Entity, TConstArrayView<UObject*> Objects)
{
	TArray<TWeakObjectPtr<UObject>>& TestObjects = GTestStyleObjects.FindOrAdd(&Entity);
	TestObjects.Reset();
	for (UObject* Object : Objects)
	{
		TestObjects.Add(Object);
	}
}

void ClearTestStyleObjects()
{
	GTestStyleObjects.Reset();
}
#endif

} // namespace UE::SceneGraph::Style

namespace verse::StyleNatives
{

TOptional<TInterfaceInstance<verse::has_cascading_style>> FindCascadedStyleInternal(
	TInterfaceInstance<verse::has_cascading_style> Style, verse::castable_type StyleType)
{
	using namespace UE::SceneGraph::Style;
	check(IsInGameThread());
	const UObject* Self = Style.GetObject();
	const UClass* StyleClass = StyleType.AsUEClassNullableUnsafeDoNotUse();
	if (!Self || !StyleClass)
	{
		return {};
	}
	const UE::Core::FWeakVersePath CallerPath = GetStyleCallerVersePath();
	const FCascadeAfter After(*Self, &CallerPath);
	if (!After.Entity)
	{
		return {};
	}
	return ToStyleInstance(
		FindEffectiveStyle(*After.Entity, CallerPath, After.Objects, After.ComponentsEnd, After.FirstIndex, StyleClass));
}

TOptional<TInterfaceInstance<verse::has_cascading_style>> ResolveEffectiveStyleInternal(
	TNonNullPtr<verse::entity> Entity, verse::castable_type StyleType)
{
	using namespace UE::SceneGraph::Style;
	check(IsInGameThread());
	const UClass* StyleClass = StyleType.AsUEClassNullableUnsafeDoNotUse();
	if (!StyleClass)
	{
		return {};
	}
	const UE::Core::FWeakVersePath CallerPath = GetStyleCallerVersePath();
	FCascadeObjects Objects;
	FCascadeComponents Components;
	const int32 ComponentsEnd = AppendCascadeObjects(*Entity, &CallerPath, Components, Objects);
	return ToStyleInstance(FindEffectiveStyle(*Entity, CallerPath, Objects, ComponentsEnd, 0, StyleClass));
}

} // namespace verse::StyleNatives
