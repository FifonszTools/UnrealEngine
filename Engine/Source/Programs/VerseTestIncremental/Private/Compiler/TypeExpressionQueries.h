// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DesugarQueries.h"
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

enum class ETypeExpressionKind : uint8
{
	// A form that is not analyzed yet, or an expression that is not a type. Nothing is reported for either.
	NotHandled,

	// Not named Type: the reflection macro cannot take that name
	IsType,
};
NESS_REFLECT_ENUM(, ETypeExpressionKind, NotHandled, IsType);

// What an expression in type position denotes
struct FTypeExpression
{
	ETypeExpressionKind Kind = ETypeExpressionKind::NotHandled;

	// As STypeTypes of the legacy compiler: what a value has to be to be taken, and what a value read is. Null unless IsType.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// Of an identifier: the one definition it means, as LookupIdentifier says it. Null if it means none, and for any other expression.
	TQueryHandle<FDefinition> Definition;

	// TODO: the effects of a function in type position (STypeTypes::_Effects), and its _Tag and _Constraints.
};
NESS_REFLECT_STRUCT(, FTypeExpression, void, Kind, NegativeType, PositiveType, Definition);

// The type Expression denotes, an expression in type position that is written in Scope, a scope of Project.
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

	// In the order they are made. An explicit type parameter has one only once its own type is analyzed.
	TArray<FFunctionTypeVariable> TypeVariables;

	// The parameters whose type is analyzed and is no type of types: data
	TArray<TQueryHandle<FDefinition>> DataParams;

	// The names GenerateUnnamedParamName made: definitions of the CFunction that no scope has here
	TArray<uLang::CUTF8String> GeneratedNames;

	// Of each function of a `type{..}` whose signature was analyzed in this one's, as the functions a CFunction's scope has
	TArray<TUniquePtr<FFunctionState>> Inner;
};

// What a parameter or type variable of a function is where the analysis of the function's signature has come to
struct FFunctionMemberState
{
	// A variable of a `where` from the start, a parameter once its type is analyzed. Before that it is data with no type.
	bool bAnalyzed = false;

	// As CDefinition::GetKind of what its name means then: a type variable, or data, which is no type
	EDefinitionKind Kind = EDefinitionKind::Data;

	// Of a type variable, null of data
	FFunctionTypeVariable* TypeVariable = nullptr;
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

// Where a type expression is analyzed
struct FTypeExpressionScope
{
	// The scope its names are looked up from: a function's for an expression in its signature, else the member's
	TQueryHandle<FScope> Scope;

	// The node the running query is of, which the expression is under
	SAstNodeRef Root;

	// What the running analysis knows of the function of Scope. Null outside every function.
	FFunctionState* Function = nullptr;

	// The expression is a super type of the class Root is, where a name closes no ring of types (DependsOnRunningDefinition)
	bool bSuperType = false;

	// Where the signature of a function written in an expression of this scope is analyzed: all this one says, in InFunction's scope
	FTypeExpressionScope MakeFunctionScope(FFunctionState& InFunction) const;
};

// Whether the type or signature of Target depends on that of the definition the running query is of. AnalyzeTypeExpression makes
// an identifier that means such a definition an error.
bool DependsOnRunningDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& Target);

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

	// The callee is a function whose signature depends on that of the definition the running query is of: it is an error
	bool bDependsOnItself = false;

	// The callee is a method of a class, struct or interface: not handled, as no query has its signature
	bool bMethod = false;

	// The callee is a function that is a parametric type, and the call has an argument for each parameter: they are analyzed
	bool bParametricType = false;

	TQueryHandle<FDefinition> Function;
	TArray<const VerseInc::CExpressionBase*> Arguments;
};
FParametricTypeCall GetParametricTypeCall(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation);

// The key type AnalyzeTypeExpression analyzes of a map type former. Null if it does not handle the former.
const VerseInc::CExpressionBase* GetMapKeyType(const VerseInc::CExprMapTypeFormer& Former);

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

// As IsAttributeHack of the legacy compiler: the attribute is the name of the class, which is not resolved
bool IsAttributeHack(const VerseInc::SAttribute& Attribute, const uLang::CUTF8String& ClassName);

// As GetEffectsFromAttributes of the legacy compiler. False if not handled.
bool GetEffectsFromAttributes(const FScope& Scope, const VerseInc::CExpressionBase& Attributed, const FBuiltInTable& Table, const FEffectSet& DefaultEffects, FEffectSet& OutEffects);

// Adds the names of the parameters that are data definitions of the function, as AddParamDefinitionsFromExpression of the legacy compiler
void AddParamNames(const VerseInc::CExpressionBase& Param, TArray<uLang::CUTF8String>& Names);

// Whether a `type{..}` under Node defines one of Names: the function of `type{_(..):t}`, which is `_`, or the data of `type{X:t where ..}`.
// The legacy compiler makes either in a scope inside the one Node is analyzed in, and checks it against what that one defines.
// Not the parameters of the function of a `type{..}`: one of them changes a type only where its name is used (AnalyzeTypeIdentifier).
bool DefinesInInnerType(const VerseInc::CAstNode& Node, const uLang::CUTF8String& TypeMacro, const TArray<uLang::CUTF8String>& Names);
