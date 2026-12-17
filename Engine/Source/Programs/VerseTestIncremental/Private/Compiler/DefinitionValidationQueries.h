// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Misc/EnumClassFlags.h"
#include "QueryEngine/QueryContext.h"

// A check DefinitionValidationQuery makes of a definition
enum class EDefinitionCheck : uint16
{
	None = 0,

	// Of a definition that is no local
	DefinitionName = 1 << 0,
	Qualifier = 1 << 1,
	Conflicts = 1 << 2,
	Dependencies = 1 << 3,
	Overrides = 1 << 4,

	// Of a function, of data, and of the type of either or of a type alias
	Function = 1 << 5,
	ParameterDefaults = 1 << 6,
	Data = 1 << 7,
	TypeMacroDefaults = 1 << 8,

	// Of a `block{..}` member of a module, and of a class, struct or interface
	BlockClauses = 1 << 9,
	ClassMembers = 1 << 10,
	ClassSuperTypes = 1 << 11,
	Persistable = 1 << 12,
};
ENUM_CLASS_FLAGS(EDefinitionCheck);
NESS_REFLECT_ENUM(, EDefinitionCheck, None, DefinitionName, Qualifier, Conflicts, Dependencies, Overrides, Function, ParameterDefaults, Data, TypeMacroDefaults, BlockClauses, ClassMembers, ClassSuperTypes, Persistable);

// The checks of a definition that are not handled, or not all of them: the definition is not known to pass them
struct FDefinitionChecksNotHandled
{
	static constexpr bool bUsesPackedSerializer = true;

	// Of EDefinitionCheck
	uint16 Checks = 0;

	bool Has(EDefinitionCheck Check) const { return (Checks & static_cast<uint16>(Check)) != 0; }
};
NESS_REFLECT_STRUCT(, FDefinitionChecksNotHandled, void, Checks);

// Makes Checks of Definition, a definition of Project that is a member of the source and in no body: the checks that read
// the definition alone, each of which applies to a definition of some kind. Its glitches are the metadata of its output,
// and no type or lookup reads it.
// The output has no value unless a check is not handled. Of the name, the qualifier, the conflicts and the dependencies,
// one that is not reports nothing; of the others the glitches are those of the parts that are made.
void DefinitionValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionChecksNotHandled> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition,
	EDefinitionCheck Checks);
