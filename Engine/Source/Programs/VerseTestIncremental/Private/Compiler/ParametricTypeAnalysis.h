// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// A parametric type that is called where a value is expected, `p(int)`, and as the class of an archetype, `p(int){..}`.

// As the result type AnalyzeInvocation gives a call (LSA:16835-16850): where CalleeNode, a node of the tree, is the
// identifier of a function and ReturnType the type of types of the one class that is the body of that function, the type
// of types an identifier of the class has where the root is. ReturnType of any other call. False if not handled.
[[nodiscard]] bool GetInvocationResultType(FExpressionAnalysis& Analysis, int32 CalleeNode, const TQueryHandle<FType>& ReturnType, TQueryHandle<FType>& OutResultType);

// As the branch of AnalyzeMacroCall of a name that is a function (LSA:20410-20444), `p(int){..}` as `(p(int)){..}`:
// MacroCall has two clauses and NameNode, a node of the tree, is its analyzed name, the identifier of a function; -1 of a
// name that means several functions, which OverloadedName has. The first clause is the argument of a call of the name,
// which chooses among several functions, and the type that call is is the type of the archetype the second clause is.
// False if not handled.
[[nodiscard]] bool AnalyzeFunctionMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const FOverloadedCallee* OverloadedName,
	const FExprCtx& ExprCtx, int32& OutNode);
