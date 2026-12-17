// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ParametricTypeAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/ArchetypeAnalysis.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/CastAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

bool GetInvocationResultType(FExpressionAnalysis& Analysis, int32 CalleeNode, const TQueryHandle<FType>& ReturnType, TQueryHandle<FType>& OutResultType)
{
	IQueryContext& Context = Analysis.Context;
	const FAnalyzedExpression& Tree = Analysis.Tree;
	OutResultType = ReturnType;
	if (Tree.Nodes[CalleeNode].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function)
	{
		return true;
	}
	const FTypeType* TypeType = GetNormalType(Analysis, ReturnType).Get()->As<FTypeType>();
	if (TypeType == nullptr)
	{
		return true;
	}

	// As SemanticTypeUtils::AsSingleClass (LegacySemanticTypes.cpp:5972-5980), of a class whose parent scope is the function
	const TQueryHandle<FType> NegativeNormalType = GetNormalType(Analysis, TypeType->NegativeType);
	const TQueryHandle<FType> PositiveNormalType = GetNormalType(Analysis, TypeType->PositiveType);
	const FClassType* Class = PositiveNormalType.Get()->As<FClassType>();
	const FClassType* NegativeClass = NegativeNormalType.Get()->As<FClassType>();
	if (Class == nullptr || NegativeClass == nullptr || Class->Definition.Declaration != Tree.GetIdentifier(CalleeNode).Definition
		|| Context.Execute(ClassTypeQuery, NegativeClass->Definition, false, FTypeVariableSubstitutionList{NegativeClass->TypeVariableSubstitutions}) != PositiveNormalType)
	{
		return true;
	}

	// Instantiating a parametric class is where its type literal is written, so the result is of the type a class
	// identifier has here (CClass::GetTypeType with the scope of the use)
	Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
	if (!GetTypeLiteralConstraints(Analysis, Class->Definition.Declaration, Constraints))
	{
		return false;
	}
	OutResultType = Context.Execute(TypeTypeQuery, NegativeNormalType, PositiveNormalType, Constraints);
	return true;
}

bool AnalyzeFunctionMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const FOverloadedCallee* OverloadedName, const FExprCtx& ExprCtx,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	if (!IsMapped(MacroCall) || IsMacroClauseCodeBlock(MacroCall.Clauses()[0]))
	{
		// TODO: a macro call the desugarer made, whose glitches are on the nearest node around it that has a mapping; and
		// a first clause of several expressions that no commas separate, a code block in a scope of its own
		return false;
	}

	// Interpret the first, parenthesized clause as the parametric type arguments: the argument of a call of the name, whose
	// callee is analyzed already. The call is mapped as the macro call is.
	const FExprCtx InvocationCtx = ExprCtx.WithResultIsCalledAsMacro(Context.Execute(BuiltInTableQuery).Get()->EffectSets);

	// A name that means several functions requires no type of the argument, and has no type of its own (LSA:16760-16765)
	TQueryHandle<FType> CalleeType;
	TQueryHandle<FType> ParamsType;
	if (NameNode != -1)
	{
		CalleeType = Tree.Nodes[NameNode].ResultType;
		const FFunctionType* FunctionType = GetNormalType(Analysis, CalleeType).Get()->As<FFunctionType>();
		check(FunctionType != nullptr);
		ParamsType = FunctionType->ParamsType;
	}

	FAnalyzedInvocation Analyzed;
	Analyzed.CallsiteBracketStyle = static_cast<uint8>(VerseInc::CExprInvocation::EBracketingStyle::Parentheses);
	Analyzed.Callee = NameNode;
	{
		TGuardValue<bool> IsAnalyzingArgument(Analysis.bIsAnalyzingArgumentsInInvocation, true);
		const FExprCtx ArgumentCtx = InvocationCtx.WithResultIsUsed(ParamsType).WithAllowNonInvokedReferenceToOverloadedFunction(false).WithIsMapRemoval(false);
		if (!AnalyzeMacroClauseAsExpression(Analysis, MacroCall, ArgumentCtx, Analyzed.Argument))
		{
			return false;
		}
	}
	if (NameNode == -1)
	{
		// The call chooses the function by its argument (LSA:16793-16814)
		check(OverloadedName != nullptr);
		if (!ResolveOverloadedCallee(Analysis, MacroCall, *OverloadedName, Analyzed.Argument, Analyzed.Callee))
		{
			return false;
		}
		if (Analyzed.Callee == -1)
		{
			// As ReplaceNodeWithError of the call, which has no callee, and of the macro call it is the name of: the unknown
			// type is no macro, and nothing more is reported
			int32 InvocationNode = Tree.AddInvocation(VerseInc::EAstNodeType::Invoke_Invocation, GetSourceId(Analysis, MacroCall), IsMapped(MacroCall), TQueryHandle<FType>(), Analyzed);
			InvocationNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), InvocationNode);
			OutNode = AddMacroCallError(Analysis, MacroCall, InvocationNode);
			return true;
		}
	}
	int32 InvocationNode = -1;
	if (!AnalyzeFunctionCall(Analysis, MacroCall, VerseInc::EAstNodeType::Invoke_Invocation, Analyzed, -1, CalleeType, InvocationCtx, InvocationNode))
	{
		return false;
	}

	// As GetTypeTypes of the call (LSA:23627-23635)
	const TQueryHandle<FType> NameType = Tree.Nodes[InvocationNode].ResultType;
	if (Tree.Nodes[InvocationNode].GetNodeType() == VerseInc::EAstNodeType::Error_ || IsUnknownType(Analysis, NameType)
		|| GetNormalType(Analysis, NameType).Get()->Kind != ETypeKind::TypeType)
	{
		// TODO: a call that is an error, whose types are the unknown type; and a call whose result is no type of types,
		// `F(1){..}`, which is ErrSemantic_ExpectedType (MaybeFunctionTypes, LSA:23552-23595)
		return false;
	}
	if (!AssertConstrainToTypeType(Analysis, NameType))
	{
		return false;
	}
	return AnalyzeTypeMacroCall(Analysis, MacroCall, InvocationNode, ExprCtx, OutNode, 1);
}
