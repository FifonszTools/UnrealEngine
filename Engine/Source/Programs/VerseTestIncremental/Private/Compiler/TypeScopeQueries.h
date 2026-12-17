// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The scopes of classes and enumerations: their own members, and the super types of a class.
// A class, a struct or an interface is one kind of scope, as CClass of the legacy compiler. A type is known by its definition's
// handle; the class of a parametric type, `c(t:type) := class{}`, by the handle of its function's definition.

// A member of a class, an enumerator, or a variant of a union
struct FTypeMember
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Name;

	// Made with the type's scope
	TQueryHandle<FDefinition> Definition;

	// Whether the legacy compiler makes it is not known
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FTypeMember, void, Name, Definition, bNotHandled);

struct FTypeMembers
{
	static constexpr bool bUsesPackedSerializer = true;

	// In the order of the source, which is the order the legacy compiler makes them in
	TOffsetArray<FTypeMember> Members;
};
NESS_REFLECT_STRUCT(, FTypeMembers, void, Members);

// The definitions of the scope of Type, the definition of a class, struct, interface, enumeration or union: the data
// definitions and functions of a class's body, the enumerators of an enumeration and the variants of a union. As
// AnalyzeMemberDefinitions, AnalyzeMacroCall_Enum and AnalyzeMacroCall_Union of the legacy compiler make them: from the syntax
// of the body alone. None of a definition that makes no such type.
// Not the members a class inherits. Its glitch list has what the legacy compiler reports of a member of a class's body that
// is no definition (ReportMemberThatIsNoDefinition), of a type, a `module{..}` and an `import` there, which are none of
// the class (AnalyzeTypeDefinition, AnalyzeImport), and of an extension field, which is no member.
void TypeMembersQuery(IQueryContext& Context, TOutputHandle<FTypeMembers> OutHandle, TQueryHandle<FDefinition> Type);

// Whether the default value of DataMember, a data member of a class, holds a definition that is a member of the class to
// the legacy compiler and that TypeMembersQuery does not list: one of a package uploaded before such a definition is the
// value's own (ScopeDefinitionsToDefaultInitializers, LSA:21950). None of a member of a built-in class.
bool HasMemberDefinitionInValue(const FDefinition& DataMember);

// Those of Name. Its content changes only when what the type has of that name does.
void TypeMemberQuery(IQueryContext& Context, TOutputHandle<FTypeMembers> OutHandle, TQueryHandle<FDefinition> Type, uLang::CUTF8String Name);

// A super class or super interface of a class
struct FSuperType
{
	static constexpr bool bUsesPackedSerializer = true;

	// The definition of the class: of an instance of a parametric type its function's, whatever the arguments
	TQueryHandle<FDefinition> Definition;

	// The class as the super type expression denotes it: as _Negative->_Superclass and _Superclass, an instance for an instance
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// As GetSuperTypeAvailableAtVersion: the upload version from which a user package has the super type, 0 for every version
	uint64 AvailableAtVersion = 0;
};
NESS_REFLECT_STRUCT(, FSuperType, void, Definition, NegativeType, PositiveType, AvailableAtVersion);

enum class ESuperTypesKind : uint8
{
	// A struct, whose super types are never analyzed, or a definition the legacy compiler makes no class of
	NoClass,

	// An expression that is not handled or is no type, a function whose signature is not handled, or a class that names
	// itself and other super types
	NotHandled,

	// A class or an interface, with the super types it has
	Analyzed,
};
NESS_REFLECT_ENUM(, ESuperTypesKind, NoClass, NotHandled, Analyzed);

// As CClass::_Superclass and _SuperInterfaces of the legacy compiler
struct FSuperTypes
{
	static constexpr bool bUsesPackedSerializer = true;

	ESuperTypesKind Kind = ESuperTypesKind::NoClass;

	// The definition is null if the class has none
	FSuperType SuperClass;

	// In the order they are written. One written twice is here twice.
	TOffsetArray<FSuperType> SuperInterfaces;
};
NESS_REFLECT_STRUCT(, FSuperTypes, void, Kind, SuperClass, SuperInterfaces);

// The super types of Class, the definition of a class, struct or interface of Project, or the function's of a parametric type.
// As the super types task of AnalyzeClass and AddSuperType of the legacy compiler: each expression of the super types clause,
// in the order written, is a type expression analyzed from the scope the class is in; an interface is a super interface, a
// class the super class of a class, and anything else no super type. The clause of a struct is never analyzed.
// It asks for the type of each class it names and not for that class's super types, so a ring of classes ends here.
// The first `@available` attribute of an expression that says a version says from which the class has that super type.
// Its glitch list has what the analysis of the expressions reports and the errors of the list as written: a struct that has
// super types, a super type that is no class or interface, a second super class and an interface that is written twice.
// A class or an interface that names itself has no super type here, and ErrSemantic_InterfaceOrClassInheritsFromItself;
// one that names another super type too is reported the same and is not handled.
void SuperTypesQuery(IQueryContext& Context, TOutputHandle<FSuperTypes> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class);

// As CClass::SClassAtVersion of the legacy compiler
struct FClassAtVersion
{
	static constexpr bool bUsesPackedSerializer = true;

	// The definition of the class: of an instance of a parametric type its function's, whatever the arguments
	TQueryHandle<FDefinition> Class;

	// The least upload version from which a user package has the class through the super types, 0 for every version
	uint64 AvailableAtVersion = 0;
};
NESS_REFLECT_STRUCT(, FClassAtVersion, void, Class, AvailableAtVersion);

// As CClass::SInheritanceClosure of the legacy compiler
struct FInheritanceClosure
{
	static constexpr bool bUsesPackedSerializer = true;

	// The class, then each class and interface it inherits, once, by version: the class alone where one of them is bCyclic
	TOffsetArray<FClassAtVersion> OriginalAndInherited;

	// The class inherits from itself
	bool bCyclic = false;

	// The class may inherit more: a super type list on the walk is not handled, or a class on it inherits from itself
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FInheritanceClosure, void, OriginalAndInherited, bCyclic, bNotHandled);

// What Class, the definition of a class, struct or interface of Project, or the function's of a parametric type, inherits
// from. As CClass::GetOrComputeInheritanceClosure of the legacy compiler (LegacySemanticClass.cpp:111-184) over the super
// types as SuperTypesQuery has them: through the super class and the super interfaces of each class, with the upload
// version from which a user package has each. An instance of a parametric class is here as its class.
// Its glitch list has ErrSemantic_InterfaceOrClassInheritsFromItself of a class that inherits from itself.
void InheritanceClosureQuery(IQueryContext& Context, TOutputHandle<FInheritanceClosure> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class);

// As CClass::GetInheritanceClosureAtVersion: the classes of Closure a package of that upload version has
TConstArrayView<FClassAtVersion> GetInheritanceClosureAtVersion(const FInheritanceClosure& Closure, uint64 UploadedAtFNVersion);

// A definition a class has of a name, its own or one it inherits
struct FClassDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Definition;

	// The class it is a member of: its definition, of the class of a parametric type the function's
	TQueryHandle<FDefinition> Class;
};
NESS_REFLECT_STRUCT(, FClassDefinition, void, Definition, Class);

enum class EClassDefinitionsKind : uint8
{
	// The definitions are those the legacy compiler finds
	Found,

	// A super type list on the walk is not handled, or a class that has the name comes after one that inherits from itself
	SuperType,

	// A member of the name is one TypeMembersQuery does not handle
	Member,

	// Two classes of the walk have the name and one inherits from the other: what is hidden takes override links
	Override,
};
NESS_REFLECT_ENUM(, EClassDefinitionsKind, Found, SuperType, Member, Override);

struct FClassDefinitions
{
	static constexpr bool bUsesPackedSerializer = true;

	EClassDefinitionsKind Kind = EClassDefinitionsKind::Found;

	// In the order of the walk. Of Override with nothing dropped, which is what no lookup finds. None of SuperType and Member.
	TOffsetArray<FClassDefinition> Definitions;
};
NESS_REFLECT_STRUCT(, FClassDefinitions, void, Kind, Definitions);

// What Class, the definition of a class, struct or interface of Project, or the function's of a parametric type, has of Name:
// its own definitions, then those it inherits. As CClass::FindDefinitions and CClass::FindInstanceMember of the legacy compiler
// with no qualifier: the super class chain, then the interfaces of the class, each depth first, then those of its super class,
// and so on up the chain. A class is entered once, and an instance of a parametric class is its class.
// The legacy compiler drops a definition that one found before it overrides. Nothing is dropped here, as the override links
// read this walk (OverrideLinksQuery): where the name is in two classes of which one inherits from the other the kind is
// Override, and a reader drops by the links.
// ContextVersion is what GetSuperTypeContextVersion says of the package the lookup is made for: the walk goes through the
// super types that are available at it.
void ClassDefinitionsQuery(IQueryContext& Context, TOutputHandle<FClassDefinitions> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class, uLang::CUTF8String Name,
	uint64 ContextVersion);

// The answer of IsSubtypeOf, and of a relation between types (TypeRelations.h)
enum class ESubtype : uint8
{
	No,
	Yes,

	// Of IsSubtypeOf: what the class inherits is not known (InheritanceClosureQuery). Of a relation between types: what its
	// FTypeRelationContext says.
	NotHandled,
};

// Whether Class is SuperType or inherits from it, each the definition of a class or interface of Project, or the function's of
// a parametric type. As CClass::IsSubtypeOf of the legacy compiler at the end of a compile: SuperType is in the closure of
// Class (InheritanceClosureQuery), whatever version a super type is available at. The closure goes through an instance of a
// parametric class to what the class inherits from, and the instance is no class a member is found in: a class is no
// subtype of the class of a parametric type but itself.
ESubtype IsSubtypeOf(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType);

// Whether SuperType is Class or in its closure (InheritanceClosureQuery), an instance of a parametric class being its class:
// what Class inherits from, as itself or as an instance
ESubtype InheritsFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType);

// Whether a class Class inherits from that is the class of a parametric type, which it then inherits as an instance, is
// SuperType or inherits from it: what Class has of SuperType may be through an instance.
bool InheritsThroughInstance(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType);

// Where the super types of Class are analyzed: the scope the class is in, for the class of a parametric type the function's
// with its type variables, which OutFunction then has. False if SuperTypesQuery analyzes none: no class or interface, or a
// function that is no parametric type a query handles. SuperTypesQuery and the identifier dump both ask this.
bool GetSuperTypeScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FFunctionState& OutFunction, FTypeExpressionScope& OutScope);

// What SuperTypeAst, an expression of the super types of a class, denotes in Scope, the scope GetSuperTypeScope gives: as
// AnalyzeTypeExpression, and of an identifier that means a built-in class the type type of that class. A query that calls
// it registers with AddTypeExpressionAnalysis, which has the access levels.
void AnalyzeSuperTypeExpression(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& SuperTypeAst,
	FTypeExpression& OutSuperType);
