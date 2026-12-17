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

// `profile{..}` and `profile(Tag){..}`, as AnalyzeMacroCall_Profile of the legacy analyzer

// The data of the analysis of `profile`. AddExpressionAnalysis adds it.
void AddProfileAnalysis(FQueryRegistration& Registration);

// `profile`, the name of the macro in a package of a version that has it (EnableProfileMacro)
const uLang::CUTF8String& GetProfileMacroWord(IQueryContext& Context);

// The scope of MacroCall, a `profile` written in Scope, into the tree, as AnalyzeMacroCall_Profile enters it: that of the
// code block of its body. CollectChild: collects what is under a node that is analyzed as any expression, in a scope.
void CollectProfileLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 Scope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// As AnalyzeMacroCall_Profile (LSA:7995-8086). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Profile(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);
