// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"
#include "Templates/FunctionFwd.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;
class IQueryContext;

// `case(Value){Pattern => Result ..}`, as AnalyzeMacroCall_Case of the legacy analyzer: the value is kept in data with no
// name, and the arms are a chain of `if`, each of the value compared with its pattern.

// The data of AnalyzeMacroCall_Case. AddExpressionAnalysis adds it.
void AddCaseAnalysis(FQueryRegistration& Registration);

// The word of the macro, as _InnateMacros._case
const uLang::CUTF8String& GetCaseMacroWord(IQueryContext& Context);

// The scopes and the locals of MacroCall, a `case` written in Scope, into the tree, as AnalyzeMacroCall_Case enters and
// makes them: the scope of the `case`, in it the data the value is kept in, the code block of the value, and the two sides
// of each arm. CollectChild: collects what is under a node that is analyzed as any expression, in a scope.
void CollectCaseLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 Scope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// As HasAttributeClassHack of the class `ignore_unreachable` (LSA:17802, 17908, 18343, 18363, 18400), of an arm: by the name,
// which is not resolved
bool HasIgnoreUnreachableAttributeHack(IQueryContext& Context, const VerseInc::CExpressionBase& Expression);

// As the CExprComparison of an arm (LSA:18494-18509, 17958-17966): Value, the value of the `case` or a part of it, compared
// with Pattern, both nodes of the tree, through FunctionType. ArmSource: the arm. bIsLast: `<>`, of the last arm.
int32 AddCaseComparison(FExpressionAnalysis& Analysis, const VerseInc::SAstNodeId& ArmSource, bool bIsLast, const TQueryHandle<FFunctionType>& FunctionType, int32 Value, int32 Pattern);

// As AnalyzeMacroCall_Case (LSA:17983-18589). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Case(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);
