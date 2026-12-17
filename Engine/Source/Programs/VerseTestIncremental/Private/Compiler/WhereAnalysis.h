// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

class FQueryRegistration;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As the text of NotRange of AnalyzeWhere (LSA:12372-12376), the glitch of a `where` that is no range of numbers
uLang::CUTF8String MakeNotRangeMessage(const char* WhereContext);

// As AnalyzeWhere (LSA:12366-12537) of a `where` in a body: its left side is analyzed, and where that is a data definition
// of an int or a float the `where` is of the range its comparisons leave. An error of any other. False if not handled.
[[nodiscard]] bool AnalyzeWhere(FExpressionAnalysis& Analysis, const VerseInc::CExprWhere& Where, const FExprCtx& ExprCtx, int32& OutNode);

// The data the analysis of a `where` reads, for a query that analyzes expressions
void AddWhereAnalysis(FQueryRegistration& Registration);
