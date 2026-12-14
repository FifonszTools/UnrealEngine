// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

// The checks of Definition, a data definition of Project that is a member of a module or of a class, struct or interface,
// that read what its type and its value do not: the relations of its type, the effects and the access level of its class's
// constructor, and the member it overrides. Its glitches are the metadata of its output, and no type or lookup reads it.
// Each is a check of AnalyzeDataDefinition of the legacy compiler; those of an attribute by where it is written are
// DefinitionAttributeGlitchesQuery's:
// - a `var` of a module whose type is no weak map (3502)
// - a `var` of a class, and `live` with a value domain: `allocates` is required of the context, the effects of the class's
//   constructor (3512)
// - a member with no value that fewer can access than can construct its class (3593), of an interface from the upload
//   version that enforces it
// - a member that has `predicts`, its own or that of the member it overrides, of a type that cannot be one (3502)
// An extension field has nothing reported: it is no data member. Not asked of a definition in a body.
// A check that reads something that is not handled reports nothing and the output says not handled; the glitches are those
// of the other checks. Not handled: a `var` of a module whose type is a weak map, or whose relation to one is not handled;
// the effects of a class's constructor that are not known; an attribute that may be `predicts`, and a call as a specifier
// of the name, which may be an accessor; a constructor whose level is not public, and an accessibility scope, its relation
// or its text that is not handled; a `predicts` member whose type is a struct or has one in it, or is not handled.
void DataDefinitionValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);
