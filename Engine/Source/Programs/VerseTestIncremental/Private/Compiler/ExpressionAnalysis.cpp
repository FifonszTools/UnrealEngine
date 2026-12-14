// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/ArchetypeAnalysis.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeRelations.h"
#include "NessCtti.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp
// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// The tag of a node is the number of its class in VERSEINC_VISIT_AST_NODE_TYPES: a change of that order changes what a
// stored tree means, and bumps this.
// 1 - initial version: a number literal, with or without `-`, and a type applied to it
// 2 - a character, a string and a path literal, `external{}`, and the glitch of an attribute on an expression that takes
//     none; a type is applied to a value whose type has no type type in it
// 3 - a code block, `block{..}` and a tuple
// 4 - an identifier, and a type applied to a value whose type is a type of types with no type in them
// 5 - an identifier whose name is a reserved operator's is an error. Not handled where a name in its qualifier is not
//     accessible, or is deprecated or experimental. The order of two data definitions is DefinitionOrdinalQuery's.
// 6 - a context has the allowed effects, and a node the effects required of it. A `var` that is named is read. `Self`.
//     A member of the class is named in the default of another.
// 7 - an identifier that names a parameter of a function with no type variables is the parameter's data definition. A
//     tree has the Vst node of a node that is mapped to one no desugared node has.
// 8 - not handled: a member of the class of a parametric type that is named outside that class
// 9 - nothing is reported of a value constrained to a type that has the unknown type in it
// 10 - a call of one function of the source with no type variables and a declared return type, or of data of a function
//      type, with arguments that are not named: the invocation, the function identifier, the brackets, the effects of the
//      callee and the divergent call in a data value. A node that requires `decides` alone has its message.
// 11 - the type an invocation calls is the normal type of its callee. A method that names itself with its own class as
//      the qualifier is analyzed. Whether a return type is an attribute class is by the super class chain.
// 12 - a definition in an expression that is data with a value domain makes a local, in the control scope it is written in:
//      a tree has its scopes, its locals and their data definitions, and an identifier that names a visible local is it
// 13 - the analysis of the root analyzes the type of a local, and what that reports is the root's. Not handled: a local
//      whose type has the unknown type in it, or of whose type the legacy compiler may report what the type expression
//      analysis does not. The access specifier of a local is the built-in class of its name, which is not looked up.
// 14 - a name that means several definitions: the call whose callee means several functions with no type variables chooses
//      one by its argument, a built-in function is called, and what the choice reports. The use checks of a callee read
//      the first definition of the chain it overrides.
// 15 - a local with no value domain has the type of its value. A `var` local, with its pointer and its reference, and
//      the read of one. `set X = Value` of a `var` local and of a `var` member of the class the root is in; `set` and
//      `var` where they are no left side are errors. A tree has its assignments. A `set` with no reference type and the
//      assignment over it have the unknown type.
// 16 - `-`, `*`, `/`, the negation of a value and `<`, `<=`, `>`, `>=` are calls of the functions of the operator's name: the
//      node of the operator with its `Op`, the function identifier, which has no mapping, and the type of a negated
//      integer or float. A node that requires `decides` alone names a comparison and a division.
// 17 - an expression that is constrained to the unknown type is analyzed, and nothing is reported of it
// 18 - whether the class a function returns is an attribute class is answered for a parametric class too, by the super
//      class of its function's class
// 19 - The locals of a root are collected from its syntax before it is analyzed, in nested lists, and a name is looked up
//      over them whatever the order of the statements: a use written before its local is an unknown identifier, a name
//      that means a local and another definition is ambiguous, and a local has the conflicts of a definition (3532, 3653)
//      and the check of a reserved name. `(local:)X` on a local, with its 3612, and on a use. A tree has the uses that
//      found a local written after them beside another definition.
// 20 - a `class`, `struct`, `interface`, `enum`, `union` or `module` macro that is not written where it may define is
//      reported and is an error. The root may be said to be the body of a function.
// 21 - a member of a value, `X.Member` and `X.Method(..)`: the name is looked up in the class, the interface or the struct
//      the type of the context is, with the unknown member, the access and the qualifier glitches; a member of an instance
//      of a parametric class has the instance's arguments in its type; a context that is a reference is read; a method that
//      is not called is a value; `(super:)F`. A use of a definition that is not accessible is reported (3593). A function
//      type is applied to a value by its parameters and its return type.
// 22 - what is required of the elements of a tuple is a flow type each, constrained by the tuple of them to what is
//      required of the tuple: of any required type, and of a tuple with named elements. A named value, `?Name := Value`.
// 23 - `return` and `defer{..}`, with what each reports: a tree has the node of each, and a statement is told that it is the
//      one statement of its code block
// 24 - an archetype, `c{..}` of a class or a struct: the macro call whose name is a type, with the arguments `Member := Value`
//      held against the data members the class has and inherits, the members with no value that are not given, the access
//      of the constructor and of each member, an abstract class, an interface, a class in its own default and the effects
//      of the constructor. A tree has the definitions that are arguments. The name of a macro call is looked up with its
//      context and its qualifier, one that is no identifier is analyzed as the expression it is, and one that is no type
//      and no function is an error. A class that is named is concrete only where its constructor can be used from there.
//      The error of a macro call has the macro call, which has its analyzed name. `return` may not leave an archetype.
// 27 - `not`, `and`, `or`, `option{..}` and `logic{..}`, each with the failure context and the scopes of its parts and with
//      what it reports: a tree has the node of each, a `return` under one is reported, and the message of a `not` or an
//      `and` that may not fail names it
// 28 - `if`, with `else` and `else if`: the condition is a code block in a failure context that must be able to fail, the
//      then clause is in the scope of the condition, and the `if` is of the join of its two clauses, `void` with one. A
//      tree has the node of each.
// 29 - a call of a function with type variables: its type is instantiated with a flow type for each, which the identifier
//      keeps; a set of functions with one among them is chosen in, `+`, `=` and `<>` with it; a type of a node that is or
//      has a flow type is read with the table of the analysis, and a message prints its child
// 32 - `loop{..}` and `break`: the body of a `loop` is a code block in which nothing may fail, a `break` is held against
//      what is around it and names the `loop` it leaves, and a `return` under a `loop` reads it by the upload version of
//      the package. A tree has the node of each.
// 33 - a module in the message of a local's conflict is described with the package of the module it is in
// 35 - each use of a name is checked by the one function of each rule (DefinitionUseChecks.h): the package's dependency
//      (3507), the access (3593), deprecated, discontinued and experimental (2009, 3695, 2304), and a function that is an
//      attribute (3670). Each identifier of a qualifier and of the left of a dot is a use, and so is the type of a local.
// 37 - in the body of a function with type variables a name of one is the type variable, a local may have one in its type,
//      and the members of a value whose type is one are those of what it is bounded by. `X?` is a call of `operator'?'`.
//      A callee that is no function is the first argument of `operator'()'`, one that is a tuple is the element of it,
//      and a callee is read or written in part. `array{..}` is a CExprMakeArray of the join of its elements, `map{..}` a
//      CExprMakeMap of its pairs.
// 38 - `for`: its filters are a code block in a failure context and in a scope the body is in too, `X : Domain` over an
//      array, a map or a generator, `Key -> Value : Domain` and `X := A..B` each make the variables of the iteration,
//      whose types what is iterated gives, and the `for` is of the array of what its body is of. A range anywhere else is
//      reported. A skip in a `for` may skip what follows it, by the upload version of the package. A tree has the node of
//      each, and a data definition what it goes over.
// 39 - an identifier that means a class of the source below `attribute` is its class, and is reported where it is used as
//      no type, attribute or macro
// 40 - the root of an attribute with arguments: the context of an attribute, and its locals; an archetype that is an
//      attribute is analyzed, with what it reports of a value an attribute cannot have. The index of a tuple element that
//      is no integer literal is described of more kinds of node (GetErrorDesc)
// 41 - a function named where the result is used as an attribute is not asked whether it returns an attribute class
// 42 - a named value can fail where its value can
static constexpr uint32 GExpressionAnalysisVersion = 42;

void FAllowedEffects::AddAllowedEffects(const FEffectSet& Effects)
{
	AllowedEffects |= Effects;
	AllowedConstructorEffects |= Effects;
	if (AllowedEffects[EVerseEffect::Decides])
	{
		// As UpdateDecidesContext: it stays valid only while `decides` remains disabled
		DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	}
}

FAllowedEffects FAllowedEffects::Without(EVerseEffect Effect) const
{
	FAllowedEffects Result = *this;
	Result.AllowedEffects &= ~FEffectSet(Effect);
	Result.AllowedConstructorEffects &= ~FEffectSet(Effect);
	return Result;
}

void FAllowedEffects::RestrictAllowedEffects(const FEffectSet& Effects)
{
	AllowedEffects &= Effects;
	AllowedConstructorEffects &= Effects;
	if (AllowedEffects[EVerseEffect::Decides])
	{
		// As UpdateDecidesContext
		DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	}
}

FAllowedEffects FAllowedEffects::With(EVerseEffect Effect, bool bEnable) const
{
	FAllowedEffects Result = *this;
	Result.AllowedEffects = bEnable ? Result.AllowedEffects | FEffectSet(Effect) : Result.AllowedEffects & ~FEffectSet(Effect);
	Result.AllowedConstructorEffects = bEnable ? Result.AllowedConstructorEffects | FEffectSet(Effect) : Result.AllowedConstructorEffects & ~FEffectSet(Effect);
	if (Result.AllowedEffects[EVerseEffect::Decides])
	{
		// As UpdateDecidesContext
		Result.DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	}
	return Result;
}
FExprCtx FExprCtx::With(const FAllowedEffects& NewAllowedEffects) const
{
	FExprCtx Result = *this;
	bool bWasAllowed = false;
	bool bIsAllowed = false;
	if (!NewAllowedEffects.Allows(EVerseEffect::Decides, bIsAllowed) || (bIsAllowed && !AllowedEffects.Allows(EVerseEffect::Decides, bWasAllowed)))
	{
		Result.bFailureContextNotHandled = true;
	}
	else if (bIsAllowed && !bWasAllowed)
	{
		Result.ReturnContext |= EReturnContext::ReturnIsDisallowedDueToFailureContext;
	}
	Result.AllowedEffects = NewAllowedEffects;
	return Result;
}

FExprCtx FExprCtx::WithDecides() const
{
	return With(AllowedEffects.With(EVerseEffect::Decides).With(EVerseEffect::NoRollback, false).With(EVerseEffect::Suspends, false));
}

FExprCtx FExprCtx::WithResultIsUsed(const TQueryHandle<FType>& NewRequiredType) const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsUsed;
	Result.RequiredType = NewRequiredType;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsDotted() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsDotted;
	Result.RequiredType = TQueryHandle<FType>();
	return Result;
}

FExprCtx FExprCtx::WithResultIsCalled() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsCalled;
	Result.RequiredType = TQueryHandle<FType>();
	return Result;
}

FExprCtx FExprCtx::WithResultIsCalledAsMacro(const FEffectSets& EffectSets) const
{
	FExprCtx Result = With(FAllowedEffects(EffectSets.Computes | EffectSets.Dictates));
	Result.ResultContext = EResultContext::ResultIsCalledAsMacro;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsUsedAsAttribute(const FEffectSets& EffectSets, const TQueryHandle<FType>& NewRequiredType) const
{
	FExprCtx Result = With(FAllowedEffects(EffectSets.Computes | EffectSets.Dictates));
	Result.ResultContext = EResultContext::ResultIsUsedAsAttribute;
	Result.RequiredType = NewRequiredType;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithIsMapRemoval(bool bNewIsMapRemoval) const
{
	FExprCtx Result = *this;
	Result.bIsMapRemoval = bNewIsMapRemoval;
	return Result;
}

FExprCtx FExprCtx::WithAllowNonInvokedReferenceToOverloadedFunction(bool bAllow) const
{
	FExprCtx Result = *this;
	Result.bAllowNonInvokedReferenceToOverloadedFunction = bAllow;
	return Result;
}

FExprCtx FExprCtx::WithInReferenceableContext() const
{
	FExprCtx Result = *this;
	Result.bInReferenceableContext = true;
	return Result;
}

FExprCtx FExprCtx::WithInSetContext() const
{
	FExprCtx Result = *this;
	Result.bInSetContext = true;
	return Result;
}

FExprCtx FExprCtx::WithOuterIsAssignmentLhs(bool bNewOuterIsAssignmentLhs) const
{
	FExprCtx Result = *this;
	Result.bOuterIsAssignmentLhs = bNewOuterIsAssignmentLhs;
	return Result;
}

FExprCtx FExprCtx::WithResultIsIgnored() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsIgnored;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsReturned(const TQueryHandle<FType>& ReturnType) const
{
	// If the return type is void or true (the unit type), allow nested returns since they can't disagree with the outer
	// return on the value being returned
	FExprCtx Result = *this;
	const ETypeKind ReturnKind = GetNormalType(ReturnType).Get()->Kind;
	if (ReturnKind != ETypeKind::Void && ReturnKind != ETypeKind::True)
	{
		Result.ReturnContext = EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn;
	}
	Result.ResultContext = EResultContext::ResultIsReturned;
	Result.RequiredType = ReturnType;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::WithResultIsIterated() const
{
	FExprCtx Result = *this;
	Result.ResultContext = EResultContext::ResultIsIterated;
	Result.RequiredType = TQueryHandle<FType>();
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

FExprCtx FExprCtx::AllowReturnFromLeadingStatementsAsSubexpressionOfReturn() const
{
	// Allow returns in statements that are subexpressions of another return, but precede any evaluation steps that
	// narrow the returned value
	FExprCtx Result = *this;
	if (EnumHasAnyFlags(ReturnContext, EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn) && ResultContext == EResultContext::ResultIsReturned)
	{
		Result.ReturnContext = ReturnContext & ~EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn;
	}
	return Result;
}

// The words of the built-in macros the analysis reads, as _InnateMacros of the legacy analyzer
struct FExpressionWords
{
	uLang::CUTF8String ArrayMacro;
	uLang::CUTF8String BlockMacro;
	uLang::CUTF8String DeferMacro;
	uLang::CUTF8String ExternalMacro;
	uLang::CUTF8String ForMacro;
	uLang::CUTF8String LoopMacro;
	uLang::CUTF8String MapMacro;
	uLang::CUTF8String OptionMacro;
	uLang::CUTF8String TypeMacro;
	uLang::CUTF8String UsingMacro;

	// The name of the type `logic`, which is no macro: `logic{..}` is the macro call of a type (IsLogicMacroCall)
	uLang::CUTF8String LogicType;

	// As Verse::Version::MapLiteralKeysHandleIterationAndFailure
	uint32 MapLiteralKeysHandleIterationAndFailureVersion = 0;
};
NESS_REFLECT_STRUCT(, FExpressionWords, void, ArrayMacro, BlockMacro, DeferMacro, ExternalMacro, ForMacro, LoopMacro, MapMacro, OptionMacro, TypeMacro, UsingMacro, LogicType, MapLiteralKeysHandleIterationAndFailureVersion);

// From the reserved symbols of the legacy compiler
static FExpressionWords MakeExpressionWords()
{
	using namespace VerseLegacy;

	FExpressionWords Words;
	Words.ArrayMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Array));
	Words.MapMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Map));
	Words.MapLiteralKeysHandleIterationAndFailureVersion = VerseLegacy::Verse::Version::MapLiteralKeysHandleIterationAndFailure;
	Words.BlockMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Block));
	Words.DeferMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Defer));
	Words.ExternalMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::External));
	Words.ForMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::For));
	Words.LoopMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Loop));
	Words.OptionMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Option));
	Words.TypeMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Type));
	Words.UsingMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Using));
	Words.LogicType = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Logic));
	return Words;
}

void AddExpressionAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GExpressionAnalysisVersion);
	Registration.AddData(MakeExpressionWords());

	// For the type of a local, and with it the lookup of an identifier and the relations of types
	AddTypeExpressionAnalysis(Registration);
	AddIdentifierAnalysis(Registration);
	AddDefinitionAnalysis(Registration);
	AddCallAnalysis(Registration);
	AddAssignmentAnalysis(Registration);
}

FExprCtx FExprCtx::WithOuterIsDefaultInitializer(uint32 UploadedAtFNVersion) const
{
	// As WithOuterIsDefaultInitializer (LSA:1088-1104). `reads` stays, as floating point math has it too.
	FExprCtx Result = *this;
	const FEffectSet ReadsAndDictates = FEffectSet(EVerseEffect::Reads) | FEffectSet(EVerseEffect::Dictates);
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::FixAllowReadsInComputesDefaultExpressions(UploadedAtFNVersion))
	{
		Result.AllowedEffects.IntersectAllowedEffects(ReadsAndDictates);
	}
	else
	{
		Result.AllowedEffects.SetAllowedEffects(ReadsAndDictates);
	}
	Result.AllowedEffects.DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	return Result;
}

FExprCtx MakeDefaultExprCtx(IQueryContext& Context)
{
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	FExprCtx ExprCtx;
	ExprCtx.AllowedEffects = FAllowedEffects(EffectSets.Computes | EffectSets.Dictates);
	return ExprCtx;
}

bool GetMemberContext(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FExprCtx& OutExprCtx, TQueryHandle<FDefinition>& OutSelf)
{
	const FScope& ScopeData = *Scope.Get();
	OutSelf = TQueryHandle<FDefinition>();
	switch (ScopeData.Kind)
	{
	case EScopeKind::Snippet:
	case EScopeKind::ModulePart:
		OutExprCtx = MakeDefaultExprCtx(Context).With(Context.Execute(BuiltInTableQuery).Get()->EffectSets.ModuleDefault);
		return true;
	case EScopeKind::Class:
	{
		const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, ScopeData.Type).Get();
		if (!Specifiers.bClass)
		{
			return false;
		}

		// The effects of the context the class is analyzed in are replaced.
		// TODO: what else that context has, of the class of a parametric type the context of the function's body, as its
		// return context: with the first node that reads one of them
		// TODO: a class whose effect specifiers are not handled (ClassSpecifiersQuery): its effects are not known
		OutExprCtx = MakeDefaultExprCtx(Context).With(Specifiers.bConstructorEffectsNotHandled ? FAllowedEffects() : FAllowedEffects(Specifiers.ConstructorEffects));
		OutSelf = ScopeData.Type;
		return true;
	}
	case EScopeKind::Function:
		// TODO: a definition of a function's scope, whose context is the body's, as is the context around a class written
		// in a function (the Class case starts from the default): with the locals of a body
		return false;
	case EScopeKind::Program:
	case EScopeKind::Enumeration:
		// No definition with a root is a member of one
		break;
	}
	return false;
}

bool IsExternalPackage(const FScope& Scope)
{
	return !Scope.Package.Identity.IsZero() && Scope.Package.Get()->Settings.Get()->Settings._Role == VerseLegacy::EPackageRole::External;
}

void DiscardRoot(FAnalyzedExpression& Tree, FGlitchList& Glitches)
{
	Tree = FAnalyzedExpression();
	Glitches = FGlitchList();
}

VerseInc::SAstNodeId GetSourceId(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	return MakeAstNodeRef(Analysis.Owner, Node).Id;
}

int32 GetPosition(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	// What is under a node follows it in the tree's nodes
	const VerseInc::SAstTree& Ast = Analysis.Owner.Member.Get()->Ast;
	const int32 OwnerIndex = Ast.FindNodeIndex(Analysis.Owner.Id);
	check(OwnerIndex != INDEX_NONE);
	int32 NodeIndex = OwnerIndex;
	while (NodeIndex < Ast.Nodes.Num() && Ast.Nodes[NodeIndex] != &Node)
	{
		++NodeIndex;
	}
	check(NodeIndex < Ast.Nodes.Num());
	return NodeIndex - OwnerIndex;
}

bool IsMapped(const VerseInc::CExpressionBase& Node)
{
	return !Node.GetMappedVstNode().Member.IsNullOrEmpty();
}

int32 AddError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	return Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, Node), true, TQueryHandle<FType>());
}

const uLang::CUTF8String& GetFunctionName(const FDefinition& Function)
{
	return IsBuiltIn(Function) ? Function.BuiltIn.Get()->Name : Function.Name;
}

bool IsSubscriptCall(FExpressionAnalysis& Analysis, int32 Node, int32& OutContainer)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	if (Tree.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return false;
	}
	const FAnalyzedInvocation& Invocation = Tree.GetInvocation(Node);
	if (Invocation.Callee == -1 || Tree.Nodes[Invocation.Callee].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function)
	{
		return false;
	}

	// The function's name and its own signature, of a built-in function and of one of the source
	const TQueryHandle<FDefinition>& FunctionHandle = Tree.GetIdentifier(Invocation.Callee).Definition;
	const FDefinition& Function = *FunctionHandle.Get();
	if (GetFunctionName(Function) != Analysis.Context.GetQueryData<FOperatorNames>()->Call)
	{
		return false;
	}
	TQueryHandle<FType> ParamType;
	if (IsBuiltIn(Function))
	{
		if (Function.BuiltIn.Get()->Signature.Params.Num() != 2)
		{
			return false;
		}
		ParamType = GetNormalType(Analysis, GetNormalType(Analysis, Function.BuiltIn.Get()->Signature.FunctionType.Get()->ParamsType).Get()->As<FTupleType>()->Elements[0]);
	}
	else
	{
		const FFunctionSignature& Signature = *Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, FunctionHandle).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature || Signature.Params.Num() != 2)
		{
			return false;
		}
		ParamType = GetNormalType(Analysis, Signature.Params[0].PositiveType);
	}
	const FReferenceType* ParamReferenceType = ParamType.Get()->As<FReferenceType>();
	const ETypeKind ReferenceValueKind = ParamReferenceType != nullptr ? GetNormalType(Analysis, ParamReferenceType->PositiveValueType).Get()->Kind : ParamType.Get()->Kind;
	if (ReferenceValueKind != ETypeKind::Array && ReferenceValueKind != ETypeKind::Map)
	{
		return false;
	}

	// Non-function callees were rewritten from <expr>[<args>] to operator'()'[<expr>, (args)], so the indexed container is
	// the first element of the argument tuple
	check(Tree.Nodes[Invocation.Argument].GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple && !Tree.GetChildren(Invocation.Argument).IsEmpty());
	OutContainer = Tree.GetChildren(Invocation.Argument)[0];
	return true;
}

// As GetDecidesGlitchSubject (LSA:8558-8620), of TreeNode, a node of the tree, or -1 of none. Empty of a node with no subject.
static uLang::CUTF8String GetDecidesGlitchSubject(FExpressionAnalysis& Analysis, int32 TreeNode)
{
	// TODO: the target of a type conversion: with casts
	const VerseInc::EAstNodeType NodeType = TreeNode != -1 ? Analysis.Tree.Nodes[TreeNode].GetNodeType() : VerseInc::EAstNodeType::Error_;
	if (NodeType == VerseInc::EAstNodeType::Invoke_QueryValue)
	{
		return "`?` query";
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_Comparison)
	{
		return uLang::CUTF8String("`%s` comparison", VerseInc::CExprComparison::OpAsCode(static_cast<VerseInc::CExprComparison::EOp>(Analysis.Tree.GetInvocation(TreeNode).Op)));
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_LogicalNot)
	{
		return "`not` expression";
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_ShortCircuitAnd)
	{
		return "`and` expression";
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_BinaryArithmetic
		&& static_cast<VerseInc::CExprBinaryArithmetic::EOp>(Analysis.Tree.GetInvocation(TreeNode).Op) == VerseInc::CExprBinaryArithmetic::EOp::Div)
	{
		return "division";
	}
	if (NodeType != VerseInc::EAstNodeType::Invoke_BinaryArithmetic && NodeType != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return uLang::CUTF8String();
	}
	// A call with no callee is under an error alone
	const FAnalyzedInvocation& Invocation = Analysis.Tree.GetInvocation(TreeNode);
	check(Invocation.Callee != -1);
	const FDefinition* CalleeFunction =
		Analysis.Tree.Nodes[Invocation.Callee].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function ? Analysis.Tree.GetIdentifier(Invocation.Callee).Definition.Get() : nullptr;
	const bool bCallOperator = CalleeFunction != nullptr && GetFunctionName(*CalleeFunction) == Analysis.Context.GetQueryData<FOperatorNames>()->Call;

	int32 Container = -1;
	if (IsSubscriptCall(Analysis, TreeNode, Container) && !Analysis.Tree.Nodes[Container].ResultType.IsNullOrEmpty())
	{
		const TQueryHandle<FType> ContainerType = GetNormalType(Analysis, Analysis.Tree.Nodes[Container].ResultType);
		const FReferenceType* ContainerReferenceType = ContainerType.Get()->As<FReferenceType>();
		const ETypeKind DecayedContainerKind = ContainerReferenceType != nullptr ? GetNormalType(Analysis, ContainerReferenceType->PositiveValueType).Get()->Kind : ContainerType.Get()->Kind;
		if (DecayedContainerKind == ETypeKind::Array)
		{
			return "array access";
		}
		if (DecayedContainerKind == ETypeKind::Map)
		{
			return "map access";
		}
	}
	if (CalleeFunction != nullptr && !bCallOperator)
	{
		return uLang::CUTF8String("call to `%s`", GetFunctionName(*CalleeFunction).AsCString());
	}
	return "call";
}

// As TryEmitNiceDecidesErrorMessage (LSA:8622-8691): false if it reports nothing
static bool TryEmitNiceDecidesErrorMessage(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, int32 TreeNode, EDecidesContext DecidesContext)
{
	const uLang::CUTF8String Subject = GetDecidesGlitchSubject(Analysis, TreeNode);
	if (Subject.IsEmpty())
	{
		return false;
	}

	const auto AppendFailureNotAllowedGlitch = [&Analysis, &Node, &Subject](const char* Where)
	{
		ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
			uLang::CUTF8String("This %s can fail, but failure is not allowed in %s. Move this %s into a failure context, such as an `if` condition.", Subject.AsCString(), Where,
				Subject.AsCString()));
		return true;
	};

	switch (DecidesContext)
	{
	case EDecidesContext::DecidesIsNotForbidden:
		// `decides` was forbidden by a construct that doesn't record itself in DecidesContext, so no specific suggestion
		// can be made; fall back to the generic message
		return false;
	case EDecidesContext::DecidesForbiddenByLoopBody:
		return AppendFailureNotAllowedGlitch("the body of a `loop`");
	case EDecidesContext::DecidesForbiddenByDeferBody:
		return AppendFailureNotAllowedGlitch("the body of a `defer`");
	case EDecidesContext::DecidesForbiddenBySpawnBody:
		return AppendFailureNotAllowedGlitch("the body of a `spawn`");
	case EDecidesContext::DecidesForbiddenByBranchBody:
		return AppendFailureNotAllowedGlitch("the body of a `branch`");
	case EDecidesContext::DecidesForbiddenByFunction:
	{
		if (Analysis.Function.Identity.IsZero())
		{
			return false;
		}
		const FFunctionSignature& Signature = *Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, Analysis.Function).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			return false;
		}

		// Suggesting `<decides>` on a `<suspends>` function would be wrong: the two effects are mutually exclusive
		const FEffectSet EnclosingEffects = Signature.PositiveType.Get()->Effects;
		if (EnclosingEffects[EVerseEffect::Decides] || EnclosingEffects[EVerseEffect::Suspends])
		{
			return false;
		}
		const char* FunctionName = Analysis.Function.Get()->Name.AsCString();
		ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
			uLang::CUTF8String("This %s can fail, but `%s` does not have the `<decides>` effect. Add `<decides>` to `%s`, or move this %s into a failure context, such as an `if` condition.",
				Subject.AsCString(), FunctionName, FunctionName, Subject.AsCString()));
		return true;
	}
	}
	checkNoEntry();
	return false;
}

// Whether `decides` is the one effect of RequiredEffects that AllowedEffects has not
static bool IsDecidesAloneMissing(const FEffectSet& RequiredEffects, const FEffectSet& AllowedEffects)
{
	return RequiredEffects[EVerseEffect::Decides] && !AllowedEffects[EVerseEffect::Decides] && AllowedEffects.HasAll(RequiredEffects & ~FEffectSet(EVerseEffect::Decides));
}

void ReportMissingEffects(FGlitchList& Glitches, const FBuiltInTable& Table, const VerseInc::CExpressionBase& Node, FEffectSet RequiredEffects, const FEffectSet& AllowedEffects,
	const char* RequiredEffectSourceString, const char* AllowedEffectSourceString, VerseLegacy::EDiagnostic Diagnostic)
{
	if (IsDecidesAloneMissing(RequiredEffects, AllowedEffects))
	{
		ReportGlitch(Glitches, Node, Diagnostic,
			uLang::CUTF8String("This %s has the 'decides' effect, which is not allowed by %s. "
				"The 'decides' effect indicates that the %s might fail, and so must occur in a failure context that will handle the failure. "
				"Some examples of failure contexts are the condition clause of an 'if', the left operand of 'or', or the clause of the 'logic' macro.",
				RequiredEffectSourceString, AllowedEffectSourceString, RequiredEffectSourceString));
		return;
	}

	TArray<const char*> MissingEffectNames;

	// If all of the sub-effects of transacts are required, then check for it as a whole
	const FEffectSet& Transacts = Table.EffectSets.Transacts;
	if (RequiredEffects.HasAll(Transacts))
	{
		if (!AllowedEffects.HasAll(Transacts))
		{
			MissingEffectNames.Add("transacts");
		}
		RequiredEffects &= ~Transacts;
	}

	// Check that each required effect is allowed
	for (int32 Index = 0; Index < EVerseEffectNum; ++Index)
	{
		const EVerseEffect Effect = static_cast<EVerseEffect>(Index);
		if (RequiredEffects[Effect] && !AllowedEffects[Effect])
		{
			MissingEffectNames.Add(ToString(Effect));
		}
	}

	if (MissingEffectNames.Num() == 1)
	{
		ReportGlitch(Glitches, Node, Diagnostic,
			uLang::CUTF8String("This %s has the '%s' effect, which is not allowed by %s.", RequiredEffectSourceString, MissingEffectNames[0], AllowedEffectSourceString));
	}
	else if (MissingEffectNames.Num() > 0)
	{
		uLang::CUTF8StringBuilder MissingEffectListBuilder;
		for (const char* MissingEffectName : MissingEffectNames)
		{
			MissingEffectListBuilder.Append("\n    ");
			MissingEffectListBuilder.Append(MissingEffectName);
		}
		ReportGlitch(Glitches, Node, Diagnostic,
			uLang::CUTF8String("This %s has effects that are not allowed by %s:%s", RequiredEffectSourceString, AllowedEffectSourceString, MissingEffectListBuilder.AsCString()));
	}
}

// The glitch of RequireEffects (LSA:8730-8796): those of RequiredEffects that AllowedEffects has not, reported on Node, which
// is null of a node of the tree with no mapping. TreeNode: the node of the tree, or -1 of none. False if not handled.
static bool ReportEffectsNotAllowed(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase* Node, int32 TreeNode, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects,
	const char* RequiredEffectSourceString)
{
	FEffectSet Allowed;
	if (!AllowedEffects.GetAllowedEffects(Allowed))
	{
		// No effect is required whatever is allowed. Any other set is held against effects that are not known.
		return RequiredEffects == FEffectSet();
	}
	if (Allowed.HasAll(RequiredEffects))
	{
		return true;
	}
	if (Node == nullptr)
	{
		// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
		return false;
	}

	// Produce a more helpful error if the decides effect is missing, since the generic error message is confusing for new users
	if (!IsDecidesAloneMissing(RequiredEffects, Allowed) || !TryEmitNiceDecidesErrorMessage(Analysis, *Node, TreeNode, AllowedEffects.DecidesContext))
	{
		ReportMissingEffects(Analysis.Glitches, *Analysis.Context.Execute(BuiltInTableQuery).Get(), *Node, RequiredEffects, Allowed, RequiredEffectSourceString, "its context",
			VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed);
	}
	return true;
}

bool RequireEffects(FExpressionAnalysis& Analysis, int32 Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects, const char* RequiredEffectSourceString)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion))
	{
		return true;
	}

	FAnalyzedNode& Analyzed = Analysis.Tree.Nodes[Node];
	Analyzed.Effects |= RequiredEffects;
	return ReportEffectsNotAllowed(Analysis, Analyzed.bMapped ? Analysis.Tree.GetSource(Node) : nullptr, Node, RequiredEffects, AllowedEffects, RequiredEffectSourceString);
}

bool RequireEffects(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects,
	const char* RequiredEffectSourceString)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion))
	{
		return true;
	}
	return ReportEffectsNotAllowed(Analysis, &Node, -1, RequiredEffects, AllowedEffects, RequiredEffectSourceString);
}

// As AnalyzeNumberLiteral (LSA:12569-12673). bIsNegative: a `-` is folded into the literal.
static bool AnalyzeNumberLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprNumber& Number, bool bIsNegative, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	FAnalyzedNumber Value;
	TQueryHandle<FType> Type;
	if (Number._bIsFloat)
	{
		if (Number._FloatFormat != VerseInc::CExprNumber::EFloatFormat::F64)
		{
			// The other message is of a float with no format, a rational. The parser makes none.
			check(Number._FloatFormat != VerseInc::CExprNumber::EFloatFormat::Unspecified);
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Unsupported float format, only 'f64' is supported");
			OutNode = AddError(Analysis, Number);
			return true;
		}
		if (Number._bFloatOutOfRange)
		{
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_FloatLiteralOutOfRange, "Float literal must be smaller than 1.7976931348623158e+308.");
			OutNode = AddError(Analysis, Number);
			return true;
		}

		Value.bFloat = true;
		Value.FloatValue = bIsNegative ? -Number._FloatValue : Number._FloatValue;
		Type = Context.Execute(FloatTypeQuery, GetFloatTypeBound(Value.FloatValue), GetFloatTypeBound(Value.FloatValue));
	}
	else
	{
		// Before the range check
		if (Number._bLegacyOctalUsed)
		{
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedOctalLiteral);
		}

		// The negative side has one more
		const uint64 MaxMagnitude = static_cast<uint64>(MAX_int64) + (bIsNegative ? 1 : 0);
		if (Number._bOverflowed || Number._Magnitude > MaxMagnitude)
		{
			ReportGlitch(Analysis.Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_IntegerLiteralOutOfRange,
				uLang::CUTF8String("Integer literal must be in the range %lld to %lld.", static_cast<long long>(MIN_int64), static_cast<long long>(MAX_int64)));
			OutNode = AddError(Analysis, Number);
			return true;
		}

		Value.IntValue = static_cast<int64>(bIsNegative ? ~Number._Magnitude + 1 : Number._Magnitude);
		const FIntBound Bound{true, Value.IntValue};
		Type = Context.Execute(IntTypeQuery, Bound, Bound);
	}

	// The literal stays where it is, with its mapping
	OutNode = Analysis.Tree.AddNumber(GetSourceId(Analysis, Number), true, Type, Value);
	return true;
}

// As AnalyzeCharLiteral (LSA:12676-12691)
static bool AnalyzeCharLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprChar& CharLiteral, int32& OutNode)
{
	check(CharLiteral._Type == VerseInc::CExprChar::EType::UTF8CodeUnit || CharLiteral._Type == VerseInc::CExprChar::EType::UnicodeCodePoint);
	const ETypeKind Kind = CharLiteral._Type == VerseInc::CExprChar::EType::UTF8CodeUnit ? ETypeKind::Char8 : ETypeKind::Char32;

	// The literal stays where it is, with its mapping. Its code point is the desugared node's.
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Char, GetSourceId(Analysis, CharLiteral), true, Analysis.Context.Execute(GlobalTypeQuery, Kind));
	return true;
}

// As AnalyzeStringLiteral (LSA:12694-12698)
static bool AnalyzeStringLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprString& StringLiteral, int32& OutNode)
{
	// The literal stays where it is, with its mapping. Its text is the desugared node's.
	const TQueryHandle<FType> StringAliasType = Analysis.Context.Execute(BuiltInTableQuery).Get()->StringAliasType;
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_String, GetSourceId(Analysis, StringLiteral), true, StringAliasType);
	return true;
}

// As AnalyzePathLiteral (LSA:12701-12709)
static bool AnalyzePathLiteral(FExpressionAnalysis& Analysis, const VerseInc::CExprPath& PathLiteral, const FExprCtx& ExprCtx, int32& OutNode)
{
	if (ExprCtx.ResultContext != EResultContext::ResultIsImported && ExprCtx.ResultContext != EResultContext::ResultIsUsedAsQualifier)
	{
		ReportGlitch(Analysis.Glitches, PathLiteral, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"Path literals are only implemented for use as a qualifier, or as an argument to the using macro or import function.");
	}

	// The literal stays where it is, with its mapping. Its path is the desugared node's.
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Path, GetSourceId(Analysis, PathLiteral), true, Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Path));
	return true;
}

bool ValidateMacroForm(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::ESimpleMacroForm AllowedForms)
{
	VerseLegacy::EDiagnostic Glitch{};
	if (VerseInc::ValidateMacroForm(MacroCall, AllowedForms, VerseInc::EMacroClauseTag::None, Glitch))
	{
		return true;
	}
	ReportGlitch(Analysis.Glitches, MacroCall, Glitch, Glitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
	return false;
}

// As AnalyzeMacroCall_External (LSA:17613-17628)
static bool AnalyzeMacroCall_External(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	if (!IsExternalPackage(*Analysis.Scope.Get()) && !ExprCtx.bAllowExternalMacroCallInNonExternalRole)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExternalNotAllowed);
	}

	// The CExprExternal takes the place of the macro call, with its mapping. Its type is `false` (CExprExternal::CExprExternal).
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::External, GetSourceId(Analysis, MacroCall), true, Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::False));
	return true;
}

bool IsControlScope(const FExpressionAnalysis& Analysis)
{
	return Analysis.CurrentScope != -1 || Analysis.Scope.Get()->Kind == EScopeKind::Function;
}

bool EnclosingScopeIsNotControl(const TQueryHandle<FDefinition>& Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	return !IsLocal(Declaration) && Declaration.Scope.Get()->Kind != EScopeKind::Function;
}

bool EnterControlScope(FExpressionAnalysis& Analysis, const VerseInc::SAstNodeId& Source, int32& OutScope)
{
	// TODO: a scope the collection made none of: one of a node the analysis comes to another way than CollectLocals walks
	OutScope = Analysis.Tree.FindScope(Analysis.CurrentScope, Source);
	return OutScope != -1;
}

// Whether MacroCall is the call of the built-in macro Word: its name is the word, with no qualifier and no context
static bool IsMacroCallOf(const VerseInc::CExprMacroCall& MacroCall, const uLang::CUTF8String& Word)
{
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	if (Name.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
	return !Identifier.Context() && !Identifier.Qualifier() && Identifier._Symbol.GetText() == Word.ToStringView();
}

bool IsLogicMacroCall(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	return IsMacroCallOf(MacroCall, Context.GetQueryData<FExpressionWords>()->LogicType);
}

// The scopes, the locals and the `using`s of Node and of what is under it, into the tree. Scope: the scope Node is written
// in, a scope of the tree or -1. bDefaultInitializer: the value of a definition under it is in a scope of its own.
// It goes where the analysis goes, by the syntax alone: a scope is made where AnalyzeCodeBlock and
// AnalyzeDataDefinitionValue enter one, a local where AnalyzeDefinition makes one. Under a node that is not analyzed
// nothing is collected.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static void CollectLocals(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, int32 Scope, bool bDefaultInitializer)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const FExpressionWords& Words = *Analysis.Context.GetQueryData<FExpressionWords>();
	const bool bControlScope = Scope != -1 || Analysis.Scope.Get()->Kind == EScopeKind::Function;

	const auto CollectChildren = [&Analysis, bDefaultInitializer](const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Children, int32 ChildScope)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Child : Children)
		{
			CollectLocals(Analysis, *Child, ChildScope, bDefaultInitializer);
		}
	};

	// As AnalyzeMacroCall_Option and AnalyzeMacroCall_Logic: the scope of the macro, and in it the clause as
	// AnalyzeMacroClauseAsExpression analyzes it, a code block in a scope of its own
	const auto CollectClauseAsExpression = [&Analysis, &Tree, &Node, &CollectChildren, Scope](const VerseInc::CExprMacroCall::CClause& Clause)
	{
		const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Node);
		const int32 MacroScope = Tree.AddScope(Scope, Source);
		CollectChildren(Clause.Exprs(), IsMacroClauseCodeBlock(Clause) ? Tree.AddScope(MacroScope, Source) : MacroScope);
	};

	switch (Node.GetNodeType())
	{
	case VerseInc::EAstNodeType::Flow_CodeBlock:
		CollectChildren(static_cast<const VerseInc::CExprCodeBlock&>(Node).GetSubExprs(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)));
		break;
	case VerseInc::EAstNodeType::MacroCall:
	{
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Node);
		VerseLegacy::EDiagnostic Glitch{};
		if (IsMacroCallOf(MacroCall, Words.ArrayMacro))
		{
			// As AnalyzeMacroCall_Array: the elements are analyzed in the scope the macro is in, where the form is `array{..}`
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Scope);
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.MapMacro))
		{
			// As AnalyzeMacroCall_Map: the key and the value of each pair are analyzed in the scope the macro is in, where the
			// form is `map{..}`. What is no pair is not analyzed.
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& Pair : MacroCall.Clauses()[0].Exprs())
				{
					if (Pair->GetNodeType() == VerseInc::EAstNodeType::Literal_Function)
					{
						const VerseInc::CExprFunctionLiteral& PairLiteral = static_cast<const VerseInc::CExprFunctionLiteral&>(*Pair);
						CollectLocals(Analysis, *PairLiteral.Domain(), Scope, bDefaultInitializer);
						CollectLocals(Analysis, *PairLiteral.Range(), Scope, bDefaultInitializer);
					}
				}
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.BlockMacro))
		{
			// As AnalyzeMacroCall_Block: the clause is a code block where the form is `block{..}` and the scope a control scope
			if (bControlScope && VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)));
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.DeferMacro) || IsMacroCallOf(MacroCall, Words.LoopMacro))
		{
			// As AnalyzeMacroCall_Defer and AnalyzeMacroCall_Loop: the clause is a code block where the form is `defer{..}`
			// or `loop{..}`
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
			{
				CollectChildren(MacroCall.Clauses()[0].Exprs(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)));
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.OptionMacro) || IsLogicMacroCall(Analysis.Context, MacroCall))
		{
			// The clause of `option{..}` and of `logic{..}` is analyzed where the form is one clause that is not empty.
			// Before the archetype below, which a `logic{..}` is not.
			if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch) && !MacroCall.Clauses()[0].Exprs().IsEmpty())
			{
				CollectClauseAsExpression(MacroCall.Clauses()[0]);
			}
		}
		else if (IsMacroCallOf(MacroCall, Words.ForMacro))
		{
			CollectIterationLocals(Analysis, MacroCall, Scope, [&Analysis, bDefaultInitializer](const VerseInc::CExpressionBase& Child, int32 ChildScope)
			{
				CollectLocals(Analysis, Child, ChildScope, bDefaultInitializer);
			});
		}
		else if (IsMacroCallOf(MacroCall, Words.UsingMacro))
		{
			// TODO: a `using` in a body, which a name is looked up through from where it is written on (AnalyzeMacroCall_Using,
			// LSA:20647-20747): collected with its scope and its position as a local is, and read by nothing
			Tree.Usings.Add(FCollectedUsing{Scope, GetPosition(Analysis, Node)});
		}
		else if (!IsMacroCallOf(MacroCall, Words.ExternalMacro) && GetDefinitionMacro(Analysis.Context, MacroCall) == EDefinitionMacro::None
			&& VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
		{
			// As AnalyzeArchetypeInstantiation, of a macro call whose name is looked up: the scope of the archetype, in which
			// the value of an argument that is a definition, which makes no local, and every other argument are analyzed.
			// TODO: the name, which may have a scope of its own where it is no identifier, as the archetype of `c{}{}`
			// (LSA:20398): nothing is collected under it, and a name that enters a scope is not handled
			const int32 ArchetypeScope = Tree.AddScope(Scope, GetSourceId(Analysis, Node));
			for (const uLang::TSRef<VerseInc::CExpressionBase>& Argument : MacroCall.Clauses()[0].Exprs())
			{
				if (Argument->GetNodeType() != VerseInc::EAstNodeType::Definition)
				{
					CollectLocals(Analysis, *Argument, ArchetypeScope, bDefaultInitializer);
				}
				else if (static_cast<const VerseInc::CExprDefinition&>(*Argument).Value())
				{
					CollectLocals(Analysis, *static_cast<const VerseInc::CExprDefinition&>(*Argument).Value(), ArchetypeScope, bDefaultInitializer);
				}
			}
		}
		break;
	}
	case VerseInc::EAstNodeType::Definition:
	{
		// As AnalyzeDefinition: data in a control scope is a local, whose value is analyzed next
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		if (!bControlScope || Element == nullptr || Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Set)
		{
			break;
		}
		const TQueryHandle<FDefinition> Local = Analysis.Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, Definition), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
		if (Local.Get()->Kind != EDeclarationKind::Data)
		{
			break;
		}
		Tree.AddLocal(Local, Scope, GetPosition(Analysis, Node));
		if (Definition.Value())
		{
			CollectLocals(Analysis, *Definition.Value(), bDefaultInitializer ? Tree.AddScope(Scope, GetSourceId(Analysis, Node)) : Scope, bDefaultInitializer);
		}
		break;
	}
	case VerseInc::EAstNodeType::Invoke_LogicalNot:
		// As AnalyzeLogicalNot: the operand is in a scope of its own
		CollectLocals(Analysis, *static_cast<const VerseInc::CExprLogicalNot&>(Node).Operand(), Tree.AddScope(Scope, GetSourceId(Analysis, Node)), bDefaultInitializer);
		break;
	case VerseInc::EAstNodeType::Invoke_ShortCircuitAnd:
	{
		// As AnalyzeBinaryOpLogicalAnd: both sides are in one scope
		const VerseInc::CExprShortCircuitAnd& And = static_cast<const VerseInc::CExprShortCircuitAnd&>(Node);
		const int32 AndScope = Tree.AddScope(Scope, GetSourceId(Analysis, Node));
		CollectLocals(Analysis, *And.Lhs(), AndScope, bDefaultInitializer);
		CollectLocals(Analysis, *And.Rhs(), AndScope, bDefaultInitializer);
		break;
	}
	case VerseInc::EAstNodeType::Invoke_ShortCircuitOr:
	{
		// As AnalyzeBinaryOpLogicalOr: each side is in a scope of its own, which is found by the side it is of
		const VerseInc::CExprShortCircuitOr& Or = static_cast<const VerseInc::CExprShortCircuitOr&>(Node);
		CollectLocals(Analysis, *Or.Lhs(), Tree.AddScope(Scope, GetSourceId(Analysis, *Or.Lhs())), bDefaultInitializer);
		CollectLocals(Analysis, *Or.Rhs(), Tree.AddScope(Scope, GetSourceId(Analysis, *Or.Rhs())), bDefaultInitializer);
		break;
	}
	case VerseInc::EAstNodeType::Flow_If:
	{
		// As AnalyzeIf: the condition is a code block, the then clause is in the scope of that block, and the else clause in
		// the scope of the `if`
		const VerseInc::CExprIf& If = static_cast<const VerseInc::CExprIf&>(Node);
		const int32 ConditionScope = Tree.AddScope(Scope, GetSourceId(Analysis, *If.GetCondition()));
		CollectChildren(If.GetCondition()->GetSubExprs(), ConditionScope);
		if (If.GetThenClause())
		{
			CollectLocals(Analysis, *If.GetThenClause(), ConditionScope, bDefaultInitializer);
		}
		if (If.GetElseClause())
		{
			CollectLocals(Analysis, *If.GetElseClause(), Scope, bDefaultInitializer);
		}
		break;
	}
	case VerseInc::EAstNodeType::Flow_Return:
		if (Analysis.Function.IsNullOrEmpty() || IsScriptBody(Analysis.Function))
		{
			// As AnalyzeReturn: an error where the root is no body of a function or the body of a script, and its value
			// is not analyzed
			break;
		}
		[[fallthrough]];
	case VerseInc::EAstNodeType::Invoke_MakeTuple:
	case VerseInc::EAstNodeType::Invoke_UnaryArithmetic:
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	case VerseInc::EAstNodeType::Invoke_Invocation:
	case VerseInc::EAstNodeType::Invoke_BinaryArithmetic:
	case VerseInc::EAstNodeType::Invoke_Comparison:
	case VerseInc::EAstNodeType::Invoke_QueryValue:
	case VerseInc::EAstNodeType::Invoke_Set:
	case VerseInc::EAstNodeType::Assignment:
	case VerseInc::EAstNodeType::Invoke_MakeRange:
		// What is under it is analyzed in the scope it is in
		Node.VisitChildrenLambda([&Analysis, Scope, bDefaultInitializer](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			if (const VerseInc::CExpressionBase* ChildExpression = Child.AsExpression())
			{
				CollectLocals(Analysis, *ChildExpression, Scope, bDefaultInitializer);
			}
		});
		break;
	default:
		// A literal, which has nothing under it, and a node that is not analyzed
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

void CollectLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Owner)
{
	// As AnyOf(_Context._DataMembers, EnclosingScopeIsNotControl) where the root starts, which no local changes
	// (AnalyzeDataDefinitionValue): the root is the default of a definition of a scope that is no control scope
	const bool bDefaultInitializer = Analysis.DataMembers.ContainsByPredicate(&EnclosingScopeIsNotControl)
		&& VerseLegacy::VerseFN::UploadedAtFNVersion::ScopeDefinitionsToDefaultInitializers(Analysis.UploadedAtFNVersion);
	const int32 Scope = bDefaultInitializer ? Analysis.Tree.AddScope(-1, GetSourceId(Analysis, Owner)) : -1;
	CollectLocals(Analysis, *Owner.Value(), Scope, bDefaultInitializer);
}

void CollectRootLocals(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Root)
{
	check(Analysis.DataMembers.IsEmpty());
	CollectLocals(Analysis, Root, -1, false);
}

FExprCtx WithControlFlowResultReferenceableContext(const FExprCtx& ExprCtx)
{
	FExprCtx Result = ExprCtx;
	Result.bInReferenceableContext = false;
	Result.bInSetContext = false;
	return Result;
}

static bool AnalyzeTupleValue(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements, const VerseInc::SAstNodeId& Source, bool bMapped,
	const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeCodeBlock (LSA:11747-11793), of the code block of Statements. Source and bMapped: of the node of the tree.
// bTuple: the block's one statement is the tuple of Statements, which the legacy analyzer makes of a clause with commas and
// maps as the block (AnalyzeMacroClauseAsCodeBlock).
static bool AnalyzeCodeBlock(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Statements, bool bTuple, const VerseInc::SAstNodeId& Source, bool bMapped,
	const FExprCtx& ExprCtx, int32& OutNode)
{
	// The nested control scope the block makes (LSA:11749-11753).
	// TODO: _AssociatedScope, the scope on the node: with its first reader (AnalyzedExpression.h)
	int32 BlockScope = -1;
	if (!EnterControlScope(Analysis, Source, BlockScope))
	{
		return false;
	}
	TGuardValue<int32> ScopeGuard(Analysis.CurrentScope, BlockScope);

	if (ExprCtx.ResultContext == EResultContext::ResultIsSpawned)
	{
		// TODO: the last statement of a spawned block is used, and ErrSemantic_ExpectedAsyncExprs of a block that is not
		// async (LSA:11756-11759, 11776-11788): with `spawn`
		return false;
	}
	const FExprCtx LeadingStatementExprCtx = ExprCtx.AllowReturnFromLeadingStatementsAsSubexpressionOfReturn().WithResultIsIgnored();
	const FExprCtx& LastStatementExprCtx = ExprCtx;

	// Analyze the statements in the code block. The tuple of a clause with commas is its one statement, and reads no argument.
	FExprArgs StatementExprArgs;
	StatementExprArgs.bIsSoleCodeBlockExpression = Statements.Num() == 1;
	TArray<int32> StatementNodes;
	if (bTuple)
	{
		int32 TupleNode = -1;
		if (!AnalyzeTupleValue(Analysis, Statements, Source, bMapped, LastStatementExprCtx, TupleNode))
		{
			return false;
		}
		StatementNodes.Add(TupleNode);
	}
	for (int32 StatementIndex = 0; !bTuple && StatementIndex < Statements.Num(); ++StatementIndex)
	{
		const bool bIsLastExpression = StatementIndex == Statements.Num() - 1;
		int32 StatementNode = -1;
		if (!AnalyzeExpression(Analysis, *Statements[StatementIndex], bIsLastExpression ? LastStatementExprCtx : LeadingStatementExprCtx, StatementNode, StatementExprArgs))
		{
			return false;
		}
		StatementNodes.Add(StatementNode);
	}

	// As CExprCodeBlock::GetResultType (LegacyExpression.cpp:734-737): the type of the last statement, `true` of none.
	// Null where the last statement is an error, as the unknown type.
	const TQueryHandle<FType> ResultType = StatementNodes.IsEmpty() ? TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::True)) : Analysis.Tree.Nodes[StatementNodes.Last()].ResultType;
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, Source, bMapped, ResultType, StatementNodes);
	return true;
}

bool AnalyzeCodeBlock(FExpressionAnalysis& Analysis, const VerseInc::CExprCodeBlock& CodeBlock, const FExprCtx& ExprCtx, int32& OutNode)
{
	// The code block stays where it is, with its mapping
	return AnalyzeCodeBlock(Analysis, CodeBlock.GetSubExprs(), false, GetSourceId(Analysis, CodeBlock), IsMapped(CodeBlock), ExprCtx, OutNode);
}

// As GetFirstNamedIndex (LSA:17286-17332)
static int32 GetFirstNamedIndex(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements)
{
	int32 I = 0;
	for (; I != Elements.Num(); ++I)
	{
		if (Elements[I]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed)
		{
			break;
		}
	}
	int32 FirstNamedIndex = I;
	for (; I != Elements.Num(); ++I)
	{
		if (Elements[I]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed)
		{
			const VerseInc::SAstName Name = static_cast<const VerseInc::CExprMakeNamed&>(*Elements[I]).GetName();
			int32 J = I + 1;
			for (; J != Elements.Num(); ++J)
			{
				if (Elements[J]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed && static_cast<const VerseInc::CExprMakeNamed&>(*Elements[J]).GetName() == Name)
				{
					break;
				}
			}
			if (J != Elements.Num())
			{
				ReportGlitch(Analysis.Glitches, *Elements[J], VerseLegacy::EDiagnostic::ErrSemantic_DuplicateNamedValueName,
					uLang::CUTF8String("Duplicate named value name %s.", uLang::CUTF8String(Name.GetText()).AsCString()));
			}
		}
		else
		{
			FirstNamedIndex = I + 1;
			ReportGlitch(Analysis.Glitches, *Elements[I], VerseLegacy::EDiagnostic::ErrSemantic_NamedMustFollowNamed,
				uLang::CUTF8String("Tuple element #%d must be named. Once an earlier element is named (prefixed with `?`) any elements that follow must also be named.", FirstNamedIndex));
		}
	}
	return FirstNamedIndex;
}

FTypeRelationContext MakeTypeRelationContext(FExpressionAnalysis& Analysis)
{
	FTypeRelationContext Relation{Analysis.Context, Analysis.Project, Analysis.UploadedAtFNVersion};
	Relation.FlowSlots = &Analysis.FlowSlots;
	return Relation;
}

bool ReplaceFlowTypes(FExpressionAnalysis& Analysis)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const auto Replace = [&Relation](TQueryHandle<FType>& Type)
	{
		if (Type.IsNullOrEmpty())
		{
			return true;
		}
		Type = ReplaceFlowTypes(Relation, Type);
		if (Type.Identity.IsZero())
		{
			return false;
		}
		checkf(!MentionsSlotType(Type), TEXT("A flow type of the analysis is in a type of its output"));
		return true;
	};
	FAnalyzedExpression& Tree = Analysis.Tree;
	for (FAnalyzedNode& Node : Tree.Nodes)
	{
		if (!Replace(Node.ResultType))
		{
			return false;
		}
	}
	for (FAnalyzedInvokeType& InvokeType : Tree.InvokeTypes)
	{
		if (!Replace(InvokeType.NegativeType))
		{
			return false;
		}
	}
	for (FAnalyzedInvocation& Invocation : Tree.Invocations)
	{
		if (!Replace(Invocation.ResolvedCalleeType))
		{
			return false;
		}
	}
	for (FAnalyzedLocal& Local : Tree.AnalyzedLocals)
	{
		if (!Replace(Local.Type) || !Replace(Local.NegativeType))
		{
			return false;
		}
	}
	for (FInstantiatedTypeVariable& TypeVariable : Tree.InstantiatedTypeVariables)
	{
		if (!Replace(TypeVariable.NegativeType) || !Replace(TypeVariable.PositiveType))
		{
			return false;
		}
	}
	return ValidateInstantiatedFunctionTypes(Analysis);
}

TQueryHandle<FType> GetNormalType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	return GetNormalTypeOrVariable(Relation, Type);
}

bool IsUnknownType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	return IsUnknownType(Relation, Type);
}

TQueryHandle<FType> GetPrintedType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	// TODO: "..." of a flow type that is in its own child (CFlowType::AsCodeRecursive, LST:698-714)
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const TQueryHandle<FType> Printed = ReplaceFlowTypes(Relation, Type);
	return Printed.IsNullOrEmpty() || IsCodeNotHandled(Printed) ? TQueryHandle<FType>() : Printed;
}

// As GetRequiredTupleType (LSA:17246-17284): what is required of each element of the tuple of Elements, the first
// FirstNamedIndex not named, that RequiredType is required of. A flow type each, of a named element the named type of one,
// which the tuple of their positive ones being below RequiredType constrains. Empty if it cannot be: no type is then
// required of them. False if not handled.
static bool GetRequiredTupleType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& RequiredType, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements, int32 FirstNamedIndex,
	TArray<TQueryHandle<FType>>& OutElementTypes)
{
	IQueryContext& Context = Analysis.Context;
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);

	TArray<TQueryHandle<FType>> NegativeElementTypes;
	FTypeList PositiveElementTypes;
	for (int32 I = 0; I != Elements.Num(); ++I)
	{
		const TQueryHandle<FType> NegativeType = CreateFlowType(Relation, ETypePolarity::Negative);
		const TQueryHandle<FType> PositiveType = CreateFlowType(Relation, ETypePolarity::Positive);
		AddFlowEdges(Relation, NegativeType, PositiveType);
		if (I < FirstNamedIndex)
		{
			NegativeElementTypes.Add(NegativeType);
			PositiveElementTypes.Types.Add(PositiveType);
		}
		else
		{
			checkf(Elements[I]->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed, TEXT("Unexpected unnamed element"));
			const uLang::CUTF8String Name(static_cast<const VerseInc::CExprMakeNamed&>(*Elements[I]).GetName().GetText());
			NegativeElementTypes.Add(Context.Execute(NamedTypeQuery, Name, NegativeType, false));
			PositiveElementTypes.Types.Add(Context.Execute(NamedTypeQuery, Name, PositiveType, false));
		}
	}
	const TQueryHandle<FType> PositiveType = Context.Execute(TupleTypeQuery, MoveTemp(PositiveElementTypes), FirstNamedIndex);
	switch (Constrain(Relation, PositiveType, RequiredType))
	{
	case ESubtype::Yes:
		OutElementTypes = MoveTemp(NegativeElementTypes);
		return true;
	case ESubtype::No:
		return true;
	case ESubtype::NotHandled:
		break;
	}
	return false;
}

// As AnalyzeTupleValue (LSA:17335-17387), of the tuple of Elements. Source and bMapped: of the node of the tree.
static bool AnalyzeTupleValue(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements, const VerseInc::SAstNodeId& Source, bool bMapped,
	const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	const int32 FirstNamedIndex = GetFirstNamedIndex(Analysis, Elements);

	// Specific tuple type already desired?
	TArray<TQueryHandle<FType>> RequiredTypes;
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		// A relation that is not handled may have changed the flow types: nothing of the root is known then
		if (!GetRequiredTupleType(Analysis, ExprCtx.RequiredType, Elements, FirstNamedIndex, RequiredTypes))
		{
			return false;
		}
	}

	// The tuple whose first element is analyzed already (FirstTupleElementAlreadyAnalyzed, LSA:17371) is made by the call
	// (CallAnalysis.cpp)
	FTypeList ElementTypes;
	TArray<int32> ElementNodes;
	for (int32 Idx = 0; Idx < Elements.Num(); ++Idx)
	{
		const TQueryHandle<FType> RequiredType = RequiredTypes.IsValidIndex(Idx) ? RequiredTypes[Idx] : TQueryHandle<FType>();
		int32 ElementNode = -1;
		if (!AnalyzeExpression(Analysis, *Elements[Idx], ExprCtx.WithResultIsUsed(RequiredType), ElementNode))
		{
			return false;
		}
		ElementNodes.Add(ElementNode);

		// An error has the unknown type
		const TQueryHandle<FType> ElementType = Analysis.Tree.Nodes[ElementNode].ResultType;
		ElementTypes.Types.Add(ElementType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ElementType);
	}

	// Set actual type
	const TQueryHandle<FType> TupleType = Context.Execute(TupleTypeQuery, MoveTemp(ElementTypes), FirstNamedIndex);
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, Source, bMapped, TupleType, ElementNodes);
	return true;
}

// As AnalyzeMakeNamed (LSA:12155-12173)
static bool AnalyzeMakeNamed(FExpressionAnalysis& Analysis, const VerseInc::CExprMakeNamed& Expression, const FExprCtx& ExprCtx, int32& OutNode)
{
	const uLang::CUTF8String Name(Expression.GetName().GetText());
	if (!Analysis.bIsAnalyzingArgumentsInInvocation)
	{
		ReportGlitch(Analysis.Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_NamedMustBeInApplicationContext,
			uLang::CUTF8String("Named parameter '%s' only supported in a function application context", Name.AsCString()));
	}

	int32 ValueNode = -1;
	if (!AnalyzeExpression(Analysis, *Expression.GetValue(), ExprCtx, ValueNode))
	{
		return false;
	}

	// An error has the unknown type
	TQueryHandle<FType> ValueType = Analysis.Tree.Nodes[ValueNode].ResultType;
	if (ValueType.IsNullOrEmpty())
	{
		ValueType = Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeNamed, GetSourceId(Analysis, Expression), IsMapped(Expression),
		Analysis.Context.Execute(NamedTypeQuery, Name, ValueType, false), {ValueNode});
	return true;
}

bool AnalyzeMacroClauseAsCodeBlock(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode, int32 ClauseIndex)
{
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[ClauseIndex];

	// If there are multiple comma separated subexpressions, wrap them in a CExprMakeTuple that is the sole subexpression of
	// the resulting code block
	const bool bTuple = Clause.Exprs().Num() > 1 && Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;

	// The block is analyzed at once: the value of a definition is analyzed in the phase its task is for (EnqueueDeferredTask,
	// LSA:24262-24267)
	return AnalyzeCodeBlock(Analysis, Clause.Exprs(), bTuple, GetSourceId(Analysis, MacroCall), true, ExprCtx, OutNode);
}

bool IsMacroClauseCodeBlock(const VerseInc::CExprMacroCall::CClause& Clause)
{
	return Clause.Exprs().Num() != 1 && Clause.Form() != VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;
}

bool AnalyzeMacroClauseAsExpression(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() == 1)
	{
		// If this is a single expression, use it directly
		return AnalyzeExpression(Analysis, *Clause.Exprs()[0], ExprCtx, OutNode);
	}

	// If this is an empty or comma separated list, a tuple of the subexpressions; otherwise a code block of them. Either
	// is mapped as the macro call is, and is analyzed as AnalyzeExpressionAst analyzes it.
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	if (!(IsMacroClauseCodeBlock(Clause) ? AnalyzeCodeBlock(Analysis, Clause.Exprs(), false, Source, true, ExprCtx, OutNode) : AnalyzeTupleValue(Analysis, Clause.Exprs(), Source, true, ExprCtx, OutNode)))
	{
		return false;
	}
	if (!ExprCtx.bInReferenceableContext)
	{
		OutNode = DecayReference(Analysis, OutNode);
	}
	return true;
}

// As AnalyzeMacroCall_Block (LSA:20609-20646)
static bool AnalyzeMacroCall_Block(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (!IsControlScope(Analysis))
	{
		if (Analysis.Scope.Get()->Kind != EScopeKind::Class)
		{
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InvalidContextForBlock);
			OutNode = AddError(Analysis, MacroCall);
			return true;
		}

		// TODO: the block clause of a class (bIsClassBlockClause, LSA:20622-20642), which the default of a member is not in
		// from the upload version that scopes definitions to default initializers on: with the block clauses of classes.
		// With it what the legacy analyzer reports in one: a call by the effects of the class (LSA:6309), 3512, and a
		// `break`, which is in no function (LSA:11968-11975), 3548
		return false;
	}

	// Analyze the macro clause as a code block, which takes the place of the macro call, with its mapping
	return AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, WithControlFlowResultReferenceableContext(ExprCtx), OutNode);
}

// As AppendAttributesNotAllowedError (LSA:24224-24230). ErrorDesc: as GetErrorDesc of the node the legacy analyzer reports it on.
static void AppendAttributesNotAllowedError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const uLang::CUTF8String& ErrorDesc)
{
	ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_AttributeNotAllowed, uLang::CUTF8String("Attributes are not allowed on %s expressions.", ErrorDesc.AsCString()));
}

// Whether the analysis is in a module or a snippet, as _Context._Scope->IsModuleOrSnippet()
static bool IsInModuleOrSnippet(const FExpressionAnalysis& Analysis)
{
	return Analysis.CurrentScope == -1 && IsModuleOrSnippet(*Analysis.Scope.Get());
}

// As AnalyzeMacroCall_Class (LSA:5430-5465), up to where it makes the class
static bool AnalyzeMacroCall_Class(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, bool bIsInterface, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1m2))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node. As a function body that
	// means a parametric type, which elides its return type.
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (ExprArgs.MacroCallDefinitionContext->bIsExplicitlyTypedFunctionBody)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext,
			"A nominal type cannot be defined as the body of a function with an explicit return type. Omit the return type to define a parametric type, or define the type separately and reference it here.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// For now, only allow class definitions at module scope
	if (!Analysis.Self.IsNullOrEmpty() || (!Analysis.Function.IsNullOrEmpty() && !IsModuleOrSnippet(*Analysis.Function.Get()->Scope.Get())))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			bIsInterface ? "Interface definitions are not yet implemented outside of a module scope." : "Class definitions are not yet implemented outside of a module scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// TODO: the class of a parametric type, which the body of its function is (LSA:5467-5560): the tree of such a body
	return false;
}

// As AnalyzeMacroCall_Enum (LSA:6884-6904), up to where it makes the enumeration
static bool AnalyzeMacroCall_Enum(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Only allow enums at snippet scope
	if (!IsInModuleOrSnippet(Analysis))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Enums must be defined at module or snippet scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// No root that is the value of a definition of a module or snippet: its enumeration is DeclaredTypeQuery's
	return false;
}

// As AnalyzeMacroCall_Union (LSA:7082-7110), up to where it makes the union
static bool AnalyzeMacroCall_Union(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// The scope is a function where the root is its body: the union of a parametric type is the body of a function of a
	// module or snippet with no return type
	bool bParametricTypeFunction = false;
	if (Analysis.CurrentScope == -1 && Analysis.Scope.Get()->Kind == EScopeKind::Function)
	{
		if (Analysis.Function.IsNullOrEmpty())
		{
			return false;
		}
		const FDefinition& Function = *Analysis.Function.Get();
		bParametricTypeFunction = !static_cast<const VerseInc::CExprDefinition&>(*Function.Node.Get()).ValueDomain() && IsModuleOrSnippet(*Function.Scope.Get());
	}
	if (!IsInModuleOrSnippet(Analysis) && !bParametricTypeFunction)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Unions must be defined at module or snippet scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// TODO: the union of a parametric type (LSA:7113-7350): the tree of such a body
	return false;
}

// As AnalyzeMacroCall_Module (LSA:5132-5151), up to where it makes the module
static bool AnalyzeMacroCall_Module(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node
	if (ExprArgs.MacroCallDefinitionContext == nullptr)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Only allow module at snippet or parent module scope
	if (!IsInModuleOrSnippet(Analysis))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Modules must be defined at snippet or module scope.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// No root that is the value of a definition of a module or snippet: its module is ModulePartsQuery's
	return false;
}

bool AnalyzeDefinitionMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode)
{
	// As the branches of AnalyzeMacroCall for them (LSA:20450-20454, 20475)
	switch (GetDefinitionMacro(Analysis.Context, MacroCall))
	{
	// The class/struct/interface macros can have attributes on the macro name, and so can `enum` and `union`
	case EDefinitionMacro::Class:
	case EDefinitionMacro::Struct:
		return AnalyzeMacroCall_Class(Analysis, MacroCall, ExprArgs, false, OutNode);
	case EDefinitionMacro::Interface:
		return AnalyzeMacroCall_Class(Analysis, MacroCall, ExprArgs, true, OutNode);
	case EDefinitionMacro::Enum:
		return AnalyzeMacroCall_Enum(Analysis, MacroCall, ExprArgs, OutNode);
	case EDefinitionMacro::Union:
		return AnalyzeMacroCall_Union(Analysis, MacroCall, ExprArgs, OutNode);
	case EDefinitionMacro::Module:
	{
		// The rest of these macros cannot have attributes on the macro name
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*MacroCall.Name());
		if (Identifier.HasAttributes())
		{
			AppendAttributesNotAllowedError(Analysis, Identifier, uLang::CUTF8String(Identifier._Symbol.GetText()));
		}
		return AnalyzeMacroCall_Module(Analysis, MacroCall, ExprArgs, OutNode);
	}
	case EDefinitionMacro::None:
		break;
	}
	checkNoEntry();
	return false;
}

// As AnalyzeMacroCall_Array (LSA:20007-20053): `array{..}`
static bool AnalyzeMacroCall_Array(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	TQueryHandle<FType> RequiredElementType;
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		if (const FArrayType* RequiredArrayType = GetNormalType(Analysis, ExprCtx.RequiredType).Get()->As<FArrayType>())
		{
			RequiredElementType = RequiredArrayType->InnerType;
		}
	}

	// Analyze the arguments. An error has the unknown type.
	TQueryHandle<FType> ElementType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	TArray<int32> ElementNodes;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Arg : MacroCall.Clauses()[0].Exprs())
	{
		int32 ElementNode = -1;
		if (!AnalyzeExpression(Analysis, *Arg, ExprCtx.WithResultIsUsed(RequiredElementType), ElementNode))
		{
			return false;
		}
		ElementNodes.Add(ElementNode);

		const TQueryHandle<FType> ExprType = Analysis.Tree.Nodes[ElementNode].ResultType;
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		ElementType = Join(Relation, ElementType, ExprType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ExprType);
		if (ElementType.IsNullOrEmpty())
		{
			// TODO: a join that is not handled (TypeRelations.h)
			return false;
		}
	}

	// The CExprMakeArray takes the place of the macro call, with its mapping
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeArray, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(Context.Execute(ArrayTypeQuery, ElementType)),
		ElementNodes);
	return true;
}

// As ValidateMapKeyType (LSA:15229-15284) of the key type a map literal infers. False if not handled.
static bool ValidateInferredMapKeyType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& KeyType, const VerseInc::CExprMacroCall& ErrorNode)
{
	// Don't bother validating a type that was the result of an erroneous type expression.
	if (IsUnknownType(Analysis, KeyType))
	{
		return true;
	}

	// A flow type is read as it is at the literal: the task runs at once in a data value and in a body with a declared return type (LSA:24262-24268)
	const TQueryHandle<FType> KeyNormalType = GetNormalType(Analysis, KeyType);
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::OptionTypeDoesntIgnoreValueHashability(Analysis.UploadedAtFNVersion) && KeyNormalType.Get()->Kind == ETypeKind::Option)
	{
		// TODO: before 31.00 an option was hashable where its value was comparable (LSA:15249-15257)
		return false;
	}
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	EComparability Comparability = EComparability::Incomparable;
	if (!GetComparability(Relation, KeyNormalType, Comparability))
	{
		return false;
	}
	if (Comparability == EComparability::ComparableAndHashable)
	{
		return true;
	}

	const TQueryHandle<FType> PrintedKeyType = GetPrintedType(Analysis, KeyType);
	if (PrintedKeyType.IsNullOrEmpty())
	{
		return false;
	}
	const uLang::CUTF8String KeyTypeCode = AsCode(Analysis.Context, *PrintedKeyType.Get());
	if (Comparability == EComparability::Incomparable)
	{
		ReportGlitch(Analysis.Glitches, ErrorNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("Inferred key type '%s' cannot be used as the type of map keys because it is not comparable for equality.", KeyTypeCode.AsCString()));
	}
	else
	{
		// Temporarily, some types are comparable but not hashable and can't be used as a key.
		ReportGlitch(Analysis.Glitches, ErrorNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			uLang::CUTF8String("Use of inferred key type '%s' as a map key is not yet implemented.", KeyTypeCode.AsCString()));
	}
	return true;
}

// As AnalyzeMacroCall_Map (LSA:20231-20310): `map{..}`
static bool AnalyzeMacroCall_Map(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	TQueryHandle<FType> RequiredKeyType;
	TQueryHandle<FType> RequiredValueType;
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		if (const FMapType* RequiredMapType = GetNormalType(Analysis, ExprCtx.RequiredType).Get()->As<FMapType>())
		{
			RequiredKeyType = RequiredMapType->KeyType;
			RequiredValueType = RequiredMapType->ValueType;
		}
	}

	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	TQueryHandle<FType> KeyType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	TQueryHandle<FType> ValueType = KeyType;
	TArray<int32> PairNodes;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Pair : MacroCall.Clauses()[0].Exprs())
	{
		if (Pair->GetNodeType() != VerseInc::EAstNodeType::Literal_Function)
		{
			if (!IsMapped(*Pair))
			{
				// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
				return false;
			}
			// It is not analyzed, and no sub-expression of the CExprMakeMap; a number is an integer until it is analyzed
			ReportGlitch(Analysis.Glitches, *Pair, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				uLang::CUTF8String("Expected map pair literal (key=>value), but found %s",
					Pair->GetNodeType() == VerseInc::EAstNodeType::Literal_Number ? "integer literal" : Pair->GetErrorDesc().AsCString()));
			continue;
		}

		const VerseInc::CExprFunctionLiteral& PairLiteral = static_cast<const VerseInc::CExprFunctionLiteral&>(*Pair);
		int32 KeyNode = -1;
		int32 ValueNode = -1;
		if (!AnalyzeExpression(Analysis, *PairLiteral.Domain(), ExprCtx.WithResultIsUsed(RequiredKeyType), KeyNode)
			|| !AnalyzeExpression(Analysis, *PairLiteral.Range(), ExprCtx.WithResultIsUsed(RequiredValueType), ValueNode))
		{
			return false;
		}

		if (Analysis.Tree.CanFail(KeyNode, Analysis.UploadedAtFNVersion))
		{
			if (!Analysis.Tree.Nodes[KeyNode].bMapped)
			{
				// TODO: the legacy analyzer reports a key with no mapping at no location (AppendGlitch, LSA:24165-24182)
				return false;
			}
			const VerseInc::CExpressionBase& KeySource = *Analysis.Tree.GetSource(KeyNode);
			if (Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion < Context.GetQueryData<FExpressionWords>()->MapLiteralKeysHandleIterationAndFailureVersion)
			{
				ReportGlitch(Analysis.Glitches, KeySource, VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedFailureInMapLiteralKey);
			}
			else
			{
				ReportGlitch(Analysis.Glitches, KeySource, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Failure in map literal keys is not yet implemented.");
			}
		}

		const TQueryHandle<FType> PairKeyType = Analysis.Tree.Nodes[KeyNode].ResultType.IsNullOrEmpty() ? UnknownType : Analysis.Tree.Nodes[KeyNode].ResultType;
		const TQueryHandle<FType> PairValueType = Analysis.Tree.Nodes[ValueNode].ResultType.IsNullOrEmpty() ? UnknownType : Analysis.Tree.Nodes[ValueNode].ResultType;

		// As GetOrCreatePairType: a partial function from the type of the key to the type of the value
		const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		const TQueryHandle<FType> PairType = Context.Execute(FunctionTypeQuery, PairKeyType, PairValueType, EffectSets.Computes | EffectSets.Decides, FTypeVariableList(), false, false);

		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		KeyType = Join(Relation, KeyType, PairKeyType);
		ValueType = KeyType.IsNullOrEmpty() ? TQueryHandle<FType>() : Join(Relation, ValueType, PairValueType);
		if (ValueType.IsNullOrEmpty())
		{
			// TODO: a join that is not handled (TypeRelations.h)
			return false;
		}

		PairNodes.Add(Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Function, GetSourceId(Analysis, *Pair), IsMapped(*Pair), PairType, {KeyNode, ValueNode}));
	}

	if (!ValidateInferredMapKeyType(Analysis, KeyType, MacroCall))
	{
		return false;
	}

	// The CExprMakeMap takes the place of the macro call, with its mapping
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeMap, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(Context.Execute(MapTypeQuery, KeyType, ValueType, false)),
		PairNodes);
	return true;
}

int32 AddMacroCallError(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode)
{
	const int32 MacroCallNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::MacroCall, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(), MakeArrayView(&NameNode, 1));
	return Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), MacroCallNode);
}

// As AnalyzeMacroCall (LSA:20396-20504)
static bool AnalyzeMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	const FExpressionWords& Words = *Analysis.Context.GetQueryData<FExpressionWords>();

	// The name is analyzed as what is called as a macro. AnalyzeIdentifier takes the word of a built-in macro, with no qualifier
	// and no context, before it looks any name up (LSA:14698-14741): the name is then a CExprIdentifierBuiltInMacro with the
	// identifier's attributes, which the analysis of the macro replaces with the macro call. The tree has no node of it.
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	const VerseInc::CExprIdentifierUnresolved* MaybeIdentifier = Name.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved ? &static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name) : nullptr;
	if (MaybeIdentifier != nullptr && !MaybeIdentifier->Context() && !MaybeIdentifier->Qualifier())
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = *MaybeIdentifier;

		// As the lines of the built-in macros (LSA:20457-20486), one per macro. The rest of these macros cannot have attributes
		// on the macro name, which is said of the one the name is.
		const auto IsMacro = [&Analysis, &Identifier](const uLang::CUTF8String& Word)
		{
			if (Identifier._Symbol.GetText() != Word.ToStringView())
			{
				return false;
			}
			if (Identifier.HasAttributes())
			{
				AppendAttributesNotAllowedError(Analysis, Identifier, uLang::CUTF8String(Identifier._Symbol.GetText()));
			}
			return true;
		};
		if (IsMacro(Words.ArrayMacro))
		{
			return AnalyzeMacroCall_Array(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.MapMacro))
		{
			return AnalyzeMacroCall_Map(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.BlockMacro))
		{
			return AnalyzeMacroCall_Block(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.DeferMacro))
		{
			return AnalyzeMacroCall_Defer(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.ExternalMacro))
		{
			return AnalyzeMacroCall_External(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.ForMacro))
		{
			return AnalyzeMacroCall_For(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.LoopMacro))
		{
			return AnalyzeMacroCall_Loop(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (IsMacro(Words.OptionMacro))
		{
			return AnalyzeMacroCall_Option(Analysis, MacroCall, ExprCtx, OutNode);
		}
		if (Identifier._Symbol.GetText() == Words.TypeMacro.ToStringView())
		{
			// TODO: `type{..}` in a value, which is the built-in macro where it is called as one (LSA:14738-14741) and that
			// AnalyzeMacroCall_Type analyzes (LSA:20482): with types as values
			return false;
		}
		if (GetDefinitionMacro(Analysis.Context, MacroCall) != EDefinitionMacro::None)
		{
			return AnalyzeDefinitionMacroCall(Analysis, MacroCall, ExprArgs, OutNode);
		}
	}

	// TODO: every other built-in macro, one branch each as AnalyzeMacroCall has them (LSA:20446-20491): AnalyzeIdentifier is
	// not handled of the word of one
	// TODO: ErrSemantic_AmbiguousDefinition, "The pattern binding .. conflicts with an existing definition.", of an arm of
	// `case` (DeclareVariantArmBindings, LSA:17649): with `case`
	// TODO: ErrSemantic_ExpectedDefinition of a member of `let` that is no definition (AnalyzeMacroCall_Let): with `let`

	// A name that is looked up, or that is no identifier: analyze the macro name
	int32 NameNode = -1;
	if (!AnalyzeExpression(Analysis, Name, ExprCtx.WithResultIsCalledAsMacro(Analysis.Context.Execute(BuiltInTableQuery).Get()->EffectSets), NameNode))
	{
		return false;
	}

	// As MaybeFunctionTypes of the name (LSA:23539-23615): a type of types is a type, an error and the unknown type an error
	const TQueryHandle<FType> NameType = Analysis.Tree.Nodes[NameNode].ResultType;
	const VerseInc::EAstNodeType NameNodeType = Analysis.Tree.Nodes[NameNode].GetNodeType();
	const bool bError = NameNodeType == VerseInc::EAstNodeType::Error_ || IsUnknownType(Analysis, NameType);
	const ETypeKind NameKind = bError ? ETypeKind::Unknown : GetNormalType(Analysis, NameType).Get()->Kind;
	if (NameKind == ETypeKind::TypeType)
	{
		// As AssertConstrain(Type, _Program->_typeType) (LSA:23544), which changes nothing but a flow type of the analysis
		if (MentionsSlotType(NameType))
		{
			IQueryContext& Context = Analysis.Context;
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			const TQueryHandle<FType> TypeType =
				Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::None);
			if (Constrain(Relation, NameType, TypeType) != ESubtype::Yes)
			{
				// TODO: a relation that is not handled (TypeRelations.h)
				return false;
			}
		}
		if (!MaybeAppendAttributesNotAllowedError(Analysis, Name))
		{
			return false;
		}
		return AnalyzeTypeMacroCall(Analysis, MacroCall, NameNode, ExprCtx, OutNode);
	}
	// TODO: Identifier_OverloadedFunction, which is taken here as a function is (LSA:20410): AnalyzeIdentifier is not handled
	// of a name that means several functions and is the callee of no call
	if (NameNodeType == VerseInc::EAstNodeType::Identifier_Function)
	{
		// Interpret a macro in the form parametric_type(...){...} as (parametric_type(...)){...}
		if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m2))
		{
			OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
			return true;
		}

		// TODO: the first clause is the argument of a call of the name, whose callee is analyzed already and whose result
		// is the type of the macro (LSA:20418-20444): the instance of a parametric class, `p(int){..}`, and the result of a
		// function with type variables, `Id(c){..}`. With the call of a parametric type and of a callee analyzed already.
		return false;
	}
	if (!bError)
	{
		// A function is no type here, closed or not (LSA:23552-23574)
		if (NameKind != ETypeKind::Function && !IsNoSubtypeOfTypeKind(NameKind))
		{
			// TODO: a type that is a subtype of `type` by the relation, whose types are flow types (LSA:23575-23594): `false`,
			// a type variable
			return false;
		}
		ReportGlitch(Analysis.Glitches, Name, VerseLegacy::EDiagnostic::ErrSemantic_UnrecognizedMacro, "Macro name must be an identifier");
	}
	OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
	return true;
}

// As AnalyzeUnaryArithmetic (LSA:17134-17200)
static bool AnalyzeUnaryArithmetic(FExpressionAnalysis& Analysis, const VerseInc::CExprUnaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode)
{
	check(Arithmetic.Op() == VerseInc::CExprUnaryArithmetic::EOp::Negate);

	const VerseInc::CExpressionBase& Operand = *Arithmetic.Operand();
	if (Operand.GetNodeType() == VerseInc::EAstNodeType::Literal_Number)
	{
		// The negation folds into the literal: no node is of it, and its mapping is removed
		return AnalyzeNumberLiteral(Analysis, static_cast<const VerseInc::CExprNumber&>(Operand), true, OutNode);
	}
	if (Operand.GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		// Two negations fold away: no node is of either, and their mappings are removed
		return AnalyzeExpression(Analysis, *static_cast<const VerseInc::CExprUnaryArithmetic&>(Operand).Operand(), ExprCtx, OutNode);
	}

	return AnalyzeNegation(Analysis, Arithmetic, ExprCtx, OutNode);
}

// As IsUsingMacroCall (LSA:24234-24248): `using` is the one macro that takes an attribute
static bool IsUsingMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	if (Node.GetNodeType() != VerseInc::EAstNodeType::MacroCall)
	{
		return false;
	}
	const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(Node).Name();
	return MacroName.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& static_cast<const VerseInc::CExprIdentifierUnresolved&>(MacroName)._Symbol.GetText() == Analysis.Context.GetQueryData<FExpressionWords>()->UsingMacro.ToStringView();
}

bool MaybeAppendAttributesNotAllowedError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	if (!Node.MayHaveAttributes() && !IsUsingMacroCall(Analysis, Node) && Node.HasAttributes())
	{
		// As MaybeAppendAttributesNotAllowedError (LSA:24251-24258)
		if (!IsMapped(Node))
		{
			// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
			return false;
		}
		AppendAttributesNotAllowedError(Analysis, Node, Node.GetErrorDesc());
	}
	return true;
}

// As AnalyzeExpressionAstImpl (LSA:11561-11745). The switch has a case per node that is analyzed, as its switch has.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
// OutOverloaded: of the callee of a call, what has the functions an identifier means where it means several. Null of any other node.
static bool AnalyzeExpressionImpl(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FExprCtx& ExprCtx, int32& OutNode, const FExprArgs& ExprArgs,
	FOverloadedCallee* OutOverloaded = nullptr)
{
	if (!MaybeAppendAttributesNotAllowedError(Analysis, Node))
	{
		return false;
	}

	// As the guard of _Context._VstNode (LSA:11573)
	TGuardValue<const VerseInc::CExpressionBase*> VstNodeGuard(Analysis.VstNode, IsMapped(Node) ? &Node : Analysis.VstNode);

	// Stays set under a tuple or a named value
	const bool bCouldBeAnalyzingArgument = Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed || Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple;
	TGuardValue<bool> MightBeAnalyzingArgument(Analysis.bIsAnalyzingArgumentsInInvocation, bCouldBeAnalyzingArgument ? Analysis.bIsAnalyzingArgumentsInInvocation : false);

	switch (Node.GetNodeType())
	{
	case VerseInc::EAstNodeType::Literal_Logic:
		// The legacy analyzer leaves one as it is (LSA:11594): it makes them itself, of `true` and `false`. The desugarer
		// makes none, so no root has one.
		checkNoEntry();
		return false;
	case VerseInc::EAstNodeType::Literal_Number:
		return AnalyzeNumberLiteral(Analysis, static_cast<const VerseInc::CExprNumber&>(Node), false, OutNode);
	case VerseInc::EAstNodeType::Literal_Char:
		return AnalyzeCharLiteral(Analysis, static_cast<const VerseInc::CExprChar&>(Node), OutNode);
	case VerseInc::EAstNodeType::Literal_String:
		return AnalyzeStringLiteral(Analysis, static_cast<const VerseInc::CExprString&>(Node), OutNode);
	case VerseInc::EAstNodeType::Literal_Path:
		return AnalyzePathLiteral(Analysis, static_cast<const VerseInc::CExprPath&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::MacroCall:
		return AnalyzeMacroCall(Analysis, static_cast<const VerseInc::CExprMacroCall&>(Node), ExprCtx, ExprArgs, OutNode);
	case VerseInc::EAstNodeType::Invoke_MakeTuple:
		// The tuple stays where it is, with its mapping
		return AnalyzeTupleValue(Analysis, static_cast<const VerseInc::CExprMakeTuple&>(Node).GetSubExprs(), GetSourceId(Analysis, Node), IsMapped(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Flow_CodeBlock:
		return AnalyzeCodeBlock(Analysis, static_cast<const VerseInc::CExprCodeBlock&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_UnaryArithmetic:
		return AnalyzeUnaryArithmetic(Analysis, static_cast<const VerseInc::CExprUnaryArithmetic&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Identifier_Unresolved:
		return OutOverloaded != nullptr
			? AnalyzeCalleeIdentifier(Analysis, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), ExprCtx, ExprArgs, OutNode, *OutOverloaded)
			: AnalyzeIdentifier(Analysis, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), ExprCtx, ExprArgs, OutNode);
	case VerseInc::EAstNodeType::Invoke_Invocation:
		return AnalyzeInvocation(Analysis, static_cast<const VerseInc::CExprInvocation&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_BinaryArithmetic:
		return AnalyzeBinaryArithmetic(Analysis, static_cast<const VerseInc::CExprBinaryArithmetic&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_Comparison:
		return AnalyzeComparison(Analysis, static_cast<const VerseInc::CExprComparison&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_QueryValue:
		return AnalyzeQueryValue(Analysis, static_cast<const VerseInc::CExprQueryValue&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_MakeNamed:
		return AnalyzeMakeNamed(Analysis, static_cast<const VerseInc::CExprMakeNamed&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Definition:
		return AnalyzeDefinition(Analysis, static_cast<const VerseInc::CExprDefinition&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Definition_Var:
		// As AnalyzeVar (LSA:12548-12556): one that is the left side of a definition is analyzed with the definition
		ReportGlitch(Analysis.Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`var` is only supported on the left-hand side of a definition.");
		OutNode = AddError(Analysis, Node);
		return true;
	case VerseInc::EAstNodeType::Invoke_Set:
		return AnalyzeSet(Analysis, static_cast<const VerseInc::CExprSet&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Assignment:
		return AnalyzeAssignment(Analysis, static_cast<const VerseInc::CExprAssignment&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Flow_Return:
		return AnalyzeReturn(Analysis, static_cast<const VerseInc::CExprReturn&>(Node), ExprCtx, ExprArgs, OutNode);
	case VerseInc::EAstNodeType::Invoke_ShortCircuitAnd:
		return AnalyzeBinaryOpLogicalAnd(Analysis, static_cast<const VerseInc::CExprShortCircuitAnd&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_ShortCircuitOr:
		return AnalyzeBinaryOpLogicalOr(Analysis, static_cast<const VerseInc::CExprShortCircuitOr&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_LogicalNot:
		return AnalyzeLogicalNot(Analysis, static_cast<const VerseInc::CExprLogicalNot&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Flow_If:
		return AnalyzeIf(Analysis, static_cast<const VerseInc::CExprIf&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Flow_Break:
		return AnalyzeBreak(Analysis, static_cast<const VerseInc::CExprBreak&>(Node), ExprCtx, OutNode);
	case VerseInc::EAstNodeType::Invoke_MakeRange:
		return AnalyzeMakeRange(Analysis, static_cast<const VerseInc::CExprMakeRange&>(Node), ExprCtx, OutNode);
	default:
		// TODO: every other node, one case each as the switch of AnalyzeExpressionAstImpl has them
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

int32 DecayReference(FExpressionAnalysis& Analysis, int32 Node)
{
	const TQueryHandle<FType> Type = Analysis.Tree.Nodes[Node].ResultType;
	if (IsUnknownType(Analysis, Type))
	{
		return Node;
	}
	const FReferenceType* ReferenceType = GetNormalType(Analysis, Type).Get()->As<FReferenceType>();
	if (ReferenceType == nullptr)
	{
		return Node;
	}
	return Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Invoke_ReferenceToValue, ReferenceType->PositiveValueType, Node);
}

bool AnalyzeExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FExprCtx& ExprCtx, int32& OutNode, const FExprArgs& ExprArgs)
{
	// As AnalyzeExpressionAst (LSA:11542-11559)
	if (!AnalyzeExpressionImpl(Analysis, Node, ExprCtx, OutNode, ExprArgs))
	{
		return false;
	}
	if (!ExprCtx.bInReferenceableContext)
	{
		OutNode = DecayReference(Analysis, OutNode);
	}
	return true;
}

bool AnalyzeCallee(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Callee, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode,
	FOverloadedCallee& OutOverloaded)
{
	// As AnalyzeExpressionAst (LSA:11542-11559). A callee that means several functions has no node to read.
	OutNode = -1;
	if (!AnalyzeExpressionImpl(Analysis, Callee, ExprCtx, OutNode, ExprArgs, &OutOverloaded))
	{
		return false;
	}
	if (OutNode != -1 && !ExprCtx.bInReferenceableContext)
	{
		OutNode = DecayReference(Analysis, OutNode);
	}
	return true;
}

// Whether ApplyTypeToType changes nothing of Type, as SemanticTypeUtils::Transform goes into a type
// (LegacySemanticTypes.cpp:1240-1359): of a flow type into its child. bInTypeType: Type is in a type type, where `void`
// becomes `true` (AsIdentityType, LSA:23924-23950). VisitedTypes: the normal types it is in, none of which is gone into again.
static bool HasNoTypeToApplyTo(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type, TArray<TQueryHandle<FType>, TInlineAllocator<8>>& VisitedTypes, bool bInTypeType = false)
{
	const TQueryHandle<FType> NormalTypeHandle = GetNormalTypeOrVariable(Relation, Type);
	if (VisitedTypes.Contains(NormalTypeHandle))
	{
		return true;
	}
	VisitedTypes.Push(NormalTypeHandle);
	ON_SCOPE_EXIT { VisitedTypes.Pop(); };
	const auto HasNone = [&Relation, &VisitedTypes](const TQueryHandle<FType>& Part, bool bPartInTypeType) { return HasNoTypeToApplyTo(Relation, Part, VisitedTypes, bPartInTypeType); };

	const FType& NormalType = *NormalTypeHandle.Get();
	switch (NormalType.Kind)
	{
	case ETypeKind::Array:
		return HasNone(NormalType.As<FArrayType>()->InnerType, bInTypeType);
	case ETypeKind::Generator:
		return HasNone(NormalType.As<FGeneratorType>()->InnerType, bInTypeType);
	case ETypeKind::Option:
		return HasNone(NormalType.As<FOptionType>()->ValueType, bInTypeType);
	case ETypeKind::Named:
		return HasNone(NormalType.As<FNamedType>()->ValueType, bInTypeType);
	case ETypeKind::Map:
		return HasNone(NormalType.As<FMapType>()->KeyType, bInTypeType) && HasNone(NormalType.As<FMapType>()->ValueType, bInTypeType);
	case ETypeKind::Tuple:
		for (const TQueryHandle<FType>& Element : NormalType.As<FTupleType>()->Elements)
		{
			if (!HasNone(Element, bInTypeType))
			{
				return false;
			}
		}
		return true;
	case ETypeKind::TypeType:
		// The two types of a type type are made identity types (LSA:23982-23998).
		// TODO: a type type in a type type, which Transform goes into: types as values
		return !bInTypeType && HasNone(NormalType.As<FTypeType>()->NegativeType, true) && HasNone(NormalType.As<FTypeType>()->PositiveType, true);
	case ETypeKind::Void:
		// TODO: `void` in a type type becomes `true` (TypeAppliedToVoidIsTrue, LSA:23937-23945): types as values
		return !bInTypeType;
	case ETypeKind::Function:
		// As TransformFunction (LegacySemanticTypes.cpp:1185-1211)
		return HasNone(NormalType.As<FFunctionType>()->ParamsType, bInTypeType) && HasNone(NormalType.As<FFunctionType>()->ReturnType, bInTypeType);
	case ETypeKind::Pointer:
		// As TransformInvariant (LegacySemanticTypes.cpp:1266-1291)
		return HasNone(NormalType.As<FPointerType>()->NegativeValueType, bInTypeType) && HasNone(NormalType.As<FPointerType>()->PositiveValueType, bInTypeType);
	case ETypeKind::Reference:
		return HasNone(NormalType.As<FReferenceType>()->NegativeValueType, bInTypeType) && HasNone(NormalType.As<FReferenceType>()->PositiveValueType, bInTypeType);
	case ETypeKind::Comparable:
	case ETypeKind::Object:
	case ETypeKind::Persistable:
	case ETypeKind::Class:
	case ETypeKind::Unknown:
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Any:
	case ETypeKind::Logic:
	case ETypeKind::Int:
	case ETypeKind::Rational:
	case ETypeKind::Float:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
	case ETypeKind::Union:
	case ETypeKind::Variable:
		// Transform leaves each as it is
		return true;
	case ETypeKind::Slot:
		// TODO: a flow type that is of no slot of the analysis, whose child Transform goes into (CFlowType::GetNormalType,
		// LegacySemanticTypes.cpp:1240-1359): no analysis makes one
		return false;
	case ETypeKind::Alias:
		// No normal type is one
		break;
	}
	checkNoEntry();
	return false;
}

// As ApplyTypeToType (LSA:23952-24000): Type as the argument of a type that is applied to it. False if not handled.
static bool ApplyTypeToType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, TQueryHandle<FType>& OutType)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	TArray<TQueryHandle<FType>, TInlineAllocator<8>> VisitedTypes;
	if (HasNoTypeToApplyTo(Relation, Type, VisitedTypes))
	{
		OutType = Type;
		return true;
	}

	// TODO: a type with a type type in it whose `void` becomes `true` (AsIdentityType, LSA:23924-23950): types as values
	return false;
}

const VerseInc::CExpressionBase* FindMappedNode(const FExpressionAnalysis& Analysis, int32 Node)
{
	if (!Analysis.Tree.Nodes[Node].bMapped)
	{
		return Analysis.VstNode;
	}
	return Analysis.Tree.FindVstNode(Node) == nullptr ? Analysis.Tree.GetSource(Node) : nullptr;
}

// As ConstrainExpressionToType and ConstrainTypeToType (LSA:24002-24059). False if not handled.
bool ConstrainExpressionToType(FExpressionAnalysis& Analysis, int32 Expression, const TQueryHandle<FType>& NegativeType, VerseLegacy::EDiagnostic TypeError, const char* TypeDescription,
	const char* ExpressionDescription)
{
	IQueryContext& Context = Analysis.Context;
	const FAnalyzedNode& Node = Analysis.Tree.Nodes[Expression];

	if (IsUnknownType(Analysis, Node.ResultType))
	{
		// An error, whose type is the unknown type, or a tuple of one: nothing is reported of it (IsUnknownType, LSA:24044)
		return true;
	}
	if (GetNormalType(Analysis, NegativeType).Get()->Kind == ETypeKind::Unknown)
	{
		// The unknown type takes the type as a suggestion, which nothing reads (LSA:24036-24040): nothing is constrained
		return true;
	}

	TQueryHandle<FType> LeftType;
	if (!ApplyTypeToType(Analysis, Node.ResultType, LeftType))
	{
		return false;
	}

	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	switch (Constrain(Relation, LeftType, NegativeType))
	{
	case ESubtype::Yes:
		return true;
	case ESubtype::No:
	{
		// The code of a flow type is its child's, as the failed relation left it
		const TQueryHandle<FType> PrintedNegativeType = GetPrintedType(Analysis, NegativeType);
		const TQueryHandle<FType> PrintedLeftType = GetPrintedType(Analysis, LeftType);
		if (PrintedNegativeType.IsNullOrEmpty() || PrintedLeftType.IsNullOrEmpty())
		{
			// TODO: the code of a type with the type of a class identifier in it: with what a class satisfies in AsCode
			return false;
		}

		if (IsUnknownType(Analysis, NegativeType))
		{
			// Nothing is reported where the right type has the unknown type in it (IsUnknownType, LSA:24044-24045)
			return true;
		}
		const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, Expression);
		if (GlitchNode == nullptr)
		{
			// TODO: the glitch of an expression mapped to a Vst node no desugared node has, and of one with no mapping where nothing around has one (LSA:24017)
			return false;
		}

		// As QualifyIfUnqualifiedAreEqual (LSA:23907-23916)
		uLang::CUTF8String Expected = AsCode(Context, *PrintedNegativeType.Get());
		uLang::CUTF8String Given = AsCode(Context, *PrintedLeftType.Get());
		if (Expected == Given)
		{
			Expected = AsCode(Context, *PrintedNegativeType.Get(), ETypeStringFlag::Qualified);
			Given = AsCode(Context, *PrintedLeftType.Get(), ETypeStringFlag::Qualified);
		}
		ReportGlitch(Analysis.Glitches, *GlitchNode, TypeError,
			uLang::CUTF8String("%s a value of type %s, but %s is an incompatible value of type %s.%s", TypeDescription, Expected.AsCString(), ExpressionDescription, Given.AsCString(),
				GetNormalType(Analysis, NegativeType).Get()->Kind == ETypeKind::Option ? " Did you mean `option`?" : ""));
		return true;
	}
	case ESubtype::NotHandled:
	default:
		return false;
	}
}

bool ApplyTypeToExpression(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, int32 Expression, VerseLegacy::EDiagnostic TypeError,
	const char* TypeDescription, const char* ExpressionDescription, int32& OutNode)
{
	// As ApplyTypeToExpression (LSA:24084-24106)
	if (!ConstrainExpressionToType(Analysis, Expression, NegativeType, TypeError, TypeDescription, ExpressionDescription))
	{
		return false;
	}

	// The node has no mapping, and no type is written for it
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::SAstNodeId Source = Tree.Nodes[Expression].Source;
	OutNode = Tree.AddInvokeType(Source, false, PositiveType, FAnalyzedInvokeType{NegativeType, false, -1, Expression});
	return true;
}

int32 AddNewPointer(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& PointerType, int32 Value)
{
	// The node has no mapping.
	// TODO: _LiveScope, the capture scope of a `live` value (LSA:21955-21961): scopes of locals
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::SAstNodeId Source = Tree.Nodes[Value].Source;
	return Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_NewPointer, Source, false, PointerType, MakeArrayView(&Value, 1));
}
