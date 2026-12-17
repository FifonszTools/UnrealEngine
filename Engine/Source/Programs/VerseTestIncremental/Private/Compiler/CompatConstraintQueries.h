// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FTypeRelationContext;
enum class EDefinitionKind : uint8;

// The root module of the packages of one compat constraint role
struct FCompatConstraintRootModule
{
	static constexpr bool bUsesPackedSerializer = true;

	VerseLegacy::EPackageRole Root = VerseLegacy::EPackageRole::Source;

	// The Verse path of the last package of the role
	FOffsetString Path;
};
NESS_REFLECT_STRUCT(, FCompatConstraintRootModule, void, Root, Path);

struct FCompatConstraintRootModules
{
	static constexpr bool bUsesPackedSerializer = true;

	// The Verse path of the last source package of a user scope, empty if there is none: nothing is linked then
	FOffsetString SourcePath;

	// Of each compat constraint role that has a package, in the order the legacy compiler links them
	TOffsetArray<FCompatConstraintRootModule> Roots;
};
NESS_REFLECT_STRUCT(, FCompatConstraintRootModules, void, SourcePath, Roots);

// The root modules LinkCompatConstraints of the legacy compiler starts from (LSA:4054-4104): of the source packages and of
// the packages of each compat constraint role the root module of the last one that has one. Reads package settings alone.
void CompatConstraintRootModulesQuery(IQueryContext& Context, TOutputHandle<FCompatConstraintRootModules> OutHandle, TQueryHandle<FDesugaredProject> Project);

enum class EConstrainedDefinitionKind : uint8
{
	// The linking does not come to the definition
	None,

	// The scope it is linked in has no definition of its name
	Missing,

	// It constrains one definition
	Definition,

	// The scope it is linked in has several definitions of its name, and none is chosen
	Several,

	NotHandled,
};
NESS_REFLECT_ENUM(, EConstrainedDefinitionKind, None, Missing, Definition, Several, NotHandled);

struct FConstrainedDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	EConstrainedDefinitionKind Kind = EConstrainedDefinitionKind::None;

	// As CDefinition::_ConstrainedDefinition: null unless the kind is Definition
	TQueryHandle<FDefinition> Definition;

	// Its definitions are linked to those of what it constrains, a definition of its kind: of a module, a class, an
	// enumeration, a union, and of a function the class of a parametric type
	bool bMembersLinked = false;

	// Of Several: the definitions of its name, in the order they are found
	TOffsetArray<TQueryHandle<FDefinition>> Candidates;
};
NESS_REFLECT_STRUCT(, FConstrainedDefinition, void, Kind, Definition, bMembersLinked, Candidates);

// What Definition, a definition of Project under a compat constraint root, constrains: the definition of the program that
// LinkCompatConstraints of the legacy compiler links it to (LSA:3859-4152), as it is when every link is made. The root module
// of the role's last package constrains that of the last source package of a user scope, whatever their paths; any other
// definition the definition of its name in what the scope it is a definition of constrains, from the root down
// (LinkDefinitionCompatConstraint): in a module, in a class with what it inherits, in an enumeration and in a union, and of
// the class of a parametric type the class of the function its function constrains. A member of a class that is no function
// constrains what the constrained class itself has of its name alone, but in the class of a parametric type: the legacy
// compiler links it before a class has its super types. Of the modules between the root module
// and the last one whose path the source root module shares, the definitions are not linked. A parameter, a type variable
// and a local constrain nothing.
// Each definition is asked from the one scope it is a definition of, as the legacy compiler comes to it once on its walk
// down from the roots: it links nothing twice, whatever its visit set holds.
// Of a module and of a definition of a module that is no function it looks no name up through a scope and reads no type: it
// reads the kinds of the definitions and what a module has of one name (ModuleMemberQuery). The qualifier of such a
// definition plays no part: the legacy compiler analyzes it after the definition is linked (LSA:4796, 21763, 24906).
// Of a definition of a class it reads the override links of the class, which no lookup may ask of it.
// A function is linked once the types are analyzed (LSA:4040): by its qualifier, and among several candidates it constrains
// the one whose type is a subtype of its own remapped type (LSA:3877-3909). No lookup may ask the link of such a function
// (IsLinkedByType).
// TODO: such a function with type variables or of a parametric class
void ConstrainedDefinitionQuery(IQueryContext& Context, TOutputHandle<FConstrainedDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// As CDefinition::GetKind of what the legacy compiler makes of the body of Function, the function of a parametric type: a
// class or a union. False if it is no function of one.
bool GetParametricTypeKind(IQueryContext& Context, const FDefinition& Function, EDefinitionKind& OutKind);

// Whether the link of Definition, a definition under a compat constraint root, reads a qualifier or a type: it is a function
// with a qualifier, or a function of a module that constrains one of several candidates, one of them a function. What
// analyzes a qualifier or a type looks names up, so a lookup does not ask the link of such a function.
bool IsLinkedByType(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition);

// Whether the class or the union of Function, the function of a parametric type under a compat constraint root, constrains
// that of ConstrainedFunction, the function it constrains: that is the function of a parametric type whose class or union
// has the same name, "c(t)". False if not handled.
// bOutSameKind: whether the two are both a class or both a union, which is then not asked of bOutSame. With none a class
// constrains no union: the definitions of the two are not linked.
bool IsSameParametricType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, const TQueryHandle<FDefinition>& ConstrainedFunction,
	bool& bOutSame, bool* bOutSameKind = nullptr);

// The class or the union itself of Function, the function of a parametric type: what the function returns the type of, with
// its type variables as they are. As _Generalized of an instance of it. Null if not handled.
// A query that calls it registers with AddFunctionSignatureAnalysis.
TQueryHandle<FType> GetParametricType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function);

// A class that a remapping replaces by a type, and how often it did (SRemapState, LSA:3508-3510)
struct FClassSubstitution
{
	TQueryHandle<FDefinition> Class;
	TQueryHandle<FType> Type;
	uint32 NumSubstituted = 0;
};

// As RemapTypeFromCompatConstraintRoot of the legacy compiler (LSA:3513-3712): Type with each class, enumeration, union and
// module in it that is of a definition under a compat constraint root replaced by the type of what that definition
// constrains (ConstrainedDefinitionQuery). Type itself if nothing in it is.
// The class or the union of a parametric type and each instance of it, of any root, is replaced by the type itself of what
// it constrains, and by the type itself of its own function where it constrains none: the legacy compiler remaps the type
// an instance is of (_Generalized) and drops the arguments.
// Relation: the relation whose flow types Type may have in it, each replaced by a new flow type of that relation with the
// child remapped. Null of a type with none.
// Substitution: a class that is replaced too, as SubstituteVerseVector3ForUnrealEngineVector3 (LSA:3714-3724). Null for none.
// Null if not handled: a definition that constrains a module alias or a type alias, and a link that is not handled.
// A query that calls it registers with AddIdentifierLookup, AddFunctionSignatureAnalysis and AddTypeRelations.
TQueryHandle<FType> RemapTypeFromCompatConstraintRoot(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FType>& Type,
	FTypeRelationContext* Relation = nullptr, FClassSubstitution* Substitution = nullptr);

// A definition of a class under a compat constraint root, and the member it constrains
struct FInheritedMemberConstraint
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Constrained;
	TQueryHandle<FDefinition> Constraint;
};
NESS_REFLECT_STRUCT(, FInheritedMemberConstraint, void, Constrained, Constraint);

struct FInheritedMemberConstraints
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FInheritedMemberConstraint> Links;

	// The names of the members of classes under the compat constraint roots of which what they constrain is not handled
	TOffsetArray<FOffsetString> NotHandledNames;

	// A definition of a module under a compat constraint root that may be a class is not handled
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FInheritedMemberConstraints, void, Links, NotHandledNames, bNotHandled);

// The definitions of the classes under the compat constraint roots that constrain a member which the class their own class
// constrains inherits: a member of a class it inherits from. Those are functions, and the members of the class of a
// parametric type. It asks ConstrainedDefinitionQuery of each class of the modules under the roots and of each definition
// of those that constrain a class.
void InheritedMemberConstraintsQuery(IQueryContext& Context, TOutputHandle<FInheritedMemberConstraints> OutHandle, TQueryHandle<FDesugaredProject> Project);

struct FConstrainingDefinitions
{
	static constexpr bool bUsesPackedSerializer = true;

	// In the order the legacy compiler links the roots
	TOffsetArray<TQueryHandle<FDefinition>> Definitions;

	// What a definition that may constrain it constrains is not handled
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FConstrainingDefinitions, void, Definitions, bNotHandled);

// The definitions under the compat constraint roots that constrain Definition, a definition of the program: those
// ConstrainedDefinitionQuery links to it. It asks that query of the root module of each role, for the source root module,
// of the definitions of the name of Definition in each scope that constrains the scope Definition is a definition of, and
// of a member of a class of those InheritedMemberConstraintsQuery has for it.
void ConstrainingDefinitionsQuery(IQueryContext& Context, TOutputHandle<FConstrainingDefinitions> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// The module that Module constrains, null if it constrains none: it is a module of the program, one the linking does not come
// to, or one that constrains what is no module. bOutMembersLinked: its definitions are linked to those of that module.
// bOutNotHandled: what it constrains is not handled.
TQueryHandle<FModuleParts> GetConstrainedModule(IQueryContext& Context, const FModuleParts& Module, bool* bOutMembersLinked = nullptr, bool* bOutNotHandled = nullptr);
