// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

class FQueryRegistration;
struct FClassDefinitions;

// As SQualifier of the legacy compiler: what `(Qualifier:)` names, and what a definition has where none is written
struct FQualifier
{
	enum class EType : uint8
	{
		// `(local:)`
		Local,

		// A module, a class or an enumeration
		NominalType,

		// The function of a parametric type, which the members of its class have
		LogicalScope,

		// None
		Unknown,
	};

	EType Type = EType::Unknown;

	// The definition of the module, class or enumeration of a NominalType, of the function of a LogicalScope. Null of any other.
	TQueryHandle<FDefinition> Definition;

	static FQualifier Local()
	{
		FQualifier Qualifier;
		Qualifier.Type = EType::Local;
		return Qualifier;
	}

	static FQualifier NominalType(const TQueryHandle<FDefinition>& Definition)
	{
		FQualifier Qualifier;
		Qualifier.Type = EType::NominalType;
		Qualifier.Definition = Definition;
		return Qualifier;
	}

	static FQualifier LogicalScope(const TQueryHandle<FDefinition>& Function)
	{
		FQualifier Qualifier;
		Qualifier.Type = EType::LogicalScope;
		Qualifier.Definition = Function;
		return Qualifier;
	}

	static FQualifier Unknown()
	{
		return FQualifier();
	}

	bool IsUnspecified() const
	{
		return Type == EType::Unknown;
	}

	bool IsLocal() const
	{
		return Type == EType::Local;
	}

	bool operator==(const FQualifier& Other) const
	{
		return Type == Other.Type && Definition == Other.Definition;
	}
};
NESS_REFLECT_ENUM(FQualifier, EType, Local, NominalType, LogicalScope, Unknown);
NESS_REFLECT_STRUCT(, FQualifier, void, Type, Definition);

// What Definition, a definition of Project, is qualified with where none is written: the module it is in, Local of a parameter
// or type variable, the enumeration of an enumerator, the class of a member of a class, of the class of a parametric type its
// function, and none of a definition of the program.
// As CDefinition::GetImplicitQualifier and CLogicalScope::AsQualifier of the legacy compiler.
// False where it is not known: a member of a class whose name a super type may have too, which it then may override
// (ClassDefinitionsQuery says no Found of the class and the name). GetNameLookupKind does not handle a lookup that finds one.
bool GetImplicitQualifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition, FQualifier& OutQualifier);

// The definition Definition, a definition of Project, is in: the module of a member of a module and of a module, the function
// of a parameter or type variable. Null of a module of the program. As CDefinition::GetEnclosingDefinition of the legacy compiler.
TQueryHandle<FDefinition> GetEnclosingDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition);

// As SResolvedDefinitionArray of the legacy compiler, in its order
// TODO: the context of each, which a `using` of an instance gives (SResolvedDefinition::_Context): `using` of an instance
struct FResolvedDefinitions
{
	TArray<TQueryHandle<FDefinition>> Definitions;
};
NESS_REFLECT_STRUCT(, FResolvedDefinitions, void, Definitions);

// What the program of Project, or Module, has of Name. As CLogicalScope::FindDefinitions of the legacy compiler: with no walk,
// and without what the scope uses. With a qualifier, those whose implicit qualifier it is. With a context package, those
// `@available` does not gate out for it; a segment of a path has none.
TArray<TQueryHandle<FDefinition>> FindProgramDefinitions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Name);
TArray<TQueryHandle<FDefinition>> FindModuleDefinitions(IQueryContext& Context, const TQueryHandle<FModuleParts>& Module, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier(),
	const TQueryHandle<FDesugaredPackage>& ContextPackage = TQueryHandle<FDesugaredPackage>());

// What Scope alone has of Name: the definitions of its logical scope, then of each scope it uses. Of a function its parameters
// and type variables, of an enumeration its enumerators, of a class its own members and those it inherits
// (ClassDefinitionsQuery). With a qualifier, those whose implicit qualifier it is, and for `(local:)` nothing of what the
// scope uses.
// ContextPackage is the package the lookup is made for, null for none: a definition `@available` gates out for it is not found.
// As one iteration of the first loop of CScope::ResolveDefinition of the legacy compiler.
// Of a class it is asked only where GetNameLookupKind, or GetClassDefinitionsLookupKind of that class, says the lookup is made.
void ScopeDefinitionsQuery(IQueryContext& Context, TOutputHandle<FResolvedDefinitions> OutHandle, TQueryHandle<FScope> Scope, uLang::CUTF8String Name, FQualifier Qualifier,
	TQueryHandle<FDesugaredPackage> ContextPackage);

// Everything Name can mean in Scope: what Scope has of it, then what each scope around it has that is not found yet.
// As CScope::ResolveDefinition of the legacy compiler: the search does not stop at the first scope that has the name, and for
// `(local:)` it ends with the outermost function around Scope.
// ContextPackage is the package the lookup is made for, as ContextPackage of the legacy compiler: Scope's for a use in Scope.
// Forwards the result of a scope that has all of it, so that a reader depends on no scope that adds nothing.
void ResolveDefinitionQuery(IQueryContext& Context, TOutputHandle<FResolvedDefinitions> OutHandle, TQueryHandle<FScope> Scope, uLang::CUTF8String Name, FQualifier Qualifier,
	TQueryHandle<FDesugaredPackage> ContextPackage);

// Drops from two or more definitions those the package of Scope cannot see, down to one.
// As FilterByPackageVisibility of the legacy analyzer.
void FilterByPackageVisibility(IQueryContext& Context, const TQueryHandle<FScope>& Scope, TArray<TQueryHandle<FDefinition>>& Definitions);

enum class EResolvedKind : uint8
{
	// No scope has the name
	Nothing,

	// More than one definition has the name, and nothing is chosen among them
	MoreThanOne,

	// One definition has the name
	Definition,

	// More than one definition has the name, and none of them is accessible from the scope
	NotAccessible,

	// More than one definition has the name, and whether one of them is accessible is not handled. LookupName answers Access.
	AccessNotHandled,
};
NESS_REFLECT_ENUM(, EResolvedKind, Nothing, MoreThanOne, Definition, NotAccessible, AccessNotHandled);

const char* ToString(EResolvedKind Kind);

struct FResolvedIdentifier
{
	EResolvedKind Kind = EResolvedKind::Nothing;

	// The one definition the name means, null if the kind is not Definition
	TQueryHandle<FDefinition> Definition;
};
NESS_REFLECT_STRUCT(, FResolvedIdentifier, void, Kind, Definition);

// The definition Name means in Scope: the only one ResolveDefinitionQuery finds, if it finds only one. Of two or more, those
// the scope's package cannot see are dropped, and then those that are not accessible from Scope (IsAccessibleFrom).
// Keyed by the name and the analyzed qualifier, not by the identifier's node, so that every such use of a name in a scope
// shares one result. A query asks through LookupName, which says where this is no answer.
void ResolveIdentifierQuery(IQueryContext& Context, TOutputHandle<FResolvedIdentifier> OutHandle, TQueryHandle<FScope> Scope, uLang::CUTF8String Name, FQualifier Qualifier);

namespace VerseInc
{
class CExpressionBase;
class CExprIdentifierUnresolved;
}

// What a query does with an identifier that uses a name
enum class EIdentifierLookupKind : uint8
{
	// `(Qualifier:)Name` whose qualifier no query analyzes yet: `(super:)`, a parametric type, a type alias
	Qualifier,

	// `Context.Name` where no query says yet what the context has: a value, a type alias
	DottedName,

	// The scope is in a package whose role gives a compat constraint root, which no query looks up from yet
	CompatConstraint,

	// The scope, or one around it, has a `using` that is not handled: what that adds to the scope is not known
	Using,

	// The scope, or one around it, is a class's, and a super type list on the class's walk is not handled
	SuperTypeScope,

	// The scope, or one around it, is a class's, and a member of the name is one no query handles
	ClassMember,

	// The scope, or one around it, is a class's, and what the class has of the name takes override links
	Override,

	// The scope is inside a class, and an extension method of the name is found from it
	ExtensionMethod,

	// `super` where the super class is an instance of a parametric type, which is no definition
	Super,

	// Whether one of the name's definitions is accessible from the scope is not handled: a `scoped{..}` level, a member of a class
	Access,

	// Looked up: from the scope, or in what is on the left of the dot
	Scope,
};

// Whether Kind says that the lookup of a name is not handled, and not that of the identifier's qualifier or context
bool IsScopeNotHandled(EIdentifierLookupKind Kind);

struct FIdentifierLookup
{
	EIdentifierLookupKind Kind = EIdentifierLookupKind::Scope;

	// What the name means. Nothing unless the kind is Scope.
	FResolvedIdentifier Resolved;
};

// Whether a name is looked up from Scope: Scope, or else why the lookup from it is not handled. Opens each scope from Scope
// outwards and what it uses.
EIdentifierLookupKind GetScopeLookupKind(const TQueryHandle<FScope>& Scope);

// Whether ResolveDefinitionQuery of Name from Scope is what CScope::ResolveDefinition of the legacy compiler finds: Scope, or
// else why not. What GetScopeLookupKind says; then, of each class on the walk from Scope, whether what it has of the name is
// known (ClassDefinitionsQuery). A function that asks ResolveDefinitionQuery of the name alone asks this first, as
// SeparateAccessAttributes of the legacy compiler looks a specifier's name up.
EIdentifierLookupKind GetResolveDefinitionKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier());

// Whether Name, a use of a name, is looked up from Scope: Scope, or else why the lookup is not handled. What
// GetResolveDefinitionKind says; then, inside a class, whether an extension method of the name is found, which the legacy
// compiler looks up there too (AnalyzeIdentifier, LSA:14808-14813). A function that asks ResolveDefinitionQuery for a use of a
// name asks this first.
EIdentifierLookupKind GetNameLookupKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier());

// Whether a lookup finds what a class has of a name: Scope, or else why that is not known.
// Every: what ClassDefinitionsQuery says the class has of the name through the super types of every version.
EIdentifierLookupKind GetClassDefinitionsLookupKind(const FClassDefinitions& Every);

// What Name means in Scope: the one way a query asks ResolveIdentifierQuery. The kind is not Scope where the lookup from Scope
// is not handled (GetNameLookupKind), which is no answer that nothing has the name.
FIdentifierLookup LookupName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier());

// Whether the name was looked up and nothing has it. False for a lookup that is not handled.
bool FoundNothing(const FIdentifierLookup& Lookup);

// What Name means in Scope in a position whose rule is that no definition is dropped for its access level: a specifier of a
// definition that is not data and the modules of its `scoped{..}`, the modules of a named `scoped{..}`. Reads ResolveDefinitionQuery, and of two or more definitions drops those the scope's package cannot see.
FIdentifierLookup LookupNameWithNoAccessFilter(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier);

// How the names of a position are looked up: LookupName, or the function of a position with a rule of its own
using FLookupNameFunction = FIdentifierLookup (*)(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier);

// What the qualifier of `(Qualifier:)Name` is
struct FAnalyzedQualifier
{
	// Scope if the qualifier is analyzed, or else why not
	EIdentifierLookupKind Kind = EIdentifierLookupKind::Scope;

	// Unknown where the legacy compiler makes an error of the qualifier
	FQualifier Qualifier;
};

// As AnalyzeQualifier of the legacy analyzer: Expression, the qualifier of a name used in Scope, is a use in Scope as any other
FAnalyzedQualifier AnalyzeQualifier(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Expression, FLookupNameFunction LookupNameFunction = &LookupName);

// What Identifier, a use of a name in Scope, means: the one way every query that resolves a use asks, and the identifier dump
// with them. As AnalyzeIdentifier of the legacy compiler: a qualifier is analyzed as a use in Scope and filters the lookup, and
// a name with a context is looked up in what the context is alone: the members of a module, the enumerators of an
// enumeration. Nothing is found where the qualifier or the context is an error. LookupNameFunction looks up each name of it
// that has no context: the caller's, where its position has a rule of its own. With LookupName, of two or more definitions
// the context has of the name those that are not accessible from Scope are dropped, if one is accessible. A query that calls
// it registers with AddIdentifierLookup.
FIdentifierLookup LookupIdentifier(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FLookupNameFunction LookupNameFunction = &LookupName);

// Adds the version and the data of LookupIdentifier, and those of what it calls: AddTypeDeclarationWords,
// AddModulePathResolution and AddAccessibility, which such a query does not add again
void AddIdentifierLookup(FQueryRegistration& Registration);
