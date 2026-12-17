// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/AstName.h"
#include "Compiler/Ast/Expression.h"
#include "NessCtti.h"
#include "QueryEngine/NessCoreBindings.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Memory/MemoryView.h"

#include "uLang/Common/Containers/SharedPointer.h"

namespace VerseInc
{
// Identifies one node of an Ast tree, in a way that survives edits elsewhere in the tree.
//
// A node's id is a hash of its parent's id and of what the node is to its parent:
// - a definition that has a name: that name, so its id does not depend on what else is defined next to it;
// - anything else: its position among its parent's other children.
//
// In this class:
//
//     c := class:
//         Base:int = 10
//         Twice(X:int):int = X + X
//
// changing `10` to `10 + 1` gives new ids only to nodes under that value: `Base` itself and its `int` keep theirs,
// as does everything in `Twice`. Adding a third definition changes no existing id.
// Renaming `Base` does change the ids of `Base` and everything in it: it counts as a new definition.
struct SAstNodeId
{
	static constexpr bool bUsesPackedSerializer = true;

	// 0 is the root of the tree
	uint64 Hash = 0;
};
NESS_REFLECT_STRUCT(VerseInc, SAstNodeId, void, Hash);

// The Ast of one top-level member of a snippet
struct SAstTree
{
	SAstTree() = default;

	// Gives the nodes of InRoot their ids. InRoot must not change afterwards. Names is the list its names refer to.
	SAstTree(const uLang::TSRef<CExpressionBase>& InRoot, const CAstNameList& Names);

	// Null if the tree has no such node
	const CExpressionBase* FindNode(const SAstNodeId& Id) const;

	// Position in Nodes, INDEX_NONE if the tree has no such node
	int32 FindNodeIndex(const SAstNodeId& Id) const;

	uLang::TSPtr<CExpressionBase> Root;

	// Every node under Root, in the order they are saved: a node, then what is under it
	::TArray<const CExpressionBase*> Nodes;

	// The id of each of Nodes. Not saved: they are worked out from the tree and DefinitionNames.
	::TArray<SAstNodeId> Ids;

	// A definition under Root that has a name: its position in Nodes, and a hash of the name
	struct SDefinitionName
	{
		int32 NodeIndex = 0;
		uint64 NameHash = 0;
	};

	// In the order of Nodes. Saved, as a name's text cannot be read while a tree is loaded.
	::TArray<SDefinitionName> DefinitionNames;

	// An id and the position in Nodes of the node that has it
	struct SIdIndex
	{
		uint64 Hash = 0;
		int32 NodeIndex = 0;
	};

	// Sorted by id, for FindNodeIndex. Not saved.
	::TArray<SIdIndex> NodesById;
};

/**
 * Binary form of an Ast tree. Equal trees save to equal bytes.
 * Only the nodes the desugarer makes are supported, and what analysis adds to a node is not saved.
 */
::TArray64<uint8> SaveAstTree(const SAstTree& Tree);

/** Has no root if the blob is not one that SaveAstTree wrote. */
SAstTree LoadAstTree(FMemoryView Blob);
} // namespace VerseInc

// A tree is saved by Ness as the bytes SaveAstTree writes. The binding is in AstSerializer.cpp.
namespace Ness
{
template <> struct TTypename<VerseInc::SAstTree> { inline static constexpr std::string_view DeclName = "AstTree"; };
template <> struct TOccupancyOf<VerseInc::SAstTree> : FRequireAll {};
} // namespace Ness
