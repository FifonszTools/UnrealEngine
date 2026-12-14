// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Templates/UniquePtr.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

enum class ETypeExpressionKind : uint8
{
	// A form that is not analyzed yet, or an expression that is not known to be a type
	NotHandled,

	// Not named Type: the reflection macro cannot take that name
	IsType,

	// Analyzed, and no type or function: as ETypeTypesTag::NotFunction of the legacy compiler. What reads it reports it.
	NotType,
};
NESS_REFLECT_ENUM(, ETypeExpressionKind, NotHandled, IsType, NotType);

// What an expression in type position denotes
struct FTypeExpression
{
	ETypeExpressionKind Kind = ETypeExpressionKind::NotHandled;

	// As STypeTypes of the legacy compiler: what a value has to be to be taken, and what a value read is. Null unless IsType.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// Of an identifier: the one definition it means, as LookupIdentifier says it. Null if it means none, and for any other expression.
	TQueryHandle<FDefinition> Definition;

	// Of NotType: as CExpressionBase::GetErrorDesc of the analyzed expression, "integer literal"
	uLang::CUTF8String ErrorDesc;

	// TODO: the effects of a function in type position (STypeTypes::_Effects), and its Function tag and _Constraints.
};
NESS_REFLECT_STRUCT(, FTypeExpression, void, Kind, NegativeType, PositiveType, Definition, ErrorDesc);

// The type Expression denotes, an expression in type position that is written in Scope, a scope of Project: of a module,
// or of a class, struct or interface for an expression of a member.
// So far a plain identifier that means a built-in type alias or a class, struct, interface, enum or type alias of the source,
// and of what is handled: arrays, maps, options, tuples, generators, function types (`t->u`, `type{_(:t)<transacts>:u}`),
// types of types (`subtype(t)`, `castable_subtype(t)`), ranges of numbers (`type{X:int where 0 <= X, X < 256}`),
// and an instance of a parametric type whose type parameters are of `type` (`c(int)`).
void TypeExpressionQuery(IQueryContext& Context, TOutputHandle<FTypeExpression> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FScope> Scope, SAstNodeRef Expression);

// A type variable of a function while the function's signature is analyzed
struct FFunctionTypeVariable
{
	// Its definition in the function's scope. Null of the second variable of an explicit type parameter.
	TQueryHandle<FDefinition> Definition;

	uLang::CUTF8String Name;

	// Of a variable of a `where` it has no content until the variable's type is analyzed (AnalyzeImplicitParam)
	TQueryHandle<FTypeVariableType> Variable;

	// Until then, what has flowed into the bounds, which are flow types (CreateImplicitParamTypeVariable). Null once Variable has them.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
};

// What the analysis of a function's signature knows of the function's parameters and type variables while it runs: what the
// legacy compiler keeps on the definitions of the CFunction. The definitions themselves are those of the function's scope.
// Filled in as the function's signature is analyzed.
struct FFunctionState
{
	// The function whose signature this one is in: the function of a `type{..}` is in the one around it. Null of any other.
	FFunctionState* Enclosing = nullptr;

	// The function's definition, and its scope, which the names in its signature are looked up from
	TQueryHandle<FDefinition> Function;
	TQueryHandle<FScope> Scope;

	// The function and the definitions of its parameters are made (AnalyzeFunctionDefinition)
	bool bDefined = false;

	// The types of its parameters are being analyzed (AnalyzeParams): one with no type yet is data with no type
	bool bAnalyzingParams = false;

	// In the order they are made. An explicit type parameter has one only once its own type is analyzed.
	TArray<FFunctionTypeVariable> TypeVariables;

	// The parameters whose type is analyzed and is no type of types: data, each with its positive type
	TArray<TQueryHandle<FDefinition>> DataParams;
	TArray<TQueryHandle<FType>> DataParamTypes;

	// The uses of a parameter in the signature before the parameter's type is analyzed: errors
	TArray<const VerseInc::CExprIdentifierUnresolved*> EarlyUses;

	// The names GenerateUnnamedParamName made: definitions of the CFunction that no scope has here
	TArray<uLang::CUTF8String> GeneratedNames;

	// Of each function of a `type{..}` whose signature was analyzed in this one's, as the functions a CFunction's scope has
	TArray<TUniquePtr<FFunctionState>> Inner;
};

// How far the running analysis of a signature has come with a parameter or type variable of a function
enum class EFunctionMemberAnalysis : uint8
{
	// The running analysis is not of the function's signature, or it stopped before the parameter: nothing is known of it
	NotAnalyzed,

	// A parameter of a signature whose parameters are being analyzed, before its own type: data with no type
	BeforeType,

	// A variable of a `where` from the start, a parameter once its type is analyzed
	Analyzed,
};

// What a parameter or type variable of a function is where the analysis of the function's signature has come to
struct FFunctionMemberState
{
	EFunctionMemberAnalysis Analysis = EFunctionMemberAnalysis::NotAnalyzed;

	// Of BeforeType: the function whose parameter it is
	FFunctionState* Function = nullptr;

	// As CDefinition::GetKind of what its name means then: a type variable, or data, which is no type
	EDefinitionKind Kind = EDefinitionKind::Data;

	// Of a type variable, null of data
	FFunctionTypeVariable* TypeVariable = nullptr;

	// Of data whose type is analyzed: the type of a use of it
	TQueryHandle<FType> DataType;
};

// What Definition, a definition of the scope of Function or of one around it, is there. The type expression analysis and the
// identifier dump both ask this, and nothing else says what a use of a function's name means.
FFunctionMemberState GetFunctionMemberState(FFunctionState* Function, const TQueryHandle<FDefinition>& Definition);

// What is known of the function Definition among those whose signature was analyzed in that of Enclosing. Null if there is none.
FFunctionState* FindInnerState(FFunctionState* Enclosing, const TQueryHandle<FDefinition>& Definition);

// The type variable Type is whose bounds are not known, as TypeVariableBound of the legacy compiler says. Null if Type is none.
// The handle of such a variable has no content: it is compared, and not read.
FFunctionTypeVariable* FindUnknownBound(FFunctionState* Function, const TQueryHandle<FType>& Type);

// The type type that the normal type of Type is, null if it is none
const FTypeType* AsTypeType(FFunctionState* Function, const TQueryHandle<FType>& Type);

struct FDefinitionUse;

// Where a type expression is analyzed
struct FTypeExpressionScope
{
	// The scope its names are looked up from: a function's for an expression in its signature, else the member's
	TQueryHandle<FScope> Scope;

	// The node the running query is of, which the expression is under
	SAstNodeRef Root;

	// What the running analysis knows of the function of Scope. Null outside every function.
	FFunctionState* Function = nullptr;

	// The expression is a super type of the class Root is, where a name closes no ring of types (GetRingUse)
	bool bSuperType = false;

	// The expression is an attribute, analyzed once every definition has its type: a name closes no ring (GetRingUse, GetDataUse)
	// TODO: goes when AttributeArgumentsQuery, which analyzes an attribute as an expression root, takes a name, a type
	// former and a literal too: the expression analysis has no type former and no built-in class yet
	bool bAttribute = false;

	// What the running query reports of what it analyzes here. Null where it reports nothing.
	FGlitchList* Glitches = nullptr;

	// The use each name is checked as (DefinitionUseChecks.h). Null: no name is checked, as in what a type or a level reads.
	const FDefinitionUse* UseChecks = nullptr;

	// Where the signature of a function written in an expression of this scope is analyzed: all this one says, in InFunction's scope
	FTypeExpressionScope MakeFunctionScope(FFunctionState& InFunction) const;
};

// Where an expression of the member Root of Scope is analyzed: Scope, and for a member of the class of a parametric type with
// the function's type variables as its signature has them, which OutFunction then has. False if the function is no
// parametric type a query handles. TypeExpressionQuery and FunctionSignatureQuery both ask this.
bool GetMemberScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Root, FFunctionState& OutFunction, FTypeExpressionScope& OutScope);

// What a use of a definition in a type expression is to the rings of types (FTypeDependencies)
enum class ERingUse : uint8
{
	// In no ring, or in one that the use does not close: the type or signature of the definition is asked for
	None,

	// The use closes a ring: asking would wait for the running query's own output. An error, of the unknown type.
	Closes,

	// In a ring that has a data definition: not handled
	HasData,

	// In a ring through the body of a function with no return type: not handled
	ThroughBody,
};

// Of a use of Target in an expression of Scope, by the rings of the definition the running query is of: a member of a module,
// or the function a class is the body of for a member of that class. The legacy compiler finds the type task of Target in
// progress at the one use its order of work closes a ring at (the TypeAlias case of AnalyzeIdentifier, Instantiate); here the
// order of the source says which use that is. None where Scope.Root is in the body of a function with a return type or in a
// value, which is not read to know a type: the type of a local.
ERingUse GetRingUse(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& Target);

// What the legacy compiler finds of data of the source where an expression names it
enum class EDataUse : uint8
{
	// Its type is known
	HasType,

	// It is initialized after the data whose type or value the expression is in: an error (LSA:13993-14012)
	InitializedAfter,

	// Used before it is written: data with no type (LSA:14077-14083)
	NoTypeYet,

	NotHandled,
};

// Of Data, where the expression of Scope names it. AnalyzeTypeExpression asks this of an identifier that means data.
EDataUse GetDataUse(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& Data);

// A call in type position whose callee is the word of a type former, and no use of a name
enum class ETypeFormerCall : uint8
{
	// Any other call: an instance of a parametric type
	None,

	Tuple,
	Subtype,
	CastableSubtype,
	ConcreteSubtype,
	CastableConcreteSubtype,
	Generator,

	// A word of the castable family where the lookup of the name is not handled: whether a definition has the name is not known
	NotHandled,
};

// As the type formers of AnalyzeInvocation of the legacy compiler: which one Callee is the word of in Scope.
// The castable family is one only where no definition has the name, and NotHandled where no query looks the name up.
ETypeFormerCall GetTypeFormerCall(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Callee);

// How AnalyzeTypeExpression takes a call in type position that is of no type former: `c(int)`
struct FParametricTypeCall
{
	// The callee is an identifier the call looks up
	bool bCalleeLookedUp = false;

	// The callee is a function whose use here closes a ring of types: it is an error, reported on the function's definee
	bool bDependsOnItself = false;

	// The callee is in a ring that has a data definition: not handled
	bool bRingHasData = false;

	// The callee is in a ring through the body of a function with no return type: not handled
	bool bRingThroughBody = false;

	// The callee is a method, or means methods of which one may override another: not handled, its signature not asked for
	bool bMethod = false;

	// The callee is a parametric type whose signature is not handled as one that may be used in its own body
	bool bUsedInBody = false;

	// The callee is a function that is a parametric type, and the call has an argument for each parameter: they are analyzed
	bool bParametricType = false;

	// The callee, of a parametric type and of a function in a ring
	TQueryHandle<FDefinition> Function;
	TArray<const VerseInc::CExpressionBase*> Arguments;
};
FParametricTypeCall GetParametricTypeCall(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation);

// The key type AnalyzeTypeExpression analyzes of a map type former. Null if it does not handle the former.
const VerseInc::CExpressionBase* GetMapKeyType(const VerseInc::CExprMapTypeFormer& Former);

// Whether AnalyzeTypeExpression in Scope knows what ValidateMapKeyType of the legacy compiler reports of KeyType, the key
// type of a map type. False where the check is not made.
bool IsMapKeyTypeChecked(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FType>& KeyType);

// Whether MacroCall is a `type{..}`, by the word of its name with no qualifier and no context, whatever attributes the name has.
// A query that calls it registers with AddTypeExpressionAnalysis.
bool IsTypeMacroCall(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall);

// Whether no type of Kind is a subtype of `type`, as MaybeFunctionTypes finds by the relation (LSA:23575-23580). False of a
// function, and of a kind whose answer is by the relation, which may make flow types.
bool IsNoSubtypeOfTypeKind(ETypeKind Kind);

// The expression of `type{..}` that AnalyzeTypeExpression analyzes. Null if MacroCall is none it handles.
const VerseInc::CExpressionBase* GetTypeMacroValue(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall);

// Whether Definition, the expression of a `type{..}`, is a function with no body that AnalyzeTypeExpression asks the signature of: `_(:t):u`
bool IsFunctionTypeDefinition(IQueryContext& Context, const VerseInc::CExprDefinition& Definition);

// The definition on the left of Where, the expression of a `type{..}`, whose value domain AnalyzeTypeExpression analyzes: `X:t`.
// Null if it does not handle the `where`.
const VerseInc::CExprDefinition* GetWhereDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprWhere& Where);

// The type Node denotes in Scope. TypeExpressionQuery is this for an expression of a module.
// A query that calls it registers with AddTypeExpressionAnalysis.
void AnalyzeTypeExpression(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result);

// Adds the version and the data of AnalyzeTypeExpression, and of AnalyzeFunctionSignature, which it calls
void AddTypeExpressionAnalysis(FQueryRegistration& Registration);

// Adds a glitch on Node to what the query that analyzes in Scope reports, as AppendGlitch of the legacy analyzer
void ReportGlitch(const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message = uLang::CUTF8String());

// As AppendExpectedTypeGlitch of the legacy compiler for Node, which AnalyzeTypeExpression made TypeExpression of, a NotType
void ReportExpectedType(FGlitchList& Glitches, const VerseInc::CExpressionBase& Node, const FTypeExpression& TypeExpression);

// As AnalyzeExpressionAst of an expression in type position and GetTypeTypes of the legacy compiler: what Node denotes in
// Scope, where one that is no type is reported as ErrSemantic_ExpectedType and is of the unknown type
void AnalyzeTypeTypes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result);

// As IsAttributeHack of the legacy compiler: the attribute is the name of the class, which is not resolved
bool IsAttributeHack(const VerseInc::SAttribute& Attribute, const uLang::CUTF8String& ClassName);

// As GetEffectsFromAttributes of the legacy compiler. False if not handled. What it reports is added to Glitches unless null.
bool GetEffectsFromAttributes(const FScope& Scope, const VerseInc::CExpressionBase& Attributed, const FBuiltInTable& Table, const FEffectSet& DefaultEffects, FGlitchList* Glitches, FEffectSet& OutEffects);

// Adds the names of the parameters that are data definitions of the function, as AddParamDefinitionsFromExpression of the legacy compiler
void AddParamNames(const VerseInc::CExpressionBase& Param, TArray<uLang::CUTF8String>& Names);

// Whether a `type{..}` under Node defines one of Names: the function of `type{_(..):t}`, which is `_`, or the data of `type{X:t where ..}`.
// The legacy compiler makes either in a scope inside the one Node is analyzed in, and checks it against what that one defines.
// Not the parameters of the function of a `type{..}`: one of them changes a type only where its name is used (AnalyzeTypeIdentifier).
bool DefinesInInnerType(const VerseInc::CAstNode& Node, const uLang::CUTF8String& TypeMacro, const TArray<uLang::CUTF8String>& Names);
