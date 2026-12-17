// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/TypeExpressionQueries.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Templates/FunctionFwd.h"
#include "Templates/UniquePtr.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class IQueryContext;
struct FDefinition;
struct FDesugaredProject;
struct FScope;

// A function written in a body, as AnalyzeFunctionDefinition of the legacy analyzer where the scope is a control scope.
// The function is a local of the root: a row of the tree, whose identity is DefinitionQuery of its node with the site
// Local. Its scope is a scope of the tree, and the scope of lookups ScopeQuery of the function's key gives. Its signature is
// FunctionSignatureQuery's, which reads nothing of the body it is written in. Its body is analyzed where the analysis
// comes to the definition, into the tree of the root.

// As _Context._Scope->GetKind() == CScope::EKind::ControlScope: the analysis is in a control scope of the tree, and not
// in the scope of a function written in the root
bool IsInControlScopeKind(const FExpressionAnalysis& Analysis);

// The scope of lookups that Scope, a scope of the tree or -1, is or is in: that of the nearest function written in the
// root around it, else the scope of the root
TQueryHandle<FScope> GetLookupScope(FExpressionAnalysis& Analysis, int32 Scope);

// What the legacy analyzer reports of Local, a function written in the root, when every definition is made: of each of
// its parameters, the task RequireUnambiguousDefinition queues (LSA:9211). False if not handled.
[[nodiscard]] bool CheckLocalFunction(FExpressionAnalysis& Analysis, int32 Local);

// Whether Definition is a function of the root with no return type and no body that is a type expression: one whose
// signature no use reads
bool IsLocalFunctionWithNoReturnType(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition);

// Whether Identifier, a use, is written before every definition of Definitions, what it means, and each of them is a
// function of the root: the legacy analyzer has made none of them where it analyzes the use (CreateFunction, LSA:9859),
// and finds nothing of the name. The use is answered then: CheckLocals has nothing to decide of it.
bool IsUseBeforeLocalFunctions(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TArray<TQueryHandle<FDefinition>>& Definitions);

// Whether Identifier, a use that means Definitions, is written before a function of the root among them. OutEarlier:
// the others, which are what the legacy analyzer has of the name where it analyzes the use. The use is answered then, as
// of IsUseBeforeLocalFunctions.
bool GetDefinitionsBeforeUse(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TArray<TQueryHandle<FDefinition>>& Definitions,
	TArray<TQueryHandle<FDefinition>>& OutEarlier);

// The local, the scope and what is under the body of Definition, a function written in Scope whose identity is Function,
// into the tree. CollectChild: collects what is under a node that is analyzed as any expression, in a scope.
void CollectLocalFunction(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition, const TQueryHandle<FDefinition>& Function, int32 Scope,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// As AnalyzeMacroCall_Type (LSA:8157-8236) of MacroCall, a `type{..}` that is a value: its one expression is analyzed in a
// scope of its own, which is no control scope, and where that is a function the CExprType has the type of types of the
// function's type. False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Type(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32& OutNode);

// As AnalyzeFunctionDefinition (LSA:9782-10402) of Definition, a function written in a control scope or in the scope of a
// `type{..}`, whose identity is Function: OutNode is its CExprFunctionDefinition. False if not handled.
[[nodiscard]] bool AnalyzeLocalFunctionDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition, const TQueryHandle<FDefinition>& Function, const FExprCtx& ExprCtx,
	int32& OutNode);

// What the signatures of the functions around a function written in a body say, the outermost first
struct FEnclosingFunctionStates
{
	FFunctionState ClassFunction;
	TArray<TUniquePtr<FFunctionState>> Functions;

	// The functions of the body that the function sees and is written after
	TArray<TQueryHandle<FDefinition>> BodyFunctions;
};

// The scope the signature of Function, a function written in a body, is analyzed in: the scope it is written in, with what
// the signatures of the functions around it say of their parameters and type variables. False if not handled.
[[nodiscard]] bool GetLocalFunctionScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Function, FEnclosingFunctionStates& OutStates,
	FTypeExpressionScope& OutScope);
