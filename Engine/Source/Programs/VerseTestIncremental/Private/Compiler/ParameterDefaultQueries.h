// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What the legacy analyzer reports of the default of each parameter of Function, a function of Project that is no local: as
// the Deferred_NonFunctionExpressions task of AnalyzeParam (LSA:9563-9597). The default is analyzed in the function, with
// the parameter as the data its value is, where `computes` and what the function has of `transacts` are allowed, and the
// type of the parameter is applied to it. Adds what it reports to Glitches, and no type or lookup reads it.
// A default that is not handled reports nothing and it is false; the glitches are those of the others.
// The default of a parameter of a parameter that is a function, `F(G(?X:int = 1):int)`, is analyzed the same way, with no
// data it is the value of. The defaults of the function of a `type{..}` in the type of a parameter,
// `F(G:type{_(?X:int = 1):int})`, are analyzed as those in the return type are (AnalyzeParameterTypeMacroDefaults).
// Not handled: a function whose parameters are not analyzed, a default of an explicit type parameter and of a parameter
// with no definition of the function, and a default the analysis of expressions does not handle.
bool CheckParameterDefaults(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, FGlitchList& Glitches);

// The version of CheckParameterDefaults, and what it reads alone. A query that calls it registers with it and
// AddExpressionAnalysis.
void AddParameterDefaultsCheck(FQueryRegistration& Registration);

// How many definitions at and under Node, the parameters of a function, have a default. A definition in a macro that is no
// `type{..}` is none: it is a definition of the scope the macro is analyzed in.
int32 CountParameterDefaults(IQueryContext& Context, const VerseInc::CAstNode& Node);
