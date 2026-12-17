// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/BodyFunctionQueries.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// 1 - initial version
static constexpr uint32 GBodyFunctionsQueryVersion = 1;

static void RegisterBodyFunctionQueries(IQuerySession& Session)
{
	AddExpressionAnalysis(Session.RegisterQuery(&BodyFunctionsQuery, "BodyFunctionsQuery")
		.AddVersion(GBodyFunctionsQueryVersion));
}
static const FQueryRegistrar GBodyFunctionQueriesRegistrar(&RegisterBodyFunctionQueries);

void BodyFunctionsQuery(IQueryContext& Context, TOutputHandle<FBodyFunctions> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Function)
{
	const FDefinition& Declaration = *Function.Get();
	check(Declaration.Kind == EDeclarationKind::Function && !IsLocal(Declaration));

	FBodyFunctions Result;
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	if (Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition && static_cast<const VerseInc::CExprDefinition&>(*Node).Value())
	{
		// The scopes and the locals of the body, as the analysis of the body collects them before it analyzes anything
		FAnalyzedExpression Tree;
		FGlitchList Glitches;
		const TQueryHandle<FScope> FunctionScope = GetFunctionScope(Context, Declaration.Node, Declaration.Scope);
		Tree.Member = Declaration.Node.Member;
		FExpressionAnalysis Analysis{Context, Project, Declaration.Node, FunctionScope, GetUploadedAtFNVersion(*FunctionScope.Get()), {}, Tree, Glitches};
		Analysis.Function = Function;
		Analysis.bCollectedForSignatures = true;
		CollectLocals(Analysis, static_cast<const VerseInc::CExprDefinition&>(*Node));

		for (const FCollectedLocal& Local : Tree.Locals)
		{
			if (Local.Definition.Get()->Kind != EDeclarationKind::Function)
			{
				continue;
			}
			FBodyFunction& BodyFunction = Result.Functions.AddDefaulted_GetRef();
			BodyFunction.Function = Local.Definition;

			// As FindVisibleLocals: those of the scope the function is written in and of each scope around it
			for (int32 Scope = Local.Scope;; Scope = Tree.Scopes[Scope].Parent)
			{
				for (const FCollectedLocal& Other : Tree.Locals)
				{
					if (Other.Scope == Scope && Other.Position < Local.Position && Other.Definition.Get()->Kind == EDeclarationKind::Function)
					{
						BodyFunction.Earlier.Add(Other.Definition);
					}
				}
				if (Scope == -1)
				{
					break;
				}
			}
			BodyFunction.Earlier.Sort([&Tree](const TQueryHandle<FDefinition>& A, const TQueryHandle<FDefinition>& B)
			{
				return Tree.Locals[Tree.FindLocal(A)].Position < Tree.Locals[Tree.FindLocal(B)].Position;
			});
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

TArray<TQueryHandle<FDefinition>> GetEarlierBodyFunctions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Function)
{
	check(IsLocal(Function) && Function.Kind == EDeclarationKind::Function);

	// The outermost function the definition is in: the one whose body is the root
	TQueryHandle<FDefinition> Root;
	for (TQueryHandle<FScope> Scope = Function.Scope; Scope.Get()->Kind == EScopeKind::Function; Scope = Scope.Get()->Parent)
	{
		Root = Scope.Get()->Function;
	}
	if (Root.IsNullOrEmpty() || IsLocal(*Root.Get()) || Root.Get()->Kind != EDeclarationKind::Function)
	{
		// TODO: a function written in a root that is no body of a function: the default of a parameter or of data, a
		// block of a class
		return {};
	}
	for (const FBodyFunction& BodyFunction : Context.Execute(BodyFunctionsQuery, Project, Root).Get()->Functions)
	{
		if (BodyFunction.Function.Get()->Node.Id.Hash == Function.Node.Id.Hash && BodyFunction.Function.Get()->Node.Member == Function.Node.Member)
		{
			return BodyFunction.Earlier.ToArray();
		}
	}
	return {};
}
