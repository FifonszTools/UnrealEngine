// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DefinitionFormAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/GlitchQueries.h"

#include "Misc/AssertionMacros.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As the left side TryAnalyzeDefinitionLhs is left with (LSA:22909-22930): the element with one `var` or `live` taken off,
// and then the callee of an invocation, which is OutInvocation. Null of a definition with no left side.
static const VerseInc::CExpressionBase* GetResidualElement(const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprInvocation*& OutInvocation)
{
	OutInvocation = nullptr;
	const VerseInc::CExpressionBase* ResidualElement = DefinitionNode.Element().Get();
	if (ResidualElement == nullptr)
	{
		return nullptr;
	}
	if (ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Definition_Live)
	{
		ResidualElement = static_cast<const VerseInc::CExprUnaryOp&>(*ResidualElement).Operand().Get();
	}
	if (ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		OutInvocation = static_cast<const VerseInc::CExprInvocation*>(ResidualElement);
		ResidualElement = OutInvocation->GetCallee().Get();
	}
	return ResidualElement;
}

bool IsDefinitionLhsDefineable(const VerseInc::CExprDefinition& DefinitionNode)
{
	const VerseInc::CExprInvocation* Invocation = nullptr;
	const VerseInc::CExpressionBase* ResidualElement = GetResidualElement(DefinitionNode, Invocation);
	return ResidualElement != nullptr && ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved;
}

bool AnalyzeDefinitionLhsNotDefineable(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, int32& OutNode)
{
	const VerseInc::CExprInvocation* Invocation = nullptr;
	if (GetResidualElement(DefinitionNode, Invocation) == nullptr)
	{
		// As AppendExpectedDefinitionError of a definition (LSA:24207-24214)
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedDefinition, "Expected definition but found ':' operator.");
	}
	if (Invocation != nullptr && Invocation->HasAttributes())
	{
		// TODO: the attributes of the invocation, which are analyzed as the effects of a function whatever its callee is
		// (LSA:22946-22955)
		return false;
	}

	ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
	OutNode = AddError(Analysis, DefinitionNode);
	return true;
}

bool AnalyzeDefinitionInAttribute(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, int32& OutNode)
{
	const VerseInc::CExprInvocation* Invocation = nullptr;
	const VerseInc::CExpressionBase* ResidualElement = GetResidualElement(DefinitionNode, Invocation);
	check(ResidualElement != nullptr && ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved);
	if (Invocation != nullptr
		&& (Invocation->HasAttributes() || Invocation->_CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets
			|| static_cast<const VerseInc::CExprIdentifierUnresolved&>(*ResidualElement).Context()))
	{
		// TODO: what TryAnalyzeDefinitionLhs reports of the left side before the definition is made an error: the effects of
		// the invocation, ErrSemantic_SquareBracketFuncDefsDisallowed, and of an extension method the name of its operator
		// and ErrSyntax_Unimplemented of a tuple context (LSA:22946-23004)
		return false;
	}

	ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute, "Definitions are not allowed directly in attribute expressions.");

	// No definition is made of it or of what is under it
	Analysis.Tree.SetLocalsNotMade(GetPosition(Analysis, DefinitionNode), GetLastPosition(Analysis, DefinitionNode));
	OutNode = AddError(Analysis, DefinitionNode);
	return true;
}
