// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchRecord.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/ScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"

namespace VerseInc
{
class CExpressionBase;
}

struct FDefinition;

// A glitch as the query that found it reports it. It says which node, not where the node is in the text.
struct FGlitch
{
	static constexpr bool bUsesPackedSerializer = true;

	// A VerseLegacy::EDiagnostic
	uint16 Id = 0;

	// Empty for the diagnostic's own text
	FOffsetString Message;

	// The node it is reported on, null if it has none
	SVstNodeRef Node;
};
NESS_REFLECT_STRUCT(, FGlitch, void, Id, Message, Node);

// Which of the build's lists of uses a use is in, as UsesOfExperimentalDefinitions, UsesOfDeprecatedDefinitions and
// UsesOfDiscontinuedDefinitions of the legacy compiler's diagnostics
enum class ETrackedUse : uint8
{
	Experimental,
	Deprecated,
	Discontinued,
};
NESS_REFLECT_ENUM(, ETrackedUse, Experimental, Deprecated, Discontinued);

// A use, in a user package, of a definition that is experimental or that an API package deprecates
struct FTrackedUse
{
	static constexpr bool bUsesPackedSerializer = true;

	ETrackedUse Kind = ETrackedUse::Experimental;

	// The accessibility root of the definition that is used
	TQueryHandle<FDefinition> Definition;
};
NESS_REFLECT_STRUCT(, FTrackedUse, void, Kind, Definition);

// What one query reported. It is the metadata of the query's output, which has none if the query reported nothing.
struct FGlitchList
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FGlitch> Glitches;
	TOffsetArray<FTrackedUse> Uses;

	bool IsEmpty() const { return Glitches.IsEmpty() && Uses.IsEmpty(); }
};
NESS_REFLECT_STRUCT(, FGlitchList, void, Glitches, Uses);

// Adds a glitch on Node, as AppendGlitch of the legacy analyzer. Node's Vst node is not opened.
// An empty Message is the diagnostic's own text.
void ReportGlitch(FGlitchList& List, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message = uLang::CUTF8String());

// Whether List has a glitch that is an error: a warning is none
bool HasError(const FGlitchList& List);

// Adds what Other has to List
void Append(FGlitchList& List, const FGlitchList& Other);

// Removes the deprecated and discontinued uses of List from First on: those of names the legacy compiler's walk of the
// references of a program does not reach, an attribute and a qualifier
void RemoveDeprecatedUses(FGlitchList& List, int32 First = 0);

// Finalizes Handle with Value, and with List as its metadata unless List has nothing.
template <typename T>
void FinalizeWithGlitches(const TOutputHandle<T>& Handle, T&& Value, FGlitchList&& List)
{
	if (List.IsEmpty())
	{
		Handle.Finalize(MoveTemp(Value));
	}
	else
	{
		Handle.FinalizeWithMetadata(MoveTemp(Value), MoveTemp(List));
	}
}

// What a query that only validates a definition outputs: its glitches are the metadata. No type or lookup reads one.
struct FDefinitionValidation
{
	static constexpr bool bUsesPackedSerializer = true;

	// Something the check reads is not handled: the check, or the part of it that reads it, is not made and reports nothing
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FDefinitionValidation, void, bNotHandled);

// A check of a declaration that is not made, or not all of it: the declaration is not known to pass it
struct FNotHandledCheck
{
	static constexpr bool bUsesPackedSerializer = true;

	// What is not checked
	FOffsetString What;

	// Where the declaration starts, as a uLang::STextRange has it
	uint32 Row = 0;
	uint32 Column = 0;
};
NESS_REFLECT_STRUCT(, FNotHandledCheck, void, What, Row, Column);

struct FSnippetGlitches
{
	static constexpr bool bUsesPackedSerializer = true;

	// What parsing and desugaring reported, then what the analysis of each member did, in source order
	TOffsetArray<FGlitchRecord> Glitches;

	// The uses the analysis of each member tracked
	TOffsetArray<FTrackedUse> Uses;

	// The checks that say they are not made: of the values in type positions, the parameter defaults, the block clauses,
	// the function bodies and the compat constraints
	TOffsetArray<FNotHandledCheck> NotHandled;
};
NESS_REFLECT_STRUCT(, FSnippetGlitches, void, Glitches, Uses, NotHandled);

// Every glitch and tracked use of Snippet, a snippet of Project whose scope is Scope, which is not read. Each glitch has its
// place in the text.
// It asks for the analysis of each member and reads only its glitch list, not its result, but for the type of a data
// definition and of a type alias, which has the handle of the analysis of the value domain or of the alias's value, and
// for whether TypePositionValuesQuery, ParameterDefaultsQuery, TypeMacroDefaultsQuery and BlockClausesQuery say not handled.
// It opens the Vst only if a list has something.
// So far of the members the value domain, the type and the value of a data definition and the checks of it that neither
// makes (DataDefinitionValidationQuery), the signature and the body of a
// function, a type alias and its value, and the specifiers of a class, struct or interface, the override links of its
// members, the checks of its members across its super types (ClassMembersValidationQuery) and those of one that is
// persistable (PersistableValidationQuery): those of a module, and the
// data and functions that are members of a class, struct or interface, the class of a parametric type too. And of every
// definition that is no local, a parameter and an enumerator too, the glitches of its name, of the definitions it
// conflicts with, of its attributes, of its dependencies and of what it overrides, and of the qualifier of its name
// (DefinitionNameQuery, DefinitionConflictsQuery, DefinitionAttributeGlitchesQuery, DefinitionDependenciesQuery,
// OverrideValidationQuery, DefinitionQualifierQuery), and of a `using` those of its attributes (UsingAttributeGlitchesQuery).
// A check that is not made, or the part of a class's check, of the checks against what a definition overrides or of the
// checks of attributes (one attribute, or a rule over several) that is not, reports nothing. And of every definition that is
// no member of a function, a `module{..}` too, the glitches of its
// access levels (DefinitionAccessLevelQuery, DefinitionAttributesQuery, DefinitionVarAccessLevelQuery,
// ScopedAccessLevelDefinitionQuery). And of each member of the snippet, of the body of a `module{..}` and of a class that is
// no definition, the form of its left side, and of a type, a `module{..}` and an `import` in a class (DefinitionQuery,
// TypeMembersQuery).
void SnippetGlitchesQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDesugaredSnippet> Snippet,
	TLazyQueryHandle<FScope> Scope);
