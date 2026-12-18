// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Shapes/VerseCodeModelShape.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API VERSECODEMODELUTILITIES_API

class FVerseCodeModelTransactionContext;
class FVerseEditScope;

/** What a shape edit did: whether it stands, why not, and where the container's statements went. */
struct FVerseShapeEditResult
{
	bool bOk = false;

	/** Why the edit was refused; empty when it stands. */
	FText Refusal;

	/**
	 * For each statement of the container before the edit, its index after; INDEX_NONE for the one removed. Empty
	 * when the edit was refused.
	 */
	TArray<int32> IndexRemap;

	/** The row written: set, created or moved. INDEX_NONE for a removal or a refusal. */
	int32 RowIndex = INDEX_NONE;

	/** The row's key after the edit; empty for a removal or a refusal. */
	FString RowKey;
};

/** What an edit hook is told. Row is the row as it reads after a write, or before a removal. */
struct FVerseShapeEditContext
{
	const FVerseShape& Shape;

	UE::Core::FVersePath ClassVersePath;

	const FVerseShapeRow* Row = nullptr;

	/** The hole Set wrote; NAME_None for Create and Remove. */
	FName Hole;
};

/**
 * A convention's fix-up around the edits of its shape, named in the shape's "hooks" by id: making the container when
 * a class has none, a further edit after a write (such as widening a callee's access), a clean-up after a removal.
 * Each runs inside the edit's scope, so it is undone with it and refused with it: a hook fails the scope to refuse.
 */
struct FVerseShapeEditHook
{
	FString Description;

	/** Before Create, when the class has no container: makes one. Returns whether it did. */
	TFunction<bool(FVerseEditScope& Edit, const FVerseShapeEditContext& Context)> EnsureContainer;

	/**
	 * After a Set or a Create whose row has the shape's structure, before its constraints are checked: a hook may
	 * bring about what a constraint asks for, such as declaring what a bound name refers to. The row is then matched
	 * again in full, and the edit refused unless it reads as written.
	 */
	TFunction<void(FVerseEditScope& Edit, const FVerseShapeEditContext& Context)> AfterWrite;

	/** After a Remove. */
	TFunction<void(FVerseEditScope& Edit, const FVerseShapeEditContext& Context)> AfterRemove;
};

/**
 * The registry of edit hooks, by id. Three are built in: `OverrideOnCreate` (Create in a class that inherits the
 * function Within names overrides it first), `ClearBareOverride` (a Remove that leaves an override with its super
 * call alone clears the override) and `BlockClauseOnCreate` (Create in a class that lacks the block clause Within
 * names, `block[N]` with N the class's count of block clauses, adds an empty one first). Game thread only.
 */
class FVerseShapeEditHooks
{
public:
	UE_API static const FName OverrideOnCreate;
	UE_API static const FName ClearBareOverride;
	UE_API static const FName BlockClauseOnCreate;

	/** Registers Hook under Id, replacing what was there. */
	UE_API static void Register(FName Id, FVerseShapeEditHook Hook);

	UE_API static void Unregister(FName Id);

	/** Null for an id nothing registered. */
	UE_API static TSharedPtr<const FVerseShapeEditHook> Find(FName Id);

	UE_API static TArray<FName> GetIds();
};

/**
 * The edits of a shape's rows, on the write layer: each is one FVerseEditScope (one undo entry, one announcement per
 * class changed, every class put back on refusal), and each writes only what the shape addresses: Set replaces the
 * one subtree, attribute or run of statements a hole bound; Create inserts one statement; Remove and Move take or move
 * one. Statements the shape does not read stay where they are, in order.
 *
 * For a shape within `@Members` the rows are the class's own members: Create imports the instantiated declaration as
 * a function of the class (always last: the caller gives no index, or the count), Set writes a declaration's Name or
 * ReturnType, or a hole in its body (not its Access, which a save respells), Remove removes the function (an override is cleared, so the inherited
 * declaration stands again), and Move is refused, since member order carries no meaning the model reads.
 *
 * After a write the row is matched again, and the edit is refused (the scope failed, so put back) unless it reads as
 * the shape with the bindings written; the after-write hooks run first, on the structural match.
 *
 * Rows are addressed by their index in the container, as FVerseShapes::Read gives them; a caller keeping a row across
 * edits keeps its key and finds it again with FVerseShapeRead::FindRow, or follows IndexRemap.
 *
 * The overloads taking an FVerseEditScope write into it, for callers composing several edits into one action; the
 * others open a scope of their own named Description.
 */
class FVerseShapeEdits
{
public:
	/** Writes Text into what HoleName bound in the row: a node is replaced by Text parsed, an attribute set to it, a run of statements replaced by those Text spells. */
	UE_API static FVerseShapeEditResult SetHole(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex, FName HoleName, const FString& Text);

	UE_API static FVerseShapeEditResult SetHole(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex, FName HoleName, const FString& Text, const FText& Description = FText());

	/**
	 * Inserts a row of the shape's first pattern, each hole filled from Values or else its default, at Index of the
	 * container, or where the shape's insert rule says for INDEX_NONE.
	 */
	UE_API static FVerseShapeEditResult Create(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 Index, const TMap<FName, FString>& Values);

	UE_API static FVerseShapeEditResult Create(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 Index, const TMap<FName, FString>& Values, const FText& Description = FText());

	/** Takes the row out. Refused for an opaque row: a statement the shape does not read is not the shape's to remove. */
	UE_API static FVerseShapeEditResult Remove(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex);

	UE_API static FVerseShapeEditResult Remove(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex, const FText& Description = FText());

	/**
	 * Moves the row to ToIndex of the container, counted after it is taken out, as FVerseCodeModelBlockExpr::MoveStatement
	 * does. Refused for an opaque row.
	 */
	UE_API static FVerseShapeEditResult Move(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 FromIndex, int32 ToIndex);

	UE_API static FVerseShapeEditResult Move(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 FromIndex, int32 ToIndex, const FText& Description = FText());
};

#undef UE_API
