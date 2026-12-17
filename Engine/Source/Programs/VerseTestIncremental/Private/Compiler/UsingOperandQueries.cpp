// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UsingOperandQueries.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - reports `type{..}` in the operand as no module; an operand whose type has the unknown type in it is no error of its own
static constexpr uint32 GUsingOperandQueryVersion = 2;

static void RegisterUsingOperandQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&UsingOperandQuery, "UsingOperandQuery")
		.AddVersion(GUsingOperandQueryVersion);
	AddUsingAnalysis(Registration);
	AddDeclarationWords(Registration);
	AddExpressionAnalysis(Registration);
}
static const FQueryRegistrar GUsingOperandQueriesRegistrar(&RegisterUsingOperandQueries);

namespace
{
// Operand, the operand of the `using` Using that is a member of the scope Scope is seen from, with what is reported of it
// into OutGlitches. False if not handled.
bool AnalyzeOperand(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Using,
	const VerseInc::CExpressionBase& Operand, FGlitchList& OutGlitches)
{
	FAnalyzedExpression Tree;
	Tree.Member = Using.Member;
	FExpressionAnalysis Analysis{Context, Project, Using, Scope, GetUploadedAtFNVersion(*Scope.Get()), {}, Tree, OutGlitches};

	// The context the `using`, a member of the scope, is analyzed in (LSA:4778), and of it the context of its operand
	// (LSA:7933)
	FExprCtx MemberExprCtx;
	if (!GetMemberContext(Context, Project, Scope, MemberExprCtx, Analysis.Self))
	{
		return false;
	}
	FExprCtx ExprCtx = MemberExprCtx.WithResultIsUsed(TQueryHandle<FType>()).WithResultIsDotted();
	ExprCtx.bInUsingContext = true;

	CollectRootLocals(Analysis, Operand);
	int32 OperandNode = -1;
	if (!AnalyzeExpression(Analysis, Operand, ExprCtx, OperandNode) || !CheckLocals(Analysis))
	{
		return false;
	}
	Tree.Root = OperandNode;
	if (!ReplaceFlowTypes(Analysis))
	{
		return false;
	}

	// As LSA:7940-7952
	const FAnalyzedNode& Analyzed = Tree.Nodes[OperandNode];
	if (Analyzed.ResultType.Identity.IsZero())
	{
		// An error, whose type is the unknown type: no module is expected of it
		return Analyzed.GetNodeType() == VerseInc::EAstNodeType::Error_;
	}
	const TQueryHandle<FType> ResultType = GetNormalType(Analysis, Analyzed.ResultType);
	if (IsUnknownType(Analysis, ResultType))
	{
		// An error under the operand was reported where it was made, and no module is expected of it
		return true;
	}
	if (!OutGlitches.Glitches.IsEmpty())
	{
		// TODO: an operand that is no error with an error reported under it, as a call of an operator that may fail: the
		// legacy compiler reports no ErrSemantic_ExpectedModule of that call
		return false;
	}
	if (ResultType.Get()->Kind == ETypeKind::Module)
	{
		// TODO: an expression that is a module, which the scope then uses
		return false;
	}
	ReportGlitch(OutGlitches, *Using.Get(), VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule);
	return true;
}
} // namespace

void UsingOperandQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Using)
{
	const FDefinition& Declaration = *Using.Get();
	check(Declaration.Kind == EDeclarationKind::Using && IsModuleOrSnippet(*Declaration.Scope.Get()));
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall);

	FDefinitionValidation Result;
	FGlitchList Glitches;
	EModuleReferenceKind OperandKind = EModuleReferenceKind::NotHandled;
	const VerseInc::CExpressionBase* Operand = GetUsingOperand(static_cast<const VerseInc::CExprMacroCall&>(*Node), OperandKind);
	if (Operand != nullptr && IsUsingOperandExpression(Context, *Operand))
	{
		// As UsingScopesQuery asks UsingQuery
		// TODO: an operand with a name or a macro in it. The legacy compiler analyzes the operand before the types and the
		// signatures of the definitions of the program (its Deferred_ModuleReferences task), so what it says of a name or
		// of a macro is by the order of its work.
		const TQueryHandle<FScope> Scope = Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Declaration.Scope, Declaration.Node));
		if (!IsUsingOperandMadeOfLiterals(Context, Scope, *Operand) || !AnalyzeOperand(Context, Project, Scope, Declaration.Node, *Operand, Glitches))
		{
			Result.bNotHandled = true;
			Glitches = FGlitchList();
		}
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
