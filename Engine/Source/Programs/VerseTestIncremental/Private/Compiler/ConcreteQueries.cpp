// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ConcreteQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version: what ClassSpecifiersQuery had of concrete and marked concrete
// 2 - what a data member with a value overrides is its override candidate, which reads no type, not its link
// 3 - whether a class on the walk inherits from itself is read from InheritanceClosureQuery
// 4 - the definition of a scoped access level is a class that is concrete
// 5 - a class that gives a value to data of a parametric class it inherits more than once is not handled
static constexpr uint32 GClassConcreteQueryVersion = 5;

struct FConcreteWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The upload version from which the data members of the interfaces of a class need a value for the class to be concrete
	uint32 ConcreteInterfaceDataVersion = 0;
};
NESS_REFLECT_STRUCT(, FConcreteWords, void, ConcreteInterfaceDataVersion);

// From the upload version tests (UploadedAtFNVersion.h) of the legacy compiler
static FConcreteWords MakeConcreteWords()
{
	FConcreteWords Words;

	// EnforceConcreteInterfaceData
	Words.ConcreteInterfaceDataVersion = 3420;

	return Words;
}

static void RegisterConcreteQueries(IQuerySession& Session)
{
	AddTypeDeclarationWords(Session.RegisterQuery(&ClassConcreteQuery, "ClassConcreteQuery")
		.AddVersion(GClassConcreteQueryVersion)
		.AddData(MakeConcreteWords()));
}
static const FQueryRegistrar GConcreteQueriesRegistrar(&RegisterConcreteQueries);

// As CClass::IsConcrete (LegacySemanticClass.cpp:415-529)
static ESpecifier IsConcrete(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Class,
	EClassDefinitionKind ClassKind, ESpecifier Abstract)
{
	if (ClassKind == EClassDefinitionKind::Interface)
	{
		return ESpecifier::No;
	}
	if (Abstract != ESpecifier::No)
	{
		// Abstract, or an attribute that may say so is not handled
		return Abstract == ESpecifier::Yes ? ESpecifier::No : ESpecifier::NotHandled;
	}
	// "A class marked <concrete> is checked to be"
	if (HasAttributeClass(GetEffectAttributes(Context, Project, Class), Table.ConcreteClass) == ESpecifier::Yes)
	{
		return ESpecifier::Yes;
	}

	// "Every data member, including inherited ones and those of implemented interfaces, must have an initializer, or be
	// overridden by one that does. Before FNv34.20 (see `EnforceConcreteInterfaceData`), those of interfaces were not
	// required to."
	const bool bAddInterfaces = GetUploadedAtFNVersion(*Class.Get()->Scope.Get()) >= Context.GetQueryData<FConcreteWords>()->ConcreteInterfaceDataVersion;
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> Visited;
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> Pending;
	Pending.Add(Class);
	TArray<TQueryHandle<FDefinition>> Uninitialized;
	TArray<TQueryHandle<FDefinition>> UninitializedOwners;
	TArray<TQueryHandle<FDefinition>> Overridden;

	// The parametric classes the walk meets again
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> InstancesMetAgain;

	// Of the members with a value whose chain has a candidate that is not handled
	TArray<uLang::CUTF8String> NotHandledNames;
	while (!Pending.IsEmpty())
	{
		const TQueryHandle<FDefinition> Current = Pending.Pop(EAllowShrinking::No);
		if (Visited.Contains(Current))
		{
			if (Current.Get()->Kind == EDeclarationKind::Function)
			{
				InstancesMetAgain.AddUnique(Current);
			}
			continue;
		}
		Visited.Add(Current);

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Current).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: the members a class inherits through a super type list that is not handled (SuperTypesQuery)
			return ESpecifier::NotHandled;
		}
		if (Context.Execute(InheritanceClosureQuery, Project, Current).Get()->bCyclic)
		{
			// TODO: the members a class inherits through a class that inherits from itself, whose super types the legacy
			// compiler drops of the class of a ring that it validates first, in the order of its work (LSA:6351-6363)
			return ESpecifier::NotHandled;
		}
		if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			Pending.Add(SuperTypes.SuperClass.Definition);
		}
		if (bAddInterfaces)
		{
			for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
			{
				Pending.Add(SuperInterface.Definition);
			}
		}

		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Current).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				// TODO: a member TypeMembersQuery does not handle
				return ESpecifier::NotHandled;
			}
			const FDefinition& Definition = *Member.Definition.Get();
			if (Definition.Kind != EDeclarationKind::Data)
			{
				continue;
			}

			// As CDataDefinition::HasInitializer: the definition has a value (LSA:21894-21896). A member of an instance of a
			// parametric class is that of its class, as ClassDefinitionsQuery has it.
			if (!static_cast<const VerseInc::CExprDefinition&>(*Definition.Node.Get()).Value())
			{
				Uninitialized.Add(Member.Definition);
				UninitializedOwners.Add(Current);
				continue;
			}

			// What a member with a value overrides, down its chain (LegacySemanticClass.cpp:510-513): by the candidates, which
			// are the links but where a link is an error of the legacy compiler
			for (TQueryHandle<FDefinition> Base = Member.Definition;;)
			{
				TQueryHandle<FDefinition> Next;
				const EOverrideCandidateKind Candidate = GetOverrideCandidate(Context, Project, Base, Next);
				if (Candidate != EOverrideCandidateKind::None && Candidate != EOverrideCandidateKind::Overrides)
				{
					// TODO: data of a name the class inherits functions of, of which an override among two or more hides one
					// (InheritedNeedsTypes): what the data overrides is of the links then (LSA:2350-2448). Also where the data
					// can access none of them, and so overrides nothing whatever the types say.
					NotHandledNames.AddUnique(Member.Name);
				}
				if (Candidate != EOverrideCandidateKind::Overrides || Overridden.Contains(Next))
				{
					break;
				}
				Overridden.Add(Next);
				Base = Next;
			}
		}
	}

	// The classes a parametric class that is met again inherits from, and itself
	TArray<TQueryHandle<FDefinition>> InheritedAgain;
	for (const TQueryHandle<FDefinition>& Instance : InstancesMetAgain)
	{
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Instance).Get();
		if (Closure.bNotHandled)
		{
			// TODO: what a class inherits that InheritanceClosureQuery does not handle
			return ESpecifier::NotHandled;
		}
		InheritedAgain.AddUnique(Instance);
		for (const FClassAtVersion& Entry : Closure.OriginalAndInherited)
		{
			InheritedAgain.AddUnique(Entry.Class);
		}
	}

	bool bNotHandled = false;
	for (int32 Index = 0; Index < Uninitialized.Num(); ++Index)
	{
		const TQueryHandle<FDefinition>& DataMember = Uninitialized[Index];
		if (Overridden.Contains(DataMember))
		{
			if (InheritedAgain.Contains(UninitializedOwners[Index]))
			{
				// TODO: data with no value of a parametric class the class inherits more than once. The legacy compiler has a
				// class for each instance and a member for each, and a member with a value overrides that of one.
				bNotHandled = true;
			}
			continue;
		}
		if (!NotHandledNames.Contains(DataMember.Get()->Name))
		{
			return ESpecifier::No;
		}

		// TODO: a candidate that is not handled (OverrideCandidatesQuery): a member of the name with a value may override this one
		bNotHandled = true;
	}
	return bNotHandled ? ESpecifier::NotHandled : ESpecifier::Yes;
}

// As CClass::IsMarkedConcrete (LegacySemanticClass.cpp:395-413)
static ESpecifier IsMarkedConcrete(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Class,
	ESpecifier Concrete)
{
	if (Concrete != ESpecifier::Yes)
	{
		return Concrete;
	}

	// A class up the super class chain has `concrete`. A class that is concrete with no `concrete` of its own is in no ring.
	bool bNotHandled = false;
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<16>> Visited;
	for (TQueryHandle<FDefinition> Current = Class; !Current.Identity.IsZero() && !Visited.Contains(Current);)
	{
		const ESpecifier Marked = HasAttributeClass(GetEffectAttributes(Context, Project, Current), Table.ConcreteClass);
		if (Marked == ESpecifier::Yes)
		{
			return ESpecifier::Yes;
		}
		bNotHandled = bNotHandled || Marked == ESpecifier::NotHandled;
		Visited.Add(Current);

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Current).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: a super class list that is not handled (SuperTypesQuery)
			return ESpecifier::NotHandled;
		}
		Current = SuperTypes.SuperClass.Definition;
	}
	return bNotHandled ? ESpecifier::NotHandled : ESpecifier::No;
}

void ClassConcreteQuery(IQueryContext& Context, TOutputHandle<FClassConcrete> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	FClassConcrete Result;

	const FDefinition& Declaration = *Class.Get();
	if (GetScopedMacroCall(Context, Declaration) != nullptr)
	{
		// As CClass::IsConcrete of a CScopedAccessLevelDefinition: a class that is not abstract and has no member, as the
		// built-in `scoped` and `attribute` it inherits from have none. No class it inherits from has `concrete`.
		Result.Concrete = ESpecifier::Yes;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (!IsSourceMember(Declaration) || GetClassMacroCall(Context, Declaration, ClassKind) == nullptr)
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	// The kind and abstract as ClassSpecifiersQuery has them, from what it reads them from
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const ESpecifier Abstract = HasAttributeClass(GetEffectAttributes(Context, Project, Class), Table.AbstractClass);

	Result.Concrete = IsConcrete(Context, Project, Table, Class, ClassKind, Abstract);
	Result.MarkedConcrete = IsMarkedConcrete(Context, Project, Table, Class, Result.Concrete);
	OutHandle.Finalize(MoveTemp(Result));
}

// As the class case of SemanticTypeUtils::PositiveTypeConstraints (LegacySemanticTypes.cpp:5911-5927)
bool GetClassTypeConstraints(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FClassType& Class, Verse::ETypeConstraintFlags& OutConstraints)
{
	const TQueryHandle<FDefinition>& Definition = Class.Definition.Declaration;
	if (Definition.IsNullOrEmpty())
	{
		// TODO: a built-in class, which ClassConcreteQuery makes no class of
		return false;
	}
	const ESpecifier Castable = Context.Execute(ClassSpecifiersQuery, Project, Definition).Get()->Castable;
	const ESpecifier Concrete = Context.Execute(ClassConcreteQuery, Project, Definition).Get()->Concrete;
	if (Castable == ESpecifier::NotHandled || Concrete == ESpecifier::NotHandled)
	{
		// TODO: a class with a super class list that is not handled, and a class whose members' override candidates are not
		// handled (ClassSpecifiersQuery, ClassConcreteQuery)
		return false;
	}
	OutConstraints = Verse::ETypeConstraintFlags::None;
	if (Castable == ESpecifier::Yes)
	{
		OutConstraints |= Verse::ETypeConstraintFlags::Castable;
	}
	if (Concrete == ESpecifier::Yes)
	{
		OutConstraints |= Verse::ETypeConstraintFlags::Concrete;
	}
	return true;
}

// As SemanticTypeUtils::TypeLiteralConstraints with a scope (LegacySemanticTypes.cpp:5957-5969)
bool GetTypeLiteralConstraints(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& ReferencingScope, uint32 UploadedAtFNVersion,
	const TQueryHandle<FDefinition>& Class, Verse::ETypeConstraintFlags& OutConstraints)
{
	const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, Class).Get();
	const ESpecifier Concrete = Context.Execute(ClassConcreteQuery, Project, Class).Get()->Concrete;
	if (Specifiers.Castable == ESpecifier::NotHandled || Concrete == ESpecifier::NotHandled)
	{
		// TODO: a class with a super class list that is not handled, and a class whose members' override links are not
		// handled (ClassConcreteQuery)
		return false;
	}

	// What the class is at the end of the analysis. The legacy analyzer sets it where it makes the node.
	OutConstraints = Verse::ETypeConstraintFlags::None;
	if (Specifiers.Castable == ESpecifier::Yes)
	{
		OutConstraints |= Verse::ETypeConstraintFlags::Castable;
	}
	if (Concrete == ESpecifier::Yes)
	{
		// Not concrete where the constructor is not accessible from the scope of the use (LST:5961-5968)
		EAccessible ConstructorAccessible = EAccessible::Yes;
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceCastableAndConcreteSubtype(UploadedAtFNVersion))
		{
			ConstructorAccessible = Specifiers.ConstructorAccess.Kind == EDefinitionAccessLevelKind::NotHandled
				? EAccessible::NotHandled
				: IsConstructorAccessibleFrom(Context, Project, Class, TQueryHandle<FType>(), ReferencingScope);
		}
		if (ConstructorAccessible == EAccessible::NotHandled)
		{
			// TODO: a constructor level that is not handled (ClassSpecifiersQuery, IsConstructorAccessibleFrom)
			return false;
		}
		if (ConstructorAccessible == EAccessible::Yes)
		{
			OutConstraints |= Verse::ETypeConstraintFlags::Concrete;
		}
	}
	return true;
}
