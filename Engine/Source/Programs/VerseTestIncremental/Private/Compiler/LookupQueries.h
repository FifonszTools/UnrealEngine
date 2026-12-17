// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;
struct FClassDefinitions;

// As SQualifier of the legacy compiler: what `(Qualifier:)` names, and what a definition has where none is written
struct FQualifier
{
	static constexpr bool bUsesPackedSerializer = true;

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

	static FQualifier Local();

	static FQualifier NominalType(const TQueryHandle<FDefinition>& Definition);

	static FQualifier LogicalScope(const TQueryHandle<FDefinition>& Function);

	static FQualifier Unknown();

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
// As CDefinition::GetImplicitQualifier and CLogicalScope::AsQualifier of the legacy compiler: of a member of a class that
// overrides one, the class of the first definition of its chain (OverrideLinksQuery).
// False where it is not known: a link of the chain is not handled.
bool GetImplicitQualifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FQualifier& OutQualifier);

// The definition Definition, a definition of Project, is in: the module of a member of a module and of a module, the function
// of a parameter or type variable. Null of a module of the program. As CDefinition::GetEnclosingDefinition of the legacy compiler.
TQueryHandle<FDefinition> GetEnclosingDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition);

// As SResolvedDefinitionArray of the legacy compiler, in its order
// TODO: the context of each, which a `using` of an instance gives (SResolvedDefinition::_Context): `using` of an instance
struct FResolvedDefinitions
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<TQueryHandle<FDefinition>> Definitions;

	// What the definitions found under a compat constraint root constrain, which a scope further out does not find
	TOffsetArray<TQueryHandle<FDefinition>> Constrained;
};
NESS_REFLECT_STRUCT(, FResolvedDefinitions, void, Definitions, Constrained);

// What the program of Project, the root of Project that Root names, or Module, has of Name. As FindDefinitions of the legacy
// compiler's CLogicalScope, CCompatConstraintRoot and CModule: with no walk, and without what the scope uses. A compat
// constraint root has its own, then the program's; a module under one its own, then those of the module it constrains; and
// what a definition found before constrains is not found (ConstrainedDefinitionQuery).
// With a qualifier, those whose implicit qualifier it is. With a context package, those `@available` does not gate out for
// it; a segment of a path has none.
TArray<TQueryHandle<FDefinition>> FindProgramDefinitions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Name);
TArray<TQueryHandle<FDefinition>> FindRootDefinitions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Name);
TArray<TQueryHandle<FDefinition>> FindModuleDefinitions(IQueryContext& Context, const TQueryHandle<FModuleParts>& Module, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier(),
	const TQueryHandle<FDesugaredPackage>& ContextPackage = TQueryHandle<FDesugaredPackage>());

// What the name map of Module alone has of Name: not what the module it constrains has
TArray<TQueryHandle<FDefinition>> FindOwnModuleDefinitions(IQueryContext& Context, const TQueryHandle<FModuleParts>& Module, const uLang::CUTF8String& Name);

// What Scope alone has of Name: the definitions of its logical scope, then of each scope it uses. Of a function its parameters
// and type variables, of an enumeration its enumerators, of a class its own members and those it inherits
// (ClassDefinitionsQuery). With a qualifier, those whose implicit qualifier it is, and for `(local:)` nothing of what the
// scope uses.
// ContextPackage is the package the lookup is made for, null for none: a definition `@available` gates out for it is not found.
// As one iteration of the first loop of CScope::ResolveDefinition of the legacy compiler.
// Of a class, a definition that one found before it overrides is not found, by the override links (OverrideLinksQuery).
// Of a class it is asked only where LookupName, or GetClassOverrideLookupKind of that class, says the lookup is made, or
// GetResolveDefinitionKindWithNoLink that it reads no link.
void ScopeDefinitionsQuery(IQueryContext& Context, TOutputHandle<FResolvedDefinitions> OutHandle, TQueryHandle<FScope> Scope, uLang::CUTF8String Name, FQualifier Qualifier,
	TQueryHandle<FDesugaredPackage> ContextPackage);

// Everything Name can mean in Scope: what Scope has of it, then what each scope around it has that is not found yet.
// As CScope::ResolveDefinition of the legacy compiler: the search does not stop at the first scope that has the name, and for
// `(local:)` it ends with the outermost function around Scope.
// ContextPackage is the package the lookup is made for, as ContextPackage of the legacy compiler: Scope's for a use in Scope.
// Forwards the result of a scope that has all of it, so that a reader depends on no scope that adds nothing.
void ResolveDefinitionQuery(IQueryContext& Context, TOutputHandle<FResolvedDefinitions> OutHandle, TQueryHandle<FScope> Scope, uLang::CUTF8String Name, FQualifier Qualifier,
	TQueryHandle<FDesugaredPackage> ContextPackage);

// As CAstPackage::CanSeeDefinition of the legacy compiler: Definition is built-in, or of a package that Package of Project
// depends on or is, a module if one of its parts is
bool CanSeeDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const FDefinition& Definition);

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

	// More than one definition has the name, and whether one of them is accessible is not handled. LookupName answers Access,
	// or AccessOfEnclosingMethod.
	AccessNotHandled,
};
NESS_REFLECT_ENUM(, EResolvedKind, Nothing, MoreThanOne, Definition, NotAccessible, AccessNotHandled);

const char* ToString(EResolvedKind Kind);

// Why IsAccessibleFrom is not handled
enum class EAccessNotHandled : uint8
{
	None,

	// The definition is in a method whose override candidate needs types: its link reads its signature, so no link is read
	// for it
	EnclosingMethod,

	// A level or an override link that is not handled, a `scoped{..}` level
	Level,
};
NESS_REFLECT_ENUM(, EAccessNotHandled, None, EnclosingMethod, Level);

struct FResolvedIdentifier
{
	static constexpr bool bUsesPackedSerializer = true;

	EResolvedKind Kind = EResolvedKind::Nothing;

	// The one definition the name means, null if the kind is not Definition
	TQueryHandle<FDefinition> Definition;

	// Why, where the kind is AccessNotHandled
	EAccessNotHandled AccessNotHandled = EAccessNotHandled::None;
	// The definitions the name means where the kind is MoreThanOne, in the lookup's order: what a use chooses among
	TOffsetArray<TQueryHandle<FDefinition>> Definitions;
};
NESS_REFLECT_STRUCT(, FResolvedIdentifier, void, Kind, Definition, AccessNotHandled, Definitions);

// The filters AnalyzeIdentifier has of Definitions, what a lookup of a name with no context finds: FilterByPackageVisibility,
// and then of two or more those that are not accessible from Scope are dropped, which may leave none. False if not handled.
bool FilterFoundDefinitions(IQueryContext& Context, const TQueryHandle<FScope>& Scope, TArray<TQueryHandle<FDefinition>>& Definitions, EAccessNotHandled& OutNotHandled);

// The filter the context branch of AnalyzeIdentifier has of Definitions, what a name on the right of a dot finds
// (LSA:14602-14617): of two or more those that are not accessible from Scope are dropped, unless none is. False if not handled.
bool FilterMemberDefinitions(IQueryContext& Context, const TQueryHandle<FScope>& Scope, TArray<TQueryHandle<FDefinition>>& Definitions, EAccessNotHandled& OutNotHandled);

// The definition Name means in Scope: the only one ResolveDefinitionQuery finds, if it finds only one. From inside a class
// what it finds of the name of the extension methods of Name is found too (LSA:14949-14954). Of two or more, those
// the scope's package cannot see are dropped, and then those that are not accessible from Scope (IsAccessibleFrom). Those
// that are left, if more than one, are the answer's Definitions: the list the legacy analyzer chooses among.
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

	// A function of the name under a compat constraint root has a qualifier or may constrain one of several functions, or
	// the link of a definition of the name is not handled: what it constrains, which is not found after it, is not known
	CompatConstraint,

	// The scope, or one around it, has a `using` that is not handled: what that adds to the scope is not known
	Using,

	// The scope, or one around it, is a class's, and a super type list on the class's walk is not handled
	SuperTypeScope,

	// The scope, or one around it, is a class's, and a member of the name is one no query handles
	ClassMember,

	// A module the lookup comes to has a declaration of the name that may be no definition (ModuleMembersQuery)
	ModuleMember,

	// A class's scope is on the walk, and what the class has of the name takes override links, one of which is not handled
	Override,

	// The name means members of a class on the walk of which one may override another, in a lookup that reads no override link
	OverriddenMember,

	// The scope is inside a class, and an extension method of the name is found from it, in a lookup with no access filter
	ExtensionMethod,

	// `super` where the super class is an instance of a parametric type, which is no definition
	Super,

	// Whether one of the name's definitions is accessible from the scope is not handled: a `scoped{..}` level, a member of a class
	Access,

	// The same of a parameter or type variable of a method that may override one, whose level is not asked for
	AccessOfEnclosingMethod,

	// A name of a specifier of data that two or more definitions have, one of them data whose level takes such a lookup
	AccessInDataSpecifier,

	// A name of the operand of a `using` that two or more definitions have, one with a level that takes a lookup
	AccessInUsingOperand,

	// Looked up: from the scope, or in what is on the left of the dot
	Scope,
};

NESS_REFLECT_ENUM(, EIdentifierLookupKind, Qualifier, DottedName, CompatConstraint, Using, SuperTypeScope, ClassMember, ModuleMember, Override, OverriddenMember, ExtensionMethod, Super, Access,
	AccessOfEnclosingMethod, AccessInDataSpecifier, AccessInUsingOperand, Scope);

// Whether Kind says that the lookup of a name is not handled, and not that of the identifier's qualifier or context
bool IsScopeNotHandled(EIdentifierLookupKind Kind);

// The kind of a lookup that is not handled for the access of one of the name's definitions: Access, or AccessOfEnclosingMethod
EIdentifierLookupKind GetAccessLookupKind(EAccessNotHandled NotHandled);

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
// known, by the override links of the class (GetClassOverrideLookupKind), and of each module (ModuleMemberQuery).
// A query that calls it registers with AddIdentifierLookup.
EIdentifierLookupKind GetResolveDefinitionKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier,
	bool bReadByNoLink = false);

// Whether ResolveDefinitionQuery of Name from Scope, for ContextPackage, is what CScope::ResolveDefinition of the legacy compiler
// finds and reads no override link: Scope, or else why not. What GetScopeLookupKind says; then, of each class on the walk
// from Scope, whether what it has of the name is known (ClassDefinitionsQuery), and of each module (ModuleMemberQuery). A
// function that asks ResolveDefinitionQuery of the name alone asks this first, as SeparateAccessAttributes of the legacy
// compiler looks a specifier's name up.
// Where two classes of a walk have the name and one inherits from the other, which of their definitions the lookup finds
// takes the override links: OverriddenMember, and no link is read. bOutFindsClassMember: it then finds at least one
// of them, a member of a class, whatever the links say. With a qualifier that is not known.
EIdentifierLookupKind GetResolveDefinitionKindWithNoLink(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier,
	const TQueryHandle<FDesugaredPackage>& ContextPackage, bool& bOutFindsClassMember);

// Whether Name, a use of a name, is looked up from Scope: Scope, or else why the lookup is not handled. What
// GetResolveDefinitionKind says; then, inside a class, the same of the name of the extension methods of the name, which the
// legacy compiler looks up there too (AnalyzeIdentifier, LSA:14949-14954). LookupName asks it, and a function that asks
// ResolveDefinitionQuery for a use of a name itself asks it first.
// bReadByNoLink: as GetModuleNameLookupKind takes it.
EIdentifierLookupKind GetNameLookupKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier(),
	bool bReadByNoLink = false);

// Whether what FindModuleDefinitions finds of Name in Module, and in the module it constrains, is known: Scope, or else why
// not. CompatConstraint of a module under a compat constraint root where what a definition of the name constrains is not
// known: what it constrains is not found after it. A function that asks FindModuleDefinitions of such a module asks it first.
// bReadByNoLink: the caller is read by the link of no function, so the link of a function that is linked by its type
// (IsLinkedByType) may be asked for it: a definition of the name that is one is then no reason.
EIdentifierLookupKind GetModuleNameLookupKind(IQueryContext& Context, const TQueryHandle<FModuleParts>& Module, const uLang::CUTF8String& Name, bool bReadByNoLink = false);

// The same of what FindRootDefinitions finds of Name under the root of Project that Root names
EIdentifierLookupKind GetRootNameLookupKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Name);

// Whether ScopeDefinitionsQuery of the scope of Class finds what the class has of Name: Scope, or else why that is not known.
// What ClassDefinitionsQuery says the class has of the name through the super types of every version; where two classes of
// the walk have the name and one inherits from the other it reads the override links: Scope if what each definition of the
// walk overrides is known, else Override.
EIdentifierLookupKind GetClassOverrideLookupKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const uLang::CUTF8String& Name);

// What Name means in Scope: the one way a query asks ResolveIdentifierQuery, for a use in a declaration as for one in a body.
// The kind is not Scope where the lookup from Scope is not handled, which is no answer that nothing has the name. What a class
// on the walk has of a name it overrides is of the override links (GetClassOverrideLookupKind), as if every link is known:
// the lookup is not handled there only where a link is not.
FIdentifierLookup LookupName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier());

// As LookupName, for a caller that the link of no function reads (ConstrainedDefinitionQuery of a function that
// IsLinkedByType answers for, which analyzes qualifiers and signatures): where LookupName does not ask such a link, this
// does, and what the function constrains is not found. The answer is the one LookupName would give if it could ask.
FIdentifierLookup LookupNameReadByNoLink(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier = FQualifier());

// Drops from Definitions, what a lookup of a name found, what each function of it that is linked by its type constrains
// (ConstrainedDefinitionQuery). As CLogicalScope::FindDefinitions once the functions are linked (LSA:4040): what a definition
// that is found constrains is not found. For a caller that the link of no function reads. False if a link is not handled.
[[nodiscard]] bool RemoveConstrainedByLinkedFunctions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, TArray<TQueryHandle<FDefinition>>& Definitions);

// Whether the name was looked up and nothing has it. False for a lookup that is not handled.
bool FoundNothing(const FIdentifierLookup& Lookup);

// What Name means in Scope in a position whose rule is that no definition is dropped for its access level: a specifier of a
// definition that is not data and the modules of its `scoped{..}`, the modules of a named `scoped{..}`. Reads
// ResolveDefinitionQuery, and of two or more definitions drops those the scope's package cannot see. Reads no override link
// (GetResolveDefinitionKindWithNoLink): not handled where the name means members of a class that override each other.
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

// Whether Qualifier, the qualifier of a name in Scope, is `local` with nothing on it, in a package whose Verse version has
// `(local:)`: the legacy compiler then makes a CExprLocal of it where a function or a control scope is around
// (LSA:14895-14916). A caller that analyzes a root says whether one is: AnalyzeQualifier knows the scopes of a lookup alone.
// A query that calls it registers with AddIdentifierLookup.
bool IsLocalQualifier(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Qualifier);

// As _Context._Self of the legacy analyzer is set where a name is looked up from Scope: inside a class, struct or interface,
// whose members are analyzed with it (LSA:6268-6270), a method's signature with them
bool HasSelf(const TQueryHandle<FScope>& Scope);

// As _Context._Function of the legacy analyzer is set where a name is looked up from Scope, and as GetScopeOfKind(Function)
// of the scope finds one: inside a function, as its signature is, and the members of the class of a parametric type
bool HasFunction(const TQueryHandle<FScope>& Scope);

// As ResolveIdentifierToDefinitions of a qualifier that means Definitions, two or more (LSA:12951-13187, with
// ResultIsUsedAsQualifier): the one of them it means, and none where it is an error. False if not handled.
bool ResolveQualifierDefinitions(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier,
	TConstArrayView<TQueryHandle<FDefinition>> Definitions, TQueryHandle<FDefinition>& OutDefinition, FGlitchList* Glitches);

// As AnalyzeQualifier of the legacy analyzer: Expression, the qualifier of a name used in Scope, is a use in Scope as any other.
// With Glitches it reports what AnalyzeQualifier does of a qualifier that is none (3612), the glitches of a path, and
// `(local:)` outside a function: not what the lookup of a name reports (3506, 3588, 3593).
FAnalyzedQualifier AnalyzeQualifier(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Expression, FLookupNameFunction LookupNameFunction = &LookupName,
	FGlitchList* Glitches = nullptr);

// What Identifier, a use of a name in Scope, means: the one way every query that resolves a use asks, and the identifier dump
// with them. As AnalyzeIdentifier of the legacy compiler: a qualifier is analyzed as a use in Scope and filters the lookup, and
// a name with a context is looked up in what the context is alone: the members of a module, the enumerators of an
// enumeration. Nothing is found where the qualifier or the context is an error. LookupNameFunction looks up each name of it
// that has no context: the caller's, where its position has a rule of its own. Unless it has, of two or more definitions
// the context has of the name those that are not accessible from Scope are dropped, if one is accessible. A query that calls
// it registers with AddIdentifierLookup.
FIdentifierLookup LookupIdentifier(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FLookupNameFunction LookupNameFunction = &LookupName);

// Whether a use of a name means members of a class of which one may override another
enum class EOverriddenMembers : uint8
{
	// No name LookupIdentifier looks up for the identifier does
	None,

	// A name of its qualifier or on the left of its dot does, or the name of the extension field of its own name
	OtherName,

	// The identifier's own name does
	Members,

	// The same, and every one of them is a method
	Methods,
};

struct FOverriddenMembers
{
	EOverriddenMembers Kind = EOverriddenMembers::None;

	// Those the scope's package sees: a lookup finds at least one of them, whatever the override links say
	TArray<TQueryHandle<FDefinition>> Visible;
};

// What Name, a use in Scope, means of the members of a class of which one may override another, with no override link read:
// those of the first class on the walk from Scope that has the name with a class it inherits from (ClassDefinitionsQuery, as
// GetResolveDefinitionKindWithNoLink). Which of them a lookup leaves is of the links (LookupName), and a link reads the value
// domains and the signatures of the members of the name. The analysis of a type, which a link may read, asks this before a
// lookup and looks no such name up: it answers by what the members are (TypeExpressionQueries.cpp). So do the lookups of an
// access level and of an attribute (AccessLevelQueries.cpp), which are not handled for such a name.
FOverriddenMembers GetOverriddenMembers(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name);

// The same of the names LookupIdentifier looks up from Scope for Identifier: its own where it has no context, and those of
// its qualifier and on the left of its dot
EOverriddenMembers GetOverriddenMembers(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier);

// Adds the version and the data of LookupIdentifier, and those of what it calls: AddTypeDeclarationWords,
// AddModulePathResolution and AddAccessibility, which such a query does not add again
void AddIdentifierLookup(FQueryRegistration& Registration);
