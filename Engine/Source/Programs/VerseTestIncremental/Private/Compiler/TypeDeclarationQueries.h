// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The type a declaration defines
struct FDeclaredType
{
	static constexpr bool bUsesPackedSerializer = true;

	// NotHandled: a form that is not analyzed yet, or a declaration that defines no type
	ETypeExpressionKind Kind = ETypeExpressionKind::NotHandled;

	// What a use of the name in type position denotes, as the type type of its identifier in the legacy compiler
	// (CClass::GetTypeType, CTypeAlias::GetTypeType). Null unless IsType.
	// Of a class: the negative and the positive class. Of an enum or a union: the enumeration or the union, twice.
	// Of a type alias: its alias types (FAliasType), one if the two types it names are one.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// Of a type alias: the type expression of its value, analyzed by a query of its own
	TQueryHandle<FTypeExpression> Aliased;

	// TODO: the constraints of the type type (TypeLiteralConstraints, CTypeAlias::_Constraints).
};
NESS_REFLECT_STRUCT(, FDeclaredType, void, Kind, NegativeType, PositiveType, Aliased);

// The type Definition defines, a declaration of a module of Project.
// So far a class, struct, interface, enum or union that is not parametric, and a type alias.
// It does not read the body of a class or enum, and its output changes only when the type does.
void DeclaredTypeQuery(IQueryContext& Context, TOutputHandle<FDeclaredType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// Whether a definition of the kind defines no type, so that its name where a type is expected is an error: data, a function, an
// import, an enumerator, a variant of a union
bool DefinesNoType(EDeclarationKind Kind);

// The kind of definition Definition is in the legacy compiler, as CDefinition::GetKind. Of a member of the source: what
// AnalyzeDefinition and AnalyzeTypeDefinition choose from how it is written. False where the kind is not stated: a `union`
// in a build that has no unions, a type, module or import definition with `var`, `live`, a context or a value domain, and a
// parameter of a function, whose kind is not in how it is written (GetFunctionMemberState). It does not say that the legacy compiler makes a
// definition: a member it makes an error of, and that a lookup finds here, has the kind of its form or none
// (an `enum` or `scoped` macro of the wrong form, an `import` of no path, a type definition with `var` or a value domain;
// each a TODO in the function). Of a member of a class it is asked of those TypeMembersQuery lists alone.
// A query that calls it registers with AddTypeDeclarationWords.
bool GetDefinitionKind(IQueryContext& Context, const FDefinition& Definition, EDefinitionKind& OutKind);

// As EClassKind of the legacy compiler
enum class EClassDefinitionKind : uint8
{
	Class,
	Struct,
	Interface,
};

// The macro the legacy compiler makes a class, a struct or an interface of for Definition, and which of them: the value of a
// definition of a module or snippet, or the body of a function of one that has no return type, which is the class of a
// parametric type (AnalyzeMacroCall_Class). Null if it makes none. Opens the scope the definition is written in.
// A query that calls it registers with AddTypeDeclarationWords.
const VerseInc::CExprMacroCall* GetClassMacroCall(IQueryContext& Context, const FDefinition& Definition, EClassDefinitionKind& OutKind);

// Whether the super class chain of Class, a class of a module or the function a class is the body of, reaches a built-in
// class, `attribute` or one that inherits it: the walk of CClass::IsCastable, by the names of the super types as they are
// written, with no type made, for a query the super types wait for. False if not handled: a super type that is no name or
// call of a name, and a name that means an alias or no one definition.
[[nodiscard]] bool HasBuiltInSuperClassByName(IQueryContext& Context, const TQueryHandle<FDefinition>& Class, bool& bOutBuiltInSuperClass);

// The built-in macros that define a class, struct, interface, enumeration, union or module of the definition they are the value of
enum class EDefinitionMacro : uint8
{
	None,
	Class,
	Struct,
	Interface,
	Enum,
	Union,
	Module,
};

// Which of them MacroCall is: by the word of its name with no qualifier and no context, as AnalyzeIdentifier of the legacy
// compiler takes the name of a built-in macro before it looks any name up (LSA:14698-14741); `union` where the build has
// unions. A query that calls it registers with AddTypeDeclarationWords.
EDefinitionMacro GetDefinitionMacro(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall);

// Whether a package of the Verse version requires the fields of a struct to be public, from which a struct may be comparable
// (CClass::GetComparability). A query that calls it registers with AddTypeDeclarationWords.
bool AreStructFieldsPublicAtVerseVersion(IQueryContext& Context, uint32 VerseVersion);

// The macro the legacy compiler makes an enumeration of for Definition, a definition of a module or snippet
// (AnalyzeMacroCall_Enum). Null if it makes none. A query that calls it registers with AddTypeDeclarationWords.
const VerseInc::CExprMacroCall* GetEnumMacroCall(IQueryContext& Context, const FDefinition& Definition);

// The macro the legacy compiler makes the class of a scoped access level of for Definition, a definition of a module or
// snippet (AnalyzeMacroCall_Scoped, LSA:8423-8437): `scoped{..}` of one clause that is not empty. Null if it makes none. A
// query that calls it registers with AddTypeDeclarationWords.
const VerseInc::CExprMacroCall* GetScopedMacroCall(IQueryContext& Context, const FDefinition& Definition);

// The macro the legacy compiler makes a union of for Definition, a definition of a module or snippet (AnalyzeMacroCall_Union).
// Null if it makes none. A query that calls it registers with AddTypeDeclarationWords.
const VerseInc::CExprMacroCall* GetUnionMacroCall(IQueryContext& Context, const FDefinition& Definition);

// Whether Definition is a variant of a union that is not the body of a function
bool IsVariantOfPlainUnion(const FDefinition& Definition);

// The definitions the value domains of the variants of Union name, a union that is not the body of a function. A query
// that calls it registers with AddTypeDeclarationWords and the lookup of identifiers.
TArray<TQueryHandle<FDefinition>> GetUnionVariantReferences(IQueryContext& Context, const TQueryHandle<FDefinition>& Union);

// The expression DeclaredTypeQuery asks the type of: what a type alias names. Null if Declaration is no type alias it handles.
// A query that calls it registers with AddTypeDeclarationWords.
const VerseInc::CExpressionBase* GetAliasedExpression(IQueryContext& Context, const FDefinition& Declaration);
void AddTypeDeclarationWords(FQueryRegistration& Registration);

// Whether a type expression may ask for more of a definition of the kind than its declaration: the signature of a function,
// what a type alias names, the type of a data definition of a module
bool HasTypeDependencies(EDeclarationKind Kind);

// What the type of a definition depends on
struct FTypeDependencies
{
	static constexpr bool bUsesPackedSerializer = true;

	// The definitions of modules its type expressions name, and those the members of the class of a parametric type name. Sorted by identity.
	TOffsetArray<TQueryHandle<FDefinition>> References;

	// The definitions its type expressions lead to that lead back to it, itself among them. In the order of the source.
	TOffsetArray<TQueryHandle<FDefinition>> Ring;

	// Those of Ring whose use in the definition closes a ring (ProjectTypeDependenciesQuery). Sorted by identity.
	TOffsetArray<TQueryHandle<FDefinition>> Closing;

	// Those it leads to that lead back only through the class of a parametric type: that function only if its signature leads back too.
	// And those that lead back through the body of a function with no return type that is no class, which the function's
	// signature reads: the definition itself if it is such a function and its body names it. Sorted by identity.
	TOffsetArray<TQueryHandle<FDefinition>> BodyRing;

	// Of a parametric type: those the members of its class lead to that lead back to them. Sorted by identity.
	TOffsetArray<TQueryHandle<FDefinition>> RingOfBody;

	// Of a parametric type: the functions whose class or union leads to its own and back through no data, itself if its own
	// names it. In definition order.
	TOffsetArray<TQueryHandle<FDefinition>> BodiesOfRing;

	// Those of BodiesOfRing that lead back with no signature of a method followed. In definition order.
	TOffsetArray<TQueryHandle<FDefinition>> BodiesOfValueRing;

	// The functions whose class, with its super types, the definition leads to and that lead back to it through no data.
	// In definition order.
	TOffsetArray<TQueryHandle<FDefinition>> RingBodies;

	// The other parametric types whose class and its own are super types of each other. In definition order.
	TOffsetArray<TQueryHandle<FDefinition>> BasesOfRing;

	// BasesOfRing follows every function an overloaded callee may mean, so the ring may be none
	bool bBasesOfRingOpen = false;
};
NESS_REFLECT_STRUCT(, FTypeDependencies, void, References, Ring, Closing, BodyRing, RingOfBody, BodiesOfRing, BodiesOfValueRing, RingBodies, BasesOfRing, bBasesOfRingOpen);

struct FDefinitionTypeDependencies
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Definition;

	// A handle of ProjectTypeDependenciesQuery, keyed by the definition
	TQueryHandle<FTypeDependencies> Dependencies;
};
NESS_REFLECT_STRUCT(, FDefinitionTypeDependencies, void, Definition, Dependencies);

struct FProjectTypeDependencies
{
	static constexpr bool bUsesPackedSerializer = true;

	// Of each definition that has a reference, sorted by the definition's identity
	TOffsetArray<FDefinitionTypeDependencies> Definitions;
};
NESS_REFLECT_STRUCT(, FProjectTypeDependencies, void, Definitions);

// What the type of each function, type definition, type alias and data definition of the modules of Project depends on, and the
// rings among them: the strongly connected components of what they name. The class of a parametric type is a place of its
// own: the legacy compiler analyzes the body of a function with no return type where the function is first used
// (StrongConnectFunctionVertex), and with it the value domains and signatures of the members of a class that is the body.
// It resolves names and asks for no type, so it is in no ring itself.
// Its own content changes only when a definition gets its first reference or loses its last.
void ProjectTypeDependenciesQuery(IQueryContext& Context, TOutputHandle<FProjectTypeDependencies> OutHandle, TQueryHandle<FDesugaredProject> Project);

// The entry of Definition in ProjectTypeDependenciesQuery's output, or one with nothing if it has none.
// Its content changes only when what that one definition names, or its ring, does.
void TypeDependenciesQuery(IQueryContext& Context, TOutputHandle<FTypeDependencies> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// What the type of a data member of a class is read from
struct FMemberTypeReads
{
	static constexpr bool bUsesPackedSerializer = true;

	// The value domain names types and members alone: its type reads the type of no definition but members written before it
	bool bTypesAndMembersOnly = false;
};
NESS_REFLECT_STRUCT(, FMemberTypeReads, void, bTypesAndMembersOnly);

// Of Member, a data member of a class. From the syntax of its value domain and what its names mean: it asks for no type, so
// a query that is about to ask for the type of Member can ask this first.
void MemberTypeReadsQuery(IQueryContext& Context, TOutputHandle<FMemberTypeReads> OutHandle, TQueryHandle<FDefinition> Member);

// Whether the payload types of Union, and of the unions its value domains name, are made with no type expression of another
// definition and none of Running, the union the asking expression is in, if it is in one: the value domains name classes,
// enums and unions only. By the names alone, with no type asked for.
bool AreUnionPayloadsApart(IQueryContext& Context, const TQueryHandle<FDefinition>& Union, const TQueryHandle<FDefinition>& Running);
