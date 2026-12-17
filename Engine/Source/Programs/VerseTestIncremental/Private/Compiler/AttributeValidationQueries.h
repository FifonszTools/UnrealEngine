// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AstSerializer.h"
#include "Compiler/AttributeArgumentQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

struct FDefinitionUse;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// An attribute with arguments that the checks of the attributes had analyzed
struct FAttributeWithArguments
{
	static constexpr bool bUsesPackedSerializer = true;

	// The attribute's expression, in the definition's top-level member
	VerseInc::SAstNodeId Node;

	// As AttributeArgumentsQuery analyzed it
	TQueryHandle<FAttributeArguments> Arguments;
};
NESS_REFLECT_STRUCT(, FAttributeWithArguments, void, Node, Arguments);

// What DefinitionAttributeGlitchesQuery outputs: its glitches are the metadata. No type or lookup reads one.
struct FAttributeValidationResult
{
	static constexpr bool bUsesPackedSerializer = true;

	// As FDefinitionValidation has it
	bool bNotHandled = false;

	// Each attribute with arguments that is analyzed, which the identifier dump prints the tree of
	TOffsetArray<FAttributeWithArguments> WithArguments;
};
NESS_REFLECT_STRUCT(, FAttributeValidationResult, void, bNotHandled, WithArguments);

// The checks of the attributes of Definition, a definition of Project that is a member of the source: whether each may be
// used where it is written, as DeferredValidateAndPropagateAttributes of the legacy compiler at each place it is called for a
// definition, and AnalyzeFinalAttribute. Its glitches are the metadata of its output, and no type or lookup reads it.
// Of a data definition also what the attributes task of AnalyzeDataDefinition reports of an attribute by where it is
// written: `predicts` on data that is no member of a class (3604), `predicts_extern` with no `predicts` and on a member of
// a struct (3604), `native` on a member of a class that is not native (3561) and on data of a module (3502).
// Of a function what the attributes task of AnalyzeFunctionDefinition reports of an attribute by where it is written:
// `native` on a method of an interface (3502), `native` or `native_callable` on a method of a class or struct that is not
// native (3561), `native_callable` on a constructor (3604) and `constructor` on a function that is not of a module (3604).
// It reads the attributes as DefinitionAttributesQuery has them, each with the class it is, and of each class the
// `attribscope_` classes among its own attributes: of a built-in class those of the table, of a class of the source those of
// its name and of its definition. A class of the source is an attribute class by its super types, up to the built-in
// `attribute` (IsAttributeType); one that is none, and a type alias of one, is reported (3553).
// Of the name of each attribute also the checks of its use from the scope it is looked up in, by the rules of
// DefinitionUseChecks.h: the package of the class or the type alias it means is depended on (3507), that definition may be
// accessed (3593), and what is reported of one that is deprecated, discontinued or experimental (2009, 3695, 2304).
// Not asked of a definition in a body. A parameter and a type variable have no attributes that are analyzed.
// Of an attribute DefinitionAttributesQuery has no class of, what the legacy compiler reports where it is of none: a
// definition (3553, "Definitions are not allowed directly in attribute expressions"), and a name, a type former or a literal,
// analyzed as where a type is written (AnalyzeTypeTypes, with no ring check: no type reads an attribute): what that
// reports, 3547 of what is no type, and 3553 of a type that is no class.
// Of an attribute with arguments that AttributeArgumentsQuery analyzes: what its analysis reports, whatever its part does,
// and of an archetype the checks of the class it is of, as GetAttributeType has it (LSA:10995-11001). One that is an error
// is of no class. The uses in it are checked where it is analyzed. The output lists each one, with its tree.
// Of the macro that is the value of a type or module definition: attributes on the macro, and on its name where the macro
// is not `class`, `struct`, `interface` or `enum` (3604). Of an enumeration: `open` or `closed` twice (3681), and both (3604).
// The check is made in parts, and a part that is not handled reports nothing while the others are made. Each attribute is a
// part: the legacy compiler validates each in a task that reads that attribute, its class and the kind of the definition
// alone (3596, 3553, 3593, 3507). Each rule that reads all the attributes is a part, and is not handled where one of them is:
// `final` (AnalyzeFinalAttribute), those of `predicts`, `predicts_extern` and `native` on data, those of `native`,
// `native_callable` and `constructor` on a function, and `open` and `closed` of an enumeration.
// Not handled as a whole, and then nothing is reported: a `union`, and a definition whose kind is not stated.
// Not handled parts: an attribute whose class is not handled and that is none of the above, as a call or a macro call
// AttributeArgumentsQuery does not handle, a name the legacy compiler takes before any lookup, a name whose lookup reads
// an override link, and a dotted name on a definition that is no data; an attribute whose class is a class of the source
// with a super type that is not handled;
// an attribute of whose name a check of its use is not handled (DefinitionUseChecks.h); an attribute of a
// class whose own super class chain is not handled; an attribute of a `module{..}` definition after the first explicit one
// of its module; the rules of data with a call among the specifiers of its name, which may be an accessor, or in a class
// whose attributes are not handled; those of a method with `native`, `native_callable` or `constructor` of a class whose
// attributes are not handled, of a class in a class, and of a class that is the body of a function marked `constructor`.
// Not checked: the effects of a function, which are the attributes of its invocation, and the attributes of a super type.
void DefinitionAttributeGlitchesQuery(IQueryContext& Context, TOutputHandle<FAttributeValidationResult> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// What the checks of the attributes of a `using` say
struct FUsingAttributeValidation
{
	static constexpr bool bUsesPackedSerializer = true;

	// As FDefinitionValidation has it
	bool bNotHandled = false;

	// As _AcknowledgedDeprecatedUsingNodes has the `using`: its `@deprecated` acknowledges the deprecated module it uses
	bool bAcknowledgesDeprecated = false;
};
NESS_REFLECT_STRUCT(, FUsingAttributeValidation, void, bNotHandled, bAcknowledgesDeprecated);

// The checks of the attributes of Using, a `using` of a module or snippet of Project: as AnalyzeUsingAttributes of the legacy
// compiler, only `@deprecated` is allowed (3604), and attributes on the name of the macro are not (3604). Each attribute is
// analyzed as one of a definition is, with the checks of its name's use. Its glitches are the metadata of its output.
// It is a query of its own because it looks names up from the scope the `using` is in, which UsingQuery makes.
// A `@deprecated` alone, in Epic's code, on a `using` that uses a module acknowledges that the module is deprecated, and
// warns where it is not (2309).
// Not handled: an attribute whose class is not, and a module whose attributes are not.
void UsingAttributeGlitchesQuery(IQueryContext& Context, TOutputHandle<FUsingAttributeValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Using);

// Where an attribute of a body is written
enum class EBodyAttributeSource : uint8
{
	// On an expression, as a `return`
	Expression,

	// On the name of a local, on its definition and on its `var`
	LocalName,
	LocalDefinition,
	LocalVar,

	// On the name of a function written in a body
	LocalFunctionName,

	// On an identifier that means a function
	FunctionIdentifier,
};

// The checks of the attributes of Attributed, written at Source in the body of Function, or in the value of the data
// definition or in a `block` clause of the class Function is: each is analyzed as
// AnalyzeAttributes of the legacy compiler analyzes one (LSA:11016-11067), with its names looked up from the scope of Use,
// and validated as DeferredValidateAndPropagateAttributes validates one written there (LSA:11070-11459). Use: the use of a
// name of an attribute, whose list has what is reported. OutAttributes: each as it is analyzed.
// False if not handled. A query that calls it registers with AddTypeExpressionAnalysis.
[[nodiscard]] bool ValidateBodyAttributes(const FDefinitionUse& Use, const TQueryHandle<FDefinition>& Function, const VerseInc::CExpressionBase& Attributed, EBodyAttributeSource Source,
	TArray<FDefinitionAttribute>& OutAttributes);
