// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelNode.h"
#include "UObject/NameTypes.h"

class FVerseCodeModelExpr;
class FVerseCodeModelFunction;

namespace UE::VerseCodeModel::ShapesPrivate
{

struct FViewSlot
{
	FName Name;

	bool bList = false;

	TArray<const FVerseCodeModelExpr*> Items;
};

/**
 * An expression as patterns see it: a kind, the attributes a pattern tests and the slots it descends into. The one
 * normalisation is here: a cast reads as the call a text-read tree has in its place, its type the callee.
 */
struct FExprView
{
	EVerseCodeModelNodeKind Kind = EVerseCodeModelNodeKind::Opaque;

	TMap<FName, FString> Attributes;

	TArray<FViewSlot> Slots;

	const FViewSlot* FindSlot(FName Name) const
	{
		return Slots.FindByPredicate([Name](const FViewSlot& Slot) { return Slot.Name == Name; });
	}
};

FExprView MakeView(const FVerseCodeModelExpr& Expr);

/** A function as a member pattern sees it: kind Function, the declaration's attributes, and its body's Statements. */
FExprView MakeMemberView(const FVerseCodeModelFunction& Function);

/** The hole a reserved identifier spells, or NAME_None; bSequence tells `vcm_seq_` from `vcm_hole_`. */
FName ParseReservedName(const FString& Identifier, bool& bSequence, bool& bAny);

/** Whether Text holds a reserved prefix anywhere: a hole that is part of a name rather than all of it. */
bool ContainsReservedPrefix(const FString& Text);

} // namespace UE::VerseCodeModel::ShapesPrivate
