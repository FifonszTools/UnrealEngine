// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StyleResolverTests.h"

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Reverse.h"
#include "Algo/Sort.h"
#include "AutoRTFM.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Style/StyleClassInfo.h"
#include "Style/StyleCore.h"
#include "Style/StyleScopeComponent.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "VerseVM/VVMVerseSubobjectBase.h"

#include "SceneGraph.has_cascading_style.gen.h"
#include "Component.StyleNatives.gen.h"

namespace UE::SceneGraph::Style::Tests
{

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

/** Sets Entity.EnforceAccessSpecifiers and Entity.ForceEpicInternalHidden for one scope, restoring both afterwards. */
struct FScopedAccessSpecifiers
{
	FScopedAccessSpecifiers(bool bEnforce, bool bHideEpicInternal)
		: bPreviousEnforce(verse::CVarEnforceAccessSpecifiers.GetValueOnGameThread())
		, ForceHiddenVariable(IConsoleManager::Get().FindConsoleVariable(TEXT("Entity.ForceEpicInternalHidden")))
		, bPreviousForceHidden(ForceHiddenVariable && ForceHiddenVariable->GetBool())
	{
		verse::CVarEnforceAccessSpecifiers->Set(bEnforce);
		UE::AccessSpecifier::SetForceEpicInternalHidden(bHideEpicInternal);
	}
	~FScopedAccessSpecifiers()
	{
		UE::AccessSpecifier::SetForceEpicInternalHidden(bPreviousForceHidden);
		verse::CVarEnforceAccessSpecifiers->Set(bPreviousEnforce);
	}
	bool bPreviousEnforce;
	IConsoleVariable* ForceHiddenVariable;
	bool bPreviousForceHidden;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleRootTest, "SceneGraph.Style.StyleRoot", TestFlags)
bool FStyleRootTest::RunTest(const FString& Parameters)
{
	UClass* Root = verse::has_cascading_style::StaticClass();
	TestTrue(TEXT("has_cascading_style is an interface"), Root->HasAnyClassFlags(CLASS_Interface));
	TestTrue(TEXT("has_cascading_style has no base interface"), Root->Interfaces.IsEmpty());
	TestFalse(TEXT("style_scope_component is no style object"),
		verse::style_scope_component::StaticClass()->ImplementsInterface(Root));
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleClassInfoReinstancingTest, "SceneGraph.Style.ClassInfoReinstancing", TestFlags)
bool FStyleClassInfoReinstancingTest::RunTest(const FString& Parameters)
{
	const UClass& ScopeClass = *verse::style_scope_component::StaticClass();
	TestTrue(TEXT("style_scope_component is a scope"), GetStyleClassInfo(ScopeClass).bIsScope);
	TestTrue(TEXT("A looked-up class info is cached"), IsStyleClassInfoCached(ScopeClass));
	FCoreUObjectDelegates::OnObjectsReinstanced.Broadcast(FCoreUObjectDelegates::FReplacementObjectMap());
	TestFalse(TEXT("Reinstancing drops the cached class infos"), IsStyleClassInfoCached(ScopeClass));
	TestTrue(TEXT("and they rebuild on the next lookup"), GetStyleClassInfo(ScopeClass).bIsScope);
	return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleClassInfoAbortedFillTest, "SceneGraph.Style.ClassInfoAbortedFill", TestFlags)
bool FStyleClassInfoAbortedFillTest::RunTest(const FString& Parameters)
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		AddInfo(TEXT("Skipped: the AutoRTFM runtime is disabled."));
		return true;
	}
	const UClass& ScopeClass = *verse::style_scope_component::StaticClass();
	ResetStyleClassInfoCache();
	bool bIsScope = false;
	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bIsScope = GetStyleClassInfo(ScopeClass).bIsScope;
		FindVerseProperty(ScopeClass, TEXT("EscapeStyleTypes"));
		AutoRTFM::AbortTransaction();
	});
	TestTrue(TEXT("The transaction aborted"), Result == AutoRTFM::ETransactionResult::AbortedByRequest);
	TestTrue(TEXT("A class info filled in an aborted transaction stays cached"), IsStyleClassInfoCached(ScopeClass));
	TestTrue(TEXT("and is the class's"), GetStyleClassInfo(ScopeClass).bIsScope);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleCascadeComponentAccessTest, "SceneGraph.Style.CascadeComponentAccess", TestFlags)
bool FStyleCascadeComponentAccessTest::RunTest(const FString& Parameters)
{
	verse::entity* Entity = NewObject<verse::entity>();
	verse::style_scope_component* Hidden = NewObject<verse::style_scope_component>(Entity);
	verse::component* Visible = NewObject<verse::lambda_test_component>(Entity);
	if (!TestTrue(TEXT("epic_internal component attached"),
			Entity->AddComponentsNative({Hidden}, EVerseAccessLevel::EpicInternal))
		|| !TestTrue(TEXT("public component attached"), Entity->AddComponentsNative({Visible})))
	{
		return false;
	}
	// Access checks deny a caller the Verse path registry doesn't know, so the caller needs a registered path.
	const FEntityTestHelpers::FScopedVerseCaller VerseCaller;
	const UE::Core::FWeakVersePath& CallerPath = VerseCaller.GetPath();

	FCascadeObjects Unenforced;
	{
		const FScopedAccessSpecifiers NotEnforced(/*bEnforce*/ false, /*bHideEpicInternal*/ false);
		CollectCascadeObjects(*Entity, CallerPath, Unenforced);
	}
	TestTrue(TEXT("Without enforcement every component cascades"),
		Unenforced.Contains(Hidden) && Unenforced.Contains(Visible));

	const FScopedAccessSpecifiers HiddenEpicInternal(/*bEnforce*/ true, /*bHideEpicInternal*/ true);
	TArray<TNonNullPtr<verse::component>> CallerComponents;
	Entity->GetComponents(CallerComponents, EEntityIterationFlags::IncludePending, CallerPath);
	FCascadeObjects Enforced;
	CollectCascadeObjects(*Entity, CallerPath, Enforced);
	TestEqual(TEXT("The cascade has the entity and the components GetComponents returns"), Enforced.Num(),
		CallerComponents.Num() + 1);
	TestFalse(TEXT("A component the caller cannot access does not cascade"), Enforced.Contains(Hidden));
	TestTrue(TEXT("An accessible component still cascades"), Enforced.Contains(Visible));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleNativeCascadeObjectsTest, "SceneGraph.Style.NativeCascadeObjects", TestFlags)
bool FStyleNativeCascadeObjectsTest::RunTest(const FString& Parameters)
{
	verse::entity* Entity = NewObject<verse::entity>();
	verse::style_scope_component* Hidden = NewObject<verse::style_scope_component>(Entity);
	verse::component* Visible = NewObject<verse::lambda_test_component>(Entity);
	if (!TestTrue(TEXT("epic_internal component attached"),
			Entity->AddComponentsNative({Hidden}, EVerseAccessLevel::EpicInternal))
		|| !TestTrue(TEXT("public component attached"), Entity->AddComponentsNative({Visible})))
	{
		return false;
	}
	const FScopedAccessSpecifiers HiddenEpicInternal(/*bEnforce*/ true, /*bHideEpicInternal*/ true);

	FCascadeObjects Native;
	CollectCascadeObjects(*Entity, Native);
	TestTrue(TEXT("Native code sees a component no Verse caller can access"), Native.Contains(Hidden));
	if (TestEqual(TEXT("Native code sees the entity and both components"), Native.Num(), 3))
	{
		TestTrue(TEXT("The entity comes first"), Native[0] == Entity);
		TestTrue(TEXT("The accessible component cascades too"), Native.Contains(Visible));
	}

	const FEntityTestHelpers::FScopedVerseCaller VerseCaller;
	FCascadeObjects Caller;
	CollectCascadeObjects(*Entity, VerseCaller.GetPath(), Caller);
	TestFalse(TEXT("The caller-path overload still hides it"), Caller.Contains(Hidden));
	TestTrue(TEXT("and keeps the accessible component"), Caller.Contains(Visible));
	return true;
}

/**
 * Cascading interfaces and style classes shaped as Verse makes them: an interface class lists its base interfaces as
 * implemented interfaces, and a class lists every interface it implements, bases included.
 * Rooted because they are made once per process and only the static below references them: the collections that tests
 * run (CollectedObjects among them) would otherwise destroy classes later tests still use.
 */
struct FTestStyleTypes
{
	UClass* InterfaceA = nullptr;
	UClass* InterfaceB = nullptr;
	/** Derives from InterfaceA. */
	UClass* DerivedA = nullptr;
	UClass* ClassA = nullptr;
	UClass* ClassB = nullptr;
	UClass* ClassDerivedA = nullptr;
	/** A plain class that implements no cascading interface. */
	UClass* Plain = nullptr;
	/** A component class implementing InterfaceA. Attach it with AddStyleComponent. */
	UClass* ComponentA = nullptr;
	/** A component class implementing InterfaceB. Attach it with AddStyleComponent. */
	UClass* ComponentB = nullptr;

	static const FTestStyleTypes& Get()
	{
		static FTestStyleTypes Types;
		if (!Types.InterfaceA)
		{
			UClass* Root = verse::has_cascading_style::StaticClass();
			UClass* InterfaceSuper = Root->GetSuperClass();
			Types.InterfaceA = NewTestClass(TEXT("SceneGraphTestStyleA"), InterfaceSuper, CLASS_Interface | CLASS_Abstract,
				{Root});
			Types.InterfaceB = NewTestClass(TEXT("SceneGraphTestStyleB"), InterfaceSuper, CLASS_Interface | CLASS_Abstract,
				{Root});
			Types.DerivedA = NewTestClass(TEXT("SceneGraphTestStyleDerivedA"), InterfaceSuper,
				CLASS_Interface | CLASS_Abstract, {Types.InterfaceA, Root});
			Types.ClassA = NewTestClass(TEXT("SceneGraphTestStyleClassA"), UObject::StaticClass(), CLASS_None,
				{Types.InterfaceA, Root});
			Types.ClassB = NewTestClass(TEXT("SceneGraphTestStyleClassB"), UObject::StaticClass(), CLASS_None,
				{Types.InterfaceB, Root});
			Types.ClassDerivedA = NewTestClass(TEXT("SceneGraphTestStyleClassDerivedA"), UObject::StaticClass(), CLASS_None,
				{Types.DerivedA, Types.InterfaceA, Root});
			Types.Plain = NewTestClass(TEXT("SceneGraphTestStylePlain"), UObject::StaticClass(), CLASS_None, {});
			Types.ComponentA = NewTestClass(TEXT("SceneGraphTestStyleComponentA"),
				verse::lambda_test_component_2::StaticClass(), CLASS_None, {Types.InterfaceA, Root});
			Types.ComponentB = NewTestClass(TEXT("SceneGraphTestStyleComponentB"), verse::test_component_2::StaticClass(),
				CLASS_None, {Types.InterfaceB, Root});
		}
		return Types;
	}

private:
	static UClass* NewTestClass(const TCHAR* Name, UClass* Super, EClassFlags Flags,
		std::initializer_list<UClass*> Interfaces)
	{
		UPackage* Package = GetTransientPackage();
		const FName ClassName = MakeUniqueObjectName(Package, UClass::StaticClass(), Name);
		UClass* Class = NewObject<UClass>(Package, ClassName, RF_Transient);
		Class->SetSuperStruct(Super);
		Class->ClassFlags |= Flags;
		for (UClass* Interface : Interfaces)
		{
			Class->Interfaces.Emplace(Interface, 0, false);
		}
		Class->Bind();
		Class->StaticLink(true);
		if (!(Flags & CLASS_Interface))
		{
			Class->AssembleReferenceTokenStream(true);
		}
		Class->AddToRoot();
		return Class;
	}
};

/** Removes the test style objects when a test returns early. */
struct FScopedStyleTest
{
	~FScopedStyleTest()
	{
		ClearTestStyleObjects();
	}
};

UObject* NewStyleObject(UClass* Class)
{
	return NewObject<UObject>(GetTransientPackage(), Class);
}

verse::entity* NewChildEntity(verse::entity& Parent)
{
	verse::entity* Child = NewObject<verse::entity>(&Parent);
	return Parent.AddEntitiesNative({Child}) ? Child : nullptr;
}

/**
 * Whether AddStyleComponent attaches components: the Verse VM keys a component by its Verse type, which a synthetic class
 * lacks.
 */
constexpr bool bStyleComponents = WITH_VERSE_BPVM;

/** A component of a synthetic style class, attached to Entity; null on the Verse VM. */
verse::component* AddStyleComponent(FAutomationTestBase& Test, verse::entity& Entity, UClass* Class,
	TOptional<EVerseAccessLevel> AccessLevel = {})
{
	if constexpr (!bStyleComponents)
	{
		return nullptr;
	}
	verse::component* Component = NewObject<verse::component>(&Entity, Class);
	const bool bAttached = Entity.AddComponentsNative({Component}, AccessLevel);
	Test.TestTrue(FString::Printf(TEXT("%s attached to %s"), *Class->GetName(), *Entity.GetName()), bAttached);
	return bAttached ? Component : nullptr;
}

/** Escape types pass synthetic classes as verse::castable_type, which only the BPVM accepts, so the Verse VM gets none. */
verse::style_scope_component* AddScope(verse::entity& Entity, std::initializer_list<UClass*> EscapeStyleTypes)
{
	verse::style_scope_component* Scope = NewObject<verse::style_scope_component>(&Entity);
	if (!Entity.AddComponentsNative({Scope}))
	{
		return nullptr;
	}
	TArray<verse::castable_type> Types;
	for (UClass* Type : EscapeStyleTypes)
	{
		Types.Add(verse::castable_type(Type));
	}
	Scope->EscapeStyleTypes.Set(MoveTemp(Types), Scope);
	return Scope;
}

/** Every entity in the subtree at Root, pending additions and removals counted, parents before their children. */
TArray<const verse::entity*> CollectSubtree(const verse::entity& Root)
{
	TArray<const verse::entity*> Entities = {&Root};
	TArray<TNonNullPtr<verse::entity>> Children;
	for (int32 Index = 0; Index < Entities.Num(); ++Index)
	{
		Children.Reset();
		Entities[Index]->GetEntities(Children, EEntityIterationFlags::IncludePending);
		for (const TNonNullPtr<verse::entity>& Child : Children)
		{
			Entities.Add(Child.Get());
		}
	}
	return Entities;
}

/** Whether Visited holds each entity in the subtree at Root exactly once, in any order. */
bool VisitsEachOnce(TArray<const verse::entity*> Visited, const verse::entity& Root)
{
	TArray<const verse::entity*> Subtree = CollectSubtree(Root);
	Algo::Sort(Visited);
	Algo::Sort(Subtree);
	return Visited == Subtree;
}

using FAccept = TFunctionRef<bool(const verse::entity& Owner, const UObject* Implementer)>;

/**
 * FindImplementers for Entities, for the Verse code at CallerPath, or for native code when CallerPath is null.
 * A non-null Accept picks the overload that takes it.
 */
TArray<const UObject*> FindImplementersFor(TConstArrayView<const verse::entity*> Entities, const UClass* StyleType,
	const UE::Core::FWeakVersePath* CallerPath = nullptr, const FAccept* Accept = nullptr)
{
	TArray<const UObject*> Found;
	Found.SetNumZeroed(Entities.Num());
	if (CallerPath && Accept)
	{
		FindImplementers(Entities, *CallerPath, StyleType, *Accept, Found);
	}
	else if (CallerPath)
	{
		FindImplementers(Entities, *CallerPath, StyleType, Found);
	}
	else if (Accept)
	{
		FindImplementers(Entities, StyleType, *Accept, Found);
	}
	else
	{
		FindImplementers(Entities, StyleType, Found);
	}
	return Found;
}

/** Entity's cascade objects for the Verse code at CallerPath, or for native code when CallerPath is null. */
FCascadeObjects CollectFor(const verse::entity& Entity, const UE::Core::FWeakVersePath* CallerPath)
{
	FCascadeObjects Objects;
	if (CallerPath)
	{
		CollectCascadeObjects(Entity, *CallerPath, Objects);
	}
	else
	{
		CollectCascadeObjects(Entity, Objects);
	}
	return Objects;
}

/** The entity each cascade object in the subtree at Root belongs to. */
TMap<const UObject*, const verse::entity*> CollectOwners(const verse::entity& Root,
	const UE::Core::FWeakVersePath* CallerPath)
{
	TMap<const UObject*, const verse::entity*> Owners;
	for (const verse::entity* Entity : CollectSubtree(Root))
	{
		for (const UObject* Object : CollectFor(*Entity, CallerPath))
		{
			Owners.Add(Object, Entity);
		}
	}
	return Owners;
}

/**
 * The nearest implementer Accept takes, found as a consumer finds it without the overloads that take Accept:
 * FindCascadedStyle from Entity, then FindCascadedStyle from each implementer Accept rejects, until Accept takes one or
 * nothing is left. Owners gives Accept each implementer's entity. Has no lambdas, as the Verse VM runs it closed.
 */
const UObject* FindAcceptedByWalkingOn(FAutomationTestBase& Test, const verse::entity& Entity, const UClass* StyleType,
	const UE::Core::FWeakVersePath* CallerPath, const TMap<const UObject*, const verse::entity*>& Owners, FAccept Accept)
{
	const UObject* Implementer = CallerPath ? FindCascadedStyle(&Entity, *CallerPath, StyleType)
		: FindCascadedStyle(&Entity, StyleType);
	for (int32 Steps = 0; Implementer; ++Steps)
	{
		const verse::entity* Owner = Owners.FindRef(Implementer);
		// Each step passes one implementer, so more steps than cascade objects means the walk does not end.
		if (!Owner || Steps > Owners.Num())
		{
			Test.AddError(FString::Printf(TEXT("Walking on from %s for %s: %s"), *Entity.GetName(),
				*StyleType->GetName(), Owner ? TEXT("the walk does not end") : TEXT("an implementer outside the tree")));
			return nullptr;
		}
		if (Accept(*Owner, Implementer))
		{
			return Implementer;
		}
		Implementer = CallerPath ? FindCascadedStyle(Implementer, *CallerPath, StyleType)
			: FindCascadedStyle(Implementer, StyleType);
	}
	return nullptr;
}

/** Whether the cascade matches Object for StyleType: an interface its class implements or a class it derives from. */
bool IsOfStyleType(const UObject& Object, const UClass& StyleType)
{
	return StyleType.HasAnyClassFlags(CLASS_Interface) ? Object.GetClass()->ImplementsInterface(&StyleType)
		: Object.GetClass()->IsChildOf(&StyleType);
}

/** The style scope among Entity's components as the Verse code at CallerPath sees them, or as native code does. */
const verse::style_scope_component* FindComponentScope(const verse::entity& Entity,
	const UE::Core::FWeakVersePath* CallerPath)
{
	TArray<TNonNullPtr<verse::component>> Components;
	if (CallerPath)
	{
		Entity.GetComponents(Components, EEntityIterationFlags::IncludePending, *CallerPath);
	}
	else
	{
		Entity.GetComponents(Components, EEntityIterationFlags::IncludePending);
	}
	for (const TNonNullPtr<verse::component>& Component : Components)
	{
		if (const verse::style_scope_component* Scope = Cast<verse::style_scope_component>(Component.Get()))
		{
			return Scope;
		}
	}
	return nullptr;
}

/**
 * Whether Scope's escape list lets StyleType out of it: an entry that is StyleType or one of its bases, and for
 * has_cascading_style only an entry of has_cascading_style itself.
 */
bool ScopeLetsThrough(const verse::style_scope_component& Scope, const UClass& StyleType)
{
	const bool bRootType = &StyleType == verse::has_cascading_style::StaticClass();
	return Scope.EscapeStyleTypes.Get().ContainsByPredicate([&StyleType, bRootType](const verse::castable_type& Type)
	{
		const UClass* Escape = Type.AsUEClassNullableUnsafeDoNotUse();
		return Escape && (Escape == &StyleType
			|| (!bRootType && (StyleType.IsChildOf(Escape) || StyleType.ImplementsInterface(Escape))));
	});
}

/**
 * Checks that the overloads with Accept find, for every entity of InOrder (a whole tree, parents first), what
 * FindAcceptedByWalkingOn finds. The Accepts reject the implementers marked unset: none, the nearest implementer of each
 * entity (Nearest, from the overloads without Accept), alternate halves of the tree's implementers, and all of them.
 * Each also rejects an Owner that is not the implementer's entity, so a wrong Owner shows as a mismatch.
 */
void TestAcceptMatchesWalkingOn(FAutomationTestBase& Test, const FString& What,
	TConstArrayView<const verse::entity*> InOrder, const UClass* StyleType, const UE::Core::FWeakVersePath* CallerPath,
	const TMap<const UObject*, const verse::entity*>& Owners, const TMap<const verse::entity*, const UObject*>& Nearest)
{
	TArray<const UObject*> Implementers;
	for (const verse::entity* Entity : InOrder)
	{
		for (const UObject* Object : CollectFor(*Entity, CallerPath))
		{
			if (IsOfStyleType(*Object, *StyleType))
			{
				Implementers.Add(Object);
			}
		}
	}
	struct FUnsetCase
	{
		const TCHAR* Name;
		TSet<const UObject*> Unset;
	};
	FUnsetCase Cases[] = {{TEXT("none unset")}, {TEXT("nearest unset")}, {TEXT("even unset")}, {TEXT("odd unset")},
		{TEXT("all unset")}};
	for (const TPair<const verse::entity*, const UObject*>& Pair : Nearest)
	{
		if (Pair.Value)
		{
			Cases[1].Unset.Add(Pair.Value);
		}
	}
	for (int32 Index = 0; Index < Implementers.Num(); ++Index)
	{
		Cases[Index % 2 == 0 ? 2 : 3].Unset.Add(Implementers[Index]);
		Cases[4].Unset.Add(Implementers[Index]);
	}

	TArray<const verse::entity*> Reversed(InOrder);
	Algo::Reverse(Reversed);
	for (const FUnsetCase& Case : Cases)
	{
		const FString CaseWhat = FString::Printf(TEXT("%s, %s"), *What, Case.Name);
		auto AcceptSet = [&Test, &Owners, &Case, &CaseWhat](const verse::entity& Owner, const UObject* Implementer)
		{
			const verse::entity* const* Known = Owners.Find(Implementer);
			if (!Known)
			{
				// Owners holds only the cascade objects the caller can reach.
				Test.AddError(FString::Printf(TEXT("%s: Accept is passed %s, which the caller can't reach"), *CaseWhat,
					*GetNameSafe(Implementer)));
				return false;
			}
			return *Known == &Owner && !Case.Unset.Contains(Implementer);
		};
		const FAccept Accept(AcceptSet);
		TMap<const verse::entity*, const UObject*> Expected;
		for (const verse::entity* Entity : InOrder)
		{
			Expected.Add(Entity, FindAcceptedByWalkingOn(Test, *Entity, StyleType, CallerPath, Owners, Accept));
		}
		const bool bNoneUnset = Case.Unset.IsEmpty();
		const bool bAllUnset = Case.Unset.Num() == Implementers.Num();
		for (const verse::entity* Entity : InOrder)
		{
			if (bNoneUnset)
			{
				Test.TestTrue(FString::Printf(TEXT("%s: walking on finds the nearest implementer of %s"), *CaseWhat,
					*Entity->GetName()), Expected[Entity] == Nearest.FindRef(Entity));
			}
			if (bAllUnset)
			{
				Test.TestNull(FString::Printf(TEXT("%s: walking on finds nothing for %s"), *CaseWhat, *Entity->GetName()),
					Expected[Entity]);
			}
		}

		const TArray<const UObject*> Found = FindImplementersFor(InOrder, StyleType, CallerPath, &Accept);
		const TArray<const UObject*> FoundReversed = FindImplementersFor(Reversed, StyleType, CallerPath, &Accept);
		for (int32 Index = 0; Index < InOrder.Num(); ++Index)
		{
			Test.TestTrue(FString::Printf(TEXT("%s: FindImplementers with Accept matches walking on, on %s"), *CaseWhat,
				*InOrder[Index]->GetName()), Found[Index] == Expected[InOrder[Index]]);
			Test.TestTrue(FString::Printf(TEXT("%s: FindImplementers with Accept in reverse order matches on %s"),
				*CaseWhat, *Reversed[Index]->GetName()), FoundReversed[Index] == Expected[Reversed[Index]]);
		}

		for (const verse::entity* SubtreeRoot : InOrder)
		{
			TArray<const verse::entity*> Visited;
			auto Visitor = [&](const verse::entity& Entity, const UObject* Implementer)
			{
				Visited.Add(&Entity);
				const FString VisitWhat = FString::Printf(
					TEXT("%s: subtree walk with Accept from %s matches walking on, on %s"), *CaseWhat,
					*SubtreeRoot->GetName(), *Entity.GetName());
				const UObject* const* Single = Expected.Find(&Entity);
				if (!Single)
				{
					Test.AddError(VisitWhat);
					return;
				}
				Test.TestTrue(VisitWhat, *Single == Implementer);
			};
			if (CallerPath)
			{
				ForEachImplementerInSubtree(*SubtreeRoot, *CallerPath, StyleType, Accept, Visitor);
			}
			else
			{
				ForEachImplementerInSubtree(*SubtreeRoot, StyleType, Accept, Visitor);
			}
			Test.TestTrue(FString::Printf(TEXT("%s: subtree walk with Accept from %s visits each subtree entity once"),
				*CaseWhat, *SubtreeRoot->GetName()), VisitsEachOnce(MoveTemp(Visited), *SubtreeRoot));
		}
	}
}

/**
 * Checks, for every entity in the tree at Root and every one of StyleTypes, that FindImplementers and
 * ForEachImplementerInSubtree find what FindCascadedStyle finds for the entity alone. An entity carries no style, so
 * FindCascadedStyle from it is FindImplementer's walk over the entity's whole cascade. Then walks on from each implementer
 * found, as a style that reads the style cascaded down to it does, and checks the overloads with Accept with
 * TestAcceptMatchesWalkingOn. A null CallerPath checks the native overloads.
 */
void TestBatchedMatchesSingle(FAutomationTestBase& Test, const TCHAR* Tree, verse::entity& Root,
	TConstArrayView<UClass*> StyleTypes, const UE::Core::FWeakVersePath* CallerPath)
{
	auto Cascaded = [CallerPath](const UObject* Self, const UClass* StyleType)
	{
		return CallerPath ? FindCascadedStyle(Self, *CallerPath, StyleType) : FindCascadedStyle(Self, StyleType);
	};
	auto Walk = [CallerPath](const verse::entity& SubtreeRoot, const UClass* StyleType,
		TFunctionRef<void(const verse::entity&, const UObject*)> Visitor)
	{
		if (CallerPath)
		{
			ForEachImplementerInSubtree(SubtreeRoot, *CallerPath, StyleType, Visitor);
		}
		else
		{
			ForEachImplementerInSubtree(SubtreeRoot, StyleType, Visitor);
		}
	};

	const TArray<const verse::entity*> InOrder = CollectSubtree(Root);
	// Children before their parents, so that the memo fills from the other end.
	TArray<const verse::entity*> Reversed = InOrder;
	Algo::Reverse(Reversed);
	const TMap<const UObject*, const verse::entity*> Owners = CollectOwners(Root, CallerPath);

	for (UClass* StyleType : StyleTypes)
	{
		const FString What = FString::Printf(TEXT("%s, %s, %s"), Tree, *StyleType->GetName(),
			CallerPath ? TEXT("caller path") : TEXT("native"));
		TMap<const verse::entity*, const UObject*> Expected;
		for (const verse::entity* Entity : InOrder)
		{
			Expected.Add(Entity, Cascaded(Entity, StyleType));
		}

		const TArray<const UObject*> Found = FindImplementersFor(InOrder, StyleType, CallerPath);
		const TArray<const UObject*> FoundReversed = FindImplementersFor(Reversed, StyleType, CallerPath);
		for (int32 Index = 0; Index < InOrder.Num(); ++Index)
		{
			Test.TestTrue(FString::Printf(TEXT("%s: FindImplementers matches FindCascadedStyle on %s"), *What,
				*InOrder[Index]->GetName()), Found[Index] == Expected[InOrder[Index]]);
			Test.TestTrue(FString::Printf(TEXT("%s: FindImplementers in reverse order matches on %s"), *What,
				*Reversed[Index]->GetName()), FoundReversed[Index] == Expected[Reversed[Index]]);
		}

		for (const verse::entity* SubtreeRoot : InOrder)
		{
			TArray<const verse::entity*> Visited;
			Walk(*SubtreeRoot, StyleType, [&](const verse::entity& Entity, const UObject* Implementer)
			{
				const UObject* const* Single = Expected.Find(&Entity);
				Test.TestTrue(FString::Printf(TEXT("%s: subtree walk from %s matches FindCascadedStyle on %s"), *What,
					*SubtreeRoot->GetName(), *Entity.GetName()), Single && *Single == Implementer);
				Test.TestTrue(FString::Printf(TEXT("%s: ForEachImplementerInSubtree from %s visits %s after its parent"),
					*What, *SubtreeRoot->GetName(), *Entity.GetName()),
					&Entity == SubtreeRoot || Visited.Contains(Entity.GetParentNative()));
				Visited.Add(&Entity);
			});
			Test.TestTrue(FString::Printf(TEXT("%s: ForEachImplementerInSubtree from %s visits each subtree entity once"),
				*What, *SubtreeRoot->GetName()), VisitsEachOnce(MoveTemp(Visited), *SubtreeRoot));
		}

		// FindCascadedStyle(Component) from an implementer the batch found: the next implementer on its entity, else null
		// where the entity's style scope keeps StyleType out, else the cascade from the entity's parent.
		for (const TPair<const verse::entity*, const UObject*>& Pair : Expected)
		{
			const UObject* Implementer = Pair.Value;
			const verse::entity* const* Owner = Implementer ? Owners.Find(Implementer) : nullptr;
			if (!Owner)
			{
				continue;
			}
			const FCascadeObjects Objects = CollectFor(**Owner, CallerPath);
			const UObject* NextOnEntity = nullptr;
			for (int32 Index = Objects.IndexOfByKey(Implementer) + 1; Index < Objects.Num() && !NextOnEntity; ++Index)
			{
				if (IsOfStyleType(*Objects[Index], *StyleType))
				{
					NextOnEntity = Objects[Index];
				}
			}
			const UObject* WalkedOn = Cascaded(Implementer, StyleType);
			if (NextOnEntity)
			{
				Test.TestTrue(FString::Printf(TEXT("%s: walking on from %s finds the next implementer on its entity"),
					*What, *Implementer->GetName()), WalkedOn == NextOnEntity);
				continue;
			}
			const verse::entity* Parent = (*Owner)->GetParentNative();
			const verse::style_scope_component* Scope = FindComponentScope(**Owner, CallerPath);
			if (Scope && !ScopeLetsThrough(*Scope, *StyleType))
			{
				Test.TestNull(FString::Printf(TEXT("%s: walking on from %s stops at its entity's scope"), *What,
					*Implementer->GetName()), WalkedOn);
				continue;
			}
			const UObject* FromParent = Parent ? FindImplementersFor({Parent}, StyleType, CallerPath)[0] : nullptr;
			Test.TestTrue(FString::Printf(TEXT("%s: walking on from %s matches FindImplementers on its entity's parent"),
				*What, *Implementer->GetName()), WalkedOn == FromParent);
		}

		TestAcceptMatchesWalkingOn(Test, What, InOrder, StyleType, CallerPath, Owners, Expected);
	}
}

void TestBatchedMatchesSingleBoth(FAutomationTestBase& Test, const TCHAR* Tree, verse::entity& Root,
	TConstArrayView<UClass*> StyleTypes, const UE::Core::FWeakVersePath& CallerPath)
{
	TestBatchedMatchesSingle(Test, Tree, Root, StyleTypes, &CallerPath);
	TestBatchedMatchesSingle(Test, Tree, Root, StyleTypes, nullptr);
}

/** The style types the batched tests check: interfaces, a derived interface, classes and has_cascading_style. */
TArray<UClass*> GetBatchedStyleTypes()
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	return {Types.InterfaceA, Types.InterfaceB, Types.DerivedA, Types.ClassA, Types.ClassB, Types.ClassDerivedA,
		Types.ComponentA, verse::has_cascading_style::StaticClass()};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleBatchedCascadeTest, "SceneGraph.Style.BatchedQueries.Cascade", TestFlags)
bool FStyleBatchedCascadeTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	// Root
	//   Styled: ComponentA, ComponentB; StyledA, StyledDerivedA, a plain object
	//     Scoped: empty scope; ScopedB
	//       Inner: no style
	//         InnerScoped: empty scope
	//           Deep
	//       InnerStyled: InnerDerivedA
	//     Unstyled: no style
	//       UnstyledChild
	//   Bare: no components
	//     BareChild: ComponentA
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Styled = NewChildEntity(*Root);
	verse::entity* Scoped = Styled ? NewChildEntity(*Styled) : nullptr;
	verse::entity* Inner = Scoped ? NewChildEntity(*Scoped) : nullptr;
	verse::entity* InnerScoped = Inner ? NewChildEntity(*Inner) : nullptr;
	verse::entity* Deep = InnerScoped ? NewChildEntity(*InnerScoped) : nullptr;
	verse::entity* InnerStyled = Scoped ? NewChildEntity(*Scoped) : nullptr;
	verse::entity* Unstyled = Styled ? NewChildEntity(*Styled) : nullptr;
	verse::entity* UnstyledChild = Unstyled ? NewChildEntity(*Unstyled) : nullptr;
	verse::entity* Bare = NewChildEntity(*Root);
	verse::entity* BareChild = Bare ? NewChildEntity(*Bare) : nullptr;
	// Each pointer is checked on its own so that static analysis sees every one dereferenced below as non-null.
	if (!Styled || !Scoped || !Inner || !InnerScoped || !Deep || !InnerStyled || !Unstyled || !UnstyledChild || !Bare
		|| !BareChild)
	{
		AddError(TEXT("Tree attached"));
		return false;
	}
	const verse::component* StyledComponentA = AddStyleComponent(*this, *Styled, Types.ComponentA);
	AddStyleComponent(*this, *Styled, Types.ComponentB);
	AddStyleComponent(*this, *BareChild, Types.ComponentA);
	verse::component* InnerPlain = NewObject<verse::lambda_test_component>(Inner);
	verse::component* UnstyledPlain = NewObject<verse::test_component>(Unstyled);
	if (!TestTrue(TEXT("Components attached"),
			Inner->AddComponentsNative({InnerPlain}) && Unstyled->AddComponentsNative({UnstyledPlain}))
		|| !TestNotNull(TEXT("Scope attached"), AddScope(*Scoped, {}))
		|| !TestNotNull(TEXT("Inner scope attached"), AddScope(*InnerScoped, {})))
	{
		return false;
	}
	FScopedStyleTest ScopedStyles;
	UObject* RootA = NewStyleObject(Types.ClassA);
	UObject* RootB = NewStyleObject(Types.ClassB);
	UObject* StyledA = NewStyleObject(Types.ClassA);
	UObject* StyledDerivedA = NewStyleObject(Types.ClassDerivedA);
	UObject* ScopedB = NewStyleObject(Types.ClassB);
	UObject* InnerDerivedA = NewStyleObject(Types.ClassDerivedA);
	SetTestStyleObjects(*Root, {RootA, RootB});
	SetTestStyleObjects(*Styled, {StyledA, StyledDerivedA, NewStyleObject(Types.Plain)});
	SetTestStyleObjects(*Scoped, {ScopedB});
	SetTestStyleObjects(*InnerStyled, {InnerDerivedA});
	// Only components scope an entity: a test style object that is a scope component is no scope.
	verse::style_scope_component* TestObjectScope = NewObject<verse::style_scope_component>(Bare);
	TestObjectScope->EscapeStyleTypes.Set(TArray<verse::castable_type>(), TestObjectScope);
	SetTestStyleObjects(*Bare, {TestObjectScope});

	TestTrue(TEXT("The root finds its own object"), FindImplementersFor({Root}, Types.InterfaceA)[0] == RootA);
	TestTrue(TEXT("A component comes before the entity's other objects"),
		FindImplementersFor({UnstyledChild}, Types.InterfaceA)[0] == (bStyleComponents ? StyledComponentA : StyledA));
	TestTrue(TEXT("A class style type skips components of other classes"),
		FindImplementersFor({UnstyledChild}, Types.ClassA)[0] == StyledA);
	TestTrue(TEXT("The scoped entity's own objects cascade inside the scope"),
		FindImplementersFor({Inner}, Types.InterfaceB)[0] == ScopedB);
	TestNull(TEXT("An empty scope keeps the objects above it out"), FindImplementersFor({Inner}, Types.InterfaceA)[0]);
	TestNull(TEXT("A second empty scope keeps out the objects of the first"),
		FindImplementersFor({Deep}, verse::has_cascading_style::StaticClass())[0]);
	TestTrue(TEXT("An object inside a scope cascades"),
		FindImplementersFor({InnerStyled}, Types.DerivedA)[0] == InnerDerivedA);
	TestTrue(TEXT("Entities without style pass the root's objects down, past a test object that is a scope component"),
		FindImplementersFor({BareChild}, Types.InterfaceB)[0] == RootB);
	TestNull(TEXT("The scope of Self's entity keeps the objects above it out of Self's cascade, though Self comes after it"),
		FindCascadedStyle(ScopedB, Types.InterfaceA));
	TestTrue(TEXT("and lets in what is on Self's entity after Self"),
		FindCascadedStyle(StyledA, Types.InterfaceA) == StyledDerivedA);

	// Accept: a rejected implementer does not end the cascade, and a scope still does.
	auto AcceptOnlyStyledDerivedA = [StyledDerivedA](const verse::entity&, const UObject* Implementer)
	{
		return Implementer == StyledDerivedA;
	};
	auto RejectStyled = [Styled](const verse::entity& Owner, const UObject*)
	{
		return &Owner != Styled;
	};
	auto RejectInnerDerivedA = [InnerDerivedA](const verse::entity&, const UObject* Implementer)
	{
		return Implementer != InnerDerivedA;
	};
	auto RejectAll = [](const verse::entity&, const UObject*)
	{
		return false;
	};
	auto AcceptAll = [](const verse::entity&, const UObject*)
	{
		return true;
	};
	const FAccept OnlyStyledDerivedA(AcceptOnlyStyledDerivedA);
	const FAccept NotStyled(RejectStyled);
	const FAccept NotInnerDerivedA(RejectInnerDerivedA);
	const FAccept TakesNone(RejectAll);
	const FAccept TakesAll(AcceptAll);
	TestTrue(TEXT("Accept: past a rejected implementer, the next one on the same entity is taken"),
		FindImplementersFor({UnstyledChild}, Types.InterfaceA, nullptr, &OnlyStyledDerivedA)[0] == StyledDerivedA);
	TestTrue(TEXT("Accept: past the rejected implementers of an entity, its parent's implementer is taken"),
		FindImplementersFor({UnstyledChild}, Types.InterfaceA, nullptr, &NotStyled)[0] == RootA);
	TestTrue(TEXT("Accept: above the scope there is an implementer of DerivedA"),
		FindImplementersFor({Unstyled}, Types.DerivedA)[0] == StyledDerivedA);
	TestNull(TEXT("Accept: past a rejected implementer below a scope that keeps the style type out, nothing is taken"),
		FindImplementersFor({InnerStyled}, Types.DerivedA, nullptr, &NotInnerDerivedA)[0]);
	TestNull(TEXT("Accept: rejecting every implementer takes nothing"),
		FindImplementersFor({UnstyledChild}, Types.InterfaceA, nullptr, &TakesNone)[0]);
	TestTrue(TEXT("Accept: taking every implementer takes the nearest"),
		FindImplementersFor({UnstyledChild}, Types.InterfaceA, nullptr, &TakesAll)[0]
			== FindImplementersFor({UnstyledChild}, Types.InterfaceA)[0]);
	const UObject* WalkedUnstyledChild = nullptr;
	ForEachImplementerInSubtree(*Styled, Types.InterfaceA, NotStyled,
		[UnstyledChild, &WalkedUnstyledChild](const verse::entity& Entity, const UObject* Implementer)
		{
			if (&Entity == UnstyledChild)
			{
				WalkedUnstyledChild = Implementer;
			}
		});
	TestTrue(TEXT("Accept: the subtree walk also takes the parent's implementer past the rejected ones"),
		WalkedUnstyledChild == RootA);

	const FEntityTestHelpers::FScopedVerseCaller VerseCaller;
	const FScopedAccessSpecifiers NotEnforced(/*bEnforce*/ false, /*bHideEpicInternal*/ false);
	TestBatchedMatchesSingleBoth(*this, TEXT("Cascade"), *Root, GetBatchedStyleTypes(), VerseCaller.GetPath());

	const verse::entity* WithNull[] = {Deep, nullptr, BareChild};
	const UObject* Found[] = {RootA, RootA, RootA};
	FindImplementers(WithNull, Types.InterfaceB, Found);
	TestTrue(TEXT("A null entity finds nothing and the others still resolve"),
		!Found[0] && !Found[1] && Found[2] == RootB);
	FindImplementers(WithNull, nullptr, Found);
	TestTrue(TEXT("A null style type finds nothing"), !Found[0] && !Found[1] && !Found[2]);
	TArray<const verse::entity*> Visited;
	bool bAllNull = true;
	ForEachImplementerInSubtree(*Root, nullptr, [&Visited, &bAllNull](const verse::entity& Entity,
		const UObject* Implementer)
	{
		Visited.Add(&Entity);
		bAllNull &= !Implementer;
	});
	TestTrue(TEXT("A subtree walk for a null style type visits each entity once, with nothing"),
		VisitsEachOnce(MoveTemp(Visited), *Root) && bAllNull);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleBatchedComponentAccessTest, "SceneGraph.Style.BatchedQueries.ComponentAccess",
	TestFlags)
bool FStyleBatchedComponentAccessTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Child = NewChildEntity(*Root);
	verse::entity* Grandchild = Child ? NewChildEntity(*Child) : nullptr;
	if (!TestNotNull(TEXT("Grandchild attached"), Grandchild))
	{
		return false;
	}
	verse::style_scope_component* HiddenScope = NewObject<verse::style_scope_component>(Child);
	HiddenScope->EscapeStyleTypes.Set(TArray<verse::castable_type>(), HiddenScope);
	verse::component* Visible = NewObject<verse::lambda_test_component>(Child);
	const verse::component* HiddenB = AddStyleComponent(*this, *Child, Types.ComponentB, EVerseAccessLevel::EpicInternal);
	if (!TestTrue(TEXT("epic_internal scope attached"),
			Child->AddComponentsNative({HiddenScope}, EVerseAccessLevel::EpicInternal))
		|| !TestTrue(TEXT("public component attached"), Child->AddComponentsNative({Visible})))
	{
		return false;
	}
	FScopedStyleTest ScopedStyles;
	UObject* RootA = NewStyleObject(Types.ClassA);
	SetTestStyleObjects(*Root, {RootA});

	const FEntityTestHelpers::FScopedVerseCaller VerseCaller;
	const UE::Core::FWeakVersePath& CallerPath = VerseCaller.GetPath();
	const FScopedAccessSpecifiers HiddenEpicInternal(/*bEnforce*/ true, /*bHideEpicInternal*/ true);

	const verse::entity* Entities[] = {Grandchild};
	const UObject* Found[] = {nullptr};
	FindImplementers(Entities, CallerPath, Types.InterfaceA, Found);
	TestTrue(TEXT("A scope the caller cannot access does not stop the caller's cascade"), Found[0] == RootA);
	TestNull(TEXT("Native code sees the scope"), FindImplementersFor({Grandchild}, Types.InterfaceA)[0]);
	if constexpr (bStyleComponents)
	{
		FindImplementers(Entities, CallerPath, Types.InterfaceB, Found);
		TestNull(TEXT("A component the caller cannot access does not cascade to it"), Found[0]);
		TestTrue(TEXT("Native code sees the component"),
			HiddenB && FindImplementersFor({Grandchild}, Types.InterfaceB)[0] == HiddenB);
	}

	TestBatchedMatchesSingleBoth(*this, TEXT("ComponentAccess"), *Root, GetBatchedStyleTypes(), CallerPath);
	return true;
}

/** What the native ForEachImplementerInSubtree finds for each entity it visits from Root. */
TMap<const verse::entity*, const UObject*> WalkSubtree(const verse::entity& Root, const UClass* StyleType)
{
	TMap<const verse::entity*, const UObject*> Visited;
	auto Visitor = [&Visited](const verse::entity& Entity, const UObject* Implementer)
	{
		Visited.Add(&Entity, Implementer);
	};
	ForEachImplementerInSubtree(Root, StyleType, Visitor);
	return Visited;
}

/**
 * Walks the subtree at Root natively for InterfaceA and, from each entity visited, runs FindImplementers,
 * FindCascadedStyle and a nested ForEachImplementerInSubtree for CallerPath, checking each against FindCascadedStyle
 * before the walk. Also runs the native overloads with an Accept that calls FindCascadedStyle itself, before and during
 * the walk, checking them against FindAcceptedByWalkingOn before the walk. The visitors and Accept are made at the top
 * of this function, as the Verse VM can run it inside a transaction.
 */
void TestReentrantWalk(FAutomationTestBase& Test, const TCHAR* Where, const verse::entity& Root,
	const UE::Core::FWeakVersePath& CallerPath)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	const TArray<const verse::entity*> Entities = CollectSubtree(Root);
	TMap<const verse::entity*, const UObject*> ExpectedA;
	TMap<const verse::entity*, const UObject*> ExpectedB;
	for (const verse::entity* Entity : Entities)
	{
		ExpectedA.Add(Entity, FindCascadedStyle(Entity, Types.InterfaceA));
		ExpectedB.Add(Entity, FindCascadedStyle(Entity, CallerPath, Types.InterfaceB));
	}

	TArray<const verse::entity*> NestedVisited;
	int32 NestedMismatches = 0;
	auto NestedVisitor = [&ExpectedB, &NestedVisited, &NestedMismatches](const verse::entity& Entity,
		const UObject* Implementer)
	{
		NestedVisited.Add(&Entity);
		const UObject* const* Expected = ExpectedB.Find(&Entity);
		NestedMismatches += !Expected || *Expected != Implementer ? 1 : 0;
	};
	const TFunctionRef<void(const verse::entity&, const UObject*)> NestedWalk(NestedVisitor);

	// Takes an implementer of InterfaceA only where an InterfaceB style cascades down to it.
	auto ReentrantAccept = [&CallerPath, &Types](const verse::entity&, const UObject* Implementer)
	{
		return FindCascadedStyle(Implementer, CallerPath, Types.InterfaceB) != nullptr;
	};
	const FAccept Accept(ReentrantAccept);
	const TMap<const UObject*, const verse::entity*> Owners = CollectOwners(Root, nullptr);
	TMap<const verse::entity*, const UObject*> ExpectedAccepted;
	for (const verse::entity* Entity : Entities)
	{
		ExpectedAccepted.Add(Entity, FindAcceptedByWalkingOn(Test, *Entity, Types.InterfaceA, nullptr, Owners, Accept));
	}
	int32 NumTaken = 0;
	int32 NumRejected = 0;
	for (const verse::entity* Entity : Entities)
	{
		NumTaken += ExpectedAccepted[Entity] ? 1 : 0;
		NumRejected += ExpectedAccepted[Entity] != ExpectedA[Entity] ? 1 : 0;
	}
	Test.TestTrue(FString::Printf(TEXT("%s: the re-entrant Accept takes some nearest implementers and rejects others"),
		Where), NumTaken > 0 && NumRejected > 0);
	int32 AcceptedMismatches = 0;
	TArray<const verse::entity*> AcceptedVisited;
	auto AcceptedVisitor = [&ExpectedAccepted, &AcceptedMismatches, &AcceptedVisited](const verse::entity& Entity,
		const UObject* Implementer)
	{
		AcceptedVisited.Add(&Entity);
		const UObject* const* Expected = ExpectedAccepted.Find(&Entity);
		AcceptedMismatches += !Expected || *Expected != Implementer ? 1 : 0;
	};
	const TFunctionRef<void(const verse::entity&, const UObject*)> AcceptedWalk(AcceptedVisitor);
	const TArray<const UObject*> Accepted = FindImplementersFor(Entities, Types.InterfaceA, nullptr, &Accept);
	for (int32 Index = 0; Index < Entities.Num(); ++Index)
	{
		Test.TestTrue(FString::Printf(TEXT("%s: FindImplementers with a re-entrant Accept matches walking on, on %s"),
			Where, *Entities[Index]->GetName()), Accepted[Index] == ExpectedAccepted.FindRef(Entities[Index]));
	}
	ForEachImplementerInSubtree(Root, Types.InterfaceA, Accept, AcceptedWalk);
	Test.TestEqual(FString::Printf(TEXT("%s: a subtree walk with a re-entrant Accept matches walking on"), Where),
		AcceptedMismatches, 0);
	Test.TestTrue(FString::Printf(TEXT("%s: a subtree walk with a re-entrant Accept visits every entity once"), Where),
		VisitsEachOnce(MoveTemp(AcceptedVisited), Root));

	TArray<const verse::entity*> Visited;
	auto Visitor = [&](const verse::entity& Entity, const UObject* Implementer)
	{
		Visited.Add(&Entity);
		const FString Name = Entity.GetName();
		Test.TestTrue(FString::Printf(TEXT("%s: the outer walk finds InterfaceA for %s"), Where, *Name),
			ExpectedA.FindRef(&Entity) == Implementer);
		Test.TestTrue(FString::Printf(TEXT("%s: FindImplementers mid-walk finds InterfaceB for %s"), Where, *Name),
			FindImplementersFor({&Entity}, Types.InterfaceB, &CallerPath)[0] == ExpectedB.FindRef(&Entity));
		Test.TestTrue(FString::Printf(TEXT("%s: FindCascadedStyle mid-walk finds InterfaceA for %s"), Where, *Name),
			FindCascadedStyle(&Entity, Types.InterfaceA) == Implementer);
		Test.TestTrue(FString::Printf(TEXT("%s: FindImplementers with a re-entrant Accept mid-walk matches for %s"), Where,
			*Name),
			FindImplementersFor({&Entity}, Types.InterfaceA, nullptr, &Accept)[0] == ExpectedAccepted.FindRef(&Entity));
		NestedVisited.Reset();
		NestedMismatches = 0;
		ForEachImplementerInSubtree(Entity, CallerPath, Types.InterfaceB, NestedWalk);
		Test.TestTrue(FString::Printf(
			TEXT("%s: a nested walk from %s visits each entity of its subtree once and finds InterfaceB for each"), Where,
			*Name), VisitsEachOnce(NestedVisited, Entity) && NestedMismatches == 0);
	};
	ForEachImplementerInSubtree(Root, Types.InterfaceA, Visitor);
	Test.TestTrue(FString::Printf(TEXT("%s: the outer walk visits every entity once"), Where),
		VisitsEachOnce(MoveTemp(Visited), Root));
}

/**
 * Builds the re-entrancy tree under Root:
 * Root (RootA, RootB)
 *   Scoped: empty scope; ScopedA
 *     ScopedChild
 *   Plain
 *     PlainChild: PlainB
 *       PlainGrandchild
 */
bool BuildReentrancyTree(verse::entity& Root)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Scoped = NewChildEntity(Root);
	verse::entity* ScopedChild = Scoped ? NewChildEntity(*Scoped) : nullptr;
	verse::entity* Plain = NewChildEntity(Root);
	verse::entity* PlainChild = Plain ? NewChildEntity(*Plain) : nullptr;
	verse::entity* PlainGrandchild = PlainChild ? NewChildEntity(*PlainChild) : nullptr;
	if (!ScopedChild || !PlainGrandchild || !AddScope(*Scoped, {}))
	{
		return false;
	}
	SetTestStyleObjects(Root, {NewStyleObject(Types.ClassA), NewStyleObject(Types.ClassB)});
	SetTestStyleObjects(*Scoped, {NewStyleObject(Types.ClassA)});
	SetTestStyleObjects(*PlainChild, {NewStyleObject(Types.ClassB)});
	return true;
}

#if WITH_AUTOMATION_WORKER
/**
 * Runs TestReentrantWalk in the OnInitialized of a component on the root of a re-entrancy tree, which on the Verse VM is
 * inside the Verse transaction. The trigger is made in this function: the Verse VM runs OnInitialized closed, and the
 * AutoRTFM closed copy of a callback exists only when a function with external linkage makes it.
 */
void RunReentrantCase(FAutomationTestBase& Test, UWorld& World, const UE::Core::FWeakVersePath& CallerPath)
{
	verse::entity* Root = NewObject<verse::entity>(&World);
	ON_SCOPE_EXIT
	{
		FEntityTestHelpers::RemoveTedsEntityData(Root);
		FEntityAutomationAccess::Shutdown(Root, &World);
	};
	verse::lambda_test_component* Trigger = NewObject<verse::lambda_test_component>(Root);
	if (!Test.TestTrue(TEXT("World tree built"), BuildReentrancyTree(*Root) && Root->AddComponentsNative({Trigger})))
	{
		return;
	}
	bool bRan = false;
	bool bClosed = false;
	Trigger->OnInitializedFunc = [&]()
	{
		bRan = true;
		bClosed = AutoRTFM::IsClosed();
		TestReentrantWalk(Test, TEXT("During initialization"), *Root, CallerPath);
	};
	FEntityAutomationAccess::NotifyInitialize(Root, &World);
	Test.TestTrue(TEXT("The trigger ran during initialization"), bRan);
	if constexpr (!WITH_VERSE_BPVM)
	{
		Test.TestTrue(TEXT("On the Verse VM it ran inside the transaction"),
			bClosed || !AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
	}
}

/** Whether Parent's GetEntities lists Child for Flags. */
bool ListsChild(const verse::entity& Parent, const verse::entity& Child, EEntityIterationFlags Flags)
{
	TArray<TNonNullPtr<verse::entity>> Children;
	Parent.GetEntities(Children, Flags);
	for (const TNonNullPtr<verse::entity>& Listed : Children)
	{
		if (Listed.Get() == &Child)
		{
			return true;
		}
	}
	return false;
}

/** What the walks see while Moved's move from From to To is pending: neither parent lists Moved, so no walk reaches it. */
void TestDuringPendingMove(FAutomationTestBase& Test, const verse::entity& Root, const verse::entity& From,
	const verse::entity& To, const verse::entity& Moved, const UObject* FromA)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	Test.TestTrue(TEXT("The removal from From is pending"), ListsChild(From, Moved, EEntityIterationFlags::None));
	Test.TestTrue(TEXT("Neither parent lists the moving entity"),
		!ListsChild(From, Moved, EEntityIterationFlags::IncludePending)
		&& !ListsChild(To, Moved, EEntityIterationFlags::IncludePending));
	Test.TestTrue(TEXT("which still names From as its parent"), Moved.GetParentNative() == &From);

	const TMap<const verse::entity*, const UObject*> FromRoot = WalkSubtree(Root, Types.InterfaceA);
	Test.TestTrue(TEXT("A walk from Root visits Root, From and To only"),
		FromRoot.Num() == 3 && FromRoot.Contains(&Root) && FromRoot.Contains(&From) && FromRoot.Contains(&To));
	Test.TestFalse(TEXT("A walk from From does not visit the moving entity"),
		WalkSubtree(From, Types.InterfaceA).Contains(&Moved));
	Test.TestFalse(TEXT("nor does a walk from To"), WalkSubtree(To, Types.InterfaceA).Contains(&Moved));
	Test.TestTrue(TEXT("A walk from the moving entity resolves it through the parent it names"),
		WalkSubtree(Moved, Types.InterfaceA).FindRef(&Moved) == FromA);
	Test.TestTrue(TEXT("and so does FindImplementers"), FindImplementersFor({&Moved}, Types.InterfaceA)[0] == FromA);
}

/**
 * Moves Moved from From to To while the move is pending, in the OnInitialized of a component on From, and checks the
 * subtree walks against what entity::GetEntities lists:
 * Root (RootA)
 *   From: the trigger; FromA
 *     Moved
 *       MovedChild
 *   To: ToA
 * The trigger is made in this function: the Verse VM runs OnInitialized closed, and the AutoRTFM closed copy of a
 * callback exists only when a function with external linkage makes it.
 */
void RunPendingMoveCase(FAutomationTestBase& Test, UWorld& World)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Root = NewObject<verse::entity>(&World);
	ON_SCOPE_EXIT
	{
		FEntityTestHelpers::RemoveTedsEntityData(Root);
		FEntityAutomationAccess::Shutdown(Root, &World);
	};
	verse::entity* From = NewChildEntity(*Root);
	verse::entity* To = NewChildEntity(*Root);
	verse::entity* Moved = From ? NewChildEntity(*From) : nullptr;
	verse::entity* MovedChild = Moved ? NewChildEntity(*Moved) : nullptr;
	// Each pointer is checked on its own so that static analysis sees every one dereferenced below as non-null.
	if (!From || !To || !Moved || !MovedChild)
	{
		Test.AddError(TEXT("Tree attached"));
		return;
	}
	verse::lambda_test_component* Trigger = NewObject<verse::lambda_test_component>(From);
	if (!Test.TestTrue(TEXT("Trigger attached"), From->AddComponentsNative({Trigger})))
	{
		return;
	}
	UObject* RootA = NewStyleObject(Types.ClassA);
	UObject* FromA = NewStyleObject(Types.ClassA);
	UObject* ToA = NewStyleObject(Types.ClassA);
	SetTestStyleObjects(*Root, {RootA});
	SetTestStyleObjects(*From, {FromA});
	SetTestStyleObjects(*To, {ToA});

	bool bRan = false;
	Trigger->OnInitializedFunc = [&]()
	{
		bRan = true;
		To->AddEntitiesNative({Moved});
		TestDuringPendingMove(Test, *Root, *From, *To, *Moved, FromA);
	};
	FEntityAutomationAccess::NotifyInitialize(Root, &World);
	Test.TestTrue(TEXT("The trigger ran during initialization"), bRan);

	Test.TestTrue(TEXT("After the move, Moved names To as its parent"), Moved->GetParentNative() == To);
	const TMap<const verse::entity*, const UObject*> FromTo = WalkSubtree(*To, Types.InterfaceA);
	Test.TestTrue(TEXT("and a walk from To visits it and its child, with To's style"),
		FromTo.FindRef(Moved) == ToA && FromTo.FindRef(MovedChild) == ToA);
	Test.TestFalse(TEXT("A walk from From does not visit it"), WalkSubtree(*From, Types.InterfaceA).Contains(Moved));
}
#endif // WITH_AUTOMATION_WORKER


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleBatchedReentrancyTest, "SceneGraph.Style.BatchedQueries.Reentrancy", TestFlags)
bool FStyleBatchedReentrancyTest::RunTest(const FString& Parameters)
{
	FScopedStyleTest ScopedStyles;
	const FEntityTestHelpers::FScopedVerseCaller VerseCaller;
	const FScopedAccessSpecifiers NotEnforced(/*bEnforce*/ false, /*bHideEpicInternal*/ false);
	verse::entity* Root = NewObject<verse::entity>();
	if (!TestTrue(TEXT("Tree built"), BuildReentrancyTree(*Root)))
	{
		return false;
	}
	TestReentrantWalk(*this, TEXT("Outside a transaction"), *Root, VerseCaller.GetPath());
#if WITH_AUTOMATION_WORKER
	FEntityTestHelpers::FEntityTestContext TestContext;
	UWorld* World = TestContext.TestWorld;
	if (TestNotNull(TEXT("Test world"), World))
	{
		RunReentrantCase(*this, *World, VerseCaller.GetPath());
	}
#endif
	return true;
}

#if WITH_AUTOMATION_WORKER
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleBatchedPendingMoveTest, "SceneGraph.Style.BatchedQueries.PendingMove", TestFlags)
bool FStyleBatchedPendingMoveTest::RunTest(const FString& Parameters)
{
	FEntityTestHelpers::FEntityTestContext TestContext;
	UWorld* World = TestContext.TestWorld;
	if (!TestNotNull(TEXT("Test world"), World))
	{
		return false;
	}
	FScopedStyleTest ScopedStyles;
	RunPendingMoveCase(*this, *World);
	return true;
}
#endif // WITH_AUTOMATION_WORKER

#if WITH_VERSE_BPVM
// The fixtures below pass synthetic classes as verse::castable_type, which only the BPVM accepts:
// the Verse VM looks every native type up among its imports.
// The Verse-path coverage is in the SceneGraphTests MTF Verse tests.

const UObject* Resolve(verse::entity& Entity, UClass* StyleType)
{
	const TOptional<TInterfaceInstance<verse::has_cascading_style>> Found =
		verse::StyleNatives::ResolveEffectiveStyleInternal(TNonNullPtr<verse::entity>(&Entity),
			verse::castable_type(StyleType));
	return Found.IsSet() ? Found.GetValue().GetObject().Get() : nullptr;
}

const UObject* FindCascaded(UObject* Self, UClass* StyleType)
{
	const TOptional<TInterfaceInstance<verse::has_cascading_style>> Found =
		verse::StyleNatives::FindCascadedStyleInternal(
			TInterfaceInstance<verse::has_cascading_style>(Self), verse::castable_type(StyleType));
	return Found.IsSet() ? Found.GetValue().GetObject().Get() : nullptr;
}

/** What the test mergers saw and return. Static because a merger is a plain function. */
struct FTestMergerState
{
	const UObject* Merged = nullptr;
	const UClass* MergedType = nullptr;
	int32 Calls = 0;
	const verse::entity* LastEntity = nullptr;
	int32 LastFirstIndex = INDEX_NONE;
	const UObject* LastFirstObject = nullptr;
	const UClass* LastStyleType = nullptr;

	static FTestMergerState& Get()
	{
		static FTestMergerState State;
		return State;
	}
};

/** Returns FTestMergerState's Merged for MergedType and nothing for every other style type. */
const UObject* TestMerger(const verse::entity& Entity, const UE::Core::FWeakVersePath& CallerPath,
	TConstArrayView<const UObject*> Objects, int32 FirstIndex, const UClass& StyleType)
{
	FTestMergerState& State = FTestMergerState::Get();
	++State.Calls;
	State.LastEntity = &Entity;
	State.LastFirstIndex = FirstIndex;
	State.LastFirstObject = Objects.IsValidIndex(FirstIndex) ? Objects[FirstIndex] : nullptr;
	State.LastStyleType = &StyleType;
	return &StyleType == State.MergedType ? State.Merged : nullptr;
}

/** Registers a merger for one scope and restores the one it replaced, with fresh merger state. */
struct FScopedStyleMerger
{
	explicit FScopedStyleMerger(FEffectiveStyleMerger Merger)
		: Previous(SetEffectiveStyleMerger(Merger))
	{
		FTestMergerState::Get() = FTestMergerState();
	}
	~FScopedStyleMerger()
	{
		SetEffectiveStyleMerger(Previous);
		FTestMergerState::Get() = FTestMergerState();
	}
	FEffectiveStyleMerger Previous;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleMergerResultTest, "SceneGraph.Style.MergerResult", TestFlags)
bool FStyleMergerResultTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Child = NewChildEntity(*Root);
	if (!TestNotNull(TEXT("Child attached"), Child))
	{
		return false;
	}
	FScopedStyleTest Scoped;
	UObject* RootA = NewStyleObject(Types.ClassA);
	UObject* ChildA = NewStyleObject(Types.ClassA);
	UObject* ChildLaterA = NewStyleObject(Types.ClassA);
	SetTestStyleObjects(*Root, {RootA});
	SetTestStyleObjects(*Child, {ChildA, ChildLaterA});

	const FScopedStyleMerger Merger(&TestMerger);
	FTestMergerState& State = FTestMergerState::Get();
	UObject* Merged = NewStyleObject(Types.ClassA);
	State.Merged = Merged;
	State.MergedType = Types.InterfaceA;

	TestTrue(TEXT("ResolveEffectiveStyle returns the merger's object"), Resolve(*Child, Types.InterfaceA) == Merged);
	TestTrue(TEXT("The merger gets the resolved entity"), State.LastEntity == Child);
	TestEqual(TEXT("and its whole cascade"), State.LastFirstIndex, 0);
	TestTrue(TEXT("for the style type asked for"), State.LastStyleType == Types.InterfaceA);

	TestTrue(TEXT("FindCascadedStyle returns the merger's object"), FindCascaded(ChildA, Types.InterfaceA) == Merged);
	TestTrue(TEXT("The merger gets Self's owner"), State.LastEntity == Child);
	TestTrue(TEXT("and the cascade after Self"), State.LastFirstObject == ChildLaterA);
	TestTrue(TEXT("past its owner's objects too"), FindCascaded(ChildLaterA, Types.InterfaceA) == Merged);

	const int32 CallsBefore = State.Calls;
	TestNull(TEXT("Without an implementer the result stays empty"), Resolve(*Child, Types.InterfaceB));
	TestNull(TEXT("for FindCascadedStyle too"), FindCascaded(RootA, Types.InterfaceA));
	TestEqual(TEXT("and the merger is not asked"), State.Calls, CallsBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleMergerDeclinesTest, "SceneGraph.Style.MergerDeclines", TestFlags)
bool FStyleMergerDeclinesTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Child = NewChildEntity(*Root);
	if (!TestNotNull(TEXT("Child attached"), Child))
	{
		return false;
	}
	FScopedStyleTest Scoped;
	UObject* RootB = NewStyleObject(Types.ClassB);
	UObject* ChildB = NewStyleObject(Types.ClassB);
	SetTestStyleObjects(*Root, {RootB});
	SetTestStyleObjects(*Child, {ChildB});

	const FScopedStyleMerger Merger(&TestMerger);
	FTestMergerState& State = FTestMergerState::Get();
	State.Merged = NewStyleObject(Types.ClassA);
	State.MergedType = Types.InterfaceA;

	TestTrue(TEXT("A merger returning nothing keeps the nearest implementer"),
		Resolve(*Child, Types.InterfaceB) == ChildB);
	TestTrue(TEXT("for FindCascadedStyle too"), FindCascaded(ChildB, Types.InterfaceB) == RootB);
	TestEqual(TEXT("The merger was asked both times"), State.Calls, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleMergerUnregisteredTest, "SceneGraph.Style.MergerUnregistered", TestFlags)
bool FStyleMergerUnregisteredTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Child = NewChildEntity(*Root);
	if (!TestNotNull(TEXT("Child attached"), Child))
	{
		return false;
	}
	FScopedStyleTest Scoped;
	UObject* RootA = NewStyleObject(Types.ClassA);
	UObject* ChildA = NewStyleObject(Types.ClassA);
	SetTestStyleObjects(*Root, {RootA});
	SetTestStyleObjects(*Child, {ChildA});

	const FScopedStyleMerger Merger(&TestMerger);
	FTestMergerState& State = FTestMergerState::Get();
	State.Merged = NewStyleObject(Types.ClassA);
	State.MergedType = Types.InterfaceA;
	TestTrue(TEXT("A registered merger replaces the result"), Resolve(*Child, Types.InterfaceA) == State.Merged);

	TestTrue(TEXT("Unregistering returns the registered merger"), SetEffectiveStyleMerger(nullptr) == &TestMerger);
	const int32 CallsBefore = State.Calls;
	TestTrue(TEXT("With no merger, ResolveEffectiveStyle returns the nearest implementer"),
		Resolve(*Child, Types.InterfaceA) == ChildA);
	TestTrue(TEXT("and FindCascadedStyle the next one"), FindCascaded(ChildA, Types.InterfaceA) == RootA);
	TestEqual(TEXT("The unregistered merger is not asked"), State.Calls, CallsBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleClassInfoTest, "SceneGraph.Style.ClassInfo", TestFlags)
bool FStyleClassInfoTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	TestTrue(TEXT("A class implementing a cascading interface is a style object"),
		GetStyleClassInfo(*Types.ClassA).bIsStyleObject);
	TestTrue(TEXT("A class implementing a derived interface is a style object"),
		GetStyleClassInfo(*Types.ClassDerivedA).bIsStyleObject);
	TestFalse(TEXT("A plain class is no style object"), GetStyleClassInfo(*Types.Plain).bIsStyleObject);
	TestFalse(TEXT("An entity is no style object"), GetStyleClassInfo(*verse::entity::StaticClass()).bIsStyleObject);
	const FStyleClassInfo& ScopeInfo = GetStyleClassInfo(*verse::style_scope_component::StaticClass());
	TestTrue(TEXT("style_scope_component is a scope"), ScopeInfo.bIsScope);
	TestFalse(TEXT("style_scope_component is no style object"), ScopeInfo.bIsStyleObject);
	TestFalse(TEXT("An entity is no scope"), GetStyleClassInfo(*verse::entity::StaticClass()).bIsScope);
	const FStyleClassInfo* const FirstClassAInfo = &GetStyleClassInfo(*Types.ClassA);
	TestTrue(TEXT("The class info is cached"), &GetStyleClassInfo(*Types.ClassA) == FirstClassAInfo);

	ResetStyleClassInfoCache();
	TestTrue(TEXT("A reset rebuilds the class info"), GetStyleClassInfo(*Types.ClassA).bIsStyleObject);

	UClass* ScopeClass = verse::style_scope_component::StaticClass();
	TestNotNull(TEXT("A Verse field is found by its Verse name"),
		FindVerseProperty(*ScopeClass, TEXT("EscapeStyleTypes")));
	TestNull(TEXT("Verse names are case-sensitive"), FindVerseProperty(*ScopeClass, TEXT("escapestyletypes")));
	TestNull(TEXT("An unknown name is no field"), FindVerseProperty(*ScopeClass, TEXT("NoSuchField")));
	TestNull(TEXT("A missing field stays missing on the cached lookup"),
		FindVerseProperty(*ScopeClass, TEXT("NoSuchField")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleCascadeObjectsTest, "SceneGraph.Style.CascadeObjects", TestFlags)
bool FStyleCascadeObjectsTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Entity = NewObject<verse::entity>();
	verse::style_scope_component* First = AddScope(*Entity, {});
	// An entity holds one component per class.
	verse::component* Second = NewObject<verse::lambda_test_component>(Entity);
	if (!TestNotNull(TEXT("First component attached"), First)
		|| !TestTrue(TEXT("Second component attached"), Entity->AddComponentsNative({Second})))
	{
		return false;
	}
	FScopedStyleTest Scoped;
	UObject* TestObject = NewStyleObject(Types.ClassA);
	SetTestStyleObjects(*Entity, {TestObject});

	FCascadeObjects Objects;
	CollectCascadeObjects(*Entity, UE::Core::InvalidVersePathHandle, Objects);
	if (TestEqual(TEXT("The entity, its two components and the test object"), Objects.Num(), 4))
	{
		TestTrue(TEXT("The entity comes first"), Objects[0] == Entity);
		TestTrue(TEXT("Then its components"), Objects.Contains(First) && Objects.Contains(Second)
			&& Objects.IndexOfByKey(First) < 3 && Objects.IndexOfByKey(Second) < 3);
		TestTrue(TEXT("The test objects come last"), Objects[3] == TestObject);
	}

	verse::entity* Bare = NewObject<verse::entity>();
	FCascadeObjects BareObjects;
	CollectCascadeObjects(*Bare, UE::Core::InvalidVersePathHandle, BareObjects);
	TestTrue(TEXT("An entity without components is its only cascade object"),
		BareObjects.Num() == 1 && BareObjects[0] == Bare);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleCascadeOrderTest, "SceneGraph.Style.CascadeOrder", TestFlags)
bool FStyleCascadeOrderTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Child = NewChildEntity(*Root);
	verse::entity* Grandchild = Child ? NewChildEntity(*Child) : nullptr;
	if (!TestNotNull(TEXT("Child attached"), Child) || !TestNotNull(TEXT("Grandchild attached"), Grandchild))
	{
		return false;
	}
	FScopedStyleTest Scoped;
	UObject* RootA = NewStyleObject(Types.ClassA);
	UObject* RootLaterA = NewStyleObject(Types.ClassA);
	UObject* RootB = NewStyleObject(Types.ClassB);
	UObject* ChildA = NewStyleObject(Types.ClassA);
	UObject* Plain = NewStyleObject(Types.Plain);
	SetTestStyleObjects(*Root, {Plain, RootA, RootLaterA, RootB});
	SetTestStyleObjects(*Child, {ChildA});

	TestTrue(TEXT("The earlier object of an entity wins"), Resolve(*Root, Types.InterfaceA) == RootA);
	TestTrue(TEXT("An entity's own object wins over its parent's"), Resolve(*Child, Types.InterfaceA) == ChildA);
	TestTrue(TEXT("Without one of its own, the nearest ancestor's object cascades"),
		Resolve(*Grandchild, Types.InterfaceA) == ChildA);
	TestTrue(TEXT("Each interface resolves on its own"), Resolve(*Grandchild, Types.InterfaceB) == RootB);
	TestNull(TEXT("An interface nothing implements fails"), Resolve(*Grandchild, Types.DerivedA));
	TestTrue(TEXT("A class style type finds the objects of that class"), Resolve(*Grandchild, Types.ClassB) == RootB);
	TestTrue(TEXT("has_cascading_style finds the nearest style object, skipping objects without style"),
		Resolve(*Root, verse::has_cascading_style::StaticClass()) == RootA);
	TestTrue(TEXT("has_cascading_style up the parent chain"),
		Resolve(*Grandchild, verse::has_cascading_style::StaticClass()) == ChildA);
	TestNull(TEXT("A null style type fails"), Resolve(*Grandchild, nullptr));

	UObject* DerivedA = NewStyleObject(Types.ClassDerivedA);
	SetTestStyleObjects(*Grandchild, {DerivedA});
	TestTrue(TEXT("An object of a derived interface implements its base"),
		Resolve(*Grandchild, Types.InterfaceA) == DerivedA);
	TestTrue(TEXT("and resolves as the derived interface"), Resolve(*Grandchild, Types.DerivedA) == DerivedA);

	verse::entity* Lonely = NewObject<verse::entity>();
	TestNull(TEXT("An entity without style and parent fails"),
		Resolve(*Lonely, verse::has_cascading_style::StaticClass()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleScopeEscapeTest, "SceneGraph.Style.ScopeEscape", TestFlags)
bool FStyleScopeEscapeTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	UClass* RootType = verse::has_cascading_style::StaticClass();
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Child = NewChildEntity(*Root);
	verse::entity* Grandchild = Child ? NewChildEntity(*Child) : nullptr;
	verse::style_scope_component* Scope = Child ? AddScope(*Child, {}) : nullptr;
	if (!TestNotNull(TEXT("Child attached"), Child) || !TestNotNull(TEXT("Grandchild attached"), Grandchild)
		|| !TestNotNull(TEXT("Scope attached"), Scope))
	{
		return false;
	}
	FScopedStyleTest Scoped;
	UObject* RootA = NewStyleObject(Types.ClassA);
	UObject* RootB = NewStyleObject(Types.ClassB);
	SetTestStyleObjects(*Root, {RootA, RootB});
	auto SetEscapes = [Scope](std::initializer_list<UClass*> EscapeStyleTypes)
	{
		TArray<verse::castable_type> Escapes;
		for (UClass* Type : EscapeStyleTypes)
		{
			Escapes.Add(verse::castable_type(Type));
		}
		Scope->EscapeStyleTypes.Set(MoveTemp(Escapes), Scope);
	};
	const FEntityTestHelpers::FScopedVerseCaller VerseCaller;
	const FScopedAccessSpecifiers NotEnforced(/*bEnforce*/ false, /*bHideEpicInternal*/ false);
	auto TestBatched = [this, Root, &VerseCaller](const TCHAR* Escapes)
	{
		TestBatchedMatchesSingleBoth(*this, *FString::Printf(TEXT("ScopeEscape, escapes %s"), Escapes), *Root,
			GetBatchedStyleTypes(), VerseCaller.GetPath());
	};

	TestNull(TEXT("An empty escape list keeps every style outside"), Resolve(*Grandchild, Types.InterfaceA));
	TestNull(TEXT("including has_cascading_style"), Resolve(*Grandchild, RootType));
	TestTrue(TEXT("The entity outside the scope still resolves its own style"),
		Resolve(*Root, Types.InterfaceA) == RootA);

	UObject* ChildB = NewStyleObject(Types.ClassB);
	SetTestStyleObjects(*Child, {ChildB});
	TestTrue(TEXT("Objects of the scoped entity cascade inside the scope"),
		Resolve(*Grandchild, Types.InterfaceB) == ChildB);
	TestTrue(TEXT("has_cascading_style finds them too"), Resolve(*Grandchild, RootType) == ChildB);
	TestBatched(TEXT("nothing"));
	SetTestStyleObjects(*Child, {});

	SetEscapes({Types.InterfaceA});
	TestTrue(TEXT("A listed interface escapes"), Resolve(*Grandchild, Types.InterfaceA) == RootA);
	TestNull(TEXT("An unlisted interface stays outside"), Resolve(*Grandchild, Types.InterfaceB));
	TestNull(TEXT("has_cascading_style stays outside when only another interface is listed"),
		Resolve(*Grandchild, RootType));
	TestTrue(TEXT("A class style type escapes with the interface it implements"),
		Resolve(*Grandchild, Types.ClassA) == RootA);
	TestBatched(TEXT("InterfaceA"));

	SetEscapes({Types.ClassA});
	TestTrue(TEXT("A listed class lets itself escape"), Resolve(*Grandchild, Types.ClassA) == RootA);
	TestNull(TEXT("A listed class keeps the interface it implements inside"), Resolve(*Grandchild, Types.InterfaceA));
	TestNull(TEXT("and every other"), Resolve(*Grandchild, Types.InterfaceB));
	TestBatched(TEXT("ClassA"));

	SetEscapes({Types.DerivedA});
	TestNull(TEXT("A listed derived interface keeps the implementers of only its base inside"),
		Resolve(*Grandchild, Types.InterfaceA));
	TestNull(TEXT("and the interfaces unrelated to it"), Resolve(*Grandchild, Types.InterfaceB));
	UObject* RootDerivedA = NewStyleObject(Types.ClassDerivedA);
	SetTestStyleObjects(*Root, {RootDerivedA, RootB});
	TestTrue(TEXT("A listed derived interface lets itself escape"),
		Resolve(*Grandchild, Types.DerivedA) == RootDerivedA);
	TestNull(TEXT("but not its base, even from an implementer of the derived interface"),
		Resolve(*Grandchild, Types.InterfaceA));
	TestBatched(TEXT("DerivedA"));
	SetEscapes({Types.InterfaceA});
	TestTrue(TEXT("A listed base interface lets a derived interface escape"),
		Resolve(*Grandchild, Types.DerivedA) == RootDerivedA);

	SetEscapes({RootType});
	TestTrue(TEXT("has_cascading_style listed lets every interface escape"),
		Resolve(*Grandchild, Types.InterfaceB) == RootB);
	TestTrue(TEXT("has_cascading_style listed lets itself escape"), Resolve(*Grandchild, RootType) == RootDerivedA);
	TestBatched(TEXT("has_cascading_style"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleFindCascadedTest, "SceneGraph.Style.FindCascadedStyle", TestFlags)
bool FStyleFindCascadedTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	UClass* RootType = verse::has_cascading_style::StaticClass();
	verse::entity* Root = NewObject<verse::entity>();
	verse::entity* Child = NewChildEntity(*Root);
	if (!TestNotNull(TEXT("Child attached"), Child))
	{
		return false;
	}
	FScopedStyleTest Scoped;
	UObject* RootA = NewStyleObject(Types.ClassA);
	UObject* RootB = NewStyleObject(Types.ClassB);
	UObject* RootLaterA = NewStyleObject(Types.ClassA);
	UObject* ChildA = NewStyleObject(Types.ClassA);
	UObject* ChildB = NewStyleObject(Types.ClassB);
	SetTestStyleObjects(*Root, {RootA, RootB, RootLaterA});
	SetTestStyleObjects(*Child, {ChildA, ChildB});

	TestTrue(TEXT("The next object of the same entity comes first"),
		FindCascaded(RootA, Types.InterfaceA) == RootLaterA);
	TestNull(TEXT("The last object of the root has nothing cascaded"), FindCascaded(RootLaterA, Types.InterfaceA));
	TestTrue(TEXT("Past its entity's objects, the parent's cascade"), FindCascaded(ChildA, Types.InterfaceA) == RootA);
	TestTrue(TEXT("Another interface after Self on its entity"), FindCascaded(ChildA, Types.InterfaceB) == ChildB);
	TestTrue(TEXT("Objects before Self do not count"), FindCascaded(ChildB, Types.InterfaceB) == RootB);
	TestTrue(TEXT("has_cascading_style finds the next style object"), FindCascaded(ChildA, RootType) == ChildB);
	TestTrue(TEXT("has_cascading_style continues into the parent"), FindCascaded(ChildB, RootType) == RootA);
	TestNull(TEXT("A null style type fails"), FindCascaded(ChildA, nullptr));

	UObject* Detached = NewStyleObject(Types.ClassA);
	TestNull(TEXT("An object outside any entity has nothing cascaded"), FindCascaded(Detached, Types.InterfaceA));

	// A removed component still names its entity but is no longer among its cascade objects.
	verse::component* Removed = NewObject<verse::lambda_test_component>(Child);
	if (TestTrue(TEXT("Component attached"), Child->AddComponentsNative({Removed})))
	{
		Removed->RemoveFromEntity();
		TestTrue(TEXT("The removed component still names its entity"), Removed->GetEntity() == Child);
		TestTrue(TEXT("Past a removed component, the cascade skips its entity's objects and continues at the parent"),
			UE::SceneGraph::Style::FindCascadedStyle(Removed, UE::Core::InvalidVersePathHandle,
				Types.InterfaceA) == RootA);
		TestTrue(TEXT("for has_cascading_style too"),
			UE::SceneGraph::Style::FindCascadedStyle(Removed, UE::Core::InvalidVersePathHandle,
				RootType) == RootA);
	}

	verse::style_scope_component* Scope = AddScope(*Child, {Types.InterfaceB});
	if (TestNotNull(TEXT("Scope attached"), Scope))
	{
		TestNull(TEXT("A scope stops FindCascadedStyle as it stops resolution"),
			FindCascaded(ChildA, Types.InterfaceA));
		TestTrue(TEXT("Its listed interfaces still escape"), FindCascaded(ChildB, Types.InterfaceB) == RootB);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStyleCollectedObjectsTest, "SceneGraph.Style.CollectedObjects", TestFlags)
bool FStyleCollectedObjectsTest::RunTest(const FString& Parameters)
{
	const FTestStyleTypes& Types = FTestStyleTypes::Get();
	FScopedStyleTest Scoped;
	TStrongObjectPtr<verse::entity> Root(NewObject<verse::entity>());
	{
		UObject* Collected = NewStyleObject(Types.ClassA);
		SetTestStyleObjects(*Root, {Collected});
		TestTrue(TEXT("The object resolves while alive"), Resolve(*Root, Types.InterfaceA) == Collected);
	}
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestNull(TEXT("A collected style object does not resolve"), Resolve(*Root, Types.InterfaceA));
	FCascadeObjects Objects;
	CollectCascadeObjects(*Root, UE::Core::InvalidVersePathHandle, Objects);
	TestEqual(TEXT("and leaves the cascade"), Objects.Num(), 1);
	TestTrue(TEXT("The class infos rebuild after a collection"), GetStyleClassInfo(*Types.ClassA).bIsStyleObject);
	return true;
}

#endif // WITH_VERSE_BPVM

} // namespace UE::SceneGraph::Style::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
