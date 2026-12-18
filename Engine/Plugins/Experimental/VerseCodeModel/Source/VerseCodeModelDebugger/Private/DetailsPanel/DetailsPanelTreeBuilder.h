// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

class FDetailsPanelFieldNode;
class FDetailsPanelFunctionNode;
class FDetailsPanelGroupNode;
class FDetailsPanelNode;
class FVerseCodeModel;
class FVerseCodeModelCompositeValue;
class FVerseCodeModelExpr;
class FVerseCodeModelField;

namespace UE::VerseCodeModelDebugger
{

/**
 * Builds the details panel's node tree for a Verse class, or for a module: a module has the Fields and Functions
 * headings alone, and nothing inherited under them.
 *
 * Descends through *values*: a row expands into whatever slots its value reports, whatever kind that
 * value is. A value's slots are finite - they come from a parsed expression - so the walk terminates on
 * its own. The one thing that must stay a leaf is a slot with no authored value: expanding one by its
 * declared type would recurse forever on a self-referential class.
 *
 * Under the class's root sit three heading groups, Attributes, Fields, then Functions. Attributes holds the class's
 * own, which is all there are: Verse does not inherit them; under an attribute whose arguments are an archetype sit
 * the rows of its members, as under a field. Fields and Functions each hold the class's own members
 * directly and the inherited ones in a group per declaring type. A function row is its signature; under it, when
 * the function has a body, sits one row per expression of that body, the body block first.
 */
struct FDetailsPanelTreeBuilder
{
	/**
	 * @param InVersePath	Verse path of the class or the module to build for.
	 * @return The root group, or null when that path is neither.
	 */
	static TSharedPtr<FDetailsPanelGroupNode> BuildScopeTree(
		const FVerseCodeModel& CodeModel,
		const UE::Core::FVersePath& InVersePath);

private:
	/** Makes the row for the slot at SlotIndex of Composite, which is ParentNode's value. Null to leave the row out. */
	using FMakeSlotNode = TFunctionRef<TSharedPtr<FDetailsPanelFieldNode>(
		const FDetailsPanelFieldNode& ParentNode,
		const FVerseCodeModelCompositeValue& Composite,
		int32 SlotIndex)>;

	/**
	 * Adds a row under ParentRow for each slot in ValueNode's value, and under each the rows of its own slots. Does
	 * nothing when the value has none. A value that is a call has a row for each of its literal arguments instead.
	 *
	 * @param ParentRow		ValueNode itself for a field; the attribute's row for an attribute's arguments, whose
	 *						ValueNode is not a row of the tree.
	 */
	static void AppendValueMembers(
		FDetailsPanelNode& ParentRow,
		const FDetailsPanelFieldNode& ValueNode,
		FMakeSlotNode MakeSlotNode,
		int32 Depth);

	/**
	 * Adds a row for Expr under ParentRow, then one for every expression under it. A child that is not an
	 * expression - the value a Literal wraps - gets no row.
	 */
	static void AppendBodyNodes(
		FDetailsPanelNode& ParentRow,
		const FDetailsPanelFunctionNode& FunctionRow,
		const FVerseCodeModelExpr& Expr,
		FString StepLabel,
		int32 Depth);
};

} // namespace UE::VerseCodeModelDebugger
