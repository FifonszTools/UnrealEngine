// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class IQueryContext;
struct FDesugaredProject;
struct FTypeExpression;
struct FTypeExpressionScope;
namespace VerseInc
{
class CExprMacroCall;
}

// Of MacroCall where Scope expects a type of a member of a module, whose name is the definition of data, `(A:int){..}`.
// The legacy analyzer analyzes the name first, as a definition of the module, and a name that is no type and no function
// is no macro: the macro call is an error and its clauses are not analyzed (AnalyzeMacroCall, LSA:20396-20503). Result is
// the unknown type. The data is a member of the module, which reports what is its own.
// Not handled: in a class and in a signature, a name that is a function, data whose type is a type of types or has the
// unknown type in it, and a macro with attributes.
void AnalyzeDefinitionMacroNameInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope,
	const VerseInc::CExprMacroCall& MacroCall, FTypeExpression& Result);
