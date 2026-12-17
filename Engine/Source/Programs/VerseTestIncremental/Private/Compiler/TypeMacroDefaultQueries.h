// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What the legacy analyzer reports of the default of each parameter of the function of a `type{_(..):t}` that is written in
// the type of Definition, a definition of Project that is no local: in the value domain of data, the return type of a
// function, the value of a type alias and the super types of a class or interface. The function of a `type` is analyzed as
// any function (AnalyzeMacroCall_Type, LSA:8157-8235), and the default of each of its parameters by the
// Deferred_NonFunctionExpressions task of AnalyzeParam (LSA:9563-9597), with the context its `type` is analyzed in: the data
// whose value domain it is in is the data member the default is in (LSA:21778-21783), and what the function of the `type`
// has of `transacts` is allowed. Adds what it reports to Glitches, and no type or lookup reads it.
// A default that is not handled reports nothing and it is false; the glitches are those of the others.
// The defaults in the types of the parameters of a function are CheckParameterDefaults's.
// Not handled: the function of a `type` whose signature is not analyzed, a default of an explicit type parameter, a default
// that names a parameter of the function of the `type`, a default in a `type` that is in the function of another, a
// default in the super types of the class of a parametric type, and a default the analysis of expressions does not handle.
bool CheckTypeMacroDefaults(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// The version of CheckTypeMacroDefaults, and what it reads alone. A query that calls it registers with it and
// AddExpressionAnalysis.
void AddTypeMacroDefaultsCheck(FQueryRegistration& Registration);

// As CheckTypeMacroDefaults does of the return type of a function, of the `type{..}` macros in the types of the parameters
// of Function, which are at and under Params: how many defaults are analyzed. What they report goes into OutGlitches.
int32 AnalyzeParameterTypeMacroDefaults(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, const VerseInc::CExpressionBase& Params,
	FGlitchList& OutGlitches);
