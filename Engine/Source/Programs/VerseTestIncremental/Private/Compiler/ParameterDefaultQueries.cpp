// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ParameterDefaultQueries.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeMacroDefaultQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - has the uses the analysis of each default tracked
// 3 - a definition in a default is not counted as a default that is not analyzed
// 4 - the defaults of a function with no return type are analyzed; a definition in a macro of a parameter's type that is
//     no `type{..}` is not counted as a default that is not analyzed
// 5 - the default of a parameter of a parameter that is a function is analyzed
// 6 - the defaults of the function of a `type{..}` in the type of a parameter are analyzed
static constexpr uint32 GParameterDefaultsQueryVersion = 6;

static void RegisterParameterDefaultQueries(IQuerySession& Session)
{
	AddExpressionAnalysis(Session.RegisterQuery(&ParameterDefaultsQuery, "ParameterDefaultsQuery")
			.AddVersion(GParameterDefaultsQueryVersion));
}
static const FQueryRegistrar GParameterDefaultQueriesRegistrar(&RegisterParameterDefaultQueries);

int32 CountParameterDefaults(IQueryContext& Context, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		// A definition in a default is no parameter
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
		return (Definition.Value() ? 1 : 0) + (Definition.Element() ? CountParameterDefaults(Context, *Definition.Element()) : 0)
			+ (Definition.ValueDomain() ? CountParameterDefaults(Context, *Definition.ValueDomain()) : 0);
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && !IsTypeMacroCall(Context, static_cast<const VerseInc::CExprMacroCall&>(Node)))
	{
		return 0;
	}

	int32 Count = 0;
	Node.VisitChildrenLambda([&Count, &Context](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		Count += CountParameterDefaults(Context, Child);
	});
	return Count;
}

namespace
{

// The default of the definition ParamAst in the parameters of the function Definition, which is to have the types
// NegativeType and PositiveType, with what is reported of it into OutGlitches. ParamDefinition: as
// ExplicitParam.DataDefinition, the parameter's definition in the function's scope, and null of a parameter of a parameter
// that is a function, which has none. False if not handled.
bool AnalyzeDefault(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const FFunctionSignature& Signature,
	const TQueryHandle<FDefinition>& ParamDefinition, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, const VerseInc::CExprDefinition& ParamAst,
	FGlitchList& OutGlitches)
{
	const FDefinition& Declaration = *Definition.Get();

	// As the context the task is queued with: _Context._Function is the function and _Context._Scope is it too, whose
	// definitions its parameters are (LSA:9990, 10015)
	FFunctionState ClassFunction;
	FFunctionState FunctionState;
	FTypeExpressionScope SignatureScope;
	if (!GetMemberScope(Context, Project, Declaration.Scope, Declaration.Node, ClassFunction, SignatureScope) || !MakeBodyFunctionState(Context, Project, Definition, FunctionState))
	{
		return false;
	}
	FunctionState.Enclosing = SignatureScope.Function;

	const TQueryHandle<FScope> FunctionScope = GetFunctionScope(Context, Declaration.Node, Declaration.Scope);
	FAnalyzedExpression Tree;
	Tree.Member = Declaration.Node.Member;
	TArray<TQueryHandle<FDefinition>> DataMembers;
	if (!ParamDefinition.IsNullOrEmpty())
	{
		DataMembers.Add(ParamDefinition);
	}
	FExpressionAnalysis Analysis{Context, Project, Declaration.Node, FunctionScope, GetUploadedAtFNVersion(*FunctionScope.Get()), MoveTemp(DataMembers), Tree, OutGlitches};
	Analysis.Function = Definition;
	Analysis.FunctionState = &FunctionState;

	// _Context._Self alone is read of the context the function is a member in
	FExprCtx MemberExprCtx;
	if (!GetMemberContext(Context, Project, Declaration.Scope, MemberExprCtx, Analysis.Self))
	{
		return false;
	}

	// Allow at least the function's effects to apply to the default expression: of them `transacts` alone
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	const FEffectSet FunctionEffects = Signature.Effects & EffectSets.Transacts;
	const FExprCtx ExprCtx = MakeDefaultExprCtx(Context).With(FAllowedEffects(FunctionEffects)).WithResultIsUsed(NegativeType);

	CollectLocals(Analysis, ParamAst);
	int32 ValueNode = -1;
	if (!AnalyzeExpression(Analysis, *ParamAst.Value(), ExprCtx, ValueNode)
		|| !ApplyTypeToExpression(Analysis, NegativeType, PositiveType, ValueNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			"This parameter expects to have a default of", "this default value", ValueNode)
		|| !CheckLocals(Analysis))
	{
		return false;
	}
	Tree.Root = ValueNode;
	return ReplaceFlowTypes(Analysis);
}
} // namespace

void ParameterDefaultsQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Function)
{
	const FDefinition& Declaration = *Function.Get();
	check(Declaration.Kind == EDeclarationKind::Function);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);

	FDefinitionValidation Result;
	FGlitchList Glitches;
	const int32 NumDefaults = DefinitionNode.Element() ? CountParameterDefaults(Context, *DefinitionNode.Element()) : 0;
	if (NumDefaults > 0)
	{
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
		int32 NumAnalyzed = 0;
		// The task of a default is queued where its parameter is analyzed, whatever the return type is (LSA:9562-9597)
		if (Signature.HasParams())
		{
			for (const FFunctionParam& Param : Signature.Params)
			{
				const VerseInc::CExpressionBase* ParamNode = Param.Node.Member.IsNullOrEmpty() ? nullptr : Param.Node.Get();
				if (ParamNode == nullptr || ParamNode->GetNodeType() != VerseInc::EAstNodeType::Definition || !static_cast<const VerseInc::CExprDefinition&>(*ParamNode).Value())
				{
					continue;
				}

				if (!Param.ImplicitParam.IsNullOrEmpty())
				{
					// TODO: the default of an explicit type parameter, whose types are those of its type variable: with the
					// defaults of the parameters of a parametric type
					continue;
				}

				// As ExplicitParam.DataDefinition: the parameter's definition in the function's scope
				TQueryHandle<FDefinition> ParamDefinition;
				for (const FFunctionMember& Member : Context.Execute(FunctionMembersQuery, Function).Get()->Members)
				{
					if (Member.Node.Hash == Param.Node.Id.Hash)
					{
						ParamDefinition = Member.Definition;
					}
				}

				FGlitchList DefaultGlitches;
				if (!ParamDefinition.IsNullOrEmpty() && AnalyzeDefault(Context, Project, Function, Signature, ParamDefinition, Param.NegativeType, Param.PositiveType,
						static_cast<const VerseInc::CExprDefinition&>(*ParamNode), DefaultGlitches))
				{
					Append(Glitches, DefaultGlitches);
					++NumAnalyzed;
				}
			}

			// A parameter of a parameter that is a function is no data definition of the function: the task of its default
			// is queued all the same, with no data it is the value of
			for (const FInnerParamDefault& Default : Signature.InnerDefaults)
			{
				FGlitchList DefaultGlitches;
				if (AnalyzeDefault(Context, Project, Function, Signature, TQueryHandle<FDefinition>(), Default.NegativeType, Default.PositiveType,
						static_cast<const VerseInc::CExprDefinition&>(*Default.Node.Get()), DefaultGlitches))
				{
					Append(Glitches, DefaultGlitches);
					++NumAnalyzed;
				}
			}

			// The function of a `type{..}` in the type of a parameter is analyzed as any function, in this one
			NumAnalyzed += AnalyzeParameterTypeMacroDefaults(Context, Project, Function, *DefinitionNode.Element(), Glitches);
		}

		// TODO: the default of a parameter with no definition of the function, whose task the legacy analyzer queues all
		// the same
		Result.bNotHandled = NumAnalyzed != NumDefaults;
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
