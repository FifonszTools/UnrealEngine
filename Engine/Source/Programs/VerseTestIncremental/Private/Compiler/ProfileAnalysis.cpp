// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ProfileAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The word AnalyzeMacroCall_Profile takes by name
struct FProfileWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _InnateMacros._profile
	FOffsetString ProfileMacro;
};
NESS_REFLECT_STRUCT(, FProfileWords, void, ProfileMacro);

void AddProfileAnalysis(FQueryRegistration& Registration)
{
	FProfileWords Words;
	Words.ProfileMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Profile));
	Registration.AddData(MoveTemp(Words));
}

const FOffsetString& GetProfileMacroWord(IQueryContext& Context)
{
	return Context.GetQueryData<FProfileWords>()->ProfileMacro;
}

// We only allow profile statements inside code blocks. You can't use them to initialize class members for example
// (LSA:8023-8033). Scope: the scope of the tree the `profile` is in.
static bool IsProfileAllowed(const FExpressionAnalysis& Analysis, int32 Scope)
{
	const bool bControlScope = Scope != -1 || Analysis.Scope.Get()->Kind == EScopeKind::Function;
	return bControlScope && !IsInDataOfNoControlScope(Analysis);
}

void CollectProfileLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 Scope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	// Where the `profile` is an error nothing under it is analyzed.
	// TODO: a `profile` whose tag is no string is an error too (LSA:8047-8053): a local under its body is collected, and
	// its root is then not handled
	VerseLegacy::EDiagnostic Glitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1m2, VerseInc::EMacroClauseTag::None, Glitch) || !IsProfileAllowed(Analysis, Scope))
	{
		return;
	}
	const bool bArguments = MacroCall.Clauses().Num() == 2;
	const VerseInc::CExprMacroCall::CClause& CodeBlockClause = MacroCall.Clauses()[bArguments ? 1 : 0];
	if ((bArguments && MacroCall.Clauses()[0].Exprs().Num() != 1) || CodeBlockClause.Exprs().Num() == 0)
	{
		return;
	}

	// The tag is analyzed in the scope the `profile` is in, the body as a code block in a scope of its own
	if (bArguments)
	{
		CollectChild(*MacroCall.Clauses()[0].Exprs()[0], Scope);
	}
	const int32 BlockScope = Analysis.Tree.AddScope(Scope, GetSourceId(Analysis, MacroCall));
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : CodeBlockClause.Exprs())
	{
		CollectChild(*Expr, BlockScope);
	}
}

bool AnalyzeMacroCall_Profile(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;

	// profile(args) {codeblock}
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1m2))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Args form: profile(args): subblock. NoArgs form: profile: subblock.
	const bool bArguments = MacroCall.Clauses().Num() == 2;
	const int32 CodeBlockClauseIndex = bArguments ? 1 : 0;

	// We only allow profile statements inside code blocks
	if (!IsProfileAllowed(Analysis, Analysis.CurrentScope))
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ProfileOnlyAllowedInFunctions, "`profile` blocks are only allowed inside of functions");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Validate the arguments
	TArray<int32, TInlineAllocator<2>> Children;
	if (bArguments)
	{
		const VerseInc::CExprMacroCall::CClause& ArgumentsClause = MacroCall.Clauses()[0];
		if (ArgumentsClause.Exprs().Num() != 1)
		{
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedParameter, "`profile` argument must be a string expression");
			OutNode = AddError(Analysis, MacroCall);
			return true;
		}

		// Analyze the user-tag expression
		const TQueryHandle<FType> StringAliasType = Analysis.Context.Execute(BuiltInTableQuery).Get()->StringAliasType;
		int32 UserTag = -1;
		if (!AnalyzeExpression(Analysis, *ArgumentsClause.Exprs()[0], ExprCtx.WithResultIsUsed(StringAliasType), UserTag))
		{
			return false;
		}

		// As IsStringType of the normal type of the tag, the unknown type of an error: an array of `char8`
		const TQueryHandle<FType>& UserTagType = Tree.Nodes[UserTag].ResultType;
		const FArrayType* ArrayType = UserTagType.IsNullOrEmpty() ? nullptr : GetNormalType(Analysis, UserTagType).Get()->As<FArrayType>();
		if (ArrayType == nullptr || GetNormalType(Analysis, ArrayType->InnerType).Get()->Kind != ETypeKind::Char8)
		{
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedParameter, "`profile` argument must be a string expression");
			OutNode = AddError(Analysis, MacroCall);
			return true;
		}
		Children.Add(UserTag);
	}

	// Validate the code block
	if (MacroCall.Clauses()[CodeBlockClauseIndex].Exprs().Num() == 0)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`profile` codeblock must not be empty");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Analyze the macro clause as a code block, and set it as the profile block body.
	// We don't yet support suspends effects inside of a profile block.
	const FExprCtx BodyExprCtx =
		WithControlFlowResultReferenceableContext(ExprCtx.AllowReturnFromLeadingStatementsAsSubexpressionOfReturn().With(ExprCtx.AllowedEffects.With(EVerseEffect::Suspends, false)));
	int32 Body = -1;
	// The type of the block is read below, even if the result of the `profile` is ignored
	const bool bResultTypeRequired = true;
	if (!AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, BodyExprCtx, Body, CodeBlockClauseIndex, bResultTypeRequired))
	{
		return false;
	}
	Children.Add(Body);

	// The CExprProfileBlock takes the place of the macro call, with its mapping: its children are the tag, where it has
	// one, and then the body, whose type is its type
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_ProfileBlock, GetSourceId(Analysis, MacroCall), true, Tree.Nodes[Body].ResultType, Children);
	return true;
}
