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
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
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

	// A closed function with no effect but `computes`, `reads` and `dictates` (ETypeTypesTag::Function): data takes it, any other reader reports it
	IsFunction,
};
NESS_REFLECT_ENUM(, ETypeExpressionKind, NotHandled, IsType, NotType, IsFunction);

// What an expression in type position denotes
struct FTypeExpression
{
	static constexpr bool bUsesPackedSerializer = true;

	ETypeExpressionKind Kind = ETypeExpressionKind::NotHandled;

	// As STypeTypes: what a value has to be to be taken and what a value read is, of IsFunction its parameters and result. Null of the other kinds.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// Of an identifier: the one definition it means, as LookupIdentifier says it. Null if it means none, and for any other expression.
	TQueryHandle<FDefinition> Definition;

	// Of NotType and IsFunction: as CExpressionBase::GetErrorDesc of the analyzed expression, "integer literal"
	FOffsetString ErrorDesc;

	// The expression is a value whose type is a function type, whatever Kind says of it
	bool bFunctionValue = false;

	// Of IsFunction: the effects of the function (STypeTypes::_Effects)
	FEffectSet Effects;

	// TODO: the constraints of a type of types (STypeTypes::_Constraints).
};
NESS_REFLECT_STRUCT(, FTypeExpression, void, Kind, NegativeType, PositiveType, Definition, ErrorDesc, bFunctionValue, Effects);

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

	// Until then: the meet of the types of the parameters it is an argument of where the names are checked, the first of
	// them elsewhere. Null if of none.
	TQueryHandle<FType> RequiredType;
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

	// As CScope::_NextUniqueSymbolId of the function once its signature is analyzed: of the state of a body alone
	uint64 NextUniqueSymbolId = 0;

	// Of each function of a `type{..}` whose signature was analyzed in this one's, as the functions a CFunction's scope has
	TArray<TUniquePtr<FFunctionState>> Inner;

	// As _NegativeType and _Signature.GetFunctionType() of a function with no return type while its body is analyzed: the
	// return types are flow types of that analysis. Null of any other.
	TQueryHandle<FFunctionType> NegativeType;
	TQueryHandle<FFunctionType> PositiveType;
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
struct FTypePositionValue;

// The key type of a map type former, whose comparability is asked once the types exist
struct FMapKeyUse
{
	TQueryHandle<FType> KeyType;

	// What the key type is written as
	const VerseInc::CExpressionBase* Node = nullptr;
};

// An operand of a type former, which is to be no attribute class: asked once the types exist
struct FTypeOperandUse
{
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// What the operand is written as
	const VerseInc::CExpressionBase* Node = nullptr;
};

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

	// Gets each value that is written where a type is and is of the unknown type (AnalyzeValueInTypePosition). Null: none is kept.
	TArray<FTypePositionValue>* Values = nullptr;

	// Gets the key of each map type whose comparability is not asked here (ValidateMapKeyType). Null: none is kept.
	TArray<FMapKeyUse>* MapKeys = nullptr;

	// Gets each operand of a type former that is a type (ValidateNonAttributeType). Null: none is kept.
	TArray<FTypeOperandUse>* Operands = nullptr;

	// The functions written in a body that Root, the signature of a function of that body, sees: those written before it.
	// Null of any other root.
	const TArray<TQueryHandle<FDefinition>>* BodyFunctions = nullptr;

	// Gets each identifier that is analyzed as one of BodyFunctions. Null: none is kept.
	TArray<const VerseInc::CExprIdentifierUnresolved*>* BodyFunctionUses = nullptr;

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

// The identifier Node starts with, under the name of a macro call, the callee of a call and the context of a member, where it
// is an unknown identifier or means data of a module that has no type yet there (GetDataUse): AnalyzeTypeExpression answers
// the error of that identifier and analyzes nothing else of Node. Null of any other expression.
const VerseInc::CExprIdentifierUnresolved* GetErrorHead(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node);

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

	// The callee is a function with no return type whose types are made of themselves: it is an error, reported on the
	// function's definee
	bool bMadeOfItself = false;

	// The callee is a function that is a parametric type: the arguments are analyzed
	bool bParametricType = false;

	// The call of a parametric type has not one argument for each parameter: an error
	bool bWrongArgumentCount = false;

	// The callee is a type of the source: the call is of the type, as a value's, and is no type
	bool bType = false;

	// The callee is a built-in function of explicit type parameters that returns a type, `weak_map(k, v)`: the arguments
	// are analyzed
	bool bBuiltInTypeFunction = false;

	// The callee is a function of a module with a return type, in no ring: the call is a value
	bool bFunction = false;

	// The callee is data of a module: the call is a value
	bool bData = false;

	// Overloads of the callee whose signature the call is in or closes a ring with. Each is an error on its definee.
	TArray<TQueryHandle<FDefinition>> OverloadsInProgress;

	// The callee, of a parametric type, of a function in a ring, of a function with a return type and of data
	TQueryHandle<FDefinition> Function;
	TArray<const VerseInc::CExpressionBase*> Arguments;
};
FParametricTypeCall GetParametricTypeCall(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation);

// The constraints of the type type a use of Alias as a value has, a type alias whose alias types are NegativeType and
// PositiveType: those of the type type of the aliased expression (CTypeAlias::_Constraints), and those the one type the
// alias names satisfies where the alias is defined. False if not handled.
[[nodiscard]] bool GetTypeAliasConstraints(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Alias, const TQueryHandle<FType>& NegativeType,
	const TQueryHandle<FType>& PositiveType, Verse::ETypeConstraintFlags& OutConstraints);

// The constraints of the type type that Argument, what Node denotes as a type in Scope, has as a value: as
// CExprIdentifierClass and CExprIdentifierTypeVariable have them, as the invocation of a parametric type has them, and none
// of a type former (LSA:15157-15579). False if not handled.
[[nodiscard]] bool GetTypeArgumentConstraints(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const FTypeExpression& Argument,
	const VerseInc::CExpressionBase& Node, Verse::ETypeConstraintFlags& OutConstraints);

// The key type AnalyzeTypeExpression analyzes of a map type former. Null if it does not handle the former.
const VerseInc::CExpressionBase* GetMapKeyType(const VerseInc::CExprMapTypeFormer& Former);

// Whether AnalyzeTypeExpression in Scope knows what ValidateMapKeyType of the legacy compiler reports of KeyType, the key
// type of a map type. False where the check is not made.
bool IsMapKeyTypeChecked(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FType>& KeyType);

// As the task ValidateMapKeyType of the legacy compiler queues (LSA:15243-15280) of MapKey, a key FTypeExpressionScope::MapKeys
// got in Scope: what it reports once every type exists, into Glitches. No type and no lookup may read it. False if not handled.
[[nodiscard]] bool ValidateMapKeyUse(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const FMapKeyUse& MapKey, FGlitchList& Glitches);

// As the tasks ValidateNonAttributeType of the legacy compiler queues (LSA:24382-24403) of Operand, an operand
// FTypeExpressionScope::Operands got: the task of the negative type and that of the positive type report one glitch.
// False if not handled.
[[nodiscard]] bool ValidateTypeOperandUse(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeOperandUse& Operand, FGlitchList& Glitches);

// Whether MacroCall is a `type{..}`, by the word of its name with no qualifier and no context, whatever attributes the name has.
// A query that calls it registers with AddTypeExpressionAnalysis.
bool IsTypeMacroCall(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall);

// Whether no type of Kind is a subtype of `type`, as MaybeFunctionTypes finds by the relation (LSA:23575-23580). False of a
// function, and of a kind whose answer is by the relation, which may make flow types.
bool IsNoSubtypeOfTypeKind(ETypeKind Kind);

// The expression of `type{..}` that AnalyzeTypeExpression analyzes. Null if MacroCall is none it handles.
const VerseInc::CExpressionBase* GetTypeMacroValue(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall);

// Whether Definition, the expression of a `type{..}` written in Scope, is a function with no body that AnalyzeTypeExpression
// asks the signature of: `_(:t):u`, or one with a name of its own that nothing is reported of
bool IsFunctionTypeDefinition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition);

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

// As MaybeFunctionTypes (LSA:23539-23612) of Type, the result type of an analyzed expression whose GetErrorDesc is ErrorDesc.
// Not handled: a type whose relation to `type` is not known without its super types or flow types.
void AnalyzeValueTypeTypes(IQueryContext& Context, const FTypeExpressionScope& Scope, const TQueryHandle<FType>& Type, const char* ErrorDesc, FTypeExpression& Result);

// As IsAttributeHack of the legacy compiler: the attribute is the name of the class, which is not resolved
bool IsAttributeHack(const VerseInc::SAttribute& Attribute, const uLang::CUTF8String& ClassName);

// As GetEffectsFromAttributes of the legacy compiler, of what is written in Scope. What it reports is added to Glitches unless null.
FEffectSet GetEffectsFromAttributes(const FScope& Scope, const VerseInc::CExpressionBase& Attributed, const FBuiltInTable& Table, const FEffectSet& DefaultEffects, FGlitchList* Glitches);

// Adds the names of the parameters that are data definitions of the function, as AddParamDefinitionsFromExpression of the legacy compiler
void AddParamNames(const VerseInc::CExpressionBase& Param, TArray<uLang::CUTF8String>& Names);

// Whether a `type{..}` under Node defines one of Names: the function of `type{_(..):t}`, which is `_`, or the data of `type{X:t where ..}`.
// The legacy compiler makes either in a scope inside the one Node is analyzed in, and checks it against what that one defines.
// Not the parameters of the function of a `type{..}`: one of them changes a type only where its name is used (AnalyzeTypeIdentifier).
bool DefinesInInnerType(const VerseInc::CAstNode& Node, const uLang::CUTF8String& TypeMacro, const TArray<uLang::CUTF8String>& Names);

// What a type former denotes, of what its operands denote, each a type: as the types the type formers of the legacy compiler
// make. A former in type position and one that is a value in an expression both make theirs here.
FTypeExpression MakeArrayTypeFormer(IQueryContext& Context, const FTypeExpression& Element);
FTypeExpression MakeGeneratorTypeFormer(IQueryContext& Context, const FTypeExpression& Element);
FTypeExpression MakeMapTypeFormer(IQueryContext& Context, const FTypeExpression& Key, const FTypeExpression& Value);
FTypeExpression MakeOptionTypeFormer(IQueryContext& Context, const FTypeExpression& Value);
FTypeExpression MakeTupleType(IQueryContext& Context, TConstArrayView<FTypeExpression> Elements);
FTypeExpression MakeArrow(IQueryContext& Context, const FTypeExpression& Domain, const FTypeExpression& Range);
FTypeExpression MakeSubtype(IQueryContext& Context, Verse::ETypeConstraintFlags ConstraintFlags, const FTypeExpression& Inner);

// The element types of `tuple(..)`: the argument of Invocation, or what the tuple it is has
TArray<const VerseInc::CExpressionBase*> GetTupleTypeElements(const VerseInc::CExprInvocation& Invocation);

// The constraints of the subtype former TypeFormer is, none of any other
Verse::ETypeConstraintFlags GetSubtypeConstraints(ETypeFormerCall TypeFormer);

// As CExprSubtype::GetErrorDesc: "castable_subtype(..)"
uLang::CUTF8String GetSubtypeErrorDesc(Verse::ETypeConstraintFlags ConstraintFlags);

// What `tuple`, `generator` and the subtype formers report of Invocation, the call each is written as, where its brackets are square
void ReportTypeFormerBrackets(const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, ETypeFormerCall TypeFormer);

// What `castable_subtype` and `concrete_subtype` report of Argument, which denotes NegativeType, where that is no class
// (IsValidCastableSubtypeArgument, IsValidConcreteSubtypeArgument). StrippedType: of a type variable, what it is bounded
// by; null where that is not known.
void ReportSubtypeArgument(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Argument, Verse::ETypeConstraintFlags ConstraintFlags,
	const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& StrippedType);

// As the end of AnalyzeIdentifier of the legacy compiler (LSA:14949-15019) for Identifier, a name with no context that
// the lookup from Scope finds nothing of, and that is no type expression, as a qualifier is, or has a qualifier: reports its
// ErrSemantic_UnknownIdentifier to Glitches. LookupNameFunction: how its place looks a name up. False if not handled, and
// nothing is reported. The caller has tested IsNameTakenBeforeLookup. A query that calls it registers with
// AddAccessLevelAnalysis and AddUnknownIdentifierAnalysis.
[[nodiscard]] bool ReportUnknownName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier,
	FLookupNameFunction LookupNameFunction, FGlitchList& Glitches);
