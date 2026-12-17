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

// `let{..}`, and `dictate`, of which only the form is analyzed

// The data of the analysis of the two macros. AddExpressionAnalysis adds it.
void AddMacroFormAnalysis(FQueryRegistration& Registration);

// `let` and `dictate`, the names of the macros
const uLang::CUTF8String& GetLetMacroWord(IQueryContext& Context);
const uLang::CUTF8String& GetDictateMacroWord(IQueryContext& Context);

// The locals of MacroCall, a `let` written in Scope, into the tree, as AnalyzeMacroCall_Let makes them: each definition in
// the scope the `let` is in. CollectChild: collects what is under a node that is analyzed as any expression, in a scope.
void CollectLetLocals(const VerseInc::CExprMacroCall& MacroCall, int32 Scope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// As AnalyzeMacroCall_Let (LSA:20648-20688). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Let(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode);

// As AnalyzeMacroCall_Dictate (LSA:8088-8153). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Dictate(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32& OutNode);
