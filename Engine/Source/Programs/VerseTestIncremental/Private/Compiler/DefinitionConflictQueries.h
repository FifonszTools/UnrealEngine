// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

class FQueryRegistration;
struct FExpressionAnalysis;

// Whether Definition, a definition of Project that is a member of the source, is ambiguous with another definition of its name
// that is found from the scope it is written in: as RequireUnambiguousDefinition of the legacy compiler, with its
// CollectConflictingDefinitions and DoesDefinitionPrecede. Its glitches are the metadata of its output, and no type or lookup
// reads it.
// A definition that is not accessible from the scope, or that the package cannot see, is no conflict, nor is a function whose
// parameters are distinct from those of Definition, nor a member of another class that overrides what Definition overrides.
// Of two definitions of one scope the later one in the source is reported, and of more than two each. In different scopes
// each is reported where it is asked of.
// Not asked of a definition in a body, of the function of a `type{..}`, nor of the class of a parametric type.
// Of a `module{..}` definition the module is checked, from the module it is in, and reported at the definition that is the
// module's node. The lookup is made with the qualifier of the definition's name.
// Not handled, and then nothing is reported: a module whose node is a directory; a parameter of a function whose signature
// is not handled; a function of the message that cannot be described; and where a qualifier, a lookup, a level, a type, a
// signature, an override link or a relation of two types it reads is not handled, or the order of two definitions is not
// known.
void DefinitionConflictsQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// The same of Local, a row of the locals of the tree of Analysis, once the root is analyzed and each local has its type:
// what the legacy compiler's task finds from the control scope the local is in, the locals that are visible from it, whatever
// the order they are written in, and then what the scope of the root finds. A nested control scope is a scope of its own;
// the local of a body that is one definition is of the function's scope, as its parameters. `(local:)X` is checked against
// the locals and the parameters alone. A local with no value domain that is ambiguous with a `var` alone is reported as a
// `set` that was meant. Its glitches are the root's, in Analysis.Glitches. InOutInConflict, one per local of the tree, is
// set of Local and of each local it is ambiguous with: a conflict is reported of the pair, of two definitions of one scope
// by the second one alone.
// False if not handled. A query that calls it registers with AddDefinitionConflicts.
[[nodiscard]] bool RequireUnambiguousLocal(FExpressionAnalysis& Analysis, int32 Local, TArray<bool>& InOutInConflict);

void AddDefinitionConflicts(FQueryRegistration& Registration);
