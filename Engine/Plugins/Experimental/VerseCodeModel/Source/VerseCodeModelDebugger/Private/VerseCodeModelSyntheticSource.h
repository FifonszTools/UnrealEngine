// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Optional.h"

namespace UE::VerseCodeModelDebugger
{

/** What a synthetic definition is, as Verse code spells it. */
enum class ESyntheticDefinitionKind : uint8
{
	Module,
	Class,
	Interface,
	Struct
};

/** The access level of a synthetic definition. Module-level definitions are never given protected or private. */
enum class ESyntheticDefinitionAccess : uint8
{
	Public,
	Internal
};

/** The class specifiers a synthetic definition can carry. */
enum class ESyntheticDefinitionSpecifiers : uint8
{
	None = 0,
	Abstract = 1 << 0,
	Final = 1 << 1,
	Concrete = 1 << 2,
	Unique = 1 << 3
};
ENUM_CLASS_FLAGS(ESyntheticDefinitionSpecifiers);

/** One synthetic definition. */
struct FSyntheticDefinition
{
	ESyntheticDefinitionKind Kind = ESyntheticDefinitionKind::Class;
	FString Name;
	/** The index of its module in the program's definitions, or INDEX_NONE when it sits in the root module. */
	int32 ParentIndex = INDEX_NONE;
	ESyntheticDefinitionAccess Access = ESyntheticDefinitionAccess::Public;
	ESyntheticDefinitionSpecifiers Specifiers = ESyntheticDefinitionSpecifiers::None;
};

/** The proportions of a synthetic program. */
struct FSyntheticShape
{
	/** The name the shape is asked for by. */
	FString Name;
	/** The levels of modules below the root module. */
	int32 Depth = 3;
	/** The share of the definitions that are modules, interfaces and structs. The rest are classes. */
	double ModuleShare = 0.0;
	double InterfaceShare = 0.0;
	double StructShare = 0.0;
	/** The share of the classes, interfaces and structs whose name holds the word chair, for a text search to find. */
	double ChairShare = 0.0;
	/** The share of the definitions that are public. The rest are internal. */
	double PublicShare = 0.0;
};

/**
 * The shape of the given name: "lyra", also given for an empty name, has the proportions of the Lyra sample's Verse
 * program, and "deep" has the same proportions with its definitions about twice as far below the root.
 *
 * @return Unset for any other name.
 */
TOptional<FSyntheticShape> FindSyntheticShape(FStringView Name);

/** The number of definitions of each kind in a synthetic program. */
struct FSyntheticKindCounts
{
	int32 Modules = 0;
	int32 Classes = 0;
	int32 Interfaces = 0;
	int32 Structs = 0;
};

/** A synthetic program: its definitions, each module before what it holds, and what made it. */
struct FSyntheticProgram
{
	FSyntheticShape Shape;
	int32 Seed = 0;
	TArray<FSyntheticDefinition> Definitions;

	FSyntheticKindCounts CountKinds() const;
};

/**
 * Generates Count definitions in Shape from Seed. The same arguments give the same list: names, order and every value.
 * A negative Count gives an empty program.
 */
FSyntheticProgram GenerateSyntheticProgram(int32 Count, const FSyntheticShape& Shape, int32 Seed);

/**
 * Writes Program as Verse source into Folder, the folder of its root module inside a content folder that can contain
 * Verse: one file for each module of the first level, with the modules below it nested. Deletes what Folder held.
 *
 * @return The number of files written.
 */
int32 WriteSyntheticVerseSource(const FSyntheticProgram& Program, const FString& Folder);

/** The body of vce.CodeModelDebugger.WriteSyntheticSource. Args: Count=, Shape=, Seed= and Plugin=, each optional. */
void WriteSyntheticSourceCommand(const TArray<FString>& Args);

/** The body of vce.CodeModelDebugger.ClearSyntheticSource. Args: Plugin=, optional. */
void ClearSyntheticSourceCommand(const TArray<FString>& Args);

} // namespace UE::VerseCodeModelDebugger
