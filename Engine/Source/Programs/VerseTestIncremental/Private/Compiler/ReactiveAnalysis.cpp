// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ReactiveAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ConcurrencyAnalysis.h"
#include "Compiler/EffectSet.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The words of the macros of reactive programming, as _InnateMacros of the legacy analyzer
struct FReactiveWords
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString AwaitMacro;
	FOffsetString BatchMacro;
	FOffsetString UponMacro;
	FOffsetString WhenMacro;
};
NESS_REFLECT_STRUCT(, FReactiveWords, void, AwaitMacro, BatchMacro, UponMacro, WhenMacro);

// From the reserved symbols of the legacy compiler
static FReactiveWords MakeReactiveWords()
{
	using namespace VerseLegacy;

	FReactiveWords Words;
	Words.AwaitMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Await));
	Words.BatchMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Batch));
	Words.UponMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Upon));
	Words.WhenMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::When));
	return Words;
}

void AddReactiveAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeReactiveWords());
}

bool IsReactiveProgrammingEnabled(IQueryContext& Context)
{
	const FBuildSettings& Settings = *Context.Execute(BuildSettingsQuery).Get();
	return Settings.bTargetVerseVM && Settings.bEnableReactiveProgramming;
}

void AnalyzeLive(FExpressionAnalysis& Analysis, const VerseInc::CExprLive& Live, int32& OutNode)
{
	// `live` is not yet implemented as a general expression
	ReportGlitch(Analysis.Glitches, Live, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`live` is only supported on the left-hand side of a definition.");
	OutNode = AddError(Analysis, Live);
}

FExprCtx WithLiveDefinitionValueEffects(IQueryContext& Context, const FExprCtx& RightCtx)
{
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	FAllowedEffects LiveAllowedEffects = RightCtx.AllowedEffects;
	LiveAllowedEffects.RestrictAllowedEffects(EffectSets.Computes | EffectSets.Allocates | EffectSets.Reads | EffectSets.Dictates);
	LiveAllowedEffects.DecidesContext = EDecidesContext::DecidesIsNotForbidden;
	return RightCtx.With(LiveAllowedEffects);
}

FExprCtx WithLiveAssignmentValueEffects(IQueryContext& Context, const FExprCtx& RightExprCtx)
{
	// The effects are these whatever the assignment is allowed, of an expression and of a constructor
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	return RightExprCtx.With(FAllowedEffects(EffectSets.Computes | EffectSets.Allocates | EffectSets.Reads | EffectSets.Dictates));
}

EReactiveMacro GetReactiveMacro(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall, uint32 UploadedAtFNVersion)
{
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	if (Name.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return EReactiveMacro::None;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
	if (Identifier.Context() || Identifier.Qualifier())
	{
		return EReactiveMacro::None;
	}

	const FReactiveWords& Words = *Context.GetQueryData<FReactiveWords>();
	const uLang::CUTF8StringView Text = Identifier._Symbol.GetText();
	if (Text == Words.AwaitMacro.ToStringView() && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableAwaitMacro(UploadedAtFNVersion))
	{
		return EReactiveMacro::Await;
	}
	if (Text == Words.BatchMacro.ToStringView() && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableBatchMacro(UploadedAtFNVersion))
	{
		return EReactiveMacro::Batch;
	}
	if (Text == Words.UponMacro.ToStringView() && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableAwaitMacro(UploadedAtFNVersion))
	{
		return EReactiveMacro::Upon;
	}
	if (Text == Words.WhenMacro.ToStringView() && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableAwaitMacro(UploadedAtFNVersion))
	{
		return EReactiveMacro::When;
	}
	return EReactiveMacro::None;
}

const FOffsetString& GetReactiveMacroWord(IQueryContext& Context, EReactiveMacro Macro)
{
	const FReactiveWords& Words = *Context.GetQueryData<FReactiveWords>();
	switch (Macro)
	{
	case EReactiveMacro::Await:
		return Words.AwaitMacro;
	case EReactiveMacro::Batch:
		return Words.BatchMacro;
	case EReactiveMacro::Upon:
		return Words.UponMacro;
	case EReactiveMacro::When:
		return Words.WhenMacro;
	case EReactiveMacro::None:
	default:
		checkNoEntry();
		return Words.AwaitMacro;
	}
}

void CollectReactiveLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EReactiveMacro Macro, int32 Scope,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	// Nothing under a macro call that is an error is analyzed
	if (!IsReactiveProgrammingEnabled(Analysis.Context))
	{
		return;
	}

	VerseLegacy::EDiagnostic Glitch{};
	switch (Macro)
	{
	case EReactiveMacro::Await:
	case EReactiveMacro::Batch:
		// As AnalyzeMacroCall_Await and AnalyzeMacroCall_Batch: the expressions are in one scope of the macro, where the
		// form is `await{..}` or `batch{..}`
		if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
		{
			const int32 MacroScope = Analysis.Tree.AddScope(Scope, GetSourceId(Analysis, MacroCall));
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : MacroCall.Clauses()[0].Exprs())
			{
				CollectChild(*SubExpr, MacroScope);
			}
		}
		break;
	case EReactiveMacro::Upon:
	case EReactiveMacro::When:
		// As AnalyzeBinaryAwaitMacro: the expressions of the first clause are in the capture scope of the macro, those of
		// the second in a scope in it, where the form is `m(..){..}`
		if (VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m2, VerseInc::EMacroClauseTag::None, Glitch))
		{
			const int32 DomainScope = Analysis.Tree.AddScope(Scope, GetSourceId(Analysis, MacroCall));
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : MacroCall.Clauses()[0].Exprs())
			{
				CollectChild(*SubExpr, DomainScope);
			}
			const int32 RangeScope = Analysis.Tree.AddScope(DomainScope, GetSourceId(Analysis, MacroCall));
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : MacroCall.Clauses()[1].Exprs())
			{
				CollectChild(*SubExpr, RangeScope);
			}
		}
		break;
	case EReactiveMacro::None:
	default:
		checkNoEntry();
		break;
	}
}

// The CExprAwait or the CExprBatch of MacroCall, of the form `m{..}`: a node of NodeType whose children are the expressions
// of the clause, each analyzed with SubExprCtx in one scope of the macro (LSA:20074-20092, 20111-20129). False if not handled.
static bool AnalyzeCompoundMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::EAstNodeType NodeType, const FExprCtx& SubExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	// The expressions are in a nested control scope. The type is that of the last one, `void` of none; null where the last
	// one is an error, as the unknown type.
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	TQueryHandle<FType> ResultType = Context.Execute(GlobalTypeQuery, ETypeKind::Void);
	TArray<int32> SubExprNodes;
	{
		int32 ControlScope = -1;
		if (!EnterControlScope(Analysis, Source, ControlScope))
		{
			return false;
		}
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, ControlScope);
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : MacroCall.Clauses()[0].Exprs())
		{
			int32 SubExprNode = -1;
			if (!AnalyzeExpression(Analysis, *SubExpr, SubExprCtx, SubExprNode))
			{
				return false;
			}
			ResultType = Tree.Nodes[SubExprNode].ResultType;
			SubExprNodes.Add(SubExprNode);
		}
	}

	// The node takes the place of the macro call, with its mapping
	OutNode = Tree.AddAnalyzedNode(NodeType, Source, true, ResultType, SubExprNodes);
	return true;
}

// As AnalyzeMacroCall_Await (LSA:20057-20093)
static bool AnalyzeMacroCall_Await(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	if (!IsReactiveProgrammingEnabled(Context))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, "Unknown identifier `await`.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	FAllowedEffects SubExprAllowedEffects = ExprCtx.AllowedEffects;
	SubExprAllowedEffects.RestrictAllowedEffects(EffectSets.Computes | EffectSets.Reads | EffectSets.Dictates);
	SubExprAllowedEffects.AddAllowedEffects(EffectSets.Decides);
	if (!AnalyzeCompoundMacroCall(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Await, ExprCtx.WithResultIsIgnored().With(SubExprAllowedEffects), OutNode))
	{
		return false;
	}

	// The effects are required of the macro call, and the CExprAwait that replaces it has them (ReplaceMapping): required
	// here, of the node the tree has by now
	return RequireEffects(Analysis, OutNode, (EffectSets.Transacts | EffectSets.Suspends) & ~EffectSets.Dictates, ExprCtx.AllowedEffects, "'await' macro");
}

// As AnalyzeMacroCall_Batch (LSA:20095-20130)
static bool AnalyzeMacroCall_Batch(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	if (!IsReactiveProgrammingEnabled(Context))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, "Unknown identifier `batch`.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	FAllowedEffects SubExprAllowedEffects = ExprCtx.AllowedEffects;
	SubExprAllowedEffects.RestrictAllowedEffects(EffectSets.NoRollback | EffectSets.Transacts | EffectSets.Decides);
	return AnalyzeCompoundMacroCall(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Batch, ExprCtx.WithResultIsIgnored().With(SubExprAllowedEffects), OutNode);
}

// As AnalyzeBinaryAwaitMacro (LSA:20133-20195): the CExprUpon or the CExprWhen of MacroCall, a node of NodeType.
// bRangeResultType: whether the task is of the type of the last expression of the second clause, and not of `void`.
static bool AnalyzeBinaryAwaitMacro(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::EAstNodeType NodeType, const char* UnknownIdentifierErrorMessage,
	const char* EffectErrorMessage, bool bRangeResultType, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	if (!IsReactiveProgrammingEnabled(Context))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, UnknownIdentifierErrorMessage);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m2))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);

	// A `return` or a `break` may not leave the macro
	const FSkipContext NewExpr{true, NodeType, Source};
	TGuardValue<FSkipContext> ReturnableGuard(Analysis.Returnable, NewExpr);
	TGuardValue<FSkipContext> BreakableGuard(Analysis.Breakable, NewExpr);

	// Both clauses are in the capture scope of the macro
	int32 DomainScope = -1;
	if (!EnterControlScope(Analysis, Source, DomainScope))
	{
		return false;
	}
	TGuardValue<int32> DomainScopeGuard(Analysis.CurrentScope, DomainScope);

	TArray<int32> DomainNodes;
	{
		FAllowedEffects DomainAllowedEffects = ExprCtx.AllowedEffects;
		DomainAllowedEffects.RestrictAllowedEffects(EffectSets.Computes | EffectSets.Reads | EffectSets.Dictates);
		DomainAllowedEffects.AddAllowedEffects(EffectSets.Decides);
		const FExprCtx DomainCtx = ExprCtx.WithResultIsIgnored().With(DomainAllowedEffects);
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : MacroCall.Clauses()[0].Exprs())
		{
			int32 SubExprNode = -1;
			if (!AnalyzeExpression(Analysis, *SubExpr, DomainCtx, SubExprNode))
			{
				return false;
			}
			DomainNodes.Add(SubExprNode);
		}
	}

	// The type of the second clause is that of its last expression, `void` of none
	TQueryHandle<FType> RangeResultType = Context.Execute(GlobalTypeQuery, ETypeKind::Void);
	TArray<int32> RangeNodes;
	{
		FAllowedEffects RangeAllowedEffects = ExprCtx.AllowedEffects;
		RangeAllowedEffects.RestrictAllowedEffects(~EffectSets.NoRollback);
		const FExprCtx RangeCtx = ExprCtx.With(RangeAllowedEffects).WithResultIsSpawned(TQueryHandle<FType>());
		int32 RangeScope = -1;
		if (!EnterControlScope(Analysis, Source, RangeScope))
		{
			return false;
		}
		TGuardValue<int32> RangeScopeGuard(Analysis.CurrentScope, RangeScope);
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : MacroCall.Clauses()[1].Exprs())
		{
			int32 SubExprNode = -1;
			if (!AnalyzeExpression(Analysis, *SubExpr, RangeCtx, SubExprNode))
			{
				return false;
			}
			RangeResultType = Tree.Nodes[SubExprNode].ResultType;
			RangeNodes.Add(SubExprNode);
		}
	}
	if (RangeResultType.IsNullOrEmpty())
	{
		// Of an error
		RangeResultType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}

	TQueryHandle<FType> ResultType;
	if (!InstantiateTaskType(Analysis, MacroCall, bRangeResultType ? RangeResultType : TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Void)), ResultType))
	{
		return false;
	}

	// The node takes the place of the macro call, with its mapping and what the macro requires
	OutNode = Tree.AddBinaryAwait(NodeType, Source, true, ResultType, DomainNodes, RangeNodes);
	return RequireEffects(Analysis, OutNode, EffectSets.Transacts & ~EffectSets.Dictates, ExprCtx.AllowedEffects, EffectErrorMessage);
}

bool AnalyzeReactiveMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EReactiveMacro Macro, const FExprCtx& ExprCtx, int32& OutNode)
{
	switch (Macro)
	{
	case EReactiveMacro::Await:
		return AnalyzeMacroCall_Await(Analysis, MacroCall, ExprCtx, OutNode);
	case EReactiveMacro::Batch:
		return AnalyzeMacroCall_Batch(Analysis, MacroCall, ExprCtx, OutNode);
	case EReactiveMacro::Upon:
		return AnalyzeBinaryAwaitMacro(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Upon, "Unknown identifier `upon`.", "'upon' macro", true, ExprCtx, OutNode);
	case EReactiveMacro::When:
		return AnalyzeBinaryAwaitMacro(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_When, "Unknown identifier `when`.", "'when' macro", false, ExprCtx, OutNode);
	case EReactiveMacro::None:
	default:
		checkNoEntry();
		return false;
	}
}
