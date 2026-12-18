// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelNode.h"
#include "UObject/NameTypes.h"

#define UE_API VERSECODEMODELUTILITIES_API

/**
 * A shape: one declaration that is at once the read pattern of a convention's statements, the template that creates
 * one, and the address of each editable part. It is data (no closure), so it serialises, travels to Python and inverts
 * into a creation text. Convention logic a shape cannot say as data is named by id and registered natively: see
 * FVerseShapeNatives.
 *
 * A shape reads the items of one list, its container: a block's statements, an array's elements or a call's
 * arguments, or the class's own members (within `@Members`). Each item that matches one of its patterns is a row
 * with a binding per hole; every other item stays in the list as an opaque row. A shape writes only the nodes a
 * hole bound; it owns no region of code and regenerates none.
 */

/** What a pattern node is. */
enum class EVerseShapeNodeType : uint8
{
	/** A node of a given kind, with attribute tests and slots. */
	Node,
	/** A hole: binds the node in its place, of the kinds the shape's hole allows. */
	Hole,
	/** A sequence hole: binds a run of items of a list slot, from Min to Max of them. Only in a list slot. */
	Sequence,
	/** Matches when one of Options matches; the first that does gives the bindings. */
	AnyOf,
	/** Matches when Options[0] does not; binds nothing. */
	Not,
	/** Matches any node, binds nothing: `$_` in a pattern. */
	Any
};

struct FVerseShapeNode;

/** A slot of a pattern node: a named single child (Items holds zero or one), or a list (Statements, Arguments, Operands, Elements). */
struct FVerseShapeSlot
{
	FName Name;

	bool bList = false;

	TArray<FVerseShapeNode> Items;
};

/**
 * One node of a pattern tree. Kinds are compared after normalisation: a cast compares as the call a text-read tree has
 * in its place, `T[X]` for a fallible cast and `T(X)` for an infallible one, so one pattern reads a built tree and a
 * tree read from text alike.
 *
 * The root of a member pattern (a shape within `@Members`) is a node of kind Function: its attributes are the
 * declaration's Name, Access, Specifiers, ReturnType and ParameterText, its one slot the Statements of the body.
 */
struct FVerseShapeNode
{
	EVerseShapeNodeType Type = EVerseShapeNodeType::Node;

	/** For a Node: the kind compared, after normalisation (never Cast). */
	EVerseCodeModelNodeKind Kind = EVerseCodeModelNodeKind::Opaque;

	/** For a Node: attribute name to the text it must equal. See UE::VerseCodeModel::ShapeAttributes. */
	TMap<FName, FString> Attributes;

	/** For a Node: attribute name to the hole that binds it, such as a definition's Name in `$E := X`. */
	TMap<FName, FName> AttributeHoles;

	/** For a Node: its slots in the order the node lists its children. */
	TArray<FVerseShapeSlot> Slots;

	/** For a Hole or a Sequence; NAME_None for Any. */
	FName HoleName;

	/** For a Sequence. */
	int32 Min = 0;
	int32 Max = MAX_int32;

	/** For AnyOf: the alternatives; for Not: the one negated. */
	TArray<FVerseShapeNode> Options;
};

/** The attribute names a pattern node tests and a hole may bind. */
namespace UE::VerseCodeModel::ShapeAttributes
{
inline const FLazyName Name(TEXT("Name"));
inline const FLazyName Qualifier(TEXT("Qualifier"));
inline const FLazyName Operator(TEXT("Operator"));
/** `Round` or `Square`. */
inline const FLazyName Bracketing(TEXT("Bracketing"));
/** A block's EVerseCodeModelBlockForm or a loop's EVerseCodeModelLoopForm, by name. */
inline const FLazyName Form(TEXT("Form"));
/** `true` or `false`. */
inline const FLazyName IsVar(TEXT("IsVar"));
inline const FLazyName DeclaredType(TEXT("DeclaredType"));
/** An archetype's type as spelled. */
inline const FLazyName TypeText(TEXT("TypeText"));

/**
 * The name of an archetype's Index-th argument, which a hole binds in `T{$Name := $Value}`. An argument whose name is a
 * hole is matched by position, its value through ArgumentSlot(Index); one written by name is matched by name.
 */
inline FName ArgumentName(int32 Index)
{
	return FName(*FString::Printf(TEXT("ArgumentName.%d"), Index));
}

/** The slot of an archetype's Index-th argument's value, for an argument a pattern matches by position. */
inline FName ArgumentSlot(int32 Index)
{
	return FName(*FString::Printf(TEXT("Argument.%d"), Index));
}

/** The argument index ArgumentName(Index) spells, or INDEX_NONE for any other attribute. */
inline int32 ParseArgumentNameIndex(FName Attribute)
{
	const FString Text = Attribute.ToString();
	return Text.StartsWith(TEXT("ArgumentName.")) && Text.RightChop(13).IsNumeric() ? FCString::Atoi(*Text.RightChop(13)) : INDEX_NONE;
}
/** A literal's or an opaque node's text. */
inline const FLazyName Text(TEXT("Text"));

// A member pattern's declaration, beyond Name. Access and ReturnType may be holes; Specifiers and ParameterText are compared as written.

/** The access level as the declaration spells it, `public`; empty for one that states none, an override that inherits it included. Read only: a save writes it. */
inline const FLazyName Access(TEXT("Access"));
/** `override` and `final` where declared, then the call specifiers in order, space-separated: `override transacts decides`. */
inline const FLazyName Specifiers(TEXT("Specifiers"));
inline const FLazyName ReturnType(TEXT("ReturnType"));
/** The parameter list with its parentheses, as the printer spells it: `()`, `(Event:shp_event)`. */
inline const FLazyName ParameterText(TEXT("ParameterText"));

/** Whether Attribute spells a type: DeclaredType, TypeText or ReturnType. One hole may bind a type in several of these at once, `:$T = $T{}`. */
inline bool IsTypeAttribute(FName Attribute)
{
	return Attribute == DeclaredType || Attribute == TypeText || Attribute == ReturnType;
}
}

/** The slot names a pattern node lists beyond UE::VerseCodeModel::Slots: the lists of a node. */
namespace UE::VerseCodeModel::ShapeSlots
{
/** The class's own members, as a container: `within` is `@Members`, each field or function a row, in the order GetChildNodes lists them. */
inline const FLazyName Members(TEXT("@Members"));
inline const FLazyName Statements(TEXT("Statements"));
inline const FLazyName Arguments(TEXT("Arguments"));
inline const FLazyName Operands(TEXT("Operands"));
inline const FLazyName Elements(TEXT("Elements"));
}

/** A pattern: the text it was written as, and the tree compiled from it. */
struct FVerseShapePattern
{
	/** The pattern as written, holes as `$Name`, `$$$Name` and `$_`. */
	FString Text;

	/** Text with every hole spelled as its reserved identifier: what is parsed, and what Create fills in. */
	FString ReservedText;

	FVerseShapeNode Root;
};

/** What a referent constraint does when the tree has no referent, as a tree read from text has none until the next build. */
enum class EVerseShapeFallback : uint8
{
	/** Compare by name: the bound name against the path's last segment, or a definition found by name. */
	ByName,
	Accept,
	Reject
};

enum class EVerseShapeConstraintKind : uint8
{
	/** The bound name refers to the definition at Argument. */
	RefersTo,
	/**
	 * The bound name refers to the class at Argument or a class deriving from it, or to a function whose return type
	 * is such a class (a factory of it).
	 */
	SubtypeOf,
	/** The bound text equals Argument, whitespace aside. */
	Spells,
	/** The bound text equals the text of the hole Argument names, whitespace aside. */
	Same,
	/** The predicate registered under the id Argument decides; see FVerseShapeNatives. */
	Native
};

struct FVerseShapeConstraint
{
	EVerseShapeConstraintKind Kind = EVerseShapeConstraintKind::Spells;

	/**
	 * For RefersTo and SubtypeOf, a Verse path ("/x.com/m/quest_base") or a bare name ("quest_base"), looked up in the
	 * module of the class being read; for Spells the text, for Same the hole, for Native the id.
	 */
	FString Argument;

	/** For RefersTo and SubtypeOf, and for a Native predicate that answers Unknown. */
	EVerseShapeFallback Fallback = EVerseShapeFallback::ByName;
};

/** A hole as the shape declares it: what it may bind and what constrains it. */
struct FVerseShapeHole
{
	FName Name;

	/** Whether the pattern spells it `$$$Name`. */
	bool bSequence = false;

	/** The kinds it may bind, after normalisation; empty for any expression. Not checked for a hole on an attribute. */
	TArray<EVerseCodeModelNodeKind> Kinds;

	TArray<FVerseShapeConstraint> Constraints;

	/**
	 * Where a picker's choices come from: `Types` (classes satisfying a SubtypeOf constraint), `Functions` (functions
	 * taking no parameter that the class can call, whose return type satisfies it), a native id, or none.
	 */
	FName Choices;
};

/** Where Create puts a row when the caller gives no index. */
namespace UE::VerseCodeModel::ShapeInsert
{
inline const FLazyName End(TEXT("end"));
inline const FLazyName Start(TEXT("start"));
/** Before the container's last statement, the deferral or result a handler list falls through to. */
inline const FLazyName BeforeLast(TEXT("before-last"));
}

struct FVerseShape
{
	FName Name;

	/**
	 * The container, as a node path from the class: a function's name for its body ("OnReceive"), or a block under it
	 * ("OnReceive.0.Then"); a block clause for its body ("block[0]"), or a block under it ("block[0].0.Then"); or the
	 * id of a native whose Container finds it, for a list no fixed path reaches; or `@Members`, the class's own
	 * members, whose patterns are function declarations.
	 */
	FString Within;

	/** A ShapeInsert name, or the id of a native placement. */
	FName Insert = UE::VerseCodeModel::ShapeInsert::End;

	/** The patterns a row may match, in order; Create writes the first. */
	TArray<FVerseShapePattern> Alternatives;

	/** Every hole the patterns use, in order of first use. */
	TArray<FVerseShapeHole> Holes;

	/** The text Create writes for a hole it is not given; may name other holes as `$Name`. */
	TMap<FName, FString> Defaults;

	/** The holes whose texts together identify a row across edits that move it. */
	TArray<FName> Key;

	/** Ids of edit hooks run around Create, Set and Remove; see FVerseShapeEditHooks. */
	TArray<FName> Hooks;

	UE_API const FVerseShapeHole* FindHole(FName HoleName) const;
};

/** Whether a binding's referent comes from a build, from a lookup by name, or is not known. */
enum class EVerseShapeResolution : uint8
{
	/** Not a name, or nothing a constraint asked about. */
	NotApplicable,
	/** The last build resolved it. */
	Resolved,
	/** The tree has no referent (read from text); found by name, or accepted by a constraint's fallback. */
	ByName,
	/** The tree has no referent and nothing was found by name. */
	Unresolved
};

/** What a hole bound in one row. */
struct FVerseShapeBinding
{
	FName Hole;

	/**
	 * For a node hole, the bound node; for a hole on an attribute, the node carrying the attribute; for a sequence, one
	 * path per item, in order. A node or attribute hole the pattern uses more than once has one path per use, all
	 * with the same text.
	 */
	TArray<FVerseCodeModelNodePath> NodePaths;

	/** For a hole on an attribute: which one. */
	FName Attribute;

	/** For a sequence: the list the items are in, and where the run starts in it. Set even for an empty run. */
	FVerseCodeModelNodePath ListPath;
	int32 ListStart = INDEX_NONE;

	/**
	 * The bound text: the node's Verse text, the attribute's value, or the items' texts one per line, each after its
	 * prefix comment's lines written `# ...`, as a text box shows statements and as Set reads them back.
	 */
	FString Text;

	/** For a sequence: each item's Verse text, in order, its comment lines before it as in Text. */
	TArray<FString> ItemTexts;

	/** What the bound name refers to, by the build or by name; empty when not known or not a name. */
	UE::Core::FVersePath Referent;

	EVerseShapeResolution Resolution = EVerseShapeResolution::NotApplicable;
};

/** An item of the container, a statement or a member: a match of the shape, or an opaque item the shape does not read. */
struct FVerseShapeRow
{
	/** The item's position in the container. */
	int32 Index = INDEX_NONE;

	FVerseCodeModelNodePath NodePath;

	/** The alternative matched; INDEX_NONE for an opaque row. */
	int32 Alternative = INDEX_NONE;

	TArray<FVerseShapeBinding> Bindings;

	/** The key holes' texts joined by `|`, with `#2`, `#3` after the first row of an equal key; empty for an opaque row. */
	FString Key;

	/** The statement's Verse text, or the member's declaration text. */
	FString Text;

	bool IsOpaque() const { return Alternative == INDEX_NONE; }

	UE_API const FVerseShapeBinding* FindBinding(FName HoleName) const;
};

/** The rows of one container. */
struct FVerseShapeRead
{
	/** Whether the class has the container: false for a class that neither declares nor overrides it. Always true within `@Members`. */
	bool bHasContainer = false;

	/** The container's path; the class's own path, with no step, within `@Members`. */
	FVerseCodeModelNodePath ContainerPath;

	TArray<FVerseShapeRow> Rows;

	/** The row whose key is Key, or null. */
	UE_API const FVerseShapeRow* FindRow(const FString& Key) const;

	/** The matched rows, in container order. */
	UE_API TArray<const FVerseShapeRow*> GetMatches() const;
};

#undef UE_API
