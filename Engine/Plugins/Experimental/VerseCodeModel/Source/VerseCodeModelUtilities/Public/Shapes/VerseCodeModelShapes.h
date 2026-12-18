// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Shapes/VerseCodeModelShape.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API VERSECODEMODELUTILITIES_API

class FVerseCodeModelBlockExpr;
class FVerseCodeModelClass;
class FVerseCodeModelExpr;
class FVerseCodeModelNode;

/** A native predicate's answer: three-valued, since a tree read from text has no referents until the next build. */
enum class EVerseShapeVerdict : uint8
{
	No,
	Yes,
	/** Not decidable from this tree; the constraint's fallback decides. */
	Unknown
};

/** What a native predicate is asked about: one binding of a row being matched. */
struct FVerseShapeNativeContext
{
	/** The class whose container is read. */
	const FVerseCodeModelClass& Class;

	/** The bound node; for a hole on an attribute, the node carrying it. Null for a sequence. */
	const FVerseCodeModelNode* Node;

	const FVerseShapeBinding& Binding;
};

/** One value a picker offers for a hole: what to show, the text Set writes, and the definition it leads to. */
struct FVerseShapeChoice
{
	FString Label;

	FString Text;

	UE::Core::FVersePath VersePath;
};

/**
 * Convention logic a shape names by id instead of holding: a predicate for a Native constraint, the choices of a
 * hole's picker, or the placement of a created row. Any member may be unset.
 */
struct FVerseShapeNative
{
	FString Description;

	TFunction<EVerseShapeVerdict(const FVerseShapeNativeContext&)> Predicate;

	TFunction<TArray<FVerseShapeChoice>(const FVerseCodeModelClass&)> Choices;

	/** The index a created row goes to in Container, from 0 to its item count. */
	TFunction<int32(const FVerseCodeModelExpr& Container)> Placement;

	/**
	 * For a shape whose Within names this native: the list the shape reads on the class (a block, an array or a call,
	 * for its statements, elements or arguments), or null when the class has none.
	 */
	TFunction<const FVerseCodeModelExpr*(const FVerseCodeModelClass& Class)> Container;
};

/** The registry of natives, by id. Game thread only. */
class FVerseShapeNatives
{
public:
	/** Registers Native under Id, replacing what was there. */
	UE_API static void Register(FName Id, FVerseShapeNative Native);

	UE_API static void Unregister(FName Id);

	/** Null for an id nothing registered. */
	UE_API static TSharedPtr<const FVerseShapeNative> Find(FName Id);

	UE_API static TArray<FName> GetIds();
};

/** The shapes defined this session, by name, for clients that address a shape by name (the toolset, Python). Game thread only. */
class FVerseShapeLibrary
{
public:
	/** Defines Shape under its name, replacing a shape of that name. */
	UE_API static void Define(FVerseShape Shape);

	UE_API static void Remove(FName ShapeName);

	/** Null for a name no shape has. */
	UE_API static TSharedPtr<const FVerseShape> Find(FName ShapeName);

	UE_API static TArray<FName> GetNames();
};

/**
 * Shapes from text and back, matching, and reading. Writing is FVerseShapeEdits.
 *
 * Patterns are Verse with holes: `$Name` binds one node or attribute, `$$$Name` a run of a list (statements,
 * arguments), `$_` anything. A pre-pass spells each hole as a reserved identifier (HolePrefix, SequencePrefix) so the
 * body parser reads the pattern as it reads a body, then the reserved identifiers become holes again. The pattern of
 * a shape within `@Members` is a function declaration instead, read by the declaration parser the same way.
 */
struct FVerseShapes
{
	/** The reserved identifier of `$Name` is HolePrefix + Name; of `$$$Name`, SequencePrefix + Name; of `$_`, AnyName. */
	static UE_API const TCHAR* HolePrefix;
	static UE_API const TCHAR* SequencePrefix;
	static UE_API const TCHAR* AnyName;

	/**
	 * The pre-pass: Pattern with every hole spelled as its reserved identifier, holes inside strings and comments left
	 * alone. False, with the reason, for a `$` not followed by a name, or a pattern already using a reserved name.
	 */
	UE_API static bool RewriteHoles(const FString& Pattern, FString& OutReserved, FText& OutError);

	/**
	 * Parses Pattern (one statement or expression) into OutPattern, adding to InOutHoles each hole first seen, in order.
	 * False, with the reason, for text the parser refuses, more than one statement, a sequence outside a list, or a
	 * hole that is part of a name rather than all of it.
	 */
	UE_API static bool CompilePattern(const FString& Pattern, FVerseShapePattern& OutPattern, TArray<FVerseShapeHole>& InOutHoles, FText& OutError);

	/**
	 * Parses Pattern as a function declaration into OutPattern, for a shape within `@Members`: `$Name<$Access>()<transacts>:$Type =` then
	 * the body's statements, each as CompilePattern reads one. A hole may stand for the name, the access level or the
	 * return type; the specifiers and the parameter list are compared as written. False, with the reason, for text that
	 * is not a function declaration, or a hole in a place a declaration cannot take one.
	 */
	UE_API static bool CompileMemberPattern(const FString& Pattern, FVerseShapePattern& OutPattern, TArray<FVerseShapeHole>& InOutHoles, FText& OutError);

	/** Whether Shape reads the class's own members (within `@Members`) rather than the items of a list. */
	UE_API static bool IsMemberShape(const FVerseShape& Shape);

	/** A shape from one pattern string, holes unconstrained: the Verse-string front end. */
	UE_API static bool FromPattern(FName ShapeName, const FString& Within, const FString& Pattern, FVerseShape& OutShape, FText& OutError);

	/**
	 * A shape from JSON:
	 *
	 *   { "shape": "name", "within": "OnReceive", "insert": "before-last",
	 *     "pattern": "...", "alternatives": ["...", ...],
	 *     "holes": { "Factory": { "kind": "Identifier" | ["Identifier", ...], "native": "Id",
	 *                             "constraint": {...} | "constraints": [{...}, ...], "choices": "Types" } },
	 *     "defaults": { "Hole": "text" }, "key": ["Hole", ...], "hooks": ["Id", ...] }
	 *
	 * A constraint is one of {"refers_to": "/path"}, {"subtype_of": "/path"}, {"spells": "text"}, {"same": "Hole"},
	 * {"native": "Id"}, each with an optional "fallback": "name" | "accept" | "reject". "native" on a hole is a Native
	 * constraint. "pattern" is the first alternative and "alternatives" the rest; either may be absent but not both.
	 * Every hole named in "holes", "defaults" or "key" must occur in a pattern.
	 */
	UE_API static bool FromJson(const FString& Json, FVerseShape& OutShape, FText& OutError);

	/** The JSON FromJson reads, which gives back an equal shape. */
	UE_API static FString ToJson(const FVerseShape& Shape);

	/**
	 * The text Create writes: alternative Alternative with each hole replaced by its value in Values, else its default.
	 * A sequence hole on a line of its own takes one line per line of its value, or none for an empty one. False, with
	 * the reason, for a hole with neither.
	 */
	UE_API static bool Instantiate(const FVerseShape& Shape, int32 Alternative, const TMap<FName, FString>& Values, FString& OutText, FText& OutError);

	/** Whether the pattern Alternative of Shape has the hole HoleName. */
	UE_API static bool UsesHole(const FVerseShape& Shape, int32 Alternative, FName HoleName);

	/**
	 * The item, a statement or a member function, as a row of Shape: its bindings when an alternative matches and
	 * every constraint holds; unset otherwise.
	 */
	UE_API static TOptional<FVerseShapeRow> Match(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item);

	/** As Match, by structure alone: the constraints are not checked. What an edit hook is handed before they are. */
	UE_API static TOptional<FVerseShapeRow> MatchStructure(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item);

	/** Whether every pattern has structure: a pattern that is one hole needs a kind or a constraint on it, or it would match every statement. */
	UE_API static bool Validate(const FVerseShape& Shape, FText& OutError);

	/**
	 * Why Item is not a row of Shape: the first constraint that fails on an item of the pattern's structure,
	 * or that the structure differs. Empty when it is a row.
	 */
	UE_API static FString ExplainMismatch(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item);

	/**
	 * The constraint that keeps Item from being a row although it has the structure of one of Shape's patterns, said as
	 * ExplainMismatch says it. Unset when the item is a row, or when no pattern has its structure.
	 */
	UE_API static TOptional<FString> FindFailedConstraint(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item);

	/** The rows of the class's own container: one per item, matched or opaque. */
	UE_API static FVerseShapeRead Read(const FVerseCodeModelClass& Class, const FVerseShape& Shape);

	/**
	 * The items the rows stand for, in row order: the class's own members for a shape within `@Members` (those a
	 * removal has not taken out), else the container's items; none when the class has no container.
	 */
	UE_API static TArray<TWeakPtr<const FVerseCodeModelNode>> GetItems(const FVerseCodeModelClass& Class, const FVerseShape& Shape);

	/** The container's path from the class, whether or not the class has it now. Unset for a Within that is not a path (a native's, see FindContainerNative). */
	UE_API static TOptional<FVerseCodeModelNodePath> GetContainerPath(const FVerseCodeModelClass& Class, const FVerseShape& Shape);

	/** The native Within names, when it is one with a Container; null for a Within that is a path. */
	UE_API static TSharedPtr<const FVerseShapeNative> FindContainerNative(const FVerseShape& Shape);

	/**
	 * The class's own container: the block, array or call whose items are the rows; null when the class neither
	 * declares nor overrides it, or has no block clause at the position Within names, and for a shape within
	 * `@Members`, whose container is the class (see GetItems).
	 * Held, not owned: the function or block clause lets it go when its body is next read again from text.
	 */
	UE_API static TSharedPtr<const FVerseCodeModelExpr> FindContainer(const FVerseCodeModelClass& Class, const FVerseShape& Shape);

	/** The items of a container: a block's statements, an array's elements or a call's arguments; none for any other node. */
	UE_API static TArray<TWeakPtr<const FVerseCodeModelExpr>> GetContainerItems(const FVerseCodeModelExpr& Container);

	/** Where Create puts a row given no index: by the shape's Insert rule, from 0 to the container's item count. */
	UE_API static int32 GetInsertIndex(const FVerseShape& Shape, const FVerseCodeModelExpr& Container);

	/** The values a picker offers for HoleName, from its Choices source. */
	UE_API static TArray<FVerseShapeChoice> GetChoices(const FVerseCodeModelClass& Class, const FVerseShape& Shape, FName HoleName);

	/** Text with its whitespace taken out: how bound texts are compared. */
	UE_API static FString NormalizeText(const FString& Text);
};

#undef UE_API
