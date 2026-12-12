// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// What a top-level member of a snippet, a member of the body of a `module{..}` or of a class, a parameter or type variable of
// a function, or an enumerator declares, as far as its own syntax says
enum class EDeclarationKind : uint8
{
	// Not a definition, `using`, `block` or `assert keep`
	NotADefinition,

	// A definition whose left side cannot be defined
	NotDefinable,

	Using,
	Block,
	AssertKeep,

	Function,

	// The value is a type former, a `subtype` or `tuple` call, or a class, struct, interface, enum, union, type or scoped macro
	TypeDefinition,

	// The value is a `module` macro: a part of the module of its name, where ModulePartsQuery says it makes one
	Module,

	// The value is a `castable_subtype`, `concrete_subtype` or `castable_concrete_subtype` call:
	// a type unless a definition of that name is in scope, and otherwise as if it were any other call
	TypeUnlessDefined,

	// The value is a `generator` call: a type if the package's upload version has generators, and otherwise as if it were any other call
	TypeIfGenerators,

	Import,

	// No value domain, in a module or snippet. In a class such a definition is data.
	TypeAlias,

	Data,

	// A parameter of a function. Whether a use means the type variable of an explicit type parameter, its signature says.
	Parameter,

	// A type variable of a `where` of a function
	TypeVariable,

	// An identifier in the body of an `enum`
	Enumerator,
};
NESS_REFLECT_ENUM(, EDeclarationKind, NotADefinition, NotDefinable, Using, Block, AssertKeep, Function, TypeDefinition, Module, TypeUnlessDefined, TypeIfGenerators, Import, TypeAlias, Data,
	Parameter, TypeVariable, Enumerator);

const char* ToString(EDeclarationKind Kind);

// Where a definition is written, which its own node does not say
enum class EDefinitionSite : uint8
{
	// A top-level member of a snippet, a member of the body of a `module{..}`, or the function of a `type{..}`
	Member,

	// A parameter of a function
	Parameter,

	// On the right of the `where` of a function's parameters
	TypeVariable,

	// A member of the body of a class, struct or interface
	ClassMember,

	// A member of the body of an `enum` that is an identifier
	Enumerator,
};
NESS_REFLECT_ENUM(, EDefinitionSite, Member, Parameter, TypeVariable, ClassMember, Enumerator);

// A definition, as CDefinition of the legacy compiler: a member of the source, a built-in definition, or a module.
// Its handle is the definition's identity. A member that defines nothing, as `using`, has one too, which no lookup gives.
struct FDefinition
{
	// The member. Null of a built-in definition and of a module, as the rest that is of a member.
	SAstNodeRef Node;

	// The scope it is written in, as CDefinition::_EnclosingScope: a snippet, the part of a `module{..}` definition, its
	// function's, or its class's or enumeration's
	TQueryHandle<FScope> Scope;

	EDeclarationKind Kind = EDeclarationKind::NotADefinition;

	// Empty if nothing is defined. An extension method `(Lhs).Name(Rhs)` is named `operator'.Name'`.
	uLang::CUTF8String Name;

	bool bVar = false;
	bool bLive = false;

	// The built-in definition this is, null if it is none. BuiltInTableQuery makes the handle of such a definition.
	TQueryHandle<FBuiltInDefinition> BuiltIn;

	// The module this is, null if it is none. A `module{..}` member is no module: it gives one a part.
	TQueryHandle<FModuleParts> Module;
};
NESS_REFLECT_STRUCT(, FDefinition, void, Node, Scope, Kind, Name, bVar, bLive, BuiltIn, Module);

// What Member declares: a top-level member of the snippet, a member of the body of the `module{..}` definition or of the class,
// a parameter or type variable of the function, or an enumerator of the enumeration, whose scope is Scope. Site says which of
// these it is, and a node is asked for with one Site alone.
// Reads the snippet's Ast alone: no name is resolved, nothing is reported, and Scope is not read.
void DefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, SAstNodeRef Member, TLazyQueryHandle<FScope> Scope, EDefinitionSite Site);

// The definition the module of Project at Path is: one, however many parts it has. The module is not read.
void ModuleDefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, uLang::CUTF8String Path);

// As CDefinition::IsBuiltIn
bool IsBuiltIn(const FDefinition& Definition);

// As CDefinition::IsA<CModule>
bool IsModule(const FDefinition& Definition);

// A member of the source: no built-in definition and no module
bool IsSourceMember(const FDefinition& Definition);

// A parameter or type variable of a function: a definition of the function's scope
bool IsFunctionMember(const FDefinition& Definition);

// The module the declaration is in: the logical scope of the scope it is written in. Opens the scopes on the way.
// Null of a parameter or type variable, whose logical scope is its function, and of a member of a class or an enumeration.
TQueryHandle<FModuleParts> GetModule(const FDefinition& Declaration);

// The identifier a definition names: its element with `var` and `live` taken off, and then the callee of a function's.
// Null if it is no identifier.
const VerseInc::CExprIdentifierUnresolved* GetDefinedName(const VerseInc::CExprDefinition& Definition);

// As CIntrinsicSymbols::MakeExtensionFieldOpName of the legacy compiler: the name an extension method `(Lhs).Name(..)` is defined with
uLang::CUTF8String MakeExtensionFieldOpName(const uLang::CUTF8StringView& Name);

// The name of a data definition. Null of an extension field `(Lhs).Name:t`, which is no data member, and of any other kind.
const VerseInc::CExprIdentifierUnresolved* GetDataMemberName(const FDefinition& Declaration);

// As "(/Verse.org/Verse:)int", as GetQualifiedNameString of the legacy compiler. Reads the scopes the member is in, the built-in
// definition, or the module. A parameter or type variable of `F` is "(/p/F:)t", a member of the class `c` or of the class
// of the parametric type `c` "(/p/c:)X", and an enumerator of `e` "(/p/e:)A" (CScope::GetScopePath).
uLang::CUTF8String GetQualifiedName(const FDefinition& Definition);

struct FSnippetDeclarations
{
	// DefinitionQuery's output for each member, in source order.
	// A change to what one member declares is not a change to this.
	TArray<TQueryHandle<FDefinition>> Declarations;
};
NESS_REFLECT_STRUCT(, FSnippetDeclarations, void, Declarations);

// The declarations of the top-level members of Snippet, whose scope is Scope, which is not read
void SnippetDeclarationsQuery(IQueryContext& Context, TOutputHandle<FSnippetDeclarations> OutHandle, TQueryHandle<FDesugaredSnippet> Snippet, TLazyQueryHandle<FScope> Scope);

// The module Definition gives a part, null if it gives none: it is no `module{..}` definition, or one that
// AnalyzeMacroCall_Module of the legacy compiler makes an error of (ModulePartsQuery)
TQueryHandle<FModuleParts> GetDefinedModule(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition);

// The declarations of the members of the body of Definition, each with the scope of the part Definition gives its module.
// As AnalyzeMemberDefinitions of AnalyzeMacroCall_Module of the legacy compiler: none if Definition gives no part.
void ModuleBodyDeclarationsQuery(IQueryContext& Context, TOutputHandle<FSnippetDeclarations> OutHandle, TQueryHandle<FDefinition> Definition);

// Declarations in order, and after each `module{..}` definition that gives its module a part those of the members of its body,
// in the same way
TArray<TQueryHandle<FDefinition>> GetDeclarationsWithBodies(IQueryContext& Context, const TQueryHandle<FSnippetDeclarations>& Declarations);

// The member of Scope that Node is in or is: a top-level member of a snippet, or a member of the body of a `module{..}` definition
SAstNodeRef GetScopeMember(const FScope& Scope, const SAstNodeRef& Node);

// The scope of the signature of the function Definition defines, which is written in Scope: a function definition, a method
// of the class of Scope, or the function of a `type{..}`. The one way a query makes it, so that every query looks a name of a
// signature up from one scope.
TQueryHandle<FScope> GetFunctionScope(IQueryContext& Context, const SAstNodeRef& Definition, const TQueryHandle<FScope>& Scope);

// A parameter or type variable of a function
struct FFunctionMember
{
	uLang::CUTF8String Name;

	// Its definition's node, in the function's top-level member
	VerseInc::SAstNodeId Node;

	// Made with the function's scope
	TQueryHandle<FDefinition> Definition;
};
NESS_REFLECT_STRUCT(, FFunctionMember, void, Name, Node, Definition);

struct FFunctionMembers
{
	// In the order AddParamDefinitionsFromExpression of the legacy compiler makes them
	TArray<FFunctionMember> Members;
};
NESS_REFLECT_STRUCT(, FFunctionMembers, void, Members);

// The definitions of the scope of Function, a function definition or the function of a `type{..}`: its parameters that have a
// name, and the type variables of each `where`. As AddParamDefinitionsFromExpression of the legacy compiler: from the function's
// syntax alone, with no type analyzed.
void FunctionMembersQuery(IQueryContext& Context, TOutputHandle<FFunctionMembers> OutHandle, TQueryHandle<FDefinition> Function);

// Those of Name. Its content changes only when what the function has of that name does.
void FunctionMemberQuery(IQueryContext& Context, TOutputHandle<FFunctionMembers> OutHandle, TQueryHandle<FDefinition> Function, uLang::CUTF8String Name);

// What a module has of one name
struct FModuleMember
{
	uLang::CUTF8String Name;

	// Every declaration of the name, in the order of the module's parts, and of one part in the order of its snippets, then of the source
	TArray<TQueryHandle<FDefinition>> Declarations;

	// A module in this one has the name: the next module of a package's Verse path, or a directory module
	bool bSubmodule = false;

	// One of Declarations is a `module{..}` definition. ModulePartsQuery of the module of the name says whether it gives a part.
	bool bModuleDefinition = false;

	// The table's entry of the name, null if there is none: a built-in definition, or a name of built-in functions
	TQueryHandle<FBuiltInDefinition> BuiltIn;

	// The built-in definitions a lookup of the name finds, as the table has them: one, or each function of a name of functions
	TArray<TQueryHandle<FDefinition>> BuiltInDefinitions;
};
NESS_REFLECT_STRUCT(, FModuleMember, void, Name, Declarations, bSubmodule, bModuleDefinition, BuiltIn, BuiltInDefinitions);

struct FModuleMembers
{
	// Sorted by name
	TArray<FModuleMember> Members;
};
NESS_REFLECT_STRUCT(, FModuleMembers, void, Members);

// The named members of Module: the top-level members of its snippets, the members of the bodies of the `module{..}` definitions
// that give it a part, the modules in it, and the built-in definitions if it is their module. The digest of a package that is
// compiled from one is a snippet of its root module. A declaration is made with the scope of its snippet or of its part.
void ModuleMembersQuery(IQueryContext& Context, TOutputHandle<FModuleMembers> OutHandle, TQueryHandle<FModuleParts> Module);

// The members of every module of the program: those of ProjectModulesQuery, then those `module{..}` definitions make, each once
TArray<TQueryHandle<FModuleMembers>> GetProjectModuleMembers(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project);

// The entry of Name in Members, null if there is none
const FModuleMember* FindMember(const FModuleMembers& Members, const uLang::CUTF8String& Name);

// What Module has of Name: its entry in ModuleMembersQuery's output, or one with only the name if there is none.
// Its content changes only when what the module has of that name does, not when another name is added or removed.
void ModuleMemberQuery(IQueryContext& Context, TOutputHandle<FModuleMember> OutHandle, TQueryHandle<FModuleParts> Module, uLang::CUTF8String Name);

namespace VerseInc
{
class CExpressionBase;
class CExprMacroCall;
enum class EMacroClauseTag : uint32_t;

// As IsIdentifierSymbol of the legacy analyzer: Expression is an identifier whose text is Word, with no context or qualifier
bool IsPlainIdentifier(const CExpressionBase& Expression, const uLang::CUTF8String& Word);

// The clause counts a macro allows, as ESimpleMacroForm of the legacy analyzer
enum class ESimpleMacroForm : uint8
{
	// No clauses: `break`, `return`
	m0 = 0x1 << 0,
	// `MacroName{}`
	m1 = 0x1 << 1,
	// `MacroName(){}`
	m2 = 0x1 << 2,
	m1m2 = m1 | m2
};

// As ValidateMacroForm of the legacy analyzer: false where it reports a glitch
bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms);
bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms, EMacroClauseTag AllowedTags);
} // namespace VerseInc

// The macro call that is the value of a TypeDefinition or Module declaration, null if it is of another kind or its value is no macro call
const VerseInc::CExprMacroCall* GetTypeMacroCall(const FDefinition& Declaration);
