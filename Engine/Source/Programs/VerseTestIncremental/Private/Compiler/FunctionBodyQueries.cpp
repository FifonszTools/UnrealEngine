// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/FunctionBodyQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/RecursiveTypeAnalysis.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the context is that of the members of the function's scope, with the effects of the signature allowed, and has Self.
//     The body of a function with an error of its definition that is no part of the body task is analyzed. A function
//     with no body is NoBody.
// 3 - the context has the function, and says that the function forbade `decides` where its signature has none
// 4 - the root is said to be the body of the function. A body with no return type that is a `class`, `struct`, `interface`,
//     `enum`, `union` or `module` macro that defines nothing there is analyzed: it is an error.
// 5 - no type of the tree names a flow type of the analysis: each is the type with the child of the flow type
// 6 - the code of the body that no path reaches is reported, and the root of a body that returns on every path is the body
//     itself: the return type is not applied to it
// 10 - the body of a function with type variables is analyzed: the analysis has what the signature made of the function's
//      parameters and type variables
// 11 - the body of a function with no return type that is no class is analyzed, a method's too: one that is no type is reported
// 12 - the body of a constructor function is analyzed and held against the function's return types
// 13 - a body with no return type that uses a function written in it is analyzed
// 14 - in the body of a function with no return type and no parameter a use of the function is of its type, whose return
//      type the body flows into: a type that is made of itself is reported
// 15 - a body with no return type that has an `if`, an `X^`, a `for`, a `first` or a `case`, or a use of a local, is
//      analyzed
// 16 - a function whose name with its parameters is too long for a symbol is an error
// 17 - the body of a constructor function that is the archetype of an instance of a parametric class is analyzed
static constexpr uint32 GFunctionBodyQueryVersion = 17;

static void RegisterFunctionBodyQueries(IQuerySession& Session)
{
	AddExpressionAnalysis(Session.RegisterQuery(&FunctionBodyQuery, "FunctionBodyQuery")
		.AddVersion(GFunctionBodyQueryVersion));
}
static const FQueryRegistrar GFunctionBodyQueriesRegistrar(&RegisterFunctionBodyQueries);

// As BodyExprCtx of the body task (LSA:10311-10317): the context the function is a member in, with what the function
// says of its body, its effects and its negative return type. False if not handled.
static bool MakeBodyExprCtx(FExpressionAnalysis& Analysis, const FDefinition& Declaration, const FEffectSet& Effects, const TQueryHandle<FType>& NegativeReturnType, FExprCtx& OutExprCtx)
{
	FExprCtx ExprCtx;
	if (!GetMemberContext(Analysis.Context, Analysis.Project, Declaration.Scope, ExprCtx, Analysis.Self))
	{
		return false;
	}

	// The effects of the signature
	FAllowedEffects BodyAllowedEffects(Effects);
	if (!Effects[EVerseEffect::Decides])
	{
		BodyAllowedEffects.DecidesContext = EDecidesContext::DecidesForbiddenByFunction;
	}
	ExprCtx.ReturnContext &= ~EReturnContext::ReturnIsDisallowedInTypePosition;
	OutExprCtx = ExprCtx.WithResultIsReturned(NegativeReturnType, GetNormalType(Analysis, NegativeReturnType).Get()->Kind).With(BodyAllowedEffects);
	return true;
}

SVstNodeRef GetRightVstNode(const VerseInc::CExprDefinition& Definition)
{
	namespace Vst = VerseLegacy::Verse::Vst;

	const SVstNodeRef& DefinitionVst = Definition.GetMappedVstNode();
	const Vst::Node* VstNode = DefinitionVst.Get();
	if (VstNode == nullptr || !VstNode->IsA<Vst::Definition>())
	{
		return SVstNodeRef();
	}
	return SVstNodeRef{DefinitionVst.Member, DefinitionVst.Member.Get()->Vst.GetId(*VstNode->As<Vst::Definition>().GetOperandRight())};
}

// As the body task of a function with no return type whose body is MacroCall, a macro that defines a type or a module
// (GetDefinitionMacro). The macro reads nothing of the signature, and where it defines nothing there the body is its error,
// of which ValidateFunctionBody reports nothing (LSA:9756-9777). False if not handled: where it defines.
static bool AnalyzeDefinitionMacroBody(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition,
	const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprMacroCall& MacroCall, FAnalyzedExpression& Tree, FGlitchList& Glitches)
{
	const FDefinition& Declaration = *Definition.Get();

	const VerseInc::CExprIdentifierUnresolved* FunctionName = GetDefinedName(DefinitionNode);
	if (FunctionName == nullptr || IsMarkedAsConstructor(Context, *FunctionName))
	{
		// TODO: ErrSemantic_ConstructorFunctionBody of the body of a constructor (ValidateConstructorFunctionBody, LSA:9655-9702),
		// which reads the return type of the signature
		return false;
	}

	const TQueryHandle<FScope> FunctionScope = GetFunctionScope(Context, Declaration.Node, Declaration.Scope);
	Tree.Member = Declaration.Node.Member;
	FExpressionAnalysis Analysis{Context, Project, Declaration.Node, FunctionScope, GetUploadedAtFNVersion(*FunctionScope.Get()), {}, Tree, Glitches};
	Analysis.Function = Definition;

	// _Context._Self alone is read of the context the function is a member in
	FExprCtx MemberExprCtx;
	if (!GetMemberContext(Context, Project, Declaration.Scope, MemberExprCtx, Analysis.Self))
	{
		return false;
	}

	// As BodyExprArgs (LSA:10318-10322): the body is the value of the function's definition
	FMacroCallDefinitionContext BodyMacroCallDefinitionContext;
	BodyMacroCallDefinitionContext.bIsExplicitlyTypedFunctionBody = DefinitionNode.ValueDomain().IsValid();
	FExprArgs BodyExprArgs;
	BodyExprArgs.MacroCallDefinitionContext = &BodyMacroCallDefinitionContext;
	int32 BodyNode = -1;
	if (!MaybeAppendAttributesNotAllowedError(Analysis, MacroCall) || !AnalyzeDefinitionMacroCall(Analysis, MacroCall, BodyExprArgs, BodyNode))
	{
		return false;
	}

	Tree.Root = BodyNode;
	return ReplaceFlowTypes(Analysis);
}

// As ValidateConstructorFunctionBody (LSA:9655-9702), of BodyNode, the analyzed body of a function marked `constructor`
// whose node is DefinitionNode, with the function's two return types. False if not handled.
static bool ValidateConstructorFunctionBody(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, int32 BodyNode, const TQueryHandle<FType>& NegativeReturnType,
	const TQueryHandle<FType>& PositiveReturnType)
{
	IQueryContext& Context = Analysis.Context;
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::CExpressionBase& Value = *DefinitionNode.Value();
	if (IsExternalPackage(*Analysis.Scope.Get()))
	{
		if (Tree.Nodes[BodyNode].GetNodeType() != VerseInc::EAstNodeType::External)
		{
			ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedExternal);
		}
	}
	else if (Tree.Nodes[BodyNode].GetNodeType() == VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation)
	{
		// A constructor is of a class known statically, which a dynamic instantiation is not
		if (Tree.GetArchetypeInstantiation(BodyNode).bIsDynamicConcreteType)
		{
			ReportGlitch(Analysis.Glitches, Value, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
				"A constructor function must instantiate a class known at compile time.  The class of a `concrete_subtype` is looked up at runtime.");
		}
		const TQueryHandle<FType> ResultType = GetNormalType(Analysis, Tree.Nodes[BodyNode].ResultType);
		if (const FClassType* ResultClass = ResultType.Get()->As<FClassType>())
		{
			// Of an instance of a parametric class the return types are the instance of the arguments as written. The legacy
			// compiler's hold the flow types of the call of the class, which a use of what the constructor returns flows into.
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			const TQueryHandle<FType> NegativeClass = Context.Execute(ClassTypeQuery, ResultClass->Definition, true, FTypeVariableSubstitutionList{ResultClass->TypeVariableSubstitutions});
			const ESubtype Negative = Constrain(Relation, PositiveReturnType, NegativeClass);
			const ESubtype Positive = Negative == ESubtype::Yes ? Constrain(Relation, ResultType, NegativeReturnType) : ESubtype::Yes;
			if (Negative == ESubtype::NotHandled || Positive == ESubtype::NotHandled)
			{
				return false;
			}
			if (Negative == ESubtype::No || Positive == ESubtype::No)
			{
				ReportGlitch(Analysis.Glitches, Value, VerseLegacy::EDiagnostic::ErrSemantic_ConstructorFunctionBodyResultType);
			}
		}
	}
	else
	{
		ReportGlitch(Analysis.Glitches, Value, VerseLegacy::EDiagnostic::ErrSemantic_ConstructorFunctionBody);
	}

	if (const FClassType* ReturnClass = GetNormalType(Analysis, PositiveReturnType).Get()->As<FClassType>())
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (ReturnClass->Definition.Declaration.Identity.IsZero() || GetClassMacroCall(Context, *ReturnClass->Definition.Declaration.Get(), ClassKind) == nullptr)
		{
			// TODO: a built-in class
			return false;
		}
		if (ClassKind == EClassDefinitionKind::Struct)
		{
			ReportGlitch(Analysis.Glitches, Value, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Struct constructor functions are not yet implemented.");
		}
	}
	return true;
}

// The body of Definition, whose node is DefinitionNode and has a value, into Tree. False if not handled: Tree and Glitches
// are then no answer.
static bool AnalyzeBody(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const VerseInc::CExprDefinition& DefinitionNode,
	FAnalyzedExpression& Tree, FGlitchList& Glitches)
{
	const FDefinition& Declaration = *Definition.Get();

	if (!DefinitionNode.ValueDomain() && DefinitionNode.Value()->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
	{
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(*DefinitionNode.Value());
		if (GetDefinitionMacro(Context, MacroCall) != EDefinitionMacro::None)
		{
			return AnalyzeDefinitionMacroBody(Context, Project, Definition, DefinitionNode, MacroCall, Tree, Glitches);
		}
	}

	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
	const bool bNoReturnType = !DefinitionNode.ValueDomain() && Signature.HasParams();
	if (!Signature.HasParams())
	{
		// TODO: a function whose signature is not handled. One whose signature is an error has a body all the same,
		// analyzed with the types the error left the function.
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved* FunctionName = GetDefinedName(DefinitionNode);
	const bool bMarkedAsConstructor = FunctionName != nullptr && IsMarkedAsConstructor(Context, *FunctionName);

	// The parameters and type variables the signature made are the definitions of the function's scope (LSA:8903, 9469-9546)
	FFunctionState ClassFunction;
	FFunctionState FunctionState;
	FTypeExpressionScope SignatureScope;
	if (!GetMemberScope(Context, Project, Declaration.Scope, Declaration.Node, ClassFunction, SignatureScope) || !MakeBodyFunctionState(Context, Project, Definition, FunctionState))
	{
		return false;
	}
	FunctionState.Enclosing = SignatureScope.Function;

	// TODO: the errors of a function definition that are no part of its body task, which no query reports yet: the tree of
	// the body stands beside each. On the definition 3532, 3523, 3603, 3568, 3596, 3642, 3674, 3594, 3543 and 3514; of its
	// effects 3565 of `varies`, 3506 of an effect that is unknown, and 3553, 3593 and 3596 of an attribute where an effect
	// goes; of its signature 3502, 3629 and 3625 of the default of a parameter. With the glitches of a function definition.
	// A native function with a body (3597) and `converges` on one that is not native (3565) are
	// FunctionDefinitionValidationQuery's.

	// As the guards of the body task: _Context._Function is the function, and _Context._Scope is it too, whose definitions
	// its parameters are
	const TQueryHandle<FScope> FunctionScope = GetFunctionScope(Context, Declaration.Node, Declaration.Scope);
	Tree.Member = Declaration.Node.Member;
	FExpressionAnalysis Analysis{Context, Project, Declaration.Node, FunctionScope, GetUploadedAtFNVersion(*FunctionScope.Get()), {}, Tree, Glitches};
	Analysis.Function = Definition;
	Analysis.FunctionState = &FunctionState;
	Analysis.bReadByNoLink = !bNoReturnType;

	// The return types of the signature: of a function with no return type two flow types of this analysis (LSA:10062-10070)
	TQueryHandle<FType> NegativeReturnType;
	TQueryHandle<FType> PositiveReturnType;
	int32 FirstReturnSlot = INDEX_NONE;
	if (bNoReturnType)
	{
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		FirstReturnSlot = Relation.FlowSlots->Slots.Num();
		NegativeReturnType = CreateFlowType(Relation, ETypePolarity::Negative);
		PositiveReturnType = CreateFlowType(Relation, ETypePolarity::Positive);
		AddFlowEdges(Relation, NegativeReturnType, PositiveReturnType);
		if (!bMarkedAsConstructor && Signature.Params.IsEmpty() && FunctionState.TypeVariables.IsEmpty() && !DefinitionNode.Element()->HasAttributes())
		{
			// As the types of the function (LSA:10108-10120), which a use of the function in its own body has
			// TODO: of a function with parameters, and of one with attributes where its parameters are, `closed` too
			const TQueryHandle<FType> ParamsType = GetOrCreateParamType(Context, FTypeList());
			FunctionState.NegativeType = Context.Execute(FunctionTypeQuery, ParamsType, NegativeReturnType, Signature.Effects, FTypeVariableList(), false, false);
			FunctionState.PositiveType = Context.Execute(FunctionTypeQuery, ParamsType, PositiveReturnType, Signature.Effects, FTypeVariableList(), false, false);
		}
	}
	else
	{
		NegativeReturnType = Signature.NegativeType.Get()->ReturnType;
		PositiveReturnType = Signature.PositiveType.Get()->ReturnType;
	}

	FExprCtx BodyExprCtx;
	if (!MakeBodyExprCtx(Analysis, Declaration, Signature.Effects, NegativeReturnType, BodyExprCtx))
	{
		return false;
	}

	// As BodyExprArgs (LSA:10318-10322): the body is the value of the function's definition
	FMacroCallDefinitionContext BodyMacroCallDefinitionContext;
	BodyMacroCallDefinitionContext.Name = GetFunctionBodyMacroName(Declaration.Name, Signature.Params);
	if (IsTooLongSymbol(BodyMacroCallDefinitionContext.Name))
	{
		// As VerifyAddSymbol of GetFunctionBodyMacroName (LSA:9652). The name is not cut to what a symbol holds.
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_TooLongIdentifier);
	}
	BodyMacroCallDefinitionContext.bIsExplicitlyTypedFunctionBody = DefinitionNode.ValueDomain().IsValid();
	FExprArgs BodyExprArgs;
	BodyExprArgs.MacroCallDefinitionContext = &BodyMacroCallDefinitionContext;
	CollectLocals(Analysis, DefinitionNode);

	// The body of a function with no return type that is no constructor (LSA:10355)
	Analysis.bFormsNotImplemented = bNoReturnType && !bMarkedAsConstructor;
	int32 BodyNode = -1;
	if (!AnalyzeExpression(Analysis, *DefinitionNode.Value(), BodyExprCtx, BodyNode, BodyExprArgs) || !CheckLocals(Analysis))
	{
		return false;
	}

	if (bMarkedAsConstructor)
	{
		if (!ValidateConstructorFunctionBody(Analysis, DefinitionNode, BodyNode, NegativeReturnType, PositiveReturnType))
		{
			return false;
		}
		Tree.Root = BodyNode;
		return ReplaceFlowTypes(Analysis);
	}

	if (bNoReturnType)
	{
		// As ValidateFunctionBody of a function with no return type (LSA:9757-9778)
		FConditionalSkipFlags SkipFlags;
		if (!ValidateControlFlow(Analysis, BodyNode, SkipFlags)
			|| !ConstrainExpressionToType(Analysis, BodyNode, NegativeReturnType, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleReturnValue, "This function returns", "the function body's result"))
		{
			return false;
		}

		// Only a function that evaluates to a type may leave out its return type: a parametric type. A body with no type
		// ends in an error: it is of the unknown type (CExprCodeBlock::GetResultType), of which nothing is reported.
		const bool bUnknown = IsUnknownType(Analysis, Tree.Nodes[BodyNode].ResultType);
		FTypeTypes BodyTypes;
		if (!bUnknown && !MaybeFunctionTypes(Analysis, BodyNode, BodyTypes))
		{
			return false;
		}
		if (!bUnknown && BodyTypes.Tag != ETypeTypesTag::Type && BodyTypes.Tag != ETypeTypesTag::Error)
		{
			// On the definee, as GetDefineeAst
			ReportGlitch(Glitches, *DefinitionNode.Element(), VerseLegacy::EDiagnostic::ErrSemantic_InvalidReturnType, "Missing return type for function.");
		}
		if (!FunctionState.NegativeType.Identity.IsZero())
		{
			// As the task of the definition, once the body is analyzed (LSA:10355-10366)
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			bool bRecursive = false;
			if (!IsRecursiveType(Relation, TQueryHandle<FType>(FunctionState.NegativeType), bRecursive)
				|| (!bRecursive && !IsRecursiveType(Relation, TQueryHandle<FType>(FunctionState.PositiveType), bRecursive)))
			{
				return false;
			}
			if (bRecursive)
			{
				ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Recursive types are not yet implemented.");

				// No type of the tree is made of itself: the return types end as the unknown type, which a use of the
				// function outside its body has of them (Instantiate, LSA:23862-23873)
				const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
				Relation.FlowSlots->Slots[FirstReturnSlot].Child = UnknownType;
				Relation.FlowSlots->Slots[FirstReturnSlot + 1].Child = UnknownType;
			}
		}
		Tree.Root = BodyNode;
		return ReplaceFlowTypes(Analysis);
	}

	// As ValidateFunctionBody (LSA:9704-9779), of a function with a return type
	if (IsExternalPackage(*FunctionScope.Get()))
	{
		// If this package is external the function body must be a single external{} macro: no type is applied to it
		if (Tree.Nodes[BodyNode].GetNodeType() != VerseInc::EAstNodeType::External)
		{
			ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedExternal);
		}
		Tree.Root = BodyNode;
		return ReplaceFlowTypes(Analysis);
	}

	// Validate control flow before inserting possibly unreachable functor applications for the implicit return
	FConditionalSkipFlags SkipFlags;
	if (!ValidateControlFlow(Analysis, BodyNode, SkipFlags))
	{
		return false;
	}

	// If the body returns unconditionally its type is ignored, and no type is applied to it
	if (SkipFlags.Unconditional != ESkipFlags::Return)
	{
		// Validate the body's result against the return type
		if (!ApplyTypeToExpression(Analysis, NegativeReturnType, PositiveReturnType, BodyNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleReturnValue, "This function returns",
				"the function body's result", BodyNode))
		{
			return false;
		}

		// The right side of the definition is the clause for block bodies; a bare expression otherwise
		const SVstNodeRef RightVstNode = GetRightVstNode(DefinitionNode);
		if (!RightVstNode.Member.IsNullOrEmpty())
		{
			Tree.SetMappedVstNode(BodyNode, RightVstNode);
		}
	}

	Tree.Root = BodyNode;
	return ReplaceFlowTypes(Analysis);
}

// As the body task of AnalyzeFunctionDefinition of the legacy analyzer, ProcessFunctionBody (LSA:10306-10339)
void FunctionBodyQuery(IQueryContext& Context, TOutputHandle<FFunctionBody> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(Declaration.Kind == EDeclarationKind::Function);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);

	FFunctionBody Result;
	FGlitchList Glitches;
	if (!DefinitionNode.Value())
	{
		// No body task is queued (LSA:10302). What is reported of a function with no body is of its definition, which
		// FunctionDefinitionValidationQuery reports: 3598 of a function of a module that is not native (LSA:10232-10237),
		// 3673 of a final function (LSA:10370-10384).
		Result.Kind = EFunctionBodyKind::NoBody;
	}
	else if (AnalyzeBody(Context, Project, Definition, DefinitionNode, Result.Body, Glitches))
	{
		Result.Kind = EFunctionBodyKind::Analyzed;
	}
	else
	{
		DiscardRoot(Result.Body, Glitches);
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
