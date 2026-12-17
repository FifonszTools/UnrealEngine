// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/WhereAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

#include <cmath>
#include <limits>

uLang::CUTF8String MakeNotRangeMessage(const char* WhereContext)
{
	return uLang::CUTF8String("The 'where' operator is limited to numeric range-like clauses with literal bounds. e.g. `type{X:int where 0 <= X, X < 256}` or `type{X:int where X > 0}`. %s", WhereContext);
}

struct FWhereAnalysisWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The name of the built-in data `Inf` (_InfDefinition)
	FOffsetString InfName;
};
NESS_REFLECT_STRUCT(, FWhereAnalysisWords, void, InfName);

void AddWhereAnalysis(FQueryRegistration& Registration)
{
	FWhereAnalysisWords Words;
	Words.InfName = "Inf";
	Registration.AddData(Words);
}

namespace
{
using EComparator = VerseInc::CExprComparison::EOp;

// One `where` in a body whose left side is a data definition: the range its comparisons leave, as AnalyzeWhere,
// AnalyzeWhereRhsExpressions and AnalyzeAndExtractWhereBound (LSA:12198-12537)
struct FWhereRange
{
	FExpressionAnalysis& Analysis;
	const VerseInc::CExprWhere& Where;

	// The node of the data definition on the left
	int32 DefinitionNode = -1;

	// The type of the definition is a float, an int if not
	bool bFloat = false;

	// The node of each clause the analysis is through
	TArray<int32, TInlineAllocator<4>> ClauseNodes;

	// The clauses whose operands are analyzed
	int32 NumClausesReached = 0;

	// As ReplaceWhereWithError (LSA:12175-12188): the error has the left side and the clauses. No local written in a clause
	// the analysis did not come to is made. False if not handled.
	bool ReplaceWithError(int32& OutNode)
	{
		for (int32 Index = NumClausesReached; Index < Where.Rhs().Num(); ++Index)
		{
			if (!SetLocalsNotMade(Analysis, *Where.Rhs()[Index]))
			{
				return false;
			}
		}
		TArray<int32, TInlineAllocator<8>> Children;
		Children.Add(DefinitionNode);
		Children.Append(ClauseNodes);
		OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, Where), true, TQueryHandle<FType>(), Children);
		return true;
	}

	// The error of a float that is beyond an infinity has nothing under it (LSA:12468-12472, 12491-12495)
	bool ReplaceWithEmptyError(int32& OutNode)
	{
		for (int32 Index = NumClausesReached; Index < Where.Rhs().Num(); ++Index)
		{
			if (!SetLocalsNotMade(Analysis, *Where.Rhs()[Index]))
			{
				return false;
			}
		}
		OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, Where), true, TQueryHandle<FType>());
		return true;
	}

	bool NotRange(const char* WhereContext, int32& OutNode)
	{
		ReportGlitch(Analysis.Glitches, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, MakeNotRangeMessage(WhereContext));
		return ReplaceWithError(OutNode);
	}

	// As IsInf: `Inf` or `-Inf`, which bounds a float alone
	bool IsInf(int32 Node, bool& bOutNegative) const
	{
		const FAnalyzedExpression& Tree = Analysis.Tree;
		bOutNegative = false;
		if (!bFloat)
		{
			return false;
		}
		if (Tree.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
		{
			bOutNegative = true;
			Node = Tree.GetInvocation(Node).Argument;
		}
		if (Node == -1 || Tree.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Identifier_Data)
		{
			return false;
		}
		const FDefinition& Data = *Tree.GetIdentifier(Node).Definition.Get();
		return IsBuiltIn(Data) && Data.BuiltIn.Get()->Name == Analysis.Context.GetQueryData<FWhereAnalysisWords>()->InfName;
	}

	// As IsLhsDataDefinition: the name of the definition on the left
	bool IsLhsDataDefinition(int32 Node) const
	{
		const FAnalyzedExpression& Tree = Analysis.Tree;
		return Tree.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Identifier_Data && Tree.GetIdentifier(Node).Definition == Tree.GetDataDefinition(DefinitionNode).Definition;
	}

	// One clause as `Definition <op> <bound>`. OutNumber: the node of the literal that is the bound, -1 of an infinity,
	// which is negative with bOutNegative. OutNotRange: what the glitch says of a clause that is no such comparison, null
	// of one that is. False if not handled.
	bool AnalyzeClause(const VerseInc::CExpressionBase& Clause, EComparator& OutComparator, int32& OutNumber, bool& bOutNegative, const char*& OutNotRange)
	{
		IQueryContext& Context = Analysis.Context;
		FAnalyzedExpression& Tree = Analysis.Tree;
		OutNumber = -1;
		bOutNegative = false;
		OutNotRange = nullptr;
		if (Clause.GetNodeType() != VerseInc::EAstNodeType::Invoke_Comparison)
		{
			OutNotRange = "A clause in the right hand side of the `where` is not a comparison";
			return true;
		}

		const VerseInc::CExprComparison& Comparison = static_cast<const VerseInc::CExprComparison&>(Clause);
		check(Comparison.GetArgument()->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple);
		const VerseInc::CExprMakeTuple& Tuple = static_cast<const VerseInc::CExprMakeTuple&>(*Comparison.GetArgument());
		check(Tuple.GetSubExprs().Num() == 2);

		// Canonicalize so that comparisons are X <op> <number>
		const bool bFlipped = Tuple.GetSubExprs()[0]->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved;
		OutComparator = bFlipped ? VerseLegacy::Verse::Vst::BinaryCompareOpFlip(Comparison.Op()) : Comparison.Op();
		const VerseInc::CExpressionBase& MaybeIdentifier = *Tuple.GetSubExprs()[bFlipped ? 1 : 0];
		const VerseInc::CExpressionBase& MaybeImmediate = *Tuple.GetSubExprs()[bFlipped ? 0 : 1];

		// Both operands are analyzed before either is looked at, the identifier first (LSA:12243-12253)
		const FExprCtx OperandCtx = MakeDefaultExprCtx(Context);
		int32 IdentifierNode = -1;
		int32 ImmediateNode = -1;
		++NumClausesReached;
		if (!AnalyzeExpression(Analysis, MaybeIdentifier, OperandCtx, IdentifierNode) || !AnalyzeExpression(Analysis, MaybeImmediate, OperandCtx, ImmediateNode))
		{
			return false;
		}

		if (IsInf(IdentifierNode, bOutNegative))
		{
			if (!IsLhsDataDefinition(ImmediateNode))
			{
				OutNotRange = "Right hand side of 'where' refers to a definition that is not the one on the left side.";
				return true;
			}
			OutComparator = VerseLegacy::Verse::Vst::BinaryCompareOpFlip(OutComparator);
		}
		else if (!IsLhsDataDefinition(IdentifierNode))
		{
			OutNotRange = "Right hand side of 'where' refers to a definition that is not the one on the left side.";
			return true;
		}
		else if (IsInf(ImmediateNode, bOutNegative))
		{
		}
		else if (Tree.Nodes[ImmediateNode].GetNodeType() == VerseInc::EAstNodeType::Literal_Number)
		{
			const bool bFloatLiteral = Tree.GetNumber(ImmediateNode).bFloat;
			if (bFloatLiteral != bFloat)
			{
				OutNotRange = bFloat ? "Right side of 'where' is comparing an float to an integer literal" : "Right side of 'where' is comparing an int to a floating point literal";
				return true;
			}
			OutNumber = ImmediateNode;
		}
		else
		{
			OutNotRange = "Clause had non-literal, non-`Inf` number as part of a sub-expression";
			return true;
		}

		// The comparison has the type of its left operand, and its tuple the types of both (LSA:12351-12356)
		const int32 OperandNodes[2] = {bFlipped ? ImmediateNode : IdentifierNode, bFlipped ? IdentifierNode : ImmediateNode};
		FTypeList OperandTypes;
		OperandTypes.Types.Add(Tree.Nodes[OperandNodes[0]].ResultType);
		OperandTypes.Types.Add(Tree.Nodes[OperandNodes[1]].ResultType);
		const TQueryHandle<FType> TupleType = Context.Execute(TupleTypeQuery, MoveTemp(OperandTypes), 2);
		FAnalyzedInvocation Analyzed;
		Analyzed.CallsiteBracketStyle = static_cast<uint8>(Comparison._CallsiteBracketStyle);
		Analyzed.Op = static_cast<uint8>(Comparison.Op());
		Analyzed.Argument = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, Tuple), IsMapped(Tuple), TupleType, MakeArrayView(OperandNodes, 2));
		ClauseNodes.Add(Tree.AddInvocation(VerseInc::EAstNodeType::Invoke_Comparison, GetSourceId(Analysis, Comparison), IsMapped(Comparison), Tree.Nodes[OperandNodes[0]].ResultType, Analyzed));
		return true;
	}

	// The node of the `where`, of Type, which the definition is of too
	void MakeWhere(const TQueryHandle<FType>& Type, TConstArrayView<int32> Clauses, int32& OutNode)
	{
		TArray<int32, TInlineAllocator<8>> Children;
		Children.Add(DefinitionNode);
		Children.Append(Clauses);
		OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Definition_Where, GetSourceId(Analysis, Where), true, Type, Children);
		Analysis.Tree.SetResultType(DefinitionNode, Type);
	}

	// As the int case of AnalyzeWhere (LSA:12391-12448)
	bool AnalyzeIntRange(int32& OutNode)
	{
		FIntBound Min;
		FIntBound Max;
		for (const uLang::TSPtr<VerseInc::CExpressionBase>& Clause : Where.Rhs())
		{
			EComparator Comparator;
			int32 Number = -1;
			bool bNegative = false;
			const char* NotRangeContext = nullptr;
			if (!AnalyzeClause(*Clause, Comparator, Number, bNegative, NotRangeContext))
			{
				return false;
			}
			if (NotRangeContext != nullptr)
			{
				return NotRange(NotRangeContext, OutNode);
			}

			int64 Bound = Analysis.Tree.GetNumber(Number).IntValue;
			switch (Comparator)
			{
			case EComparator::lt:
				// Avoid underflow, since constraints are inclusive of the range
				if (Bound == MIN_int64)
				{
					ReportGlitch(Analysis.Glitches, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
						"ints are currently only 64-bit so it's not possible for an int to be strictly less than the minimum int64");
					return ReplaceWithError(OutNode);
				}
				--Bound;
				[[fallthrough]];
			case EComparator::lteq:
				if (!Max.bFinite || Bound < Max.Value)
				{
					Max = FIntBound{true, Bound};
				}
				break;
			case EComparator::gt:
				// Avoid overflow, since constraints are inclusive of the range
				if (Bound == MAX_int64)
				{
					ReportGlitch(Analysis.Glitches, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
						"ints are currently only 64-bit so it's not possible for an int to be strictly greater than the maximum int64");
					return ReplaceWithError(OutNode);
				}
				++Bound;
				[[fallthrough]];
			case EComparator::gteq:
				if (!Min.bFinite || Bound > Min.Value)
				{
					Min = FIntBound{true, Bound};
				}
				break;
			case EComparator::eq:
			case EComparator::noteq:
			default:
				return NotRange("A comparison in the rhs is not one of <, <=, >, >=.", OutNode);
			}
		}

		MakeWhere(Analysis.Context.Execute(IntTypeQuery, Min, Max), ClauseNodes, OutNode);
		return true;
	}

	// As the float case of AnalyzeWhere (LSA:12449-12530)
	bool AnalyzeFloatRange(int32& OutNode)
	{
		// These are ok as bounds because nan is no bound
		const double Infinity = std::numeric_limits<double>::infinity();
		double Min = -Infinity;
		double Max = Infinity;
		for (const uLang::TSPtr<VerseInc::CExpressionBase>& Clause : Where.Rhs())
		{
			EComparator Comparator;
			int32 Number = -1;
			bool bNegative = false;
			const char* NotRangeContext = nullptr;
			if (!AnalyzeClause(*Clause, Comparator, Number, bNegative, NotRangeContext))
			{
				return false;
			}
			if (NotRangeContext != nullptr)
			{
				return NotRange(NotRangeContext, OutNode);
			}

			double Bound = Number != -1 ? Analysis.Tree.GetNumber(Number).FloatValue : bNegative ? -Infinity : Infinity;
			switch (Comparator)
			{
			case EComparator::lt:
				if (Bound == -Infinity)
				{
					ReportGlitch(Analysis.Glitches, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "It's not possible for a float to be strictly less than negative infinity");
					return ReplaceWithEmptyError(OutNode);
				}
				// The zero is the one away from the side the bound moves to, as zeros are not told apart
				Bound = Bound == Infinity ? std::numeric_limits<double>::max() : std::nexttoward(Bound != 0.0 ? Bound : -0.0, -Infinity);
				[[fallthrough]];
			case EComparator::lteq:
				Max = Max <= Bound ? Max : Bound;
				break;
			case EComparator::gt:
				if (Bound == Infinity)
				{
					ReportGlitch(Analysis.Glitches, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "It's not possible for a float to be strictly greater than infinity");
					return ReplaceWithEmptyError(OutNode);
				}
				Bound = Bound == -Infinity ? -std::numeric_limits<double>::max() : std::nexttoward(Bound != 0.0 ? Bound : 0.0, Infinity);
				[[fallthrough]];
			case EComparator::gteq:
				Min = Min >= Bound ? Min : Bound;
				break;
			case EComparator::eq:
			case EComparator::noteq:
			default:
				return NotRange("A comparison in the rhs is not one of <, <=, >, >=.", OutNode);
			}
		}

		// The comparisons of a float are removed from the `where` (LSA:12527)
		MakeWhere(Analysis.Context.Execute(FloatTypeQuery, GetFloatTypeBound(Min), GetFloatTypeBound(Max)), TConstArrayView<int32>(), OutNode);
		return true;
	}
};
} // namespace

bool AnalyzeWhere(FExpressionAnalysis& Analysis, const VerseInc::CExprWhere& Where, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::CExpressionBase* Lhs = Where.Lhs().Get();
	if (Lhs == nullptr || !IsMapped(Where))
	{
		// TODO: a `where` with no Vst node of its own, which the error is reported on
		return false;
	}

	// The left hand side is analyzed in a context of its own (SExprCtx::Default)
	FWhereRange Range{Analysis, Where};
	if (!AnalyzeExpression(Analysis, *Lhs, MakeDefaultExprCtx(Analysis.Context), Range.DefinitionNode))
	{
		return false;
	}
	if (Tree.Nodes[Range.DefinitionNode].GetNodeType() != VerseInc::EAstNodeType::Definition_Data)
	{
		// What is no data definition after it is an error: the comparisons are not analyzed
		return Range.NotRange("The left hand side of the `where` should be a data definition", OutNode);
	}

	// The only forms supported are when the left side is a numeric and the right side looks like a range
	const TQueryHandle<FType> LhsType = Tree.Nodes[Range.DefinitionNode].ResultType;
	const ETypeKind LhsKind = LhsType.IsNullOrEmpty() ? ETypeKind::Unknown : GetNormalType(Analysis, LhsType).Get()->Kind;
	if (LhsKind == ETypeKind::Int)
	{
		return Range.AnalyzeIntRange(OutNode);
	}
	if (LhsKind == ETypeKind::Float)
	{
		Range.bFloat = true;
		return Range.AnalyzeFloatRange(OutNode);
	}

	// `where` is not yet implemented as a general expression
	ReportGlitch(Analysis.Glitches, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
		"The 'where' operator is only supported in function parameter definitions, or as a range-like condition on numerics");
	return Range.ReplaceWithError(OutNode);
}
