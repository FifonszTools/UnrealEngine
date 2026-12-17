// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/PointerToReferenceAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/ArrayView.h"
#include "HAL/Platform.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

bool AnalyzePointerToReference(FExpressionAnalysis& Analysis, const VerseInc::CExprPointerToReference& PointerToReference, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	if (Analysis.bFormsNotImplemented && IsMapped(PointerToReference))
	{
		// As LSA:15596-15603, of an `X^` in a type of a declaration and in the body of a function with no return type: the
		// error has the node, whose operand is not analyzed and is no node of the tree, and no local under it is made
		if (!SetLocalsNotMade(Analysis, PointerToReference))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, PointerToReference, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"Support for the '^' postfix operator in this context is not yet implemented.");
		OutNode = AddError(Analysis, PointerToReference);
		return true;
	}
	if (!IsMapped(PointerToReference) || !PointerToReference.Operand() || (Analysis.Function.Identity.IsZero() && Analysis.DataMembers.IsEmpty())
		|| !Analysis.AttributeScope.Identity.IsZero())
	{
		// TODO: ErrSemantic_Unimplemented of an `X^` the legacy analyzer comes to before the stage of the values of data
		// (LSA:15596-15603): one in a type, one in an attribute. No stage is read here.
		return false;
	}

	int32 OperandNode = -1;
	if (!AnalyzeExpression(Analysis, *PointerToReference.Operand(), ExprCtx.WithResultIsUsed(TQueryHandle<FType>()), OperandNode))
	{
		return false;
	}

	// Produce an error if the operand result is not a pointer
	const TQueryHandle<FType> OperandType = Analysis.Tree.Nodes[OperandNode].ResultType;
	const FPointerType* PointerType = OperandType.IsNullOrEmpty() ? nullptr : GetNormalType(Analysis, OperandType).Get()->As<FPointerType>();
	TQueryHandle<FType> NegativeValueType;
	TQueryHandle<FType> PositiveValueType;
	if (PointerType != nullptr)
	{
		NegativeValueType = PointerType->NegativeValueType;
		PositiveValueType = PointerType->PositiveValueType;
	}
	else
	{
		NegativeValueType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		PositiveValueType = NegativeValueType;
		if (!IsUnknownType(Analysis, OperandType))
		{
			ReportGlitch(Analysis.Glitches, PointerToReference, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedPointerType);
		}
	}

	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_PointerToReference, GetSourceId(Analysis, PointerToReference), true,
		Context.Execute(ReferenceTypeQuery, NegativeValueType, PositiveValueType), MakeArrayView(&OperandNode, 1));
	return true;
}
