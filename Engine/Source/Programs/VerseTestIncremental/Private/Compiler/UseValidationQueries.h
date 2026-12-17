// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryContext.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The checks of each use of a name in what Definition declares, a definition of Project that is a member of the source: the
// rules of DefinitionUseChecks.h (3593, 3507, 2009, 3695, 2304, 3670). Its glitches are the metadata of its output, and no
// type or lookup reads it.
// A query that says what a definition is (TypeExpressionQuery, FunctionSignatureQuery, SuperTypesQuery, ModuleAliasQuery)
// checks no use: an access level, an attribute and an override link read those queries, and a rule reads all three. This
// query analyzes the same expressions again from the same scopes with every name checked, and keeps what the rules report:
// - data: its value domain
// - a function: its signature, but the defaults of its parameters, whose analysis checks their uses (ParameterDefaultsQuery)
// - a type alias: what it names
// - a class and an interface, the class of a parametric type too: its super types
// - a module alias: the module at its path, as ResolvePathToModule (LSA:7569)
// - the qualifier of the name of any definition that the legacy analyzer analyzes (AnalyzeDefinitionQualifier)
// The same use of the same name gets the same answer here as in a body. Not asked of a definition in a body, whose uses
// the analysis of the body checks.
// A check that is not handled reports nothing and the output says not handled; the glitches are those of the other checks.
// Not handled: an expression the analysis does not handle, a member TypeMembersQuery does not handle, a module alias
// ModuleAliasQuery does not handle, and a qualifier AnalyzeDefinitionQualifier does not handle before it looks its names up.
void DefinitionUseValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// The same of Using, a `using` of a module or snippet of Project, whose module UsingQuery says and checks no use: of each
// name of its operand (ResolveIdentifierToDefinition), of the module at its path (ResolvePathToModule, LSA:7569), and of
// each module from the outermost one to the one that is used, which is to be accessible from the `using` (LSA:7959-7984).
// A `using` whose `@deprecated` acknowledges its module (UsingAttributeGlitchesQuery) warns of no deprecated definition.
// Not handled: a `using` whose attributes are not, one in a package with a compat constraint root, and a name that is not
// one definition.
void UsingUseValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Using);
