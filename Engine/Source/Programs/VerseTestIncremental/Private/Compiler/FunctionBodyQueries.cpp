// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/FunctionBodyQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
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
static constexpr uint32 GFunctionBodyQueryVersion = 10;

static void RegisterFunctionBodyQueries(IQuerySession& Session)
{
	AddExpressionAnalysis(Session.RegisterQuery(&FunctionBodyQuery, "FunctionBodyQuery")
		.AddVersion(GFunctionBodyQueryVersion));
}
static const FQueryRegistrar GFunctionBodyQueriesRegistrar(&RegisterFunctionBodyQueries);

// As BodyExprCtx of the body task (LSA:10311-10317): the context the function is a member in, with what the function
// says of its body. OutSelf: as _Context._Self. False if not handled.
static bool MakeBodyExprCtx(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Declaration, const FFunctionType& NegativeType, FExprCtx& OutExprCtx,
	TQueryHandle<FDefinition>& OutSelf)
{
	FExprCtx ExprCtx;
	if (!GetMemberContext(Context, Project, Declaration.Scope, ExprCtx, OutSelf))
	{
		return false;
	}

	// The effects of the signature
	FAllowedEffects BodyAllowedEffects(NegativeType.Effects);
	if (!NegativeType.Effects[EVerseEffect::Decides])
	{
		BodyAllowedEffects.DecidesContext = EDecidesContext::DecidesForbiddenByFunction;
	}
	ExprCtx.ReturnContext &= ~EReturnContext::ReturnIsDisallowedInTypePosition;
	OutExprCtx = ExprCtx.WithResultIsReturned(NegativeType.ReturnType).With(BodyAllowedEffects);
	return true;
}

// The right side of the Vst definition that Definition is mapped to: the clause of the body. Null if it is mapped to none.
static SVstNodeRef GetRightVstNode(const VerseInc::CExprDefinition& Definition)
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
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		// TODO: a function whose signature is not handled. One whose signature is an error has a body all the same,
		// analyzed with the types the error left the function.
		return false;
	}
	if (!DefinitionNode.ValueDomain())
	{
		// TODO: a function with no return type. Its return types are flow types the type of the body flows into, its body
		// task is run by the first use of the function (SetDefinitionTask, LSA:10348-10367), a body that is no type is
		// ErrSemantic_InvalidReturnType (LSA:9757-9778), and the body of a constructor is ValidateConstructorFunctionBody's:
		// with parametric types and constructors
		return false;
	}

	const FFunctionType& NegativeType = *Signature.NegativeType.Get();
	const FFunctionType& PositiveType = *Signature.PositiveType.Get();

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

	FExprCtx BodyExprCtx;
	if (!MakeBodyExprCtx(Context, Project, Declaration, NegativeType, BodyExprCtx, Analysis.Self))
	{
		return false;
	}

	// As BodyExprArgs (LSA:10318-10322): the body is the value of the function's definition
	FMacroCallDefinitionContext BodyMacroCallDefinitionContext;
	BodyMacroCallDefinitionContext.bIsExplicitlyTypedFunctionBody = DefinitionNode.ValueDomain().IsValid();
	FExprArgs BodyExprArgs;
	BodyExprArgs.MacroCallDefinitionContext = &BodyMacroCallDefinitionContext;
	CollectLocals(Analysis, DefinitionNode);
	int32 BodyNode = -1;
	if (!AnalyzeExpression(Analysis, *DefinitionNode.Value(), BodyExprCtx, BodyNode, BodyExprArgs) || !CheckLocals(Analysis))
	{
		return false;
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
		if (!ApplyTypeToExpression(Analysis, NegativeType.ReturnType, PositiveType.ReturnType, BodyNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleReturnValue, "This function returns",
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
