// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/MacroFormAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionFormAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The words AnalyzeMacroCall takes by name
struct FMacroFormWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _InnateMacros._let and _InnateMacros._dictate
	FOffsetString LetMacro;
	FOffsetString DictateMacro;
};
NESS_REFLECT_STRUCT(, FMacroFormWords, void, LetMacro, DictateMacro);

void AddMacroFormAnalysis(FQueryRegistration& Registration)
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FMacroFormWords Words;
	Words.LetMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Let));
	Words.DictateMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Dictate));
	Registration.AddData(MoveTemp(Words));
}

const FOffsetString& GetLetMacroWord(IQueryContext& Context)
{
	return Context.GetQueryData<FMacroFormWords>()->LetMacro;
}

const FOffsetString& GetDictateMacroWord(IQueryContext& Context)
{
	return Context.GetQueryData<FMacroFormWords>()->DictateMacro;
}

void CollectLetLocals(const VerseInc::CExprMacroCall& MacroCall, int32 Scope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	// Where the `let` is an error nothing under it is analyzed, and what is no definition is not analyzed
	VerseLegacy::EDiagnostic Glitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
	{
		return;
	}
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : MacroCall.Clauses()[0].Exprs())
	{
		if (Expr->GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			CollectChild(*Expr, Scope);
		}
	}
}

bool AnalyzeMacroCall_Let(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (ExprArgs.ArchetypeInstantiationContext != EArchetypeInstantiationContext::ArchetypeInstantiationArgument)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`let` is currently only supported as argument to an archetype instantiation.");
	}
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() > 1 && Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Definitions inside `let` should be separated by semicolons or newlines.");
	}

	// Note, no control scope is added. The archetype instantiation will add a control scope. Any `let`-bound names are
	// available within the archetype instantiation.
	TArray<int32> SubExprs;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
	{
		if (Expr->GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			// The node does not keep it
			ReportExpectedDefinitionError(*Expr, Analysis.Glitches);
			continue;
		}
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Expr);
		if (IsMapRemoval(Analysis.Context, Definition) || !IsDefinitionLhsDefineable(Definition))
		{
			// TODO: a member whose left side cannot be defined: it goes to the definition's own analysis with no branch
			// before it (LSA:20679-20680, 21295-21307)
			return false;
		}
		int32 SubExpr = -1;
		if (!AnalyzeDefinition(Analysis, Definition, ExprCtx.WithResultIsIgnored(), SubExpr))
		{
			return false;
		}
		SubExprs.Add(SubExpr);
	}

	// The CExprLet takes the place of the macro call, with its mapping. As CExprLet::GetResultType: the type of the last
	// definition, `true` of none.
	const TQueryHandle<FType> ResultType = SubExprs.IsEmpty() ? TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::True)) : Analysis.Tree.Nodes[SubExprs.Last()].ResultType;
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_Let, GetSourceId(Analysis, MacroCall), true, ResultType, SubExprs);
	return true;
}

bool AnalyzeMacroCall_Dictate(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "Malformed `dictate` macro invocation. Expected: `dictate { Code ... }`.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// TODO: `dictate{..}`, an `if` over the call of PredictsIsRunningOnServer of /Verse.org/Predicts (LSA:8098-8152):
	// with `dictate`
	return false;
}
