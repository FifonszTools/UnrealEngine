// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What the legacy analyzer reports of the `block{..}` members of Declaration, a declaration of a module or snippet of
// Project: of a `block{..}` that is such a member itself, and of each one in the body of a class, struct or interface. As
// AnalyzeDefinitionExpression analyzes such a member (LSA:20850-20860), in the scope it is a member of and with the context
// of a member (AnalyzeMemberDefinitions, LSA:4778): the clause of a class is a code block, analyzed with the effects of the
// class's constructor; in a module, a struct or an interface the macro is an error (AnalyzeMacroCall_Block,
// LSA:20609-20646). Adds what it reports to Glitches, and no type or lookup reads it.
// A block that is not handled reports nothing but the error of a block of a struct or an interface, which is not of its
// clause, and it is false; the glitches are those of the others.
// Not handled: a block of the class of a parametric type, and one the analysis of expressions does not handle.
bool CheckBlockClauses(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Declaration, FGlitchList& Glitches);

// The version of CheckBlockClauses, and what it reads alone. A query that calls it registers with it and
// AddExpressionAnalysis.
void AddBlockClausesCheck(FQueryRegistration& Registration);
