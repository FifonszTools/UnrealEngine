// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What the legacy analyzer reports of the operand of Using, a `using{..}` that is a member of a module or snippet of
// Project, where the operand is an expression UsingQuery answers nothing of from its form (IsUsingOperandExpression). As the
// Deferred_ModuleReferences task of AnalyzeMacroCall_Using analyzes any expression that is no path (LSA:7928-7952): in the
// scope as the operand sees it, with the context of a member, as what is on the left of a dot, and ErrSemantic_ExpectedModule
// where its type is no module and is not unknown. Its glitches are the metadata of its output. No lookup reads it: what the
// `using` uses is UsingQuery's answer.
// Not handled: an operand with anything in it but literals and operators that mean built-in functions, which the legacy
// compiler analyzes before the types and signatures of the program are; an operand the analysis of expressions does not
// handle; one that is no error with an error reported under it; and one whose type is a module.
void UsingOperandQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Using);
