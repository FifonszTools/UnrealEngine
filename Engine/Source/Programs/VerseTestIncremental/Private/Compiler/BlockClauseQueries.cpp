// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/BlockClauseQueries.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - has the uses the analysis of each block tracked
// 3 - a block of a struct or an interface whose clause is not analyzed is reported as one that is
static constexpr uint32 GBlockClausesVersion = 3;

struct FBlockClauseWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// `block`
	FOffsetString BlockMacro;
};
NESS_REFLECT_STRUCT(, FBlockClauseWords, void, BlockMacro);

void AddBlockClausesCheck(FQueryRegistration& Registration)
{
	// From the reserved symbols of the legacy compiler
	FBlockClauseWords Words;
	Words.BlockMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Block));

	Registration.AddVersion(GBlockClausesVersion);
	Registration.AddData(MoveTemp(Words));
}

namespace
{
// Block, a `block{..}` that is a member of Scope, with what is reported of it into OutGlitches. False if not handled.
bool AnalyzeBlock(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Block, FGlitchList& OutGlitches)
{
	FAnalyzedExpression Tree;
	Tree.Member = Block.Member;
	FExpressionAnalysis Analysis{Context, Project, Block, Scope, GetUploadedAtFNVersion(*Scope.Get()), {}, Tree, OutGlitches};

	// The context a member of the scope is analyzed in, of a class with _Context._Self and the effects of its constructor
	// (LSA:6309-6310). The result of a member is used, with no type asked of it (LSA:4778).
	FExprCtx MemberExprCtx;
	if (!GetMemberContext(Context, Project, Scope, MemberExprCtx, Analysis.Self))
	{
		return false;
	}
	const FExprCtx ExprCtx = MemberExprCtx.WithResultIsUsed(TQueryHandle<FType>());

	const VerseInc::CExpressionBase& Node = *Block.Get();
	CollectRootLocals(Analysis, Node);
	int32 BlockNode = -1;
	if (!AnalyzeExpression(Analysis, Node, ExprCtx, BlockNode) || !CheckLocals(Analysis))
	{
		return false;
	}
	Tree.Root = BlockNode;
	return ReplaceFlowTypes(Analysis);
}

// As the test of the class of a block clause (LSA:20632-20639), of Block, a member of a class, struct or interface whose
// clause is not analyzed: the glitch is of the form of the macro and of the kind of the class alone
void ReportBlockOfNoClass(const VerseInc::CExpressionBase& Block, EClassDefinitionKind ClassKind, FGlitchList& OutGlitches)
{
	if (ClassKind != EClassDefinitionKind::Class && VerseInc::ValidateMacroForm(static_cast<const VerseInc::CExprMacroCall&>(Block), VerseInc::ESimpleMacroForm::m1))
	{
		ReportGlitch(OutGlitches, Block, VerseLegacy::EDiagnostic::ErrSemantic_InvalidContextForBlock);
	}
}
} // namespace

bool CheckBlockClauses(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Declaration, FGlitchList& Glitches)
{
	const FDefinition& Definition = *Declaration.Get();
	const FBlockClauseWords& Words = *Context.GetQueryData<FBlockClauseWords>();

	bool bNotHandled = false;
	FGlitchList Reported;
	const auto Analyze = [&Context, &Project, &bNotHandled, &Reported](const TQueryHandle<FScope>& Scope, const SAstNodeRef& Block)
	{
		FGlitchList BlockGlitches;
		if (AnalyzeBlock(Context, Project, Scope, Block, BlockGlitches))
		{
			Append(Reported, BlockGlitches);
			return true;
		}
		bNotHandled = true;
		return false;
	};

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (Definition.Kind == EDeclarationKind::Block)
	{
		// A member of a module or snippet
		Analyze(Definition.Scope, Definition.Node);
	}
	else if (const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Definition, ClassKind))
	{
		// As AnalyzeMemberDefinitions with the class as the scope (LSA:6310): each member that is a macro of the plain name
		const TQueryHandle<FScope> Scope = Context.Execute(ScopeQuery, MakeClassScopeKey(Declaration));
		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : ClassMacro->Clauses()[ClassMacro->Clauses().Num() - 1].Exprs())
		{
			if (MemberAst->GetNodeType() != VerseInc::EAstNodeType::MacroCall
				|| !VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(*MemberAst).Name(), Words.BlockMacro))
			{
				continue;
			}
			if (Definition.Kind == EDeclarationKind::Function)
			{
				// TODO: a block of the class of a parametric type, which is analyzed in the function and where a name may
				// mean a type variable of it: with the body of a parametric type
				bNotHandled = true;
				ReportBlockOfNoClass(*MemberAst, ClassKind, Reported);
				continue;
			}
			if (!Analyze(Scope, MakeAstNodeRef(Definition.Node, *MemberAst)))
			{
				ReportBlockOfNoClass(*MemberAst, ClassKind, Reported);
			}
		}
	}

	Append(Glitches, Reported);
	return !bNotHandled;
}
