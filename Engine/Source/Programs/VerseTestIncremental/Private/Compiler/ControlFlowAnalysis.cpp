// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ControlFlowAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AstSerializer.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAttributeAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LocalQualifierAnalysis.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As ValidateReturnContext (LSA:12002-12046)
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static void ValidateReturnContext(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& AstNode)
{
	const FSkipContext& Returnable = VerseLegacy::VerseFN::UploadedAtFNVersion::RejectReturnFromLoopInUnbreakable(Analysis.UploadedAtFNVersion) ? Analysis.Returnable : Analysis.Breakable;

	// Invalid uses of return with specific error messages:
	// `defer`, an archetype, `spawn`, `branch`, `when`, `upon`, `set live` and a live definition set the context, and `loop`
	// what a `break` reads.
	if (!Returnable.bSet)
	{
		return;
	}
	switch (Returnable.NodeType)
	{
	case VerseInc::EAstNodeType::Flow_Defer:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfDefer);
		break;
	case VerseInc::EAstNodeType::Concurrent_Spawn:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfSpawn);
		break;
	case VerseInc::EAstNodeType::Concurrent_Branch:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfBranch);
		break;
	case VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfArchetype);
		break;
	case VerseInc::EAstNodeType::Concurrent_When:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfWhen);
		break;
	case VerseInc::EAstNodeType::Concurrent_Upon:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfUpon);
		break;
	case VerseInc::EAstNodeType::Assignment:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfSetLive);
		break;
	case VerseInc::EAstNodeType::Definition_Data:
		ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfVarLive);
		break;
	default:
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

bool IsScriptBody(const TQueryHandle<FDefinition>& Function)
{
	// Of the definitions of a script snippet its function's alone is mapped to the parameter clause (DesugarScriptSnippet)
	const SVstNodeRef& VstNode = Function.Get()->Node.Get()->GetMappedVstNode();
	if (VstNode.Member.IsNullOrEmpty())
	{
		return false;
	}
	const VerseLegacy::Verse::Vst::Snippet& Snippet = *VstNode.Member.Get()->Vst.Root;
	return Snippet._bScript && !Snippet.GetChildren().IsEmpty() && VstNode.Get() == Snippet.GetChildren()[0].Get();
}

// Whether Target is at or under Node, and under the value of no definition
static bool FindOutsideValues(const VerseInc::CAstNode& Node, const VerseInc::CAstNode& Target)
{
	if (&Node == &Target)
	{
		return true;
	}
	const VerseInc::CAstNode* Value = Node.GetNodeType() == VerseInc::EAstNodeType::Definition ? static_cast<const VerseInc::CExprDefinition&>(Node).Value().Get() : nullptr;
	bool bFound = false;
	Node.VisitChildrenLambda([&bFound, &Target, Value](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bFound = bFound || (&Child != Value && FindOutsideValues(Child, Target));
	});
	return bFound;
}

bool IsInSignature(const TQueryHandle<FDefinition>& Function, const VerseInc::CExprReturn& Return)
{
	const VerseInc::CExpressionBase* Node = Function.Get()->Node.Get();
	if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return false;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Node);
	return (Definition.Element() && FindOutsideValues(*Definition.Element(), Return)) || (Definition.ValueDomain() && FindOutsideValues(*Definition.ValueDomain(), Return));
}

bool AnalyzeReturn(FExpressionAnalysis& Analysis, const VerseInc::CExprReturn& Return, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (Analysis.Function.IsNullOrEmpty())
	{
		ReportGlitch(Analysis.Glitches, Return, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedIdentifier, "`return` may only be used in a routine.");
		OutNode = AddError(Analysis, Return);
		return true;
	}

	if (IsScriptBody(Analysis.Function))
	{
		ReportGlitch(Analysis.Glitches, Return, VerseLegacy::EDiagnostic::ErrSemantic_ReturnAtScriptTopLevel);
		OutNode = AddError(Analysis, Return);
		return true;
	}

	// The function has no type where its signature is analyzed
	if (IsInSignature(Analysis.Function, Return))
	{
		ReportGlitch(Analysis.Glitches, Return, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedIdentifier, "`return` may only be used in the body of a routine.");
		OutNode = AddError(Analysis, Return);
		return true;
	}

	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Analysis.Project, Analysis.Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		// The owner of the root analyzes no body of such a function
		return false;
	}
	const TQueryHandle<FType> NegativeReturnType = Signature.NegativeType.Get()->ReturnType;
	const bool bExpectedReturnTypeIsVoid = GetNormalType(NegativeReturnType).Get()->Kind == ETypeKind::Void;

	if (ExprCtx.ResultContext != EResultContext::ResultIsReturned)
	{
		if (ExprCtx.bFailureContextNotHandled)
		{
			// TODO: ErrSemantic_ReturnInFailureContext where it is not known whether the `return` is in a failure context: with
			// the failure contexts (LSA:12071)
			return false;
		}
		if (EnumHasAnyFlags(ExprCtx.ReturnContext, EReturnContext::ReturnIsDisallowedDueToFailureContext))
		{
			constexpr VerseLegacy::EDiagnostic Diagnostic = VerseLegacy::EDiagnostic::ErrSemantic_ReturnInFailureContext;
			if (bExpectedReturnTypeIsVoid && !Return.Result())
			{
				const char* Edit = ExprArgs.bIsSoleCodeBlockExpression ? "replace `{return}` with `{}`" : "remove the redundant `return`";
				ReportGlitch(Analysis.Glitches, Return, Diagnostic,
					uLang::CUTF8String("%s If there is no remaining work to skip, %s.", VerseLegacy::GetDiagnosticInfo(Diagnostic).Description, Edit));
			}
			else
			{
				ReportGlitch(Analysis.Glitches, Return, Diagnostic);
			}
		}
		else if (EnumHasAnyFlags(ExprCtx.ReturnContext, EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn))
		{
			ReportGlitch(Analysis.Glitches, Return, VerseLegacy::EDiagnostic::ErrSemantic_InvalidPositionForReturn);
		}
		else if (EnumHasAnyFlags(ExprCtx.ReturnContext, EReturnContext::ReturnIsDisallowedInTypePosition))
		{
			ReportGlitch(Analysis.Glitches, Return, VerseLegacy::EDiagnostic::ErrSemantic_InvalidPositionForReturn, "Invalid position for return; return must not occur in a type expression.");
		}
	}

	ValidateReturnContext(Analysis, Return);

	// Analyze the result subexpression
	int32 ResultNode = -1;
	if (Return.Result())
	{
		FExprCtx ResultCtx = ExprCtx.WithResultIsReturned(NegativeReturnType, GetNormalType(NegativeReturnType).Get()->Kind);
		ResultCtx.ReturnContext = ExprCtx.ReturnContext | EReturnContext::ReturnIsDisallowedDueToSubexpressionOfAnotherReturn;
		if (!AnalyzeExpression(Analysis, *Return.Result(), ResultCtx, ResultNode))
		{
			return false;
		}

		// If this function's return type is void, and the value being returned isn't a value of type true, produce a warning
		if (bExpectedReturnTypeIsVoid)
		{
			// An error has the unknown type
			const TQueryHandle<FType> ResultType = Tree.Nodes[ResultNode].ResultType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown))
				: Tree.Nodes[ResultNode].ResultType;
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			switch (IsSubtype(Relation, ResultType, TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::True))))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
				if (!Tree.Nodes[ResultNode].bMapped || Tree.FindVstNode(ResultNode) != nullptr)
				{
					// TODO: the glitch is on _Context._VstNode where the result has no mapping, and on the Vst node of a result
					// that is mapped to one no desugared node has
					return false;
				}
				ReportGlitch(Analysis.Glitches, *Tree.GetSource(ResultNode), VerseLegacy::EDiagnostic::WarnSemantic_VoidFunctionReturningValue);
				break;
			case ESubtype::NotHandled:
			default:
				return false;
			}
		}

		// Validate the result subexpression's type, and apply the return type
		if (!ApplyTypeToExpression(Analysis, NegativeReturnType, Signature.PositiveType.Get()->ReturnType, ResultNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleReturnValue,
				"This function returns", "this return's argument", ResultNode))
		{
			return false;
		}
	}
	else if (!bExpectedReturnTypeIsVoid)
	{
		if (IsCodeNotHandled(Analysis.Context, NegativeReturnType))
		{
			// TODO: the code of a type with the type of a class identifier in it whose castable or concrete answer is not handled
			return false;
		}
		ReportGlitch(Analysis.Glitches, Return, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleReturnValue,
			uLang::CUTF8String("This function returns a value of type %s, but this return does provide a value to return.", AsCode(Context, *NegativeReturnType.Get()).AsCString()));
	}

	// The `return` stays where it is, with its mapping. As CExprReturn::GetResultType (LegacyExpression.cpp:754-757): `false`.
	// TODO: _Function, the function that is returned from: the root's, until a function is defined in a body
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_Return, GetSourceId(Analysis, Return), IsMapped(Return),
		TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::False)), MakeArrayView(&ResultNode, ResultNode == -1 ? 0 : 1));

	// Analyze the attributes on the return expression
	return AnalyzeExpressionAttributes(Analysis, Return, OutNode);
}

bool AnalyzeMacroCall_Defer(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;

	// Validate that the macro is the right form
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// The `defer` node is mapped as the macro call is, and its body is mapped as it is
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	const FSkipContext Defer{true, VerseInc::EAstNodeType::Flow_Defer, Source};
	TGuardValue<FSkipContext> ReturnableGuard(Analysis.Returnable, Defer);
	TGuardValue<FSkipContext> BreakableGuard(Analysis.Breakable, Defer);

	// Analyze the macro clause as a code block, and set it as the defer body.
	// Do not pass on failure context since a fail may not cross the `defer` boundary.
	// Also do not allow the async effect in defer.
	FAllowedEffects BodyAllowedEffects = ExprCtx.AllowedEffects;
	BodyAllowedEffects.RestrictAllowedEffects(~(FEffectSet(EVerseEffect::Decides) | FEffectSet(EVerseEffect::Suspends)));
	BodyAllowedEffects.DecidesContext = EDecidesContext::DecidesForbiddenByDeferBody;
	int32 BodyNode = -1;
	if (!AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, ExprCtx.With(BodyAllowedEffects).WithResultIsIgnored(), BodyNode))
	{
		return false;
	}
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_Defer, Source, true, TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::True)),
		MakeArrayView(&BodyNode, 1));

	// Ensure correct defer semantics

	if (Tree.GetChildren(BodyNode).IsEmpty())
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::WarnSemantic_EmptyBlock, "Expected one or more expressions in the `defer` block but it is empty.");
	}

	// Ensure defer is called as a statement rather than an expression - generally within a code block: routine, do, if
	// then/else, for, loop, branch, spawn and not as the last expression
	if (ExprCtx.ResultContext != EResultContext::ResultIsIgnored)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_DeferLocation);
	}
	return true;
}

// As RequireExpressionCanFail (LSA:17007-17017), of Expression, a node of the tree. False if not handled.
static bool RequireExpressionCanFail(FExpressionAnalysis& Analysis, int32 Expression, const char* Context)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	if (Tree.CanFail(Expression, Analysis.UploadedAtFNVersion) || IsUnknownType(Analysis, Tree.Nodes[Expression].ResultType))
	{
		return true;
	}
	if (!Tree.Nodes[Expression].bMapped || Tree.FindVstNode(Expression) != nullptr)
	{
		// TODO: the glitch is on _Context._VstNode where the expression has no mapping (FindMappedVstNode, LSA:24109-24119),
		// and on the Vst node of an expression that is mapped to one no desugared node has
		return false;
	}
	ReportGlitch(Analysis.Glitches, *Tree.GetSource(Expression), VerseLegacy::EDiagnostic::ErrSemantic_ExpectedFallibleExpression,
		uLang::CUTF8String("Expected an expression that can fail in %s", Context));
	return true;
}

// The glitch of a `defer` that is the right side of `and` or `or` (LSA:17058-17065, 17100-17107)
static void ReportDeferOperand(FExpressionAnalysis& Analysis, int32 Rhs, const char* Operator)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	if (Tree.Nodes[Rhs].GetNodeType() != VerseInc::EAstNodeType::Flow_Defer)
	{
		return;
	}
	// A `defer` has the mapping of its macro call
	check(Tree.Nodes[Rhs].bMapped && Tree.FindVstNode(Rhs) == nullptr);
	ReportGlitch(Analysis.Glitches, *Tree.GetSource(Rhs), VerseLegacy::EDiagnostic::ErrSemantic_DeferLocation,
		uLang::CUTF8String("A `defer` will not work as intended within an `%s` - place the `defer` before or after this expression and place any conditional within the body of the `defer`.",
			Operator));
}

bool JoinResultTypes(FExpressionAnalysis& Analysis, int32 Node1, int32 Node2, TQueryHandle<FType>& OutType)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;

	// An error has the unknown type
	const TQueryHandle<FType> UnknownType = Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	const TQueryHandle<FType> Type1 = Tree.Nodes[Node1].ResultType.IsNullOrEmpty() ? UnknownType : Tree.Nodes[Node1].ResultType;
	const TQueryHandle<FType> Type2 = Tree.Nodes[Node2].ResultType.IsNullOrEmpty() ? UnknownType : Tree.Nodes[Node2].ResultType;
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	OutType = Join(Relation, Type1, Type2);
	return !OutType.IsNullOrEmpty();
}

bool AnalyzeLogicalNot(FExpressionAnalysis& Analysis, const VerseInc::CExprLogicalNot& LogicalNot, const FExprCtx& ExprCtx, int32& OutNode)
{
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, LogicalNot);

	// Evaluate the operand in a failure context, and a local scope. The local scope is needed since a failure inside not
	// might prevent initialization of definitions, and since not "hides" failure evaluation will continue.
	int32 OperandNode = -1;
	{
		int32 ControlScope = -1;
		if (!EnterControlScope(Analysis, Source, ControlScope))
		{
			return false;
		}
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, ControlScope);
		if (!AnalyzeExpression(Analysis, *LogicalNot.Operand(), ExprCtx.WithDecides().WithResultIsIgnored(), OperandNode))
		{
			return false;
		}
	}

	// The `not` stays where it is, with its mapping. As CExprLogicalNot::GetResultType (LegacyExpression.cpp:564-567): `logic`.
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_LogicalNot, Source, IsMapped(LogicalNot),
		TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Logic)), MakeArrayView(&OperandNode, 1));

	// If the context doesn't allow failure, produce an error. The node of the tree is made after its operand.
	if (!RequireEffects(Analysis, OutNode, FEffectSet(EVerseEffect::Decides), ExprCtx.AllowedEffects, "logical not operation"))
	{
		return false;
	}

	// Require that the operand might fail
	return RequireExpressionCanFail(Analysis, OperandNode, "the operand of 'not'");
}

bool AnalyzeBinaryOpLogicalAnd(FExpressionAnalysis& Analysis, const VerseInc::CExprShortCircuitAnd& And, const FExprCtx& ExprCtx, int32& OutNode)
{
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, And);

	// Need a new scope since  a and b ~> if(a) {b} else {false?}
	// Definition in LHS is visible in RHS, but nothing is visible outside of &&
	int32 Operands[2] = {-1, -1};
	{
		int32 ControlScope = -1;
		if (!EnterControlScope(Analysis, Source, ControlScope))
		{
			return false;
		}
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, ControlScope);
		if (!AnalyzeExpression(Analysis, *And.Lhs(), ExprCtx.WithResultIsIgnored(), Operands[0])
			|| !RequireExpressionCanFail(Analysis, Operands[0], "the left operand of 'and' ")
			|| !AnalyzeExpression(Analysis, *And.Rhs(), ExprCtx, Operands[1]))
		{
			return false;
		}
		ReportDeferOperand(Analysis, Operands[1], "and");
	}

	// The `and` stays where it is, with its mapping. Its type is that of its right side, null of an error.
	const TQueryHandle<FType> ResultType = Analysis.Tree.Nodes[Operands[1]].ResultType;
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_ShortCircuitAnd, Source, IsMapped(And), ResultType, MakeArrayView(Operands));
	return RequireEffects(Analysis, OutNode, FEffectSet(EVerseEffect::Decides), ExprCtx.AllowedEffects, "logical and operation");
}

bool AnalyzeBinaryOpLogicalOr(FExpressionAnalysis& Analysis, const VerseInc::CExprShortCircuitOr& Or, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Need separate scopes for LHS and RHS since a or b ~> if(x:=a) {x} else {b}
	// This is also needed since initialization of definitions in LHS might not be evaluated.
	// The two scopes are in one scope: each is found by the operand it is of.
	int32 Operands[2] = {-1, -1};
	{
		int32 LhsControlScope = -1;
		if (!EnterControlScope(Analysis, GetSourceId(Analysis, *Or.Lhs()), LhsControlScope))
		{
			return false;
		}
		TGuardValue<int32> LhsCurrentScopeGuard(Analysis.CurrentScope, LhsControlScope);
		FExprCtx LhsExprCtx = ExprCtx.WithDecides();
		LhsExprCtx.bInReferenceableContext = false;
		if (!AnalyzeExpression(Analysis, *Or.Lhs(), LhsExprCtx, Operands[0]))
		{
			return false;
		}
	}

	if (!RequireExpressionCanFail(Analysis, Operands[0], "the left operand of 'or'"))
	{
		return false;
	}

	{
		// Need a new scope since definitions in this part might not be evaluated
		int32 RhsControlScope = -1;
		if (!EnterControlScope(Analysis, GetSourceId(Analysis, *Or.Rhs()), RhsControlScope))
		{
			return false;
		}
		TGuardValue<int32> RhsCurrentScopeGuard(Analysis.CurrentScope, RhsControlScope);
		FExprCtx RhsExprCtx = ExprCtx;
		RhsExprCtx.bInReferenceableContext = false;
		if (!AnalyzeExpression(Analysis, *Or.Rhs(), RhsExprCtx, Operands[1]))
		{
			return false;
		}
		ReportDeferOperand(Analysis, Operands[1], "or");
	}

	TQueryHandle<FType> JoinType;
	if (!JoinResultTypes(Analysis, Operands[0], Operands[1], JoinType))
	{
		return false;
	}

	// The `or` stays where it is, with its mapping
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_ShortCircuitOr, GetSourceId(Analysis, Or), IsMapped(Or), JoinType, MakeArrayView(Operands));
	return true;
}

bool AnalyzeMacroCall_Option(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	TQueryHandle<FType> DesiredValueType;
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		if (const FOptionType* DesiredOptionType = GetNormalType(Analysis, ExprCtx.RequiredType).Get()->As<FOptionType>())
		{
			DesiredValueType = DesiredOptionType->ValueType;
		}
	}

	if (MacroCall.Clauses()[0].Exprs().IsEmpty())
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_EmptyOption);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	int32 ValueNode = -1;
	{
		// Need a new scope since initialization of definitions in this part might not be evaluated
		int32 ControlScope = -1;
		if (!EnterControlScope(Analysis, Source, ControlScope))
		{
			return false;
		}
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, ControlScope);

		// Process the value subexpressions in a failure context
		if (!AnalyzeMacroClauseAsExpression(Analysis, MacroCall, ExprCtx.WithDecides().WithResultIsUsed(DesiredValueType), ValueNode))
		{
			return false;
		}
	}

	// The CExprMakeOption takes the place of the macro call, with its mapping. An error has the unknown type.
	const TQueryHandle<FType> ValueType = Analysis.Tree.Nodes[ValueNode].ResultType;
	const TQueryHandle<FType> OptionType =
		Context.Execute(OptionTypeQuery, ValueType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ValueType);
	OutNode = Analysis.Tree.AddMakeOption(Source, true, OptionType, ValueNode);
	return true;
}

bool AnalyzeMacroCall_Logic(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	// Verify that macro is of the form 'm1{}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
		return true;
	}

	if (MacroCall.Clauses()[0].Exprs().IsEmpty())
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_LogicWithoutExpression);
		OutNode = AddMacroCallError(Analysis, MacroCall, NameNode);
		return true;
	}

	// Analyze the predicate
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	int32 PredicateNode = -1;
	{
		// Need a new scope since initialization of definitions in this part might not be evaluated
		int32 ControlScope = -1;
		if (!EnterControlScope(Analysis, Source, ControlScope))
		{
			return false;
		}
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, ControlScope);
		if (!AnalyzeMacroClauseAsExpression(Analysis, MacroCall, ExprCtx.WithDecides().WithResultIsIgnored(), PredicateNode))
		{
			return false;
		}
	}

	// Require that the predicate can fail
	if (!RequireExpressionCanFail(Analysis, PredicateNode, "the 'logic' clause"))
	{
		return false;
	}

	// Translate logic{<predicate>} to (<predicate> && true) || false: the `or` takes the place of the macro call, with its
	// mapping, and the nodes under it have none. As CExprLogic: `true` is of `logic`, `false` of the type `true`. The `and`
	// is of the type of its right side, and nothing is required of it. NameNode is under no node: the name goes with the
	// macro call.
	const TQueryHandle<FType> LogicType = Context.Execute(GlobalTypeQuery, ETypeKind::Logic);
	const int32 AndOperands[2] = {PredicateNode, Tree.AddLogic(Source, false, LogicType, FAnalyzedLogic{true})};
	const int32 AndNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_ShortCircuitAnd, Source, false, LogicType, MakeArrayView(AndOperands));
	const int32 OrOperands[2] = {AndNode, Tree.AddLogic(Source, false, TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::True)), FAnalyzedLogic{false})};
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_ShortCircuitOr, Source, true, LogicType, MakeArrayView(OrOperands));
	return true;
}

bool AnalyzeIf(FExpressionAnalysis& Analysis, const VerseInc::CExprIf& If, const FExprCtx& ExprCtx, int32& OutNode)
{
	if (Analysis.bFormsNotImplemented)
	{
		// As LSA:17479-17483, of an `if` in a type of a declaration and in the body of a function with no return type: no
		// local under it is made
		if (!SetLocalsNotMade(Analysis, If))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, If, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Support for 'if' in this context is not yet implemented.");
		OutNode = AddError(Analysis, If);
		return true;
	}

	// Analyze the condition subexpression
	FAnalyzedIf AnalyzedIf;
	if (!AnalyzeCodeBlock(Analysis, *If.GetCondition(), ExprCtx.WithDecides().WithResultIsIgnored(), AnalyzedIf.Condition))
	{
		return false;
	}

	// Verify that condition subexpression can fail
	if (!RequireExpressionCanFail(Analysis, AnalyzedIf.Condition, "the 'if' condition clause"))
	{
		return false;
	}

	// Analyze the then clause subexpression
	const bool bHasBothClauses = If.GetThenClause() && If.GetElseClause();
	const FExprCtx ClauseExprCtx = WithControlFlowResultReferenceableContext(bHasBothClauses ? ExprCtx : ExprCtx.AllowReturnFromLeadingStatementsAsSubexpressionOfReturn().WithResultIsIgnored());
	if (If.GetThenClause())
	{
		// As _AssociatedScope of the condition: the scope the collection made of the condition block
		int32 ConditionScope = -1;
		if (!EnterControlScope(Analysis, GetSourceId(Analysis, *If.GetCondition()), ConditionScope))
		{
			return false;
		}
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, ConditionScope);
		if (!AnalyzeExpression(Analysis, *If.GetThenClause(), ClauseExprCtx, AnalyzedIf.ThenClause))
		{
			return false;
		}
	}

	// Analyze the option else clause subexpression
	if (If.GetElseClause() && !AnalyzeExpression(Analysis, *If.GetElseClause(), ClauseExprCtx, AnalyzedIf.ElseClause))
	{
		return false;
	}

	// If either the then or else clause is not present, the result of the CExprIf is of type void
	TQueryHandle<FType> ResultType = Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Void);
	if (bHasBothClauses)
	{
		// Calculate the result type as the join of the result type of the then and else clauses
		if (!JoinResultTypes(Analysis, AnalyzedIf.ThenClause, AnalyzedIf.ElseClause, ResultType))
		{
			return false;
		}
	}

	// The `if` stays where it is, with its mapping: an `else if` has none
	OutNode = Analysis.Tree.AddIf(GetSourceId(Analysis, If), IsMapped(If), ResultType, AnalyzedIf);
	return true;
}

bool AnalyzeMacroCall_Loop(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Validate that the macro is the right form
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// The `loop` node is mapped as the macro call is, and its body is mapped as it is
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	const FSkipContext Loop{true, VerseInc::EAstNodeType::Flow_Loop, Source};
	TGuardValue<FSkipContext> BreakableGuard(Analysis.Breakable, Loop);
	TGuardValue<bool> LoopGuard(Analysis.bInLoop, true);

	// Analyze the macro clause as a code block, and set it as the loop body
	FAllowedEffects BodyAllowedEffects = ExprCtx.AllowedEffects.With(EVerseEffect::Decides, false);
	BodyAllowedEffects.DecidesContext = EDecidesContext::DecidesForbiddenByLoopBody;
	const FExprCtx BodyExprCtx = ExprCtx.AllowReturnFromLeadingStatementsAsSubexpressionOfReturn().WithResultIsIgnored().With(BodyAllowedEffects);
	int32 BodyNode = -1;
	if (!AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, BodyExprCtx, BodyNode))
	{
		return false;
	}
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_Loop, Source, true, TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::True)),
		MakeArrayView(&BodyNode, 1));
	return true;
}

bool IsIterationGenerator(const VerseInc::CExprDefinition& Definition)
{
	if (Definition.Value())
	{
		return Definition.Value()->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeRange;
	}
	return Definition.Element()
		&& (Definition.Element()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Arrow || Definition.Element()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved);
}

// `X := Value` among the filters of a package uploaded before `first`, which is no generator: its value is analyzed as what
// is iterated and before the variable is made (AnalyzeFilterExpressionAst, LSA:18981)
static bool IsValueFirstDefinition(const FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition)
{
	return !VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFirstMacro(Analysis.UploadedAtFNVersion) && Definition.Element()
		&& Definition.Element()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Definition.Value();
}

// Node and every node under it, the expressions of attributes and the qualifier of an identifier with them
static void ListNodesUnder(const VerseInc::CExpressionBase& Node, TSet<const VerseInc::CExpressionBase*>& OutNodes)
{
	OutNodes.Add(&Node);
	for (const VerseInc::SAttribute& Attribute : Node._Attributes)
	{
		ListNodesUnder(*Attribute._Expression, OutNodes);
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node).Qualifier())
	{
		ListNodesUnder(*static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node).Qualifier(), OutNodes);
	}
	Node.VisitChildrenLambda([&OutNodes](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		if (const VerseInc::CExpressionBase* ChildExpression = Child.AsExpression())
		{
			ListNodesUnder(*ChildExpression, OutNodes);
		}
	});
}

int32 GetLastPosition(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	TSet<const VerseInc::CExpressionBase*> Under;
	ListNodesUnder(Node, Under);

	const VerseInc::SAstTree& Ast = Analysis.Owner.Member.Get()->Ast;
	const int32 OwnerIndex = Ast.FindNodeIndex(Analysis.Owner.Id);
	int32 Position = GetPosition(Analysis, Node);
	while (OwnerIndex + Position + 1 < Ast.Nodes.Num() && Under.Contains(Ast.Nodes[OwnerIndex + Position + 1]))
	{
		++Position;
	}
	return Position;
}

// As BindExpressionResultToFreshIdentifier (LSA:18595-18637), of Expr, an expression of `for{..}` or `first{..}` the body
// has the value of: whether it becomes the value of a name the legacy analyzer generates. Else OutVariable is the
// identifier whose name the body has, of `X : ..`, `X := ..` or `Key -> X : ..`.
static bool IsBoundToFreshIdentifier(const VerseInc::CExpressionBase& Expr, const VerseInc::CExprIdentifierUnresolved*& OutVariable)
{
	OutVariable = nullptr;
	const VerseInc::CExpressionBase* Element = Expr.GetNodeType() == VerseInc::EAstNodeType::Definition ? static_cast<const VerseInc::CExprDefinition&>(Expr).Element().Get() : nullptr;
	if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Arrow)
	{
		Element = static_cast<const VerseInc::CExprArrow&>(*Element).Range().Get();
	}
	if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		OutVariable = static_cast<const VerseInc::CExprIdentifierUnresolved*>(Element);
		return false;
	}
	return true;
}

// As DesugarBraceIterationForm (LSA:18641-18688), of MacroCall, a `for{..}` or `first{..}` with expressions: whether the
// expression of an index becomes the value of a name. With commas each one the rule binds, else the last.
static bool IsBraceIterationBinding(const VerseInc::CExprMacroCall& MacroCall, int32 Index)
{
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	const bool bMakeTuple = Clause.Exprs().Num() > 1 && Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;
	const VerseInc::CExprIdentifierUnresolved* Variable = nullptr;
	return MacroCall.Clauses().Num() == 1 && (bMakeTuple || Index == Clause.Exprs().Num() - 1) && IsBoundToFreshIdentifier(*Clause.Exprs()[Index], Variable);
}

// Whether the names GenerateUniqueName makes in Scope, a scope of the tree or -1, are known: a control scope counts from
// zero, and the scope of a function from where its signature left off
static bool AreGeneratedNamesKnown(const FExpressionAnalysis& Analysis, int32 Scope)
{
	if (Scope != -1 && Analysis.Tree.Scopes[Scope].Function.Identity.IsZero())
	{
		return true;
	}
	const VerseInc::CExpressionBase* Function = nullptr;
	if (Scope != -1)
	{
		// The scope of a function written in the root: its signature has where it left off
		const TQueryHandle<FDefinition>& Local = Analysis.Tree.Scopes[Scope].Function;
		if (Analysis.bCollectedForSignatures || Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, Local).Get()->Kind != EFunctionSignatureKind::HasSignature)
		{
			return false;
		}
		Function = Local.Get()->Node.Get();
	}
	else
	{
		if (Analysis.Function.IsNullOrEmpty() || Analysis.FunctionState == nullptr || Analysis.Scope.Get()->Kind != EScopeKind::Function)
		{
			return false;
		}
		Function = Analysis.Function.Get()->Node.Get();
	}

	// TODO: the names a `for{..}` or `first{..}` in the default of a parameter generates in the function's scope, which
	// the legacy analyzer counts before those of the body (LSA:9568-9596, 18623): the body does not read the defaults
	const VerseInc::CExpressionBase* Signature = Function != nullptr && Function->GetNodeType() == VerseInc::EAstNodeType::Definition
		? static_cast<const VerseInc::CExprDefinition&>(*Function).Element().Get()
		: nullptr;
	return Signature == nullptr || !HasBraceIteration(Analysis.Context, *Signature);
}

// As GenerateUniqueName of "__tmp" (LSA:23718-23731) in Scope, the scope a `for{..}` or `first{..}` that is written at
// Position is in: until no definition the scope sees has the name. Of generated names it sees those of the locals of the
// scopes around that are made by then.
static uLang::CUTF8String GenerateBraceIterationName(FExpressionAnalysis& Analysis, int32 Scope, int32 Position)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	uint64 First = 0;
	if (Scope == -1)
	{
		First = Analysis.FunctionState->NextUniqueSymbolId;
	}
	else if (!Tree.Scopes[Scope].Function.Identity.IsZero())
	{
		First = Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, Tree.Scopes[Scope].Function).Get()->NextUniqueSymbolId;
	}
	uint64& NextUniqueSymbolId = Analysis.NextUniqueSymbolIds.FindOrAdd(Scope, First);
	for (;;)
	{
		const uLang::CUTF8String Name("__dupe___tmp_%llu", static_cast<unsigned long long>(NextUniqueSymbolId++));
		const bool bMade = Tree.FindVisibleLocals(Scope, Name.ToStringView(), true).ContainsByPredicate([&Tree, Position](int32 Local) { return Tree.Locals[Local].Position <= Position; });
		if (!bMade)
		{
			return Name;
		}
	}
}

// Of Value, an expression of `for{..}` or `first{..}` that is the value of a generated name: whether the legacy analyzer
// analyzes `Name := Value` as a local definition, which it makes before the value (LSA:19060-19064). Else as a generator
// of a range (LSA:18783-18898), or as `X := Value` of a package uploaded before `first` (LSA:18981-19056): the name is
// made after the value.
static bool IsDefinitionValue(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Value)
{
	return Value.GetNodeType() != VerseInc::EAstNodeType::Invoke_MakeRange && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFirstMacro(Analysis.UploadedAtFNVersion);
}

// The local the collection made of the name generated for Value, an expression of `for{..}` or `first{..}`: a row of the
// tree, -1 if there is none
static int32 FindGeneratedLocal(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Value)
{
	const uint64 Source = GetSourceId(Analysis, Value).Hash;
	return Analysis.Tree.Locals.IndexOfByPredicate([Source](const FCollectedLocal& Local)
	{
		const FDefinition& Definition = *Local.Definition.Get();
		return IsGeneratedLocal(Definition) && Definition.Node.Id.Hash == Source;
	});
}

void CollectIterationLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 Scope, bool bDefaultInitializer,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	FAnalyzedExpression& Tree = Analysis.Tree;

	// As AnalyzeMacroCall_For: an error where the form is not `for(..){..}` or `for{..}`, and where `for{..}` is empty.
	// Nothing is collected of a `for{..}` in a scope whose generated names are not known: it is not analyzed.
	VerseLegacy::EDiagnostic Glitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1m2, VerseInc::EMacroClauseTag::Do | VerseInc::EMacroClauseTag::None, Glitch))
	{
		return;
	}
	const bool bBraceForm = MacroCall.Clauses().Num() == 1;
	const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Filters = MacroCall.Clauses()[0].Exprs();
	if (bBraceForm && (Filters.Num() == 0 || !AreGeneratedNamesKnown(Analysis, Scope)))
	{
		return;
	}

	// As AnalyzeFilterBlock: the scope of the filters, which the body is in too
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	const int32 FilterScope = Tree.AddScope(Scope, Source);

	// As DesugarBraceIterationForm: the names are generated before a filter is analyzed, in the scope the macro is in. The
	// local of each is made where the filter it is the name of is analyzed: before its value where the value is that of
	// a local definition, and after it of a range and of a package uploaded before `first` (IsDefinitionValue).
	for (int32 Index = 0; Index < Filters.Num(); ++Index)
	{
		if (IsBraceIterationBinding(MacroCall, Index))
		{
			const uLang::CUTF8String Name = GenerateBraceIterationName(Analysis, Scope, GetPosition(Analysis, MacroCall));
			Tree.AddLocal(Analysis.Context.Execute(GeneratedLocalQuery, MakeAstNodeRef(Analysis.Owner, *Filters[Index]), TLazyQueryHandle<FScope>(Analysis.Scope), Name), FilterScope,
				IsDefinitionValue(Analysis, *Filters[Index]) ? GetPosition(Analysis, *Filters[Index]) : GetLastPosition(Analysis, *Filters[Index]));
		}
	}
	const auto AddVariable = [&Analysis, &Tree, FilterScope](const VerseInc::CExpressionBase& Node, int32 Position)
	{
		const TQueryHandle<FDefinition> Local = Analysis.Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, Node), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
		if (Local.Get()->Kind == EDeclarationKind::Data)
		{
			Tree.AddLocal(Local, FilterScope, Position);
		}
	};
	for (int32 Index = 0; Index < Filters.Num(); ++Index)
	{
		const uLang::TSRef<VerseInc::CExpressionBase>& Filter = Filters[Index];
		if (IsBraceIterationBinding(MacroCall, Index))
		{
			// The value of the generated name: of a range, and of a package uploaded before `first`, it is analyzed in the scope
			// of the filters, else as the value of a local (AnalyzeDataDefinitionValue)
			CollectChild(*Filter, IsDefinitionValue(Analysis, *Filter) && bDefaultInitializer ? Tree.AddScope(FilterScope, GetSourceId(Analysis, *Filter)) : FilterScope);
			continue;
		}
		const VerseInc::CExprDefinition* Definition = Filter->GetNodeType() == VerseInc::EAstNodeType::Definition ? static_cast<const VerseInc::CExprDefinition*>(Filter.Get()) : nullptr;
		if (Definition == nullptr || !(IsIterationGenerator(*Definition) || IsValueFirstDefinition(Analysis, *Definition)))
		{
			CollectChild(*Filter, FilterScope);
			continue;
		}

		// As AnalyzeFilterExpressionAst: a definition with no left side or with `X^` on its left is an error with nothing
		// analyzed under it. Else what the iteration goes over is analyzed, and then its variables are made: a variable is
		// written where the last node under its definition is, so that a use in what it goes over is before it.
		const VerseInc::CExpressionBase* Element = Definition->Element().Get();
		if (Element == nullptr || Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference)
		{
			continue;
		}
		CollectChild(Definition->Value() ? *Definition->Value() : *Definition->ValueDomain(), FilterScope);
		const int32 Position = GetLastPosition(Analysis, *Definition);
		if (Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			AddVariable(*Definition, Position);
		}
		else if (Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Arrow)
		{
			// The key and then the value, each by its identifier
			const VerseInc::CExprArrow& Arrow = static_cast<const VerseInc::CExprArrow&>(*Element);
			for (const VerseInc::CExpressionBase* Side : {Arrow.Domain().Get(), Arrow.Range().Get()})
			{
				if (Side->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
				{
					AddVariable(*Side, Position);
				}
			}
		}
	}

	// As AnalyzeMacroClauseAsCodeBlock of the body: a code block in the scope of the filters. That of `for{..}` is names.
	const int32 BodyScope = Tree.AddScope(FilterScope, Source);
	for (int32 Index = 0; !bBraceForm && Index < MacroCall.Clauses()[1].Exprs().Num(); ++Index)
	{
		CollectChild(*MacroCall.Clauses()[1].Exprs()[Index], BodyScope);
	}
}

bool AnalyzeMakeRange(FExpressionAnalysis& Analysis, const VerseInc::CExprMakeRange& MakeRange, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;

	if (ExprCtx.ResultContext != EResultContext::ResultIsIterated)
	{
		ReportGlitch(Analysis.Glitches, MakeRange, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Ranges only supported as iterated expression of `for`, `sync`, `rush`, or `race`.");
	}
	const TQueryHandle<FType> IntType = Context.Execute(IntTypeQuery, FIntBound{}, FIntBound{});
	int32 Bounds[2] = {-1, -1};
	if (!AnalyzeExpression(Analysis, *MakeRange._Lhs, ExprCtx.WithResultIsUsed(IntType), Bounds[0]) || !AnalyzeExpression(Analysis, *MakeRange._Rhs, ExprCtx.WithResultIsUsed(IntType), Bounds[1]))
	{
		return false;
	}

	// Ensure that the range bounds are both integers
	TQueryHandle<FType> ItemType;
	if (!JoinResultTypes(Analysis, Bounds[0], Bounds[1], ItemType))
	{
		return false;
	}
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	switch (Constrain(Relation, ItemType, IntType))
	{
	case ESubtype::Yes:
		break;
	case ESubtype::No:
		ReportGlitch(Analysis.Glitches, MakeRange, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Non-integer ranges are not supported");
		break;
	case ESubtype::NotHandled:
	default:
		// TODO: a relation that is not handled (TypeRelations.h)
		return false;
	}

	// The range stays where it is, with its mapping
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeRange, GetSourceId(Analysis, MakeRange), IsMapped(MakeRange),
		TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Range)), MakeArrayView(Bounds));
	return true;
}

// The element type of Type where its normal type is an array (LSA:17577-17582, 18847-18851), else null. Type may be a
// flow type of the analysis.
static TQueryHandle<FType> GetArrayElementType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	if (Type.IsNullOrEmpty())
	{
		return TQueryHandle<FType>();
	}
	const FArrayType* ArrayType = GetNormalType(Analysis, Type).Get()->As<FArrayType>();
	return ArrayType != nullptr ? ArrayType->InnerType : TQueryHandle<FType>();
}

// The key and the value type of what an iteration goes over, of the type of it, by the kind of its normal type: an array,
// a generator or a map that is not weak (LSA:18847-18861). False of any other type, the unknown type, which a null handle
// is, among them.
static bool GetIterationTypes(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& DomainType, TQueryHandle<FType>& OutKeyType, TQueryHandle<FType>& OutValueType)
{
	if (DomainType.IsNullOrEmpty())
	{
		return false;
	}
	const FType* DomainNormalType = GetNormalType(Analysis, DomainType).Get();
	const FMapType* DomainMapType = DomainNormalType->As<FMapType>();
	if (DomainNormalType->Kind == ETypeKind::Array)
	{
		OutKeyType = Analysis.Context.Execute(IntTypeQuery, FIntBound{}, FIntBound{});
		OutValueType = GetArrayElementType(Analysis, DomainType);
		return true;
	}
	if (DomainNormalType->Kind == ETypeKind::Generator)
	{
		OutKeyType = DomainNormalType->As<FGeneratorType>()->InnerType;
		OutValueType = OutKeyType;
		return true;
	}
	if (DomainMapType != nullptr && !DomainMapType->bWeak)
	{
		OutKeyType = DomainMapType->KeyType;
		OutValueType = DomainMapType->ValueType;
		return true;
	}
	return false;
}

// The type of an iteration whose body is of BodyType: an array of it, of the unknown type where the body is an error
static TQueryHandle<FType> GetIterationResultType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& BodyType)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FType> ElemType = BodyType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : BodyType;
	return Context.Execute(ArrayTypeQuery, ElemType);
}

// The variable of an iteration that Node, its definition or its identifier, makes, as CreateDataDefinition of Identifier's
// symbol with Type (LSA:18872-18877, 18916-18921): OutDefinition is the local the collection made of it, and OutNode the
// CExprIdentifierData that takes the place of Identifier, with its mapping. Type: null of the unknown type.
// bAnalyzeQualifier: as AnalyzeDefinitionQualifier of the variable (LSA:18879-18885, 19036-19042), which nothing calls of
// a key or a value. A context and attributes on the name are not read, as there. False if not handled.
static bool AnalyzeIterationVariable(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const VerseInc::CExprIdentifierUnresolved& Identifier,
	const TQueryHandle<FType>& Type, bool bAnalyzeQualifier, TQueryHandle<FDefinition>& OutDefinition, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	if (Identifier.Qualifier() && !bAnalyzeQualifier)
	{
		// TODO: a qualifier on a key or a value, which the legacy analyzer does not read
		return false;
	}

	// As ValidateDefinitionIdentifier
	RequireNonReservedSymbol(Analysis.Context, Identifier, Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion, Analysis.UploadedAtFNVersion, Analysis.Glitches);

	OutDefinition = Analysis.Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, Node), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
	const int32 Local = Tree.FindLocal(OutDefinition);
	if (Local == -1 || Tree.Locals[Local].Scope != Analysis.CurrentScope || Tree.AnalyzedLocals[Local].Node != -1)
	{
		// TODO: a variable the collection made no local of, or one of another scope: one the analysis comes to another way
		// than CollectIterationLocals walks
		return false;
	}
	Tree.SetLocalType(Local, TQueryHandle<FType>(), Type);
	if (Identifier.Qualifier())
	{
		if (IsLocalQualifier(Analysis.Context, Analysis.Scope, *Identifier.Qualifier()))
		{
			RequireLocalQualifierInFunction(Analysis, *Identifier.Qualifier(), Local);
		}
		else if (!AnalyzeLocalDefinitionQualifier(Analysis, Identifier, Local))
		{
			return false;
		}
	}

	FAnalyzedIdentifier AnalyzedIdentifier;
	AnalyzedIdentifier.Definition = OutDefinition;
	OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, GetSourceId(Analysis, Identifier), IsMapped(Identifier), Type, AnalyzedIdentifier);
	return true;
}

// As the branch of AnalyzeFilterExpressionAst of a definition that IsTypeIterator or IsRangeIterator answers for
// (LSA:18765-18977): `X := A..B`, `X : Domain` or `Key -> Value : Domain`. bValueFirst: as its branch of `X := Value` of a
// package uploaded before `first` (LSA:18979-19056), which is no generator. False if not handled.
static bool AnalyzeIterationGenerator(FExpressionAnalysis& Analysis, const char* ScopeName, const VerseInc::CExprDefinition& Definition, bool bValueFirst, const FExprCtx& ExprCtx,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (!Definition.Element())
	{
		// TODO: ErrSemantic_ExpectedDefinition of a definition with no left side whose value is a range, and the error that
		// takes its place (LSA:18767-18771)
		return false;
	}
	const VerseInc::CExpressionBase& Element = *Definition.Element();
	if (Definition.HasAttributes() || Definition.IsNamed())
	{
		// TODO: attributes on the definition and `?X : Domain`: the legacy analyzer reads neither the attributes nor IsNamed of
		// the definition (LSA:18765-18898)
		return false;
	}

	// If the definition node is in the form x^ :??= ??, then it's something we don't want in an iteration
	if (Element.GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference)
	{
		ReportGlitch(Analysis.Glitches, Definition, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument, uLang::CUTF8String("No mutable variables inside %s", ScopeName));
		OutNode = AddError(Analysis, Definition);
		return true;
	}

	// Analyze the RHS of the definition (either :<expr> or :=<expr>). A type that is null is the unknown type.
	const TQueryHandle<FType> IntType = Context.Execute(IntTypeQuery, FIntBound{}, FIntBound{});
	bool bHasIterationKeyType = false;
	TQueryHandle<FType> IterationKeyType;
	TQueryHandle<FType> IterationValueType;
	int32 ValueDomainNode = -1;
	int32 ValueNode = -1;
	if (Definition.Value())
	{
		// We have a value, a range: the type is the item type. AnalyzeMakeRange gives the node the range type whatever it reports.
		if (!AnalyzeExpression(Analysis, *Definition.Value(), ExprCtx.WithDecides().WithResultIsIterated(), ValueNode))
		{
			return false;
		}
		// TODO: ErrSemantic_ExpectedIterationIterable of a value, and below of what is iterated, whose node has no type
		// (LSA:18792-18795, 18843-18846, 18996-18999): no counterpart, as every node here has a type, null of the unknown type
		check(bValueFirst || Tree.Nodes[ValueNode].GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeRange);
		IterationValueType = bValueFirst ? Tree.Nodes[ValueNode].ResultType : IntType;

		if (Definition.ValueDomain())
		{
			// ValueDomain is set, check that they agree on type. The legacy analyzer does it in a task that runs at once: a `for`
			// is analyzed from Deferred_NonFunctionExpressions on, which is above Deferred_ValidateType (LSA:24262-24267).
			TQueryHandle<FType> DesiredNegativeType;
			TQueryHandle<FType> DesiredPositiveType;
			if (!AnalyzeLocalValueDomain(Analysis, *Definition.ValueDomain(), DesiredNegativeType, DesiredPositiveType))
			{
				return false;
			}

			// A value that is an error is of the unknown type, which every type takes
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			switch (IterationValueType.IsNullOrEmpty() ? ESubtype::Yes : Constrain(Relation, IterationValueType, DesiredNegativeType))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
			{
				const TQueryHandle<FType> PrintedDesiredType = GetPrintedType(Analysis, DesiredNegativeType);
				if (PrintedDesiredType.IsNullOrEmpty())
				{
					// TODO: the code of a type that is not handled (IsCodeNotHandled)
					return false;
				}
				ReportGlitch(Analysis.Glitches, Definition, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
					uLang::CUTF8String("The definition's right hand type `%s` is not compatible with the expected type `%s`", AsCode(Context, *IterationValueType.Get()).AsCString(),
						AsCode(Context, *PrintedDesiredType.Get()).AsCString()));
				break;
			}
			case ESubtype::NotHandled:
			default:
				// TODO: a relation that is not handled (TypeRelations.h)
				return false;
			}
		}
	}
	else
	{
		// We only have a ValueDomain, it must be an array, map, or generator
		if (!AnalyzeExpression(Analysis, *Definition.ValueDomain(), ExprCtx.WithDecides().WithResultIsUsed(TQueryHandle<FType>()), ValueDomainNode))
		{
			return false;
		}
		bHasIterationKeyType = GetIterationTypes(Analysis, Tree.Nodes[ValueDomainNode].ResultType, IterationKeyType, IterationValueType);
		if (!bHasIterationKeyType)
		{
			ReportGlitch(Analysis.Glitches, Definition, VerseLegacy::EDiagnostic::ErrSemantic_ExpectIterable, uLang::CUTF8String("Must be an array, map, or generator after ':' inside %s", ScopeName));
		}
	}

	// The type of a variable, and of the nodes that have it: null of the unknown type, and of a type that is it now
	const auto GetVariableType = [&Analysis](const TQueryHandle<FType>& Type) { return IsUnknownType(Analysis, Type) ? TQueryHandle<FType>() : Type; };
	IterationKeyType = GetVariableType(IterationKeyType);
	IterationValueType = GetVariableType(IterationValueType);

	// Analyze the LHS of the definition
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Definition);
	if (Element.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// If the LHS is an identifier, use it as the name of the iteration value: the CExprDataDefinition takes the place of
		// the definition, with its mapping. As CExprDataDefinition::GetResultType: the type of its variable.
		// RequireUnambiguousDefinition of the variable: CheckLocals.
		FAnalyzedDataDefinition DataDefinition;
		if (!AnalyzeIterationVariable(Analysis, Definition, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Element), IterationValueType, true, DataDefinition.Definition,
				DataDefinition.Element))
		{
			return false;
		}
		DataDefinition.ValueDomain = ValueDomainNode;
		DataDefinition.Value = ValueNode;
		OutNode = Tree.AddDataDefinition(Source, IsMapped(Definition), IterationValueType, DataDefinition);
		return true;
	}

	if (Element.GetNodeType() == VerseInc::EAstNodeType::Invoke_Arrow)
	{
		const VerseInc::CExprArrow& Arrow = static_cast<const VerseInc::CExprArrow&>(Element);
		if (!bHasIterationKeyType)
		{
			ReportGlitch(Analysis.Glitches, Arrow, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier, "Expected identifier: definition pattern does not match value");
		}

		// If the LHS is in the form identifier->identifier, use the first identifier as the name of iteration key, and the
		// second as the name of the iteration value. A side that is no identifier is an error, and is not analyzed.
		FAnalyzedIterationPairDefinition PairDefinition;
		TArray<int32, TInlineAllocator<2>> ArrowSides;
		const auto AnalyzeSide = [&Analysis, &ArrowSides](const VerseInc::CExpressionBase& Side, const TQueryHandle<FType>& Type, TQueryHandle<FDefinition>& OutDefinition)
		{
			if (Side.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				// As FindMappedVstNode (LSA:24109-24119), of the side
				const VerseInc::CExpressionBase* GlitchNode = IsMapped(Side) ? &Side : Analysis.VstNode;
				if (GlitchNode == nullptr)
				{
					// TODO: the glitch of a side with no mapping where nothing around has one
					return false;
				}
				ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier);
				return true;
			}
			int32 SideNode = -1;
			if (!AnalyzeIterationVariable(Analysis, Side, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Side), Type, false, OutDefinition, SideNode))
			{
				return false;
			}
			ArrowSides.Add(SideNode);
			return true;
		};
		if (!AnalyzeSide(*Arrow.Domain(), IterationKeyType, PairDefinition.KeyDefinition) || !AnalyzeSide(*Arrow.Range(), IterationValueType, PairDefinition.ValueDefinition))
		{
			return false;
		}
		if (ArrowSides.Num() != 2)
		{
			// The definition stays as it is, with its mapping, its arrow with the variable of a side that is an identifier in
			// the place of it. That variable is made, and nothing is required of it (CheckLocals).
			FAnalyzedDefinition AnalyzedDefinition;
			AnalyzedDefinition.Element = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_Arrow, GetSourceId(Analysis, Arrow), IsMapped(Arrow), TQueryHandle<FType>(), ArrowSides);
			AnalyzedDefinition.ValueDomain = ValueDomainNode;
			AnalyzedDefinition.Value = ValueNode;
			OutNode = Tree.AddDefinition(Source, IsMapped(Definition), TQueryHandle<FType>(), AnalyzedDefinition);
			for (const TQueryHandle<FDefinition>& Variable : {PairDefinition.KeyDefinition, PairDefinition.ValueDefinition})
			{
				if (!Variable.IsNullOrEmpty())
				{
					Tree.AnalyzedLocals[Tree.FindLocal(Variable)].Node = OutNode;
				}
			}
			return true;
		}

		// Transform the CExprDefinition to a CExprIterationPairDefinition, of the type of the pair: as GetOrCreatePairType
		// (LSA:20221-20228), a pure partial function from the key type to the value type. The arrow is of the type of it.
		// RequireUnambiguousDefinition of the key and of the value: CheckLocals.
		const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		const TQueryHandle<FType> PairType = Context.Execute(FunctionTypeQuery, IterationKeyType.IsNullOrEmpty() ? UnknownType : IterationKeyType,
			IterationValueType.IsNullOrEmpty() ? UnknownType : IterationValueType, EffectSets.Computes | EffectSets.Decides, FTypeVariableList(), false, false);
		PairDefinition.Element = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_Arrow, GetSourceId(Analysis, Arrow), IsMapped(Arrow),
			TQueryHandle<FType>(Context.Execute(TypeTypeQuery, PairType, PairType, Verse::ETypeConstraintFlags::None)), ArrowSides);
		PairDefinition.ValueDomain = ValueDomainNode;
		PairDefinition.Value = ValueNode;
		OutNode = Tree.AddIterationPairDefinition(Source, IsMapped(Definition), PairType, PairDefinition);
		return true;
	}

	// As FindMappedVstNode (LSA:24109-24119), of the left side
	const VerseInc::CExpressionBase* GlitchNode = IsMapped(Element) ? &Element : Analysis.VstNode;
	if (GlitchNode == nullptr)
	{
		// TODO: the glitch of a left side with no mapping where nothing around has one
		return false;
	}
	ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier);

	// The definition stays as it is, with its mapping and with what is analyzed under it
	FAnalyzedDefinition AnalyzedDefinition;
	AnalyzedDefinition.ValueDomain = ValueDomainNode;
	AnalyzedDefinition.Value = ValueNode;
	OutNode = Tree.AddDefinition(Source, IsMapped(Definition), TQueryHandle<FType>(), AnalyzedDefinition);
	return true;
}

// As AnalyzeFilterExpressionAst of `Name := Value`, the definition DesugarBraceIterationForm makes of Value, an expression
// of `for{..}` or `first{..}`, with a name it generates. The definition has no mapping of its own: it is mapped as Value
// is. False if not handled.
static bool AnalyzeBoundFilter(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Value, const FExprCtx& ExprCtx, bool& bOutIsGenerator, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 Local = FindGeneratedLocal(Analysis, Value);
	if (Local == -1 || Tree.Locals[Local].Scope != Analysis.CurrentScope || Tree.AnalyzedLocals[Local].Node != -1)
	{
		// TODO: a name the collection made no local of, or one of another scope: one the analysis comes to another way than
		// CollectIterationLocals walks
		return false;
	}

	const bool bRange = Value.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeRange;
	if (IsDefinitionValue(Analysis, Value))
	{
		// Do generic analyze: a local definition
		bOutIsGenerator = false;
		return AnalyzeGeneratedLocalDefinition(Analysis, Value, Local, ExprCtx, OutNode);
	}

	// `Name := A..B`, a generator whose variable is an `int` (LSA:18783-18799, 18869-18898), and `Name := Value` of a
	// package uploaded before `first`, whose variable has the type of the value (LSA:18981-19056). The variable is made
	// after its value is analyzed. Its name is no reserved symbol and has no qualifier.
	bOutIsGenerator = bRange;
	FAnalyzedDataDefinition DataDefinition;
	DataDefinition.Definition = Tree.Locals[Local].Definition;
	if (!AnalyzeExpression(Analysis, Value, ExprCtx.WithDecides().WithResultIsIterated(), DataDefinition.Value))
	{
		return false;
	}
	TQueryHandle<FType> VariableType = bRange ? TQueryHandle<FType>(Analysis.Context.Execute(IntTypeQuery, FIntBound{}, FIntBound{})) : Tree.Nodes[DataDefinition.Value].ResultType;
	if (IsUnknownType(Analysis, VariableType))
	{
		VariableType = TQueryHandle<FType>();
	}
	Tree.SetLocalType(Local, TQueryHandle<FType>(), VariableType);

	// The CExprIdentifierData of the name has no mapping
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Value);
	FAnalyzedIdentifier AnalyzedIdentifier;
	AnalyzedIdentifier.Definition = DataDefinition.Definition;
	DataDefinition.Element = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, Source, false, VariableType, AnalyzedIdentifier);
	OutNode = Tree.AddDataDefinition(Source, IsMapped(Value), VariableType, DataDefinition);
	return true;
}

// As AnalyzeFilterExpressionAst (LSA:18749-19071), of Filter, a filter of `for` or `first`. bOutIsGenerator: as bIsGenerator.
// bBound: the filter is the value of a name the legacy analyzer generates (IsBraceIterationBinding). False if not handled.
static bool AnalyzeFilterExpression(FExpressionAnalysis& Analysis, const char* ScopeName, const VerseInc::CExpressionBase& Filter, bool bBound, const FExprCtx& ExprCtx, bool& bOutIsGenerator,
	int32& OutNode)
{
	bOutIsGenerator = true;
	if (bBound)
	{
		return AnalyzeBoundFilter(Analysis, Filter, ExprCtx, bOutIsGenerator, OutNode);
	}
	if (Filter.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Filter);

		// First determine if this is any of
		//     Identifier : Expr     (with no value)
		//     Arrow      : Expr     (with no value)
		//     Identifier := MakeRange
		// If it is then process it, otherwise do generic analyze.
		if (IsIterationGenerator(Definition))
		{
			return AnalyzeIterationGenerator(Analysis, ScopeName, Definition, false, ExprCtx, OutNode);
		}

		// When 'first' got implemented it also fixed an incorrect binding behaviour in the implementation of 'for'. This is
		// here to restore that error if uploaded before.
		if (IsValueFirstDefinition(Analysis, Definition))
		{
			bOutIsGenerator = false;
			return AnalyzeIterationGenerator(Analysis, ScopeName, Definition, true, ExprCtx, OutNode);
		}
	}

	bOutIsGenerator = false;
	return AnalyzeExpression(Analysis, Filter, ExprCtx, OutNode);
}

// As AnalyzeFilterBlock (LSA:17414-17474), of the filters of MacroCall, a `for` or a `first`, in the scope of them, which
// the caller has entered: OutNode is the code block of them. False if not handled.
static bool AnalyzeFilterBlock(FExpressionAnalysis& Analysis, const char* ScopeName, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, bool bRequiresGeneratorOrFallible,
	int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Filters = MacroCall.Clauses()[0].Exprs();

	const FExprCtx SubExprCtx = ExprCtx.WithDecides().WithResultIsIgnored();

	bool bFoundGenerator = false;
	TArray<int32> FilterNodes;
	TArray<int32> FallibleFilterExpressionIndices;
	const int32 NumStatements = Filters.Num();
	for (int32 StatementIndex = 0; StatementIndex < NumStatements; ++StatementIndex)
	{
		// The value of a generated name is in a definition
		const VerseInc::CExpressionBase& FilterExpression = *Filters[StatementIndex];
		const bool bBound = IsBraceIterationBinding(MacroCall, StatementIndex);
		const bool bRequiresFallible = bRequiresGeneratorOrFallible && !bBound && FilterExpression.GetNodeType() != VerseInc::EAstNodeType::Definition;

		bool bIsGenerator = true;
		int32 FilterNode = -1;
		if (!AnalyzeFilterExpression(Analysis, ScopeName, FilterExpression, bBound, SubExprCtx, bIsGenerator, FilterNode))
		{
			return false;
		}
		FilterNodes.Add(FilterNode);
		bFoundGenerator |= bIsGenerator;

		if (bRequiresFallible)
		{
			FallibleFilterExpressionIndices.Push(StatementIndex);
		}
	}

	// The code block of the filters has no mapping. As CExprCodeBlock::GetResultType: the type of the last, `true` of none.
	const TQueryHandle<FType> ResultType = FilterNodes.IsEmpty() ? TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::True)) : Tree.Nodes[FilterNodes.Last()].ResultType;
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, GetSourceId(Analysis, MacroCall), false, ResultType, FilterNodes);

	const bool bFoundFallible = Tree.CanFail(OutNode, Analysis.UploadedAtFNVersion);

	// Avoid over-reporting empty macros; zero arguments are diagnosed as malformed macro forms
	if (bRequiresGeneratorOrFallible && !(NumStatements == 0 || bFoundGenerator || bFoundFallible))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectIterable,
			uLang::CUTF8String("Arguments to %s must include either a <decides> expression or a generator expression (X:=range, X:array, or X:map)", ScopeName));
	}
	else
	{
		for (const int32 StatementIndex : FallibleFilterExpressionIndices)
		{
			if (!RequireExpressionCanFail(Analysis, FilterNodes[StatementIndex], uLang::CUTF8String("the '%s' filter expression", ScopeName).AsCString()))
			{
				return false;
			}
		}
	}
	return true;
}

// As AnalyzeMacroClauseAsCodeBlock of the clause DesugarBraceIterationForm appends to MacroCall, a `for{..}` or
// `first{..}` (LSA:18652-18685): a code block of one expression, the name of the last expression or the tuple of the
// names of the expressions between commas. The block, and the name or the tuple, are mapped as the macro call is; a name
// in the tuple has no mapping. The name of a definition is that of its variable, as the source writes it, else the
// generated name the expression is the value of. False if not handled.
static bool AnalyzeBraceIterationBody(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Exprs = Clause.Exprs();
	const bool bMakeTuple = Exprs.Num() > 1 && Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;

	// The nested control scope the block makes
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	int32 BlockScope = -1;
	if (!EnterControlScope(Analysis, Source, BlockScope))
	{
		return false;
	}
	TGuardValue<int32> ScopeGuard(Analysis.CurrentScope, BlockScope);

	// A name is analyzed after everything the macro call has under it
	const int32 Position = GetLastPosition(Analysis, MacroCall) + 1;
	const auto AnalyzeName = [&Analysis, &Tree, &MacroCall, &Exprs, Position](int32 Index, bool bMapped, const FExprCtx& NameExprCtx, int32& OutNameNode)
	{
		const VerseInc::CExprIdentifierUnresolved* Variable = nullptr;
		if (!IsBoundToFreshIdentifier(*Exprs[Index], Variable))
		{
			return AnalyzeMadeIdentifier(Analysis, MacroCall, bMapped, uLang::CUTF8String(Variable->_Symbol.GetText()), Position, NameExprCtx, OutNameNode);
		}
		const int32 Local = FindGeneratedLocal(Analysis, *Exprs[Index]);
		return Local != -1 && AnalyzeGeneratedLocalUse(Analysis, MacroCall, bMapped, Tree.Locals[Local].Definition, Position, NameExprCtx, OutNameNode);
	};

	int32 StatementNode = -1;
	if (bMakeTuple)
	{
		if (!AnalyzeMadeTuple(Analysis, Exprs.Num(), Source, true, ExprCtx,
				[&AnalyzeName](int32 Index, const FExprCtx& ElementExprCtx, int32& OutElementNode) { return AnalyzeName(Index, false, ElementExprCtx, OutElementNode); }, StatementNode))
		{
			return false;
		}
	}
	else if (!AnalyzeName(Exprs.Num() - 1, true, ExprCtx, StatementNode))
	{
		return false;
	}

	// As CExprCodeBlock::GetResultType: the type of its one statement
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, Source, true, Tree.Nodes[StatementNode].ResultType, MakeArrayView(&StatementNode, 1));
	return true;
}

// As AnalyzeAnyIterated (LSA:17532-17610), of MacroCall, a `for` or a `first`, whose node is of NodeType and whose name is
// ScopeName: of two clauses, or of the one clause of `for{..}`, whose body DesugarBraceIterationForm makes. False if not
// handled.
static bool AnalyzeAnyIterated(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::EAstNodeType NodeType, const char* ScopeName, const FExprCtx& ExprCtx,
	int32& OutNode)
{
	if (Analysis.bFormsNotImplemented)
	{
		// As LSA:17536-17543, of an iteration in a type of a declaration and in the body of a function with no return type:
		// the error has the macro call, and no local under it is made
		if (!SetLocalsNotMade(Analysis, MacroCall))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			uLang::CUTF8String("Support for macro '%s' in this context is not yet implemented.", ScopeName));
		const int32 MacroCallNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::MacroCall, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>());
		OutNode = Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), MacroCallNode);
		return true;
	}

	const bool bBraceForm = MacroCall.Clauses().Num() == 1;
	if (bBraceForm && !AreGeneratedNamesKnown(Analysis, Analysis.CurrentScope))
	{
		// TODO: the names GenerateUniqueName makes (LSA:23718-23731) in a scope that is no control scope and not that of the
		// function whose body the root is: the scope's count of them is not known from the root alone
		return false;
	}

	// TODO: ErrSemantic_Unimplemented of a `for` directly in the body of a function with no return type (LSA:17536-17543),
	// which is not analyzed

	// Analyze the of clause
	const VerseInc::CExprMacroCall::CClause& OfClause = MacroCall.Clauses()[0];
	if (OfClause.Exprs().Num() == 0)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro,
			uLang::CUTF8String("The macro '%s' cannot have zero arguments - it expects iterator mapping such as %s(Value:Iterable).", ScopeName, ScopeName));
	}

	// The filters are a code block in a scope of their own, which the body is in too.
	// If the OfClause is a tuple, then it's ok with non-failing expressions.
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	const bool bMakeTuple = OfClause.Exprs().Num() > 1 && OfClause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;
	int32 FilterScope = -1;
	if (!EnterControlScope(Analysis, Source, FilterScope))
	{
		return false;
	}
	TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, FilterScope);
	int32 Children[2] = {-1, -1};
	if (!AnalyzeFilterBlock(Analysis, ScopeName, MacroCall, ExprCtx.WithDecides().WithResultIsIgnored(), !bMakeTuple, Children[0]))
	{
		return false;
	}

	// Analyze body. Propagate the required type into the body subexpression: of a `for` the element type of the array that
	// is required, of a `first` what is required.
	const bool bFor = NodeType == VerseInc::EAstNodeType::Flow_Iteration;
	const TQueryHandle<FType> RequiredBodyType = bFor ? GetArrayElementType(Analysis, ExprCtx.RequiredType) : ExprCtx.RequiredType;

	// Analyze the body clause as a code block with the iteration variable: it is mapped as the macro call is
	const FExprCtx BodyExprContext = ExprCtx.ResultContext == EResultContext::ResultIsIgnored ? ExprCtx.WithResultIsIgnored() : ExprCtx.WithResultIsUsed(RequiredBodyType);
	if (!(bBraceForm ? AnalyzeBraceIterationBody(Analysis, MacroCall, BodyExprContext, Children[1]) : AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, BodyExprContext, Children[1], 1)))
	{
		return false;
	}

	// The result of a `for` is an array of the element type: the type of the body, the unknown type of one that is an error.
	// That of a `first` is the type of the body. The CExprIteration takes the place of the macro call, with its mapping.
	const TQueryHandle<FType>& BodyType = Analysis.Tree.Nodes[Children[1]].ResultType;
	OutNode = Analysis.Tree.AddAnalyzedNode(NodeType, Source, true, bFor ? GetIterationResultType(Analysis, BodyType) : BodyType, MakeArrayView(Children));
	return true;
}

bool AnalyzeMacroCall_For(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Verify that macro is of the form 'for{}', 'for(){}' or 'for() do {}'
	VerseLegacy::EDiagnostic Glitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1m2, VerseInc::EMacroClauseTag::Do | VerseInc::EMacroClauseTag::None, Glitch))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, Glitch, Glitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Desugar m1 form: for{exprs} -> for(exprs){bodyExpr}. The body is made where it is analyzed (AnalyzeBraceIterationBody).
	if (MacroCall.Clauses().Num() == 1 && MacroCall.Clauses()[0].Exprs().Num() == 0)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag, "Empty clause, must be at least one expression in for{...}.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// As _Context._Loop, which `rush` and `branch` read. A `break` under a `for` reads what is around the `for`.
	TGuardValue<bool> LoopGuard(Analysis.bInLoop, true);
	return AnalyzeAnyIterated(Analysis, MacroCall, VerseInc::EAstNodeType::Flow_Iteration, "for", ExprCtx, OutNode);
}

// The word AnalyzeMacroCall_First takes by name
struct FControlFlowWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _InnateMacros._first
	FOffsetString FirstMacro;
};
NESS_REFLECT_STRUCT(, FControlFlowWords, void, FirstMacro);

void AddControlFlowAnalysis(FQueryRegistration& Registration)
{
	FControlFlowWords Words;
	Words.FirstMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::First));
	Registration.AddData(MoveTemp(Words));
}

const FOffsetString& GetFirstMacroWord(IQueryContext& Context)
{
	return Context.GetQueryData<FControlFlowWords>()->FirstMacro;
}

bool AnalyzeMacroCall_First(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Verify that macro is of the form 'first{}', 'first(){}' or 'first() do {}'
	VerseLegacy::EDiagnostic Glitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1m2, VerseInc::EMacroClauseTag::Do | VerseInc::EMacroClauseTag::None, Glitch))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, Glitch, Glitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Desugar m1 form: first{exprs} -> first(exprs){bodyExpr}. The body is made where it is analyzed (AnalyzeBraceIterationBody).
	if (MacroCall.Clauses().Num() == 1 && MacroCall.Clauses()[0].Exprs().Num() == 0)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag, "Empty clause, must be at least one expression in first{...}.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// The CExprFirst has what the macro requires
	TGuardValue<bool> LoopGuard(Analysis.bInLoop, true);
	return AnalyzeAnyIterated(Analysis, MacroCall, VerseInc::EAstNodeType::Flow_First, "first", ExprCtx, OutNode)
		&& RequireEffects(Analysis, OutNode, FEffectSet(EVerseEffect::Decides), ExprCtx.AllowedEffects, "first");
}

// As ValidateBreakContext (LSA:11908-11964): produce an error message for a break that is in an invalid context
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static void ValidateBreakContext(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& AstNode)
{
	if (Analysis.Breakable.bSet)
	{
		switch (Analysis.Breakable.NodeType)
		{
		case VerseInc::EAstNodeType::Flow_Loop:
			// The only valid use of break is within a `loop`
			return;

		// Invalid uses of break with specific error messages:
		case VerseInc::EAstNodeType::Flow_Defer:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfDefer);
			return;
		case VerseInc::EAstNodeType::Concurrent_Spawn:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfSpawn);
			return;
		case VerseInc::EAstNodeType::Concurrent_Branch:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfBranch);
			return;
		case VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfArchetype);
			return;
		case VerseInc::EAstNodeType::Concurrent_When:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfWhen);
			return;
		case VerseInc::EAstNodeType::Concurrent_Upon:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfUpon);
			return;
		case VerseInc::EAstNodeType::Assignment:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfSetLive);
			return;
		case VerseInc::EAstNodeType::Definition_Data:
			ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_MayNotSkipOutOfVarLive);
			return;
		default:
			break;
		}
	}

	// Invalid uses of break without a specific error message:
	ReportGlitch(Analysis.Glitches, AstNode, VerseLegacy::EDiagnostic::ErrSemantic_BreakNotInBreakableContext);
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

bool AnalyzeBreak(FExpressionAnalysis& Analysis, const VerseInc::CExprBreak& Break, const FExprCtx& ExprCtx, int32& OutNode)
{
	if (Analysis.Function.IsNullOrEmpty())
	{
		ReportGlitch(Analysis.Glitches, Break, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedIdentifier, "`break` may only be used in a function.");
		OutNode = AddError(Analysis, Break);
		return true;
	}

	ValidateBreakContext(Analysis, Break);

	bool bDecidesIsAllowed = false;
	if (!ExprCtx.AllowedEffects.Allows(EVerseEffect::Decides, bDecidesIsAllowed))
	{
		// TODO: ErrSemantic_BreakInFailureContext where the allowed effects of the root are not known (LSA:11981-11984)
		return false;
	}
	if (bDecidesIsAllowed)
	{
		ReportGlitch(Analysis.Glitches, Break, VerseLegacy::EDiagnostic::ErrSemantic_BreakInFailureContext);
	}

	// The `break` stays where it is, with its mapping, and the associated control flow is linked to it.
	// As CExprBreak::GetResultType (LegacyExpression.cpp): `false`.
	OutNode = Analysis.Tree.AddBreak(GetSourceId(Analysis, Break), IsMapped(Break), TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::False)),
		FAnalyzedBreak{Analysis.Breakable.bSet, Analysis.Breakable.Source});

	// Analyze the attributes on the break expression
	return AnalyzeExpressionAttributes(Analysis, Break, OutNode);
}

// As SReachabilityAnalysisVisitor (LSA:285-335)
struct FReachabilityAnalysisVisitor
{
	FExpressionAnalysis& Analysis;

	// As _VstNode: the nearest node around that has a mapping, a node of the tree. -1 if none has one.
	int32 VstNode = -1;

	// As _DominatingSkips: the skipping jumps that dominate the current expression
	FConditionalSkipFlags DominatingSkips;
};

// A glitch at SGlitchLocus(_VstNode) of the visitor
static void ReportAtVstNode(FReachabilityAnalysisVisitor& Visitor, VerseLegacy::EDiagnostic Diagnostic)
{
	const FAnalyzedExpression& Tree = Visitor.Analysis.Tree;
	FGlitch& Glitch = Visitor.Analysis.Glitches.Glitches.AddDefaulted_GetRef();
	Glitch.Id = static_cast<uint16>(Diagnostic);
	if (Visitor.VstNode != -1)
	{
		const SVstNodeRef* VstNode = Tree.FindVstNode(Visitor.VstNode);
		Glitch.Node = VstNode != nullptr ? *VstNode : Tree.GetSource(Visitor.VstNode)->GetMappedVstNode();
	}
}

// As ProduceWarningIfUnreachable (LSA:319-334)
static void ProduceWarningIfUnreachable(FReachabilityAnalysisVisitor& Visitor)
{
	// If this code is dominated by an unconditional jump that skips it, and *not* an unconditional warning suppression,
	// emit a warning
	if (EnumHasAnyFlags(Visitor.DominatingSkips.Unconditional, ESkipFlags::NonSuppressed))
	{
		// Unless the code is also dominated by an unconditional warning suppression
		if (!EnumHasAnyFlags(Visitor.DominatingSkips.Unconditional, ESkipFlags::Suppressed))
		{
			ReportAtVstNode(Visitor, VerseLegacy::EDiagnostic::WarnSemantic_UnreachableCode);
		}

		// Once dead code is found suppress further warnings
		Visitor.DominatingSkips.Unconditional |= ESkipFlags::Suppressed;
	}
}

static bool Visit(FReachabilityAnalysisVisitor& Visitor, int32 Node);

// As VisitChildren of the node with the visitor
static bool VisitChildren(FReachabilityAnalysisVisitor& Visitor, int32 Node)
{
	for (const int32 Child : Visitor.Analysis.Tree.GetChildren(Node))
	{
		if (!Visit(Visitor, Child))
		{
			return false;
		}
	}
	return true;
}

// As SReachabilityAnalysisVisitor::Visit (LSA:337-632). False if not handled.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool Visit(FReachabilityAnalysisVisitor& Visitor, int32 Node)
{
	const FAnalyzedExpression& Tree = Visitor.Analysis.Tree;
	TGuardValue<int32> VstNodeGuard(Visitor.VstNode, Tree.Nodes[Node].bMapped ? Node : Visitor.VstNode);

	// Produce an unreachable warning if this expression is dominated by a jump that skips it
	ProduceWarningIfUnreachable(Visitor);

	switch (Tree.Nodes[Node].GetNodeType())
	{
	case VerseInc::EAstNodeType::Error_:
		// Don't recurse on the children of error nodes
		return true;
	case VerseInc::EAstNodeType::Noop_:
		// No children here
		return true;
	case VerseInc::EAstNodeType::Flow_If:
	{
		const FAnalyzedIf& If = Tree.GetIf(Node);
		if (!Visit(Visitor, If.Condition))
		{
			return false;
		}

		// Produce an unreachable warning once if there was a jump in the condition that skips the rest of the if
		ProduceWarningIfUnreachable(Visitor);

		FConditionalSkipFlags ThenEarlyExit;
		if (If.ThenClause != -1)
		{
			FReachabilityAnalysisVisitor ThenVisitor = Visitor;
			if (!Visit(ThenVisitor, If.ThenClause))
			{
				return false;
			}
			ThenEarlyExit = ThenVisitor.DominatingSkips;
		}

		FConditionalSkipFlags ElseEarlyExit;
		if (If.ElseClause != -1)
		{
			FReachabilityAnalysisVisitor ElseVisitor = Visitor;
			if (!Visit(ElseVisitor, If.ElseClause))
			{
				return false;
			}
			ElseEarlyExit = ElseVisitor.DominatingSkips;
		}

		Visitor.DominatingSkips.Conditional |= ThenEarlyExit.Conditional | ElseEarlyExit.Conditional;
		Visitor.DominatingSkips.Unconditional |= ThenEarlyExit.Unconditional & ElseEarlyExit.Unconditional;
		return true;
	}
	case VerseInc::EAstNodeType::Flow_Iteration:
	case VerseInc::EAstNodeType::Flow_First:
	{
		// A skip in an iteration may skip what follows it, from the upload version that analyzes skips from `for` on
		FReachabilityAnalysisVisitor ChildVisitor = Visitor;
		if (!VisitChildren(ChildVisitor, Node))
		{
			return false;
		}
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::AnalyzeSkipsFromForLoops(Visitor.Analysis.UploadedAtFNVersion))
		{
			Visitor.DominatingSkips.Conditional |= ChildVisitor.DominatingSkips.Unconditional | ChildVisitor.DominatingSkips.Conditional;
		}
		return true;
	}
	case VerseInc::EAstNodeType::Concurrent_SyncIterated:
	case VerseInc::EAstNodeType::Concurrent_RushIterated:
	case VerseInc::EAstNodeType::Concurrent_RaceIterated:
		// TODO: as `for` (LSA:387-400): with the iterated `sync`, `rush` and `race`
		return false;
	case VerseInc::EAstNodeType::Flow_Defer:
	{
		// defer should not have jumps that skip outside it. However, there may be an erroneous skipping jump remaining that
		// we produced an error for earlier in analysis; don't propagate that skip outside this expression to prevent
		// spurious errors about unreachable code following it.
		FReachabilityAnalysisVisitor ChildVisitor = Visitor;
		ChildVisitor.DominatingSkips = FConditionalSkipFlags{ESkipFlags::None, ESkipFlags::None};
		return VisitChildren(ChildVisitor, Node);
	}
	case VerseInc::EAstNodeType::Concurrent_Branch:
	case VerseInc::EAstNodeType::Concurrent_Spawn:
	{
		// As `defer`: branch and spawn should not have jumps that skip outside them
		FReachabilityAnalysisVisitor ChildVisitor = Visitor;
		ChildVisitor.DominatingSkips = FConditionalSkipFlags{ESkipFlags::None, ESkipFlags::None};
		return VisitChildren(ChildVisitor, Node);
	}
	case VerseInc::EAstNodeType::Flow_Loop:
	{
		// A break in a loop doesn't dominate expressions dominated by the loop, but a return does
		FReachabilityAnalysisVisitor BodyVisitor = Visitor;
		BodyVisitor.DominatingSkips.Conditional = ESkipFlags::None;
		if (!VisitChildren(BodyVisitor, Node))
		{
			return false;
		}

		// Only allow loop if sub-expression(s) are async or have some conditional jump that skips out of them. The invoke
		// time is asked where the answer depends on it alone.
		if (BodyVisitor.DominatingSkips.Conditional == ESkipFlags::None)
		{
			bool bBodyIsAsync = false;
			if (!Tree.IsAsync(Tree.GetChildren(Node)[0], bBodyIsAsync))
			{
				return false;
			}
			if (!bBodyIsAsync)
			{
				ReportAtVstNode(Visitor, VerseLegacy::EDiagnostic::ErrSemantic_InfiniteIteration);
			}
		}
		else if (BodyVisitor.DominatingSkips.Conditional == ESkipFlags::Return)
		{
			Visitor.DominatingSkips.Unconditional |= ESkipFlags::Return;
			Visitor.DominatingSkips.Conditional |= ESkipFlags::Return;
		}
		return true;
	}
	case VerseInc::EAstNodeType::Concurrent_Sync:
	{
		// sync has independent subexpressions that dominate the subsequent expressions, meaning that they will all be
		// evaluated before the subsequent expressions are evaluated
		FConditionalSkipFlags EarlyExits{ESkipFlags::None, ESkipFlags::None};
		for (const int32 Subexpression : Tree.GetChildren(Node))
		{
			FReachabilityAnalysisVisitor SubexpressionVisitor = Visitor;
			if (!Visit(SubexpressionVisitor, Subexpression))
			{
				return false;
			}
			EarlyExits.Unconditional |= SubexpressionVisitor.DominatingSkips.Unconditional;
			EarlyExits.Conditional |= SubexpressionVisitor.DominatingSkips.Conditional;
		}
		Visitor.DominatingSkips.Unconditional |= EarlyExits.Unconditional;
		Visitor.DominatingSkips.Conditional |= EarlyExits.Conditional;
		return true;
	}
	case VerseInc::EAstNodeType::Concurrent_Rush:
	case VerseInc::EAstNodeType::Concurrent_Race:
	{
		// rush and race have independent subexpressions that don't dominate the subsequent expressions, meaning that they
		// might not be evaluated before the subsequent expressions are evaluated
		FConditionalSkipFlags AllSubexpressionSkips{ESkipFlags::All, ESkipFlags::All};
		FConditionalSkipFlags AnySubexpressionSkips{ESkipFlags::None, ESkipFlags::None};
		for (const int32 Subexpression : Tree.GetChildren(Node))
		{
			FReachabilityAnalysisVisitor SubexpressionVisitor = Visitor;
			if (!Visit(SubexpressionVisitor, Subexpression))
			{
				return false;
			}
			AllSubexpressionSkips.Unconditional &= SubexpressionVisitor.DominatingSkips.Unconditional;
			AllSubexpressionSkips.Conditional &= SubexpressionVisitor.DominatingSkips.Conditional;
			AnySubexpressionSkips.Unconditional |= SubexpressionVisitor.DominatingSkips.Unconditional;
			AnySubexpressionSkips.Conditional |= SubexpressionVisitor.DominatingSkips.Conditional;
		}

		// Propagate skips from some subexpressions as conditional skips
		Visitor.DominatingSkips.Conditional |= AnySubexpressionSkips.Conditional;
		Visitor.DominatingSkips.Conditional |= AnySubexpressionSkips.Unconditional;

		// Propagate unconditional skips from *all* subexpressions as unconditional skips
		Visitor.DominatingSkips.Unconditional |= AllSubexpressionSkips.Unconditional;
		return true;
	}
	case VerseInc::EAstNodeType::Flow_CodeBlock:
		// Recurse on the code block's children. Don't produce an error that the code block is unreachable if one of the
		// children is a skipping jump.
		return VisitChildren(Visitor, Node);
	case VerseInc::EAstNodeType::Flow_Let:
		// As a code block
		return VisitChildren(Visitor, Node);
	case VerseInc::EAstNodeType::Flow_ProfileBlock:
		// As a code block
		return VisitChildren(Visitor, Node);
	case VerseInc::EAstNodeType::Flow_Return:
	case VerseInc::EAstNodeType::Flow_Break:
	{
		// Recurse on the node's children
		if (!VisitChildren(Visitor, Node))
		{
			return false;
		}

		// After visiting the children, check again if this parent node is unreachable
		ProduceWarningIfUnreachable(Visitor);

		// Record the return/break as dominating the subsequent expressions.
		const ESkipFlags Skip = Tree.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Flow_Break ? ESkipFlags::Break : ESkipFlags::Return;
		Visitor.DominatingSkips.Unconditional |= Skip;
		Visitor.DominatingSkips.Conditional |= Skip;

		// If the return/break has the ignore_unreachable attribute, suppress reachability errors following it
		if (Tree.HasAttributes(Node) && Tree.HasAttributeClass(Node, FindIgnoreUnreachableClass(*Visitor.Analysis.Context.Execute(BuiltInTableQuery).Get())))
		{
			Visitor.DominatingSkips.Unconditional |= ESkipFlags::Suppressed;
			Visitor.DominatingSkips.Conditional |= ESkipFlags::Suppressed;
		}
		return true;
	}
	case VerseInc::EAstNodeType::Definition_Function:
		// Don't recurse into nested function definitions
		return true;
	case VerseInc::EAstNodeType::Definition_Class:
		// TODO: a node the reachability does not go into (LSA:517-520): with the definitions in a body
		return false;
	case VerseInc::EAstNodeType::Ir_AllOne:
	case VerseInc::EAstNodeType::Ir_For:
	case VerseInc::EAstNodeType::Ir_IteratedBody:
	case VerseInc::EAstNodeType::Ir_ArrayAdd:
	case VerseInc::EAstNodeType::Ir_MapAdd:
	case VerseInc::EAstNodeType::Ir_ArrayUnsafeCall:
	case VerseInc::EAstNodeType::Ir_ConvertToDynamic:
	case VerseInc::EAstNodeType::Ir_ConvertFromDynamic:
	case VerseInc::EAstNodeType::Ir_DataOfDynamic:
	case VerseInc::EAstNodeType::Context_Project:
	case VerseInc::EAstNodeType::Context_CompilationUnit:
	case VerseInc::EAstNodeType::Context_Package:
		// No tree has one (LSA:522-541)
		checkNoEntry();
		return false;
	case VerseInc::EAstNodeType::Concurrent_Upon:
	case VerseInc::EAstNodeType::Concurrent_When:
		// As the default, of a node the legacy visitor finds no child of (CExprBinaryAwaitOp has no VisitChildren): what is
		// under an `upon` or a `when` is not visited
		ProduceWarningIfUnreachable(Visitor);
		return true;
	default:
		// Every other node, as the cases of the default (LSA:543-630). Recurse on the node's children.
		if (!VisitChildren(Visitor, Node))
		{
			return false;
		}

		// After visiting the children, check again if this parent node is unreachable
		ProduceWarningIfUnreachable(Visitor);
		return true;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

bool ValidateControlFlow(FExpressionAnalysis& Analysis, int32 Root, FConditionalSkipFlags& OutSkipFlags)
{
	// Iterate recursively across all expressions in routine
	FReachabilityAnalysisVisitor Visitor{Analysis};
	if (!Visit(Visitor, Root))
	{
		return false;
	}
	OutSkipFlags = Visitor.DominatingSkips;
	return true;
}
