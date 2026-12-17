// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DesugarQueries.h"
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
struct FGlitchList;

// What a top-level member of a snippet, a member of the body of a `module{..}` or of a class, a parameter or type variable of
// a function, an enumerator or a variant of a union declares, as far as its own syntax says
enum class EDeclarationKind : uint8
{
	// Not a definition, `using`, `block` or `assert keep`
	NotADefinition,

	// A definition with no name: its left side cannot be defined (DefinitionQuery)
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

	// `Name : type` in the body of a `union`
	UnionVariant,
};
NESS_REFLECT_ENUM(, EDeclarationKind, NotADefinition, NotDefinable, Using, Block, AssertKeep, Function, TypeDefinition, Module, TypeUnlessDefined, TypeIfGenerators, Import, TypeAlias, Data,
	Parameter, TypeVariable, Enumerator, UnionVariant);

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

	// A definition in an expression: a local of the root it is in
	Local,

	// A member of the body of a `union` that is `Name : type`
	UnionVariant,

	// A local with a name the legacy analyzer generates, as for an expression of `for{..}`: no identifier means it
	GeneratedLocal,
};
NESS_REFLECT_ENUM(, EDefinitionSite, Member, Parameter, TypeVariable, ClassMember, Enumerator, Local, UnionVariant, GeneratedLocal);

// A definition, as CDefinition of the legacy compiler: a member of the source, a built-in definition, or a module.
// Its handle is the definition's identity. A member that defines nothing, as `using`, has one too, which no lookup gives.
struct FDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	// The member. Null of a built-in definition and of a module, as the rest that is of a member.
	SAstNodeRef Node;

	// The scope it is written in, as CDefinition::_EnclosingScope: a snippet, the part of a `module{..}` definition, its
	// function's, or its class's, enumeration's or union's. Of a local the scope its root is analyzed in: no scope is its own.
	TQueryHandle<FScope> Scope;

	// Member of a built-in definition and of a module
	EDefinitionSite Site = EDefinitionSite::Member;

	EDeclarationKind Kind = EDeclarationKind::NotADefinition;

	// Empty if nothing is defined. An extension method `(Lhs).Name(Rhs)` is named `operator'.Name'`.
	FOffsetString Name;

	bool bVar = false;
	bool bLive = false;

	// The built-in definition this is, null if it is none. BuiltInTableQuery makes the handle of such a definition.
	TQueryHandle<FBuiltInDefinition> BuiltIn;

	// The module this is, null if it is none. A `module{..}` member is no module: it gives one a part.
	TQueryHandle<FModuleParts> Module;
};
NESS_REFLECT_STRUCT(, FDefinition, void, Node, Scope, Site, Kind, Name, bVar, bLive, BuiltIn, Module);

// What Member declares: a top-level member of the snippet, a member of the body of the `module{..}` definition or of the class,
// a parameter or type variable of the function, an enumerator of the enumeration or a variant of the union, whose scope is
// Scope; or a definition in an expression of a root that is analyzed in Scope, a local. Site says which of these it is, and a node is asked for with
// one Site alone.
// Reads the snippet's Ast alone: no name is resolved, and Scope is not read. Its glitch list has what the legacy compiler
// reports of a member of a snippet or of the body of a `module{..}` that is no definition (ReportMemberThatIsNoDefinition),
// and of such a member and of a member of a class the form of its left side: what cannot be defined (3549; AnalyzeDefinition,
// AnalyzeTypeDefinition and AnalyzeImport of the legacy analyzer), and of a function square brackets (3621) and a tuple as
// its context (3101; TryAnalyzeDefinitionLhs). TypeMembersQuery adds the list of each member of its class. Of a local the
// analysis of its root reports.
void DefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, SAstNodeRef Member, TLazyQueryHandle<FScope> Scope, EDefinitionSite Site);

// The local of the name Name the legacy analyzer generates for Value, an expression of a root that is analyzed in Scope:
// data, as CreateDataDefinition of the generated symbol. Reads nothing.
void GeneratedLocalQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, SAstNodeRef Value, TLazyQueryHandle<FScope> Scope, uLang::CUTF8String Name);

// The definition the module of Project at Path under Root is: one, however many parts it has. The module is not read.
void ModuleDefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, VerseLegacy::EPackageRole Root, uLang::CUTF8String Path);

// As CDefinition::IsBuiltIn
bool IsBuiltIn(const FDefinition& Definition);

// As CDefinition::IsA<CModule>
bool IsModule(const FDefinition& Definition);

// A member of the source: no built-in definition and no module
bool IsSourceMember(const FDefinition& Definition);

// A parameter or type variable of a function: a definition of the function's scope
bool IsFunctionMember(const FDefinition& Definition);

// A definition in an expression, which is of a control scope of its root: no member of Definition.Scope
bool IsLocal(const FDefinition& Definition);

// A local whose name is a generated symbol
bool IsGeneratedLocal(const FDefinition& Definition);

// The module the declaration is in: the logical scope of the scope it is written in. Opens the scopes on the way.
// Null of a parameter or type variable, whose logical scope is its function, and of a member of a class or an enumeration.
TQueryHandle<FModuleParts> GetModule(const FDefinition& Declaration);

// The invocation that is the element of a function's definition, with `var` taken off. Null if it is none.
const VerseInc::CExprInvocation* GetFunctionInvocation(const VerseInc::CExprDefinition& Definition);

// The identifier a definition names: its element with `var` and `live` taken off, and then the callee of a function's.
// Null if it is no identifier.
const VerseInc::CExprIdentifierUnresolved* GetDefinedName(const VerseInc::CExprDefinition& Definition);

// As the test of AnalyzeTypeDefinition (LSA:22616-22619): the left side of a type definition is `id` or `id(..)`, with no
// `var`, no context and no value domain. A TypeDefinition or Module declaration is of that form, as DefinitionQuery makes it.
bool IsTypeDefinitionLhsDefineable(const FDefinition& Declaration, const VerseInc::CExprDefinition& Definition);

// As the test of AnalyzeTypeAlias (LSA:22690-22700): Declaration is a type alias whose value is a definition, as
// `s := r := struct{}`, in a package of an upload version that makes an error of it. The alias is no definition then, and
// the definition that is its value is not analyzed.
bool IsDefinitionAsTypeAliasValue(const FDefinition& Declaration, uint32 UploadedAtFNVersion);

// As CIntrinsicSymbols::MakeExtensionFieldOpName of the legacy compiler: the name an extension method `(Lhs).Name(..)` is defined with
uLang::CUTF8String MakeExtensionFieldOpName(const uLang::CUTF8StringView& Name);

// As VerifyAddSymbol of the legacy analyzer (LSA:24139-24149) fails of Text: a symbol cannot be that long
bool IsTooLongSymbol(const uLang::CUTF8StringView& Text);

// As CIntrinsicSymbols of the legacy compiler (Legacy/Semantics/LegacySemanticProgram.cpp:181-191, 232-256): what the name
// of an operator starts and ends with, the names of each kind that are not reserved, and the names of the operators a node
// calls. Data of the analysis of an expression, and a member of the names DefinitionNameQuery and a type expression read.
struct FOperatorNames
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString OperatorOpNamePrefix;
	FOffsetString PrefixOpNamePrefix;
	FOffsetString PostfixOpNamePrefix;
	FOffsetString OpNameSuffix;
	TOffsetArray<FOffsetString> OperatorOpNames;
	TOffsetArray<FOffsetString> PrefixOpNames;

	// `prefix'-'`
	FOffsetString Negate;

	// By CExprBinaryArithmetic::EOp, as GetArithmeticOpName: `operator'+'`, `operator'-'`, `operator'*'`, `operator'/'`
	TOffsetArray<FOffsetString> Arithmetic;

	// By CExprComparison::EOp, as GetComparisonOpName: `operator'<'`, `'<='`, `'>'`, `'>='`, `'='`, `'<>'`
	TOffsetArray<FOffsetString> Comparison;

	// As _OpNameQuery and _OpNameCall: `operator'?'` and `operator'()'`
	FOffsetString Query;
	FOffsetString Call;
};
NESS_REFLECT_STRUCT(, FOperatorNames, void, OperatorOpNamePrefix, PrefixOpNamePrefix, PostfixOpNamePrefix, OpNameSuffix, OperatorOpNames, PrefixOpNames, Negate, Arithmetic, Comparison, Query,
	Call);

// The one place the names of the operators are written
FOperatorNames MakeOperatorNames();

// As IsReservedOperatorSymbol of the legacy analyzer: an operator's name that no definition and no use may have
bool IsReservedOperatorSymbol(const FOperatorNames& Names, const uLang::CUTF8StringView& Name);

// The name of a data definition. Null of an extension field `(Lhs).Name:t`, which is no data member, and of any other kind.
const VerseInc::CExprIdentifierUnresolved* GetDataMemberName(const FDefinition& Declaration);

// As "(/Verse.org/Verse:)int", as GetQualifiedNameString of the legacy compiler. Reads the scopes the member is in, the built-in
// definition, or the module. A parameter or type variable of `F` is "(/p/F:)t", a member of the class `c` or of the class
// of the parametric type `c` "(/p/c:)X", and an enumerator of `e` or a variant of the union `e` "(/p/e:)A", of the union of the parametric type `u` "(/p/u/u(t):)A"
// (CScope::GetScopePath).
uLang::CUTF8String GetQualifiedName(const FDefinition& Definition);

// As CScope::GetScopePath of the legacy compiler: the names of the logical scopes from the program to Scope, "/p/c"
uLang::CUTF8String GetScopePath(const TQueryHandle<FScope>& Scope);

struct FSnippetDeclarations
{
	static constexpr bool bUsesPackedSerializer = true;

	// DefinitionQuery's output for each member, in source order.
	// A change to what one member declares is not a change to this.
	TOffsetArray<TQueryHandle<FDefinition>> Declarations;
};
NESS_REFLECT_STRUCT(, FSnippetDeclarations, void, Declarations);

// The declarations of the top-level members of Snippet, whose scope is Scope, and after each those of the type aliases and
// types written in its types. Scope is read only for the upload version, where a type alias has a definition as its value.
void SnippetDeclarationsQuery(IQueryContext& Context, TOutputHandle<FSnippetDeclarations> OutHandle, TQueryHandle<FDesugaredSnippet> Snippet, TLazyQueryHandle<FScope> Scope);

// As CDefinition::_ParentScopeOrdinal of the legacy compiler: where a definition is written among those of its snippet
struct FDefinitionOrdinal
{
	static constexpr bool bUsesPackedSerializer = true;

	// The member's place among the members of the snippet, and the node's among the nodes of the member
	int32 Member = INDEX_NONE;
	int32 Node = INDEX_NONE;

	// Written before Other, or Other itself
	bool IsAtOrBefore(const FDefinitionOrdinal& Other) const
	{
		return Member < Other.Member || (Member == Other.Member && Node <= Other.Node);
	}
};
NESS_REFLECT_STRUCT(, FDefinitionOrdinal, void, Member, Node);

// Of Definition, a member of the source. Two of one snippet compare as the legacy compiler's ordinals of one scope do.
// Opens the member list of the snippet and the member, so that who asks opens neither.
void DefinitionOrdinalQuery(IQueryContext& Context, TOutputHandle<FDefinitionOrdinal> OutHandle, TQueryHandle<FDefinition> Definition);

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

// The declaration of Scope, a module or snippet, that Node is of: the member Node is in or is, or the definition written in a
// type of it that Node is or is under
SAstNodeRef GetScopeDeclaration(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Node);

// The declaration of Scope that Definition, one written in a type, is written in: as GetScopeDeclaration, but not Definition
SAstNodeRef GetScopeDeclarationAround(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Definition);

// Whether Definition is a declaration of Scope, a module or snippet, that is written in a type of a member
bool IsDeclarationInType(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Definition);

// The data of a module in whose value domain the class that Scope is or is in is written, null if there is none. As what
// _Context._DataMembers of the legacy analyzer has of it where it analyzes the members of the class.
TQueryHandle<FDefinition> GetDataAroundScope(IQueryContext& Context, TQueryHandle<FScope> Scope);

// The scope of the signature of the function Definition defines, which is written in Scope: a function definition, a method
// of the class of Scope, or the function of a `type{..}`. The one way a query makes it, so that every query looks a name of a
// signature up from one scope.
TQueryHandle<FScope> GetFunctionScope(IQueryContext& Context, const SAstNodeRef& Definition, const TQueryHandle<FScope>& Scope);

// A parameter or type variable of a function
struct FFunctionMember
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Name;

	// Its definition's node, in the function's top-level member
	VerseInc::SAstNodeId Node;

	// Made with the function's scope
	TQueryHandle<FDefinition> Definition;
};
NESS_REFLECT_STRUCT(, FFunctionMember, void, Name, Node, Definition);

struct FFunctionMembers
{
	static constexpr bool bUsesPackedSerializer = true;

	// In the order AddParamDefinitionsFromExpression of the legacy compiler makes them
	TOffsetArray<FFunctionMember> Members;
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
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Name;

	// Every declaration of the name, in the order of the module's parts, and of one part in the order of its snippets, then of the source
	TOffsetArray<TQueryHandle<FDefinition>> Declarations;

	// A module in this one has the name: the next module of a package's Verse path, or a directory module
	bool bSubmodule = false;

	// One of Declarations is a `module{..}` definition. ModulePartsQuery of the module of the name says whether it gives a part.
	bool bModuleDefinition = false;

	// The table's entry of the name, null if there is none: a built-in definition, or a name of built-in functions
	TQueryHandle<FBuiltInDefinition> BuiltIn;

	// The built-in definitions a lookup of the name finds, as the table has them: one, or each function of a name of functions
	TOffsetArray<TQueryHandle<FDefinition>> BuiltInDefinitions;

	// Whether one of Declarations is a definition is not known: a lookup of the name that comes to the module is not handled
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FModuleMember, void, Name, Declarations, bSubmodule, bModuleDefinition, BuiltIn, BuiltInDefinitions, bNotHandled);

struct FModuleMembers
{
	static constexpr bool bUsesPackedSerializer = true;

	// Sorted by name
	TOffsetArray<FModuleMember> Members;
};
NESS_REFLECT_STRUCT(, FModuleMembers, void, Members);

// The named members of Module: the top-level members of its snippets, the members of the bodies of the `module{..}` definitions
// that give it a part, the modules in it, and the built-in definitions if it is their module. The digest of a package that is
// compiled from one is a snippet of its root module. A declaration is made with the scope of its snippet or of its part.
// A `generator(..)` call that is a type and whose left side cannot be defined is an error and no member.
void ModuleMembersQuery(IQueryContext& Context, TOutputHandle<FModuleMembers> OutHandle, TQueryHandle<FModuleParts> Module);

struct FProjectModulePath
{
	static constexpr bool bUsesPackedSerializer = true;

	// As FModuleParts::Root
	VerseLegacy::EPackageRole Root = VerseLegacy::EPackageRole::Source;

	FOffsetString Path;
};
NESS_REFLECT_STRUCT(, FProjectModulePath, void, Root, Path);

struct FProjectModulePaths
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FProjectModulePath> Modules;
};
NESS_REFLECT_STRUCT(, FProjectModulePaths, void, Modules);

// The root and path of every module of the project that has a part: those of ProjectModulesQuery, then those `module{..}`
// definitions make, each once. Its content changes only when a module is added or removed.
void ProjectModulePathsQuery(IQueryContext& Context, TOutputHandle<FProjectModulePaths> OutHandle, TQueryHandle<FDesugaredProject> Project);

// The members of every module of the project, the program's and those of each compat constraint root, in the order of
// ProjectModulePathsQuery
TArray<TQueryHandle<FModuleMembers>> GetProjectModuleMembers(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project);

// The members of every module of the program alone, as a walk of the logical scopes of CSemanticProgram comes to them
TArray<TQueryHandle<FModuleMembers>> GetProgramModuleMembers(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project);

// The entry of Name in Members, null if there is none
const FModuleMember* FindMember(const FModuleMembers& Members, const uLang::CUTF8String& Name);

// What Module has of Name: its entry in ModuleMembersQuery's output, or one with only the name if there is none.
// Its content changes only when what the module has of that name does, not when another name is added or removed.
void ModuleMemberQuery(IQueryContext& Context, TOutputHandle<FModuleMember> OutHandle, TQueryHandle<FModuleParts> Module, uLang::CUTF8String Name);

namespace VerseLegacy
{
enum class EDiagnostic : uint16_t;
}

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

// As ValidateMacroForm of the legacy analyzer: false where it reports a glitch, which is OutGlitch
bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms);
bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms, EMacroClauseTag AllowedTags);
bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms, EMacroClauseTag AllowedTags, VerseLegacy::EDiagnostic& OutGlitch);
} // namespace VerseInc

// The macro call that is the value of a TypeDefinition or Module declaration, null if it is of another kind or its value is no macro call
const VerseInc::CExprMacroCall* GetTypeMacroCall(const FDefinition& Declaration);

// Reports Member, a member of a snippet, of the body of a `module{..}` or of a class, where it is no definition, as
// AnalyzeDefinitionExpression of the legacy analyzer does with AppendExpectedDefinitionError: an expression that is no
// definition, `using`, `block` or `assert keep`, and a definition with no left side. From the member's syntax alone.
// A query that calls it registers with AddDeclarationWords.
void ReportMemberThatIsNoDefinition(IQueryContext& Context, const VerseInc::CExpressionBase& Member, FGlitchList& Glitches);

// Reports Member, a member of the body of a class, struct or interface, where it is a `using`: as AnalyzeMacroCall_Using of
// the legacy compiler, which takes one in a module, a snippet and a body of code alone
void ReportUsingInClass(IQueryContext& Context, const VerseInc::CExpressionBase& Member, FGlitchList& Glitches);

// The name of the macro call that Operand is, the operand of a `using` of a module or snippet, where that name is a
// definition that is a type alias there, with a plain name and no attributes. Null if it is none. The definition is one of
// the scope: the legacy analyzer analyzes the operand as an expression. A query that calls it registers with
// AddDeclarationWords.
const VerseInc::CExprDefinition* GetTypeAliasMacroNameOfUsing(IQueryContext& Context, const VerseInc::CExpressionBase& Operand);

// Operand, the operand of a `using` of a module or snippet, where it is the definition of a function with a plain name and
// a return type. Null if it is none. The function is one of the scope, as the type alias above. A query that calls it
// registers with AddDeclarationWords.
const VerseInc::CExprDefinition* GetFunctionOfUsing(IQueryContext& Context, const VerseInc::CExpressionBase& Operand);

// As AppendExpectedDefinitionError of the legacy analyzer, of Expression before it is analyzed
void ReportExpectedDefinitionError(const VerseInc::CExpressionBase& Expression, FGlitchList& Glitches);

void AddDeclarationWords(FQueryRegistration& Registration);
